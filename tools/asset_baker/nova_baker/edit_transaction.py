"""PLEDIT-01/02. Approved changes to existing JSON sources in isolated REF copies.

The caller owns field permissions, live-scope authorization and preview. This
module binds that reviewed action to one read set and one exact write set. It
never dispatches a live action and never retries or repairs a write on query.
"""
from contextlib import ExitStack
from dataclasses import dataclass, replace
from hashlib import file_digest, sha256
import json
from pathlib import Path
import re
import stat
from typing import Callable

from . import windows_commit as win
from .asset_impact import _inventory
from .ref_delivery import HISTORY, PROJECT, _groups, _validate
from .source_json import parse


class TransactionError(ValueError):
    def __init__(self, code, path="", *, paths=(), operation=""):
        self.code, self.operation = code, operation
        self.paths = tuple(sorted(set(paths))) or ((str(path),) if path else ())
        self.path = str(path) if path else next(iter(self.paths), "")
        super().__init__(f"{code} at {', '.join(self.paths)}" if self.paths else code)


def _require(condition, code, path=""):
    if not condition:
        raise TransactionError(code, path)


@dataclass(frozen=True)
class Snapshot:
    root: Path
    _files: tuple[tuple[str, bytes], ...]
    _versions: bytes

    @property
    def files(self):
        return dict(self._files)

    @property
    def versions(self):
        return json.loads(self._versions)

    @property
    def digest(self):
        return _revision(self.root, self.versions)


def _revision(root, versions):
    # Each version carries a file ID, USN, size and checksum, even on a
    # dependency for which there is no proposed change.
    return win._pin(dict(project=str(root), versions=versions))


@dataclass(frozen=True)
class Plan:
    before: Snapshot
    action: str
    _updates: tuple[tuple[str, bytes], ...]
    validate: Callable | None
    require_recheck: bool
    retry_of: str | None = None

    @property
    def updates(self):
        return dict(self._updates)

    @property
    def digest(self):
        return win._pin(self.review)

    @property
    def review(self):
        return dict(action=self.action, revision=self.before.digest, requireRecheck=self.require_recheck,
                    retryOf=self.retry_of,
                    writeSet={k: sha256(v).hexdigest() for k, v in self._updates})


def _binding(stack, root):
    """Pin the authoring session and the complete source tree used to generate types.json.

    Inspect actual directory entries. Never open a path supplied by session.json.
    Bare REF projects have no session and retain their original revision format.
    """
    if root.name.casefold() != "project":
        return None
    error, name = "rebuild_required", "../session.json"
    try:
        names = [path.name for path in root.parent.iterdir()]
        sessions = [entry for entry in names if entry.casefold() == "session.json"]
        if not sessions and not any(entry.casefold() == "client" for entry in names):
            return None
        _require(sessions == ["session.json"], error, name)
        path = root.parent / "session.json"
        handle = win._lock(stack, path)
        with path.open("rb") as stream:
            raw = stream.read(win.MAX_METADATA_BYTES + 1)
        _require(len(raw) <= win.MAX_METADATA_BYTES, error, name)
        record = parse(raw).value
        _require(record.get("schema") == "nova.scene.client.v1" and record.get("profile") == "preview"
                 and isinstance(record.get("files"), dict), error, name)
        expected = record["files"].get("code")
        _require(isinstance(expected, dict) and expected, error, name)
        versions = {name: win._identity(handle, raw)}
        if "client" in record["files"]:
            name = "../client"
            _require([entry for entry in names if entry.casefold() == "client"] == ["client"], error, name)
            client = win._lock(stack, root.parent / "client", directory=True)
            versions[name] = win._identity(client)

        entries = [path.name for path in root.iterdir()]
        name = "Types"
        _require([k for k in entries if k.casefold() == "types"] == [name], error, name)
        pending, actual = [root / name], set()
        while pending:
            directory = pending.pop()
            name = directory.relative_to(root).as_posix()
            versions[name] = win._identity(win._lock(stack, directory, directory=True))
            seen = set()
            for path in sorted(directory.iterdir()):
                name = path.relative_to(root).as_posix()
                key = path.name.casefold()
                _require(key not in seen, error, name)
                seen.add(key)
                info = path.lstat()
                if stat.S_ISDIR(info.st_mode):
                    pending.append(path)
                    continue
                relative = path.relative_to(root / "Types").as_posix()
                _require(stat.S_ISREG(info.st_mode) and relative in expected, error, name)
                handle = win._lock(stack, path)
                with path.open("rb") as stream:
                    digest = file_digest(stream, "sha256").hexdigest()
                _require(digest == expected[relative], error, name)
                versions[name] = dict(win._identity(handle), size=path.stat().st_size, sha256=digest)
                actual.add(relative)
        missing = expected.keys() - actual
        if missing:
            raise TransactionError(error, "Types/" + min(missing))

        error, name = "catalog_digest_mismatch", "types.json"
        _require([k for k in entries if k.casefold() == name] == [name], error, name)
        win._lock(stack, root / name)
        return versions, record.get("digest"), record.get("namespace")
    except TransactionError:
        raise
    except (OSError, ValueError, TypeError, RecursionError) as exc:
        if isinstance(exc, win.CommitError) and exc.code in ("usn_unavailable", "identity_unavailable"):
            raise
        raise TransactionError(error, name) from exc


def _locked(stack, root, handle, tx=None, targets=(), *, status_only=False):
    """Pin all inputs until commit, enlisting *each* replaced target in TxF."""
    binding = None if status_only else _binding(stack, root)
    files, directories = win._read(root)
    if binding:
        _, digest, namespace = binding
        manifest = parse(files[PROJECT]).value
        decl = manifest["declarations"]
        _require(namespace is None or namespace == manifest["namespace"], "rebuild_required", PROJECT)
        _require(decl["path"] == "types.json" and decl["sha256"] == digest
                 and sha256(files["types.json"]).hexdigest() == digest, "catalog_digest_mismatch", "types.json")
    parents = {part for name in files for part in Path(name).parents if part != Path(".")}
    for parent in sorted(parents | {Path(name) for name in directories}):
        win._lock(stack, root / parent, directory=True)
    handles = {name: win._lock(stack, root / name, tx=tx if name in targets else None)
               for name in sorted(files)}

    def verify():
        _, current = win._read(root, files)
        _require(current == directories, "stale", root)
        versions = dict(project=win._identity(handle), directories=sorted(current),
                        files={k: win._identity(h, files[k]) for k, h in handles.items()})
        if not status_only:
            with ExitStack() as check:
                _require(_binding(check, root) == binding, "stale", "../session.json")
            if binding:
                versions["binding"] = binding[0]
        return Snapshot(root, tuple(files.items()), win._encode(versions))

    return verify


def snapshot(root):
    """Capture all declared sources, PNGs, metadata, history and declarations."""
    try:
        with ExitStack() as stack:
            project, handle = win._root(stack, root)
            return _locked(stack, project, handle)()
    except win.CommitError as exc:
        raise TransactionError(exc.code, exc.path or root) from exc
    except OSError as exc:
        raise TransactionError("read_failed", exc.filename or root) from exc


def _graph(files):
    try:
        project, selected = _inventory(files)
        _require(selected.keys() == files.keys(), "invalid_snapshot")
        result, _ = _validate(project, selected, project["declarations"]["sha256"])
        _groups(project, result)
        return result
    except TransactionError:
        raise
    except ValueError as exc:
        path = getattr(exc, "file", None) or getattr(exc, "path", None)
        if not isinstance(path, str):
            path = getattr(exc, "diagnostic", {}).get("path", PROJECT)
        raise TransactionError("invalid_candidate", path) from exc


def _appended_events(original, revised):
    old, new = parse(original), parse(revised)
    start = len(old.value["events"])
    end = len(new.value["events"])
    _require(end > start, "history_rewrite", HISTORY)

    def boundary(doc, count):
        if count:
            return doc.spans[("events", count - 1)][1]
        return doc.spans[("events",)][0] + 1

    # Preserve original event tokens, formatting and trailing bytes exactly.
    _require(new.raw[:boundary(new, start)] + new.raw[boundary(new, end):] == old.raw,
             "history_rewrite", HISTORY)
    return new.value["events"][start:]


def graph(source):
    """Validate a complete in-memory REF snapshot including startup roots."""
    return _graph(source.files)


def _candidate(before, updates, validate):
    files = before.files
    result = graph(before)
    types = parse(files[PROJECT]).value["declarations"]["path"]
    for name, payload in updates.items():
        _require(type(name) is str and name in files and name.endswith(".json")
                 and name not in (PROJECT, types), "invalid_target", name)
        _require(type(payload) is bytes and payload and files[name] != payload, "invalid_update", name)
    candidate = files | updates
    revised = _graph(candidate)
    if HISTORY in updates:
        events = _appended_events(files[HISTORY], candidate[HISTORY])
        # The graph verifies the final local IDs. Also require exactly the
        # allocations and retirements caused by this edit, with no ID churn.
        expected = set()
        for guid, asset in result.assets.items():
            _require(guid in revised.assets, "identity_changed", HISTORY)
            current = revised.assets[guid].entries
            for local in current.keys() - asset.entries.keys():
                expected.add(("addLocal", guid, local))
            for local in asset.entries.keys() - current.keys():
                expected.add(("retireLocal", guid, local))
        for event in events:
            kind = "addLocal" if "addLocal" in event else "retireLocal"
            key = (kind, event.get(kind), event.get("localId"))
            _require(key in expected, "unexpected_event", HISTORY)
            expected.remove(key)
        _require(not expected, "missing_event", HISTORY)
    if validate is not None:
        _require(callable(validate) and validate(candidate.copy()) is not False, "invalid_candidate")
    return candidate


def plan(before, updates, *, action, validate=None, require_recheck=False):
    """Validate a complete candidate without creating a journal or touching disk."""
    _require(isinstance(before, Snapshot) and type(updates) is dict and updates, "invalid_request")
    _require(type(require_recheck) is bool, "invalid_request")
    _require(type(action) is str and action.isprintable() and action.strip() == action
             and 0 < len(action) <= 128, "invalid_action")
    writes = updates.copy()
    _candidate(before, writes, validate)
    return Plan(before, action, tuple(sorted(writes.items())), validate, require_recheck)


def _folder(root, operation):
    _require(type(operation) is str and re.fullmatch("[0-9a-f]{64}", operation), "invalid_operation")
    folder = root.parent / (".nova-edit-" + operation)
    repo = Path(__file__).resolve().parents[3]
    for path in (root, folder):
        _require(not path.is_relative_to(repo) and not repo.is_relative_to(path), "invalid_root", path)
    return folder


def _conflicts(before, after, staged=None):
    staged = staged or {}
    files, current = before["files"], after["files"]
    changed = files.keys() ^ current.keys()
    changed.update(set(before["directories"]) ^ set(after["directories"]))
    previous, binding = before.get("binding", {}), after.get("binding", {})
    changed.update(k for k in previous.keys() | binding.keys() if previous.get(k) != binding.get(k))
    keys = ("volume", "id", "created")
    if any(before["project"][k] != after["project"][k] for k in keys):
        changed.add(".")
    for name in files.keys() & current.keys():
        if name in staged:
            if any(staged[name][k] != current[name][k] for k in (*keys, "size", "sha256")):
                changed.add(name)
        elif files[name] != current[name]:
            changed.add(name)
    return sorted(changed)


def _unsupported(exc):
    # Win32 NOT_SUPPORTED, unavailable resource managers and operations
    # unavailable on a transactional handle. Sharing violations remain stale.
    return (exc.code in ("lock_failed", "move_failed") and
            getattr(exc.__cause__, "winerror", None) in
            (1, 50, 6718, 6719, 6801, 6805, 6816, 6819, 6825, 6832, 6834, 6847, 6853))


def _receipt(operation, state, *, after=None, paths=(), recovered=False):
    return dict(operation=operation, state=state, after=after, paths=sorted(paths), recovered=recovered)


def _intent(stack, folder, root, operation):
    win._lock(stack, folder, directory=True)
    intent = win._load(stack, folder / "intent.json")
    pin = intent.pop("pin")
    _require(pin == win._pin(intent), "invalid_record")
    review, before, staged = intent["review"], intent["before"], intent["staged"]
    _require(operation == win._pin(review) and review["revision"] == _revision(root, before)
             and review["writeSet"] == {k: v["sha256"] for k, v in staged.items()}, "invalid_record")
    return review, before, staged


def query(root, operation):
    """Inspect one submission. Uncertain outcomes never trigger a new move."""
    conflicts = ()
    with ExitStack() as stack:
        try:
            root, handle = win._root(stack, root)
            folder = _folder(root, operation)
            try:
                folder.lstat()
            except FileNotFoundError:
                return _receipt(operation, "missing")
            conflicts = (str(folder / "intent.json"),)
            _, before, staged = _intent(stack, folder, root, operation)
            conflicts = sorted(staged)
            identity = win._identity(handle)
            _require(all(identity[k] == before["project"][k] for k in ("volume", "id", "created")),
                     "wrong_project", root)
            if (folder / "result.json").exists():
                result = win._load(stack, folder / "result.json")
                after = result["versions"]
                _require(result == dict(operation=operation, versions=after,
                                        pin=win._pin([operation, after]))
                         and not _conflicts(before, after, staged), "invalid_record")
                return _receipt(operation, "committed", after=_revision(root, after))
            # A later code edit invalidates approval, not the historical fact
            # that the REF files moved together. Never authorize an inverse
            # from this interrupted-operation reconstruction.
            current = _locked(stack, root, handle, status_only=True)()
            sources = before.copy()
            binding = sources.pop("binding", None)
            # A rolled back rename of assets.ids.json can advance its parent
            # directory timestamp. Check root identity and *all* file versions.
            if not _conflicts(sources, current.versions):
                return _receipt(operation, "not_committed", recovered=True)
            conflicts = _conflicts(sources, current.versions, staged)
            if not conflicts:
                after = current.digest
                if binding:
                    after = None
                    try:
                        checked = snapshot(root)
                        if not _conflicts(before, checked.versions, staged):
                            after = checked.digest
                    except TransactionError:
                        pass
                return _receipt(operation, "committed", after=after, recovered=True)
        except (AttributeError, KeyError, TypeError, ValueError, OSError, RecursionError):
            pass
    return _receipt(operation, "unknown", paths=conflicts)


def retry(proposal, operation):
    """Propose a distinct, separately approved attempt after a proven rollback."""
    _require(isinstance(proposal, Plan), "invalid_request")
    _require(query(proposal.before.root, operation)["state"] == "not_committed", "retry_denied")
    try:
        with ExitStack() as stack:
            root, _ = win._root(stack, proposal.before.root)
            review, before, _ = _intent(stack, _folder(root, operation), root, operation)
            _require(not _conflicts(before, proposal.before.versions), "stale")
            current = proposal.review
            _require(all(review[k] == current[k] for k in ("action", "writeSet", "requireRecheck")),
                     "retry_denied")
            return replace(proposal, retry_of=operation)
    except TransactionError:
        raise
    except (AttributeError, KeyError, TypeError, OSError, ValueError, RecursionError) as exc:
        raise TransactionError("invalid_record", operation=operation) from exc


def _checkpoint(stage):
    """Test seam for interruptions before, between and after transactional moves."""


def _replay(proposal):
    operation, root = proposal.digest, proposal.before.root
    receipt = query(root, operation)
    if receipt["state"] == "committed" and not receipt["recovered"]:
        current = snapshot(root)
        if current.digest == receipt["after"]:
            return current
        raise TransactionError("stale", paths=proposal.updates, operation=operation)
    code = "not_committed" if receipt["state"] == "not_committed" else "repair_required"
    raise TransactionError(code, paths=receipt["paths"] or proposal.updates, operation=operation)


def _stage(stack, tx, folder, proposal):
    folder.mkdir()
    win._lock(stack, folder, directory=True)
    handles, stages = {}, {}
    for i, (name, payload) in enumerate(proposal._updates):
        path = folder / f"payload-{i}"
        win._persist(path, payload)
        handles[name] = win._lock(stack, path, tx=tx, staging=True)
        with path.open("rb") as src:
            _require(src.read(len(payload) + 1) == payload, "invalid_stage", name)
        stages[name] = win._identity(handles[name], payload)
    intent = dict(review=proposal.review, before=proposal.before.versions, staged=stages)
    intent["pin"] = win._pin(intent)
    proof = folder / "intent.json"
    win._persist(proof, win._encode(intent))
    _require(win._load(stack, proof, writing=True) == intent, "invalid_record", proof)
    _checkpoint("intent")
    return handles, stages


def commit(proposal, *, approved, recheck=None):
    """Submit the exact reviewed plan once. Never fall back to sequential writes."""
    _require(isinstance(proposal, Plan) and (recheck is None or callable(recheck)), "invalid_request")
    operation = proposal.digest
    _require(type(approved) is str and approved == operation, "approval_required")
    before, writes = proposal.before, proposal.updates
    submitted = False
    try:
        with ExitStack() as stack:
            root, handle = win._root(stack, before.root)
            folder = _folder(root, operation)
            if folder.exists():
                return _replay(proposal)
            _require(not proposal.require_recheck or recheck is not None, "recheck_required")
            if proposal.retry_of is not None:
                retry(proposal, proposal.retry_of)
            with win._transaction() as tx:
                try:
                    verify = _locked(stack, root, handle, tx, writes)
                    current = verify()
                except win.CommitError as exc:
                    if exc.code in ("usn_unavailable", "identity_unavailable") or _unsupported(exc):
                        raise
                    raise TransactionError("stale", exc.path, operation=operation) from exc
                if current.digest != before.digest or current.files != before.files:
                    raise TransactionError("stale", paths=_conflicts(before.versions, current.versions)
                                           or [str(root)], operation=operation)
                candidate = _candidate(current, writes, proposal.validate)
                handles, stages = _stage(stack, tx, folder, proposal)
                if recheck is not None:
                    _require(recheck() is not False, "stale")
                _require(verify().digest == before.digest, "stale", root)
                for name, payload in writes.items():
                    _require(win._identity(handles[name], payload) == stages[name], "stale", name)
                for i, name in enumerate(writes):
                    win._check(win._move(str(folder / f"payload-{i}"), str(root / name),
                                         None, None, 1, tx), "move_failed", name)
                    _checkpoint("moved:" + name)
                # Directory handles pin existing entries but allow additions.
                # Keep the renames provisional until the final code inventory.
                expected = before.versions.get("binding")
                if expected:
                    with ExitStack() as check:
                        binding = _binding(check, root)
                        _require(binding and binding[0] == expected, "stale", "../session.json")
                submitted = True
            _checkpoint("replaced")
            after = snapshot(root)
            conflicts = _conflicts(before.versions, after.versions, stages)
            if after.files != candidate or conflicts:
                raise TransactionError("repair_required", paths=conflicts or writes, operation=operation)
            result = dict(operation=operation, versions=after.versions,
                          pin=win._pin([operation, after.versions]))
            win._persist(folder / "result.json", win._encode(result))
            _checkpoint("committed")
            return after
    except (win.CommitError, OSError, TransactionError) as exc:
        if submitted:
            if isinstance(exc, TransactionError) and exc.code == "repair_required":
                raise
            raise TransactionError("repair_required", paths=writes, operation=operation) from exc
        if isinstance(exc, TransactionError):
            raise
        code = getattr(exc, "code", "write_failed")
        if isinstance(exc, win.CommitError) and _unsupported(exc):
            code = "transaction_unavailable"
        elif code == "source_changed":
            code = "stale"
        raise TransactionError(code, getattr(exc, "path", None) or getattr(exc, "filename", ""),
                               paths=writes, operation=operation) from exc


def verify_after(proposal, after):
    """Only a recorded post-commit revision can authorize planning an inverse."""
    _require(isinstance(proposal, Plan) and isinstance(after, Snapshot), "invalid_request")
    _require(after.root == proposal.before.root and
             after.files == proposal.before.files | proposal.updates, "stale")
    receipt = query(after.root, proposal.digest)
    # Recovered staged IDs establish that a move occurred. Without the final
    # receipt they cannot establish the exact USN immediately after the move.
    _require(receipt["state"] == "committed" and not receipt["recovered"]
             and receipt["after"] == after.digest, "stale")


def resume(after, operation, original):
    """Rehydrate a completed non-live plan for undo in another process.

    Original bytes travel in the caller's undo request. No file path from a
    request is opened, and every byte must match the recorded preimage.
    """
    _require(isinstance(after, Snapshot) and type(original) is dict, "invalid_request")
    try:
        with ExitStack() as stack:
            root, _ = win._root(stack, after.root)
            folder = _folder(root, operation)
            review, versions, staged = _intent(stack, folder, root, operation)
            _require(review["requireRecheck"] is False, "recheck_required")
            _require(original.keys() == staged.keys(), "invalid_inverse")
            files = after.files
            _require(files.keys() == versions["files"].keys() and staged.keys() <= files.keys(), "stale")
            for name, raw in original.items():
                version = versions["files"][name]
                _require(type(raw) is bytes and len(raw) == version["size"]
                         and sha256(raw).hexdigest() == version["sha256"], "invalid_inverse", name)
            before = Snapshot(root, tuple((files | original).items()), win._encode(versions))
            result = plan(before, {name: files[name] for name in staged}, action=review["action"])
            result = replace(result, retry_of=review["retryOf"])
            _require(result.digest == operation, "stale")
            verify_after(result, after)
            return result
    except TransactionError:
        raise
    except (AttributeError, KeyError, TypeError, OSError, ValueError, RecursionError) as exc:
        raise TransactionError("invalid_record", operation=operation) from exc


def undo_plan(proposal, after, *, updates=None, validate=None, require_recheck=False):
    """Bind an inverse to the exact committed revision. Retire IDs by appending events."""
    verify_after(proposal, after)
    original = proposal.before.files
    inverse = {k: original[k] for k in proposal.updates}
    if updates is not None:
        _require(type(updates) is dict and updates.keys() <= inverse.keys(), "invalid_inverse")
        _require(HISTORY in inverse or all(inverse[k] == v for k, v in updates.items()), "invalid_inverse")
        inverse.update(updates)
    return plan(after, inverse, action="undo:" + proposal.digest, validate=validate,
                require_recheck=proposal.require_recheck or require_recheck)
