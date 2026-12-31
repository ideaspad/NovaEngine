"""Explicit V05 authoring operations. The cold reader never calls these."""
from collections.abc import Mapping
from dataclasses import dataclass
import json
import os
from pathlib import Path
import shutil
import tempfile
from types import MappingProxyType

from .registry import (CookError, MAX_ASSETS, MAX_METADATA_BYTES, _read_bounded,
                       _validate_rel_path, canonical, digest, document)
from .source_index import (History, Reference, SourceIndex, _check_path, _guid,
                           _key, _local, _reference_fields, scan_project)


def referrers(index: SourceIndex, guid: str, local_id=None) -> tuple[Reference, ...]:
    """Find all resolved fields including old Keys, optionally filtered by slice."""
    _guid(guid, "guid")
    if local_id is not None:
        _local(local_id, "localId")
    return tuple(edge for edge in index.references
                 if edge.target == guid and (local_id is None or edge.local_id == local_id))


def _check_files(names, role):
    if not isinstance(names, list):
        raise CookError("invalid_history", path=role)
    used = {"nova.project.json": "nova.project.json"}
    for name in names:
        if not isinstance(name, str):
            raise CookError("invalid_history", path=role)
        _validate_rel_path(name)
        folded = name.casefold()
        if folded in used:
            raise CookError("duplicate_path", path=role, paths=[used[folded], name])
        used[folded] = name


def read_history(root) -> dict:
    """Read only the declared identity shards of a project revision.

    Keep file names and replay order even for empty shards. Source and
    reference checks remain the responsibility of scan_project after merge.
    """
    remaining = MAX_METADATA_BYTES

    def read(name):
        nonlocal remaining
        path = _check_path(root, name)
        if not path.is_file():
            raise CookError("missing_input", path=name)
        data = _read_bounded(path, remaining, MAX_METADATA_BYTES, "metadata_budget", name)
        remaining -= len(data)
        return document(data, name)

    try:
        root = Path(root).resolve()
        names = read("nova.project.json").get("identityFiles", [])
        _check_files(names, "nova.project.json")
        return {"identityFiles": names, "documents": {name: read(name) for name in names}}
    except OSError as error:
        raise CookError("source_io", path=error.filename, reason=str(error)) from error


def _streams(obj, role, sharded):
    history = History()
    if not sharded:
        history.replay(obj, role)
        return {"": obj["events"]}
    if not isinstance(obj, dict) or set(obj) != {"identityFiles", "documents"}:
        raise CookError("invalid_history", path=role)
    names, docs = obj["identityFiles"], obj["documents"]
    _check_files(names, role)
    if not isinstance(docs, dict) or set(docs) != set(names):
        raise CookError("invalid_history", path=role)
    streams = {}
    for name in names:
        history.replay(docs[name], f"{role}/{name}")
        streams[name] = docs[name]["events"]
    return streams


def _preserve_shards(older, newer, before, after):
    # A new file may be inserted, but existing files cannot disappear or
    # exchange positions. Otherwise replay could change even with no edits.
    it = iter(newer)
    for name in older:
        if name not in it:
            raise CookError("history_rewritten", paths=[before + "/identityFiles", after + "/identityFiles"],
                            shard=name)


def validate_merge(base, left, right, candidate, *, third=None, retire_after_edits=()):
    """Validate complete history documents, before scanning the merged tree.

    Pass read_history snapshots for multi-file projects. A plain {"events":
    [...]} is one append-only file. Never concatenate streams or mix formats.
    Preserve every parent's event order and the common prefix per file. Compare
    allocations before deduplication, even when an ID is already retired
    at the tip of a branch. Resolve collisions by renumbering one parent
    and its references, then submit the corrected histories again. A parent
    retiring a GUID that a peer edited needs an explicit retire_after_edits
    decision. The candidate must still preserve every edit before retirement.
    """
    sharded = isinstance(base, dict) and "identityFiles" in base
    prefixes = _streams(base, "base", sharded)
    parents = {"left": left, "right": right}
    if third is not None:
        parents["third"] = third

    def additions(streams, role):
        _preserve_shards(prefixes, streams, "base", role)
        for name, events in streams.items():
            prefix = prefixes.get(name, [])
            suffix = "/" + name if name else ""
            stream = suffix + "/events"
            if events[:len(prefix)] != prefix:
                raise CookError("history_rewritten", paths=["base" + stream, role + stream])
            for i in range(len(prefix), len(events)):
                yield stream, f"{role}{stream}/{i}", events[i]

    reserved = {}

    def reserve(identity, path):
        if identity in reserved:
            raise CookError("independent_allocation", identity=identity, paths=[reserved[identity], path])
        reserved[identity] = path

    suffixes = {}
    retirements = {}
    edits = {}
    for role, obj in parents.items():
        streams = _streams(obj, role, sharded)
        suffixes[role] = streams
        for _, path, event in additions(streams, role):
            if "allocate" in event:
                reserve(("guid", event["allocate"]), path + "/allocate")
                if "key" in event:
                    reserve(("key", event["key"]), path + "/key")
            if "addLocal" in event:
                reserve(("local", event["addLocal"], event["localId"]), path + "/localId")
            if "rename" in event:
                reserve(("key", event["new"]), path + "/new")
            if "retire" in event:
                retirements.setdefault(event["retire"], {})[role] = path
            for op in ("addLocal", "retireLocal", "rename"):
                if op in event:
                    edits.setdefault(event[op], {})[role] = path

    resolutions = set(retire_after_edits)
    for guid, removals in retirements.items():
        for role, removed in removals.items():
            for peer, edited in edits.get(guid, {}).items():
                if role != peer and guid not in resolutions:
                    raise CookError("retirement_conflict", guid=guid, paths=[removed, edited])

    # A valid history cannot repeat an identical event. Check ordered
    # inclusion in linear time, including allocations retired in the same edit.
    merged = _streams(candidate, "candidate", sharded)
    positions = {(stream, canonical(event)): i
                 for i, (stream, _, event) in enumerate(additions(merged, "candidate"))}
    for role, streams in suffixes.items():
        _preserve_shards(streams, merged, role, "candidate")
        previous = -1
        for stream, path, event in additions(streams, role):
            current = positions.get((stream, canonical(event)), -1)
            if current <= previous:
                raise CookError("history_lost_or_reordered", event=event,
                                paths=[path, "candidate" + stream])
            previous = current


@dataclass(frozen=True)
class CopyPlan:
    """Preview the exact replacement history and create-only source bytes."""
    root: Path
    inputs: Mapping[str, str]
    writes: Mapping[str, bytes]
    history_file: str
    request: bytes


def _read_input(root, index, name):
    if name.endswith(".meta"):
        source = _check_path(root, name[:-5])
        path = source.with_name(source.name + ".meta")
        if path.is_symlink():
            raise CookError("invalid_path", path=name)
    else:
        path = _check_path(root, name)
    data = path.read_bytes()
    if digest(data) != index.inputs[name]:
        raise CookError("source_changed", path=name)
    return data


def plan_copy(root, copies, *, history_file=None) -> CopyPlan:
    """Map original GUIDs to explicit fresh {guid, path, key?} declarations.

    Paths are project-relative. Private assets remain private. No path,
    name or payload participates in GUID assignment.
    """
    root = Path(root).resolve()
    return _prepare(root, scan_project(root), copies, history_file)


class _NumberToken(str):
    """A numeric lexeme from a source declaration already validated by scan_project."""


def _encode_source(value):
    # Preserve exact decimals until the typed importer rounds them to float32.
    # Going through a Python float here can change both range checks and rounding.
    if isinstance(value, _NumberToken):
        return value.encode("ascii")
    if isinstance(value, dict):
        return b"{" + b",".join(canonical(k) + b":" + _encode_source(value[k]) for k in sorted(value)) + b"}"
    if isinstance(value, list):
        return b"[" + b",".join(_encode_source(v) for v in value) + b"]"
    return canonical(value)


def _prepare(root, index, copies, history_file):
    cfg = index.project
    if not isinstance(copies, dict) or not copies:
        raise CookError("invalid_copy")
    if len(index.assets) + len(copies) > MAX_ASSETS:
        raise CookError("asset_limit", limit=MAX_ASSETS)
    records = cfg.get("identityFiles", [])
    if history_file is None and records:
        history_file = records[-1]
    if history_file not in records:
        raise CookError("invalid_history", path=history_file)

    history = History()
    for name in records:
        doc = document(_read_input(root, index, name), name)
        history.replay(doc, name)
        if name == history_file:
            output = doc
    occupied = {path.casefold() for path in index.inputs}
    replacements = {}
    for old in copies:
        _guid(old, "source")
    for old in sorted(copies):
        spec = copies[old]
        if old not in index.assets:
            raise CookError("missing_asset", guid=old)
        asset = index.assets[old]
        expected = {"guid", "path"} if asset.key is None else {"guid", "path", "key"}
        if not isinstance(spec, dict) or set(spec) != expected or not isinstance(spec["path"], str):
            raise CookError("invalid_copy", guid=old, required=sorted(expected))
        name = spec["path"]
        dst = _check_path(root, name)
        if (not any(name.startswith(r + "/") for r in cfg["assetRoots"])
                or dst.suffix != Path(asset.path).suffix or name.casefold() in occupied or dst.exists()):
            raise CookError("invalid_copy_path", path=name)
        occupied.add(name.casefold())
        fresh = _guid(spec["guid"], name)
        event = {"allocate": fresh, "locals": sorted(asset.local_ids)}
        if "key" in spec:
            event["key"] = _key(spec["key"], cfg["namespace"], name)
        history.append(event, name)
        output["events"].append(event)
        replacements[old] = fresh

    # Rewrite using resolved edges. This also handles redirects. An external
    # key must remain bound when the new Prefab uses a different namespace.
    edges = {(r.source, r.field): r for r in index.references}
    writes = {}
    for old, spec in copies.items():
        asset = index.assets[old]
        name = spec["path"]
        meta = json.loads(asset.declaration, parse_float=_NumberToken)
        meta["guid"] = replacements[old]
        if "key" in spec:
            meta["key"] = spec["key"]
        if asset.kind == "Prefab":
            owner = asset.key.split(":")[0] if asset.key else cfg["namespace"]
            for field, value in _reference_fields(meta.get("nodes", [])):
                edge = edges[old, field]
                if edge.target in replacements:
                    value.pop("key", None)
                    value["guid"] = replacements[edge.target]
                elif "key" in value:
                    value["key"] = _key(value["key"], owner, asset.path)
        if name.endswith(".json"):
            writes[name] = _encode_source(meta)
        else:
            writes[name] = asset.data
            writes[name + ".meta"] = _encode_source(meta)
    writes[history_file] = canonical(output)
    return CopyPlan(root, index.inputs, MappingProxyType(writes), history_file, canonical(copies))


def _publish(root, plan, stage):
    # Keep a recovery record outside the scanned roots. No prior asset may
    # be overwritten. A cold scan during publication rejects the incomplete
    # set until the history commit. External writers must serialize edits.
    history = plan.history_file
    previous = _read_input(root, plan, history)
    hashes = {name: digest(data) for name, data in plan.writes.items()}
    (stage / "history.before").write_bytes(previous)
    (stage / "journal.json").write_bytes(canonical({"history": history, "after": hashes}))
    staged = {}
    for i, (name, data) in enumerate(plan.writes.items()):
        staged[name] = stage / str(i)
        staged[name].write_bytes(data)

    created = []
    directories = []
    replacing = False
    try:
        for name in staged:
            if name == history:
                continue
            dst = root / name
            parent = root
            for part in dst.relative_to(root).parts[:-1]:
                parent /= part
                if not parent.exists():
                    parent.mkdir()
                    directories.append(parent)
            # Hard links give create-only publication with an inode we
            # can check before rollback if a peer replaced the file.
            os.link(staged[name], dst)
            created.append(name)
        for name in plan.inputs:
            if name != history:
                _read_input(root, plan, name)
        _read_input(root, plan, history)
        replacing = True
        os.replace(staged[history], root / history)
        result = scan_project(root)
        _check_snapshot({**plan.inputs, **hashes}, result.inputs, "source_changed")
        return result
    except BaseException as error:
        repair = []
        if replacing and not staged[history].exists():
            target = root / history
            try:
                if digest(target.read_bytes()) == hashes[history]:
                    os.replace(stage / "history.before", target)
                else:
                    repair.append(history)
            except OSError:
                repair.append(history)
        for name in reversed(created):
            target = root / name
            try:
                if target.samefile(staged[name]) and digest(target.read_bytes()) == hashes[name]:
                    target.unlink()
                else:
                    repair.append(name)
            except FileNotFoundError:
                pass
            except OSError:
                repair.append(name)
        for directory in reversed(directories):
            try:
                directory.rmdir()
            except OSError:
                pass  # A peer may have added another file.
        if repair:
            raise CookError("repair_required", paths=repair, journal=str(stage)) from error
        raise


def _check_snapshot(expected, actual, error):
    if expected != actual:
        changed = sorted(path for path in expected.keys() | actual.keys()
                         if expected.get(path) != actual.get(path))
        raise CookError(error, changed_paths=changed)


def commit_copy(root, plan: CopyPlan) -> SourceIndex:
    """Revalidate a preview, create the group and return a fresh cold scan."""
    root = Path(root).resolve()
    if root != plan.root:
        raise CookError("wrong_project", path=str(root))
    try:
        index = scan_project(root)
        _check_snapshot(plan.inputs, index.inputs, "stale_copy")
        checked = _prepare(root, index, document(plan.request, "copy"), plan.history_file)
        if checked != plan:
            raise CookError("stale_copy", path=str(root))
        stage = Path(tempfile.mkdtemp(prefix=".nova-copy-", dir=root))
        retain = False
        try:
            return _publish(root, checked, stage)
        except CookError as error:
            retain = error.diagnostic["code"] == "repair_required"
            raise
        finally:
            if not retain:
                shutil.rmtree(stage)
    except OSError as error:
        raise CookError("copy_io", path=error.filename, reason=str(error)) from error
