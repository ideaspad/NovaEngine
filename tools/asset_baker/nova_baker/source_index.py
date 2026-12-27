"""Cold, read-only project scan for the SPEC-010 source contract.

Only source declarations, never paths or file contents, establish identity.
History files are append-only event streams in project declaration order.
A snapshot checks consistency. Detecting an omitted historical event also
requires previous revisions, which are not available to a cold reader.
"""
from collections.abc import Mapping
from dataclasses import dataclass
from pathlib import Path
import re
import stat
from types import MappingProxyType

from .registry import (CookError, MAX_ASSETS, MAX_DEPS, MAX_METADATA_BYTES,
                       MAX_SOURCE_BYTES, _file, _read_bounded, digest, document)


@dataclass(frozen=True)
class SourceAsset:
    guid: str
    path: str
    kind: str
    key: str | None
    local_ids: frozenset[str]
    data: bytes
    declaration: bytes

    @property
    def metadata(self) -> dict:
        return document(self.declaration, self.path)


@dataclass(frozen=True)
class Reference:
    source: str
    field: str
    target: str
    local_id: str


@dataclass(frozen=True)
class SourceIndex:
    assets: Mapping[str, SourceAsset]
    keys: Mapping[str, str]  # Qualified names, including explicit redirects.
    references: tuple[Reference, ...]
    inputs: Mapping[str, str]  # All read files and SHA-256, including the project.
    project_bytes: bytes

    @property
    def project(self) -> dict:
        return document(self.project_bytes, "nova.project.json")


def _guid(value, path):
    if not isinstance(value, str) or not re.fullmatch("[0-9a-f]{16}", value) or value == "0"*16:
        raise CookError("invalid_guid", path=path, value=value)
    return value


def _local(value, path):
    if not isinstance(value, str) or not re.fullmatch("0|[1-9][0-9]*", value):
        raise CookError("invalid_local_id", path=path, value=value)
    return value


def _local_set(values, path):
    if not isinstance(values, list):
        raise CookError("invalid_locals", path=path)
    result = set()
    for value in values:
        if _local(value, path) in result:
            raise CookError("duplicate_local", path=path, localId=value)
        result.add(value)
    return result


def _qualify(value, namespace):
    if isinstance(value, str) and ":" not in value and namespace:
        return f"{namespace}:{value}"
    return value


def _key(value, namespace, path):
    value = _qualify(value, namespace)
    if isinstance(value, str):
        if re.fullmatch("[a-z0-9_-]+:[a-z0-9_-]+(?:/[a-z0-9_-]+)*", value):
            return value
    raise CookError("invalid_key", path=path, value=value)


class History:
    """Replay one or more ordered shards. Keep sealed names and IDs reserved."""

    def __init__(self):
        self.allocated = {}
        self.bound = {}
        self.alive = {}
        self.redirects = {}
        self.locals = {}
        self.used = {}

    def _reserve(self, key, guid, path):
        if key in self.bound:
            raise CookError("reused_key", key=key, paths=[self.bound[key], path], guid=guid)
        self.bound[key] = path

    def append(self, event, path):
        ops = {"allocate", "rename", "retire", "addLocal", "retireLocal"}
        if not isinstance(event, dict) or len(ops.intersection(event)) != 1:
            raise CookError("invalid_event", path=path)
        op = next(iter(ops.intersection(event)))
        guid = _guid(event[op], path)
        if op == "allocate":
            if set(event) - {op, "key", "locals"}:
                raise CookError("invalid_event", path=path)
            if guid in self.allocated:
                raise CookError("reused_guid", guid=guid, paths=[self.allocated[guid], path])
            key = _key(event["key"], None, path) if "key" in event else None
            if key is not None:
                self._reserve(key, guid, path)
            ids = _local_set(event.get("locals", []), path)
            self.allocated[guid] = path
            self.alive[guid] = key
            self.locals[guid] = ids
            self.used[guid] = ids.copy()
        elif guid not in self.alive:
            raise CookError("inactive_guid", guid=guid, path=path)
        elif op == "rename":
            if (set(event) != {op, "old", "new", "redirect"}
                    or not isinstance(event["redirect"], bool)
                    or _key(event["old"], None, path) != self.alive[guid]):
                raise CookError("invalid_rename", guid=guid, path=path)
            key = _key(event["new"], None, path)
            self._reserve(key, guid, path)
            self.alive[guid] = key
            if event["redirect"]:
                self.redirects[event["old"]] = guid
        elif op == "retire":
            if len(event) != 1:
                raise CookError("invalid_event", path=path)
            del self.alive[guid]
        else:
            if set(event) != {op, "localId"}:
                raise CookError("invalid_event", path=path)
            local = _local(event["localId"], path)
            if op == "addLocal":
                if local in self.used[guid]:
                    raise CookError("reused_local", guid=guid, localId=local, path=path)
                self.locals[guid].add(local)
                self.used[guid].add(local)
            elif local in self.locals[guid]:
                self.locals[guid].remove(local)
            else:
                raise CookError("inactive_local", guid=guid, localId=local, path=path)

    def replay(self, obj, path):
        if not isinstance(obj, dict) or set(obj) != {"events"} or not isinstance(obj["events"], list):
            raise CookError("invalid_history", path=path)
        for i, event in enumerate(obj["events"]):
            self.append(event, f"{path}/events/{i}")

    def validate(self, assets):
        for guid, asset in assets.items():
            if guid not in self.alive:
                code = "retired_asset" if guid in self.allocated else "unregistered_asset"
                raise CookError(code, guid=guid, path=asset.path)
            if asset.key != self.alive[guid] or asset.local_ids != self.locals[guid]:
                raise CookError("identity_mismatch", guid=guid, path=asset.path,
                                expected_key=self.alive[guid], expected_locals=sorted(self.locals[guid]))
        for guid in self.alive:
            if guid not in assets:
                raise CookError("missing_asset", guid=guid, path=self.allocated[guid])


# Use the same Windows filename rules on every authoring host, including
# Python 3.11 where ntpath.isreserved is unavailable. Keys are independent.
_DEVICE_STEM = re.compile(r"CON|PRN|AUX|NUL|CONIN\$|CONOUT\$|(?:COM|LPT)[1-9¹²³]")


def _check_path(root, name):
    """Reject nonportable names before host lookup, then verify the exact path."""
    if not isinstance(name, str):
        raise CookError("invalid_path", path=str(name))
    for part in name.split("/"):
        stem = part.partition(".")[0].rstrip(" ").upper()
        if part.endswith((" ", ".")) or re.search(r'[<>?"*|]', part) or _DEVICE_STEM.fullmatch(stem):
            raise CookError("invalid_path", path=name)
    path = _file(root, name)
    if path.relative_to(root).as_posix() != name:
        raise CookError("invalid_path", path=name)
    return path


def _collect(root, roots, records):
    # Group by case-sensitive relative path before pairing. The host file
    # system may allow lookups with a different spelling from the directory.
    files = {}
    names = {}

    def reserve(name):
        if not isinstance(name, str):
            raise CookError("invalid_path", path=str(name))
        folded = name.casefold()
        if folded in names:
            raise CookError("duplicate_path", paths=[names[folded], name])
        names[folded] = name

    # A case-insensitive host may resolve either spelling to the other one.
    # Reserve all declarations first so both paths survive in the diagnostic.
    reserve("nova.project.json")
    for name in records:
        reserve(name)
    for name in roots:
        reserve(name)
    for name in records:
        _check_path(root, name)
    pending = []
    for name in roots:
        path = _check_path(root, name)
        if not path.is_dir():
            raise CookError("missing_root", path=name)
        pending.append(path)
    while pending:
        for path in pending.pop().iterdir():
            name = path.relative_to(root).as_posix()
            reserve(name)
            info = path.lstat()
            if stat.S_ISLNK(info.st_mode) or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
                raise CookError("invalid_path", path=name)
            if stat.S_ISDIR(info.st_mode):
                pending.append(path)
            elif stat.S_ISREG(info.st_mode):
                if len(files) >= MAX_ASSETS * 2:
                    raise CookError("asset_limit", limit=MAX_ASSETS)
                files[name] = path
            else:
                raise CookError("invalid_path", path=name)
    orphan = sorted(n for n in files if n.endswith(".meta")
                    and (n[:-5] not in files or n[:-5].endswith(".meta")))
    missing = sorted(n for n in files if not n.endswith((".meta", ".json")) and n + ".meta" not in files)
    return files, orphan, missing


def _declare(path, data, declaration, namespace):
    meta = document(declaration, path)
    guid = _guid(meta.get("guid"), path)
    kind = meta.get("type")
    key = None
    if "key" in meta:
        key = _qualify(meta["key"], namespace)
        if not isinstance(key, str):
            raise CookError("invalid_key", path=path, value=key)
    if not isinstance(kind, str) or not kind or not isinstance(meta.get("import", {}), dict):
        raise CookError("invalid_declaration", path=path)
    if kind == "Texture":
        rows = meta.get("import", {}).get("slices", [])
    elif kind == "Prefab":
        rows = meta.get("nodes", [])
    else:
        rows = []
    if not isinstance(rows, list) or any(not isinstance(row, dict) for row in rows):
        raise CookError("invalid_locals", path=path)
    ids = _local_set([row.get("localId") for row in rows], path)
    return SourceAsset(guid, path, kind, key, frozenset(ids), data, declaration), rows


def _references(assets, keys, pending):
    # V05's image field is specifically a Texture slice, not a whole image.
    errors = []
    result = []
    for source, field, image, ns in pending:
        try:
            if not isinstance(image, dict) or set(image) not in ({"guid", "localId"}, {"key", "localId"}):
                raise CookError("invalid_image")
            local = _local(image["localId"], field)
            guid = (_guid(image["guid"], field) if "guid" in image
                    else keys.get(_key(image["key"], ns, field)))
            if guid not in assets:
                raise CookError("missing_target")
            if assets[guid].kind != "Texture":
                raise CookError("wrong_type")
            if local not in assets[guid].local_ids:
                raise CookError("missing_slice")
            result.append(Reference(source.guid, field, guid, local))
        except CookError as error:
            errors.append(dict(path=source.path, field=field, value=image, reason=error.diagnostic["code"]))
    return tuple(result), errors


def _scan(root):
    inputs = {}
    remaining = [MAX_SOURCE_BYTES, MAX_METADATA_BYTES]

    def read(path, metadata=False):
        name = path.relative_to(root).as_posix()
        if not path.is_file():
            raise CookError("missing_input", path=name)
        limit = MAX_METADATA_BYTES if metadata else MAX_SOURCE_BYTES
        code = "metadata_budget" if metadata else "source_budget"
        raw = _read_bounded(path, remaining[metadata], limit, code, name)
        remaining[metadata] -= len(raw)
        inputs[name] = digest(raw)
        return raw

    project = read(_check_path(root, "nova.project.json"), True)
    cfg = document(project, "nova.project.json")
    roots = cfg.get("assetRoots", [])
    records = cfg.get("identityFiles", [])
    ns = cfg.get("namespace")
    if not isinstance(roots, list) or not isinstance(records, list):
        raise CookError("invalid_project", path="nova.project.json")
    if (roots or ns is not None) and (not isinstance(ns, str) or not re.fullmatch("[a-z0-9_-]+", ns)):
        raise CookError("invalid_namespace", path="nova.project.json")
    files, orphan, missing = _collect(root, roots, records)
    history = History()
    for name in records:
        history.replay(document(read(root / name, True), name), name)

    assets, keys, pending = {}, {}, []
    for name in sorted(files.keys() - set(missing)):
        if name.endswith(".meta"):
            continue
        if len(assets) >= MAX_ASSETS:
            raise CookError("asset_limit", limit=MAX_ASSETS)
        _check_path(root, name)
        data = read(files[name])
        if name.endswith(".json"):
            if name + ".meta" in files:
                raise CookError("duplicate_declaration", path=name)
            declaration = data
        else:
            declaration = read(files[name + ".meta"], True)
        asset, rows = _declare(name, data, declaration, ns)
        if asset.guid in assets:
            raise CookError("duplicate_guid", guid=asset.guid, paths=[assets[asset.guid].path, name])
        if asset.key is not None:
            # Check collisions before rejecting a noncanonical spelling so
            # diagnostics can name both files, independent of walk order.
            folded = asset.key.casefold()
            if folded in keys:
                other = assets[keys[folded]]
                raise CookError("duplicate_key", key=asset.key, other_key=other.key, paths=[other.path, name])
            keys[folded] = asset.guid
        assets[asset.guid] = asset
        if asset.kind == "Prefab":
            owner = asset.key.split(":")[0] if asset.key else ns
            start = len(pending)
            for i, node in enumerate(rows):
                if "image" in node:
                    pending.append((asset, f"nodes[{i}].image", node["image"], owner))
            if len(pending) - start > MAX_DEPS:
                raise CookError("dependency_limit", path=name, limit=MAX_DEPS)
    for asset in assets.values():
        if asset.key is not None:
            _key(asset.key, None, asset.path)
    keys.update((key, guid) for key, guid in history.redirects.items() if guid in assets)
    refs, errors = _references(assets, keys, pending)
    if orphan or missing:
        # Missing sources never acquire an identity from a nearby sidecar.
        # Resolve the remaining project to report all broken field paths.
        raise CookError("unpaired_source", orphan=orphan, missing=missing, errors=errors)
    history.validate(assets)
    if errors:
        raise CookError("invalid_references", errors=errors)
    return SourceIndex(MappingProxyType(assets), MappingProxyType(keys), refs,
                       MappingProxyType(inputs), project)


def scan_project(root) -> SourceIndex:
    """Resolve a complete project without consulting caches or writing inputs.

    Call again and compare inputs before publishing a derived candidate.
    """
    try:
        return _scan(Path(root).resolve())
    except OSError as error:
        raise CookError("source_io", path=error.filename, reason=str(error)) from error
