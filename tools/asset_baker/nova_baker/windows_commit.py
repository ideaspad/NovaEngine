"""RFEDIT-03. Single-file commit on opted-in, disposable local Windows copies.

Requires NTFS, readable per-file USNs and transactional rename support. No
fallback unlocks the old path before replacement. The caller owns the live
preview and approval policy. Recovery is read-only, including on uncertainty.
"""
from contextlib import ExitStack, contextmanager
import ctypes
from ctypes import wintypes as win
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import stat
import struct

from .placement_patch import verify_patch
from .ref_delivery import HISTORY, _capture
from .registry import CookError, MAX_METADATA_BYTES
from .source_index import _collect


class CommitError(ValueError):
    def __init__(self, code, path=""):
        self.code, self.path = code, str(path)
        super().__init__(f"{code} at {path}")


def _require(condition, code, path=""):
    if not condition:
        raise CommitError(code, path)


def _api(library, name, result, *args):
    if os.name != "nt":
        return None
    try:
        function = getattr(ctypes.WinDLL(library, use_last_error=True), name)
    except (AttributeError, OSError):
        return None
    function.argtypes, function.restype = args, result
    return function


_H, _D, _P, _W, _B = win.HANDLE, win.DWORD, win.LPVOID, win.LPCWSTR, win.BOOL
_OPEN = (_W, _D, _D, _P, _D, _D, _H)
_open = _api("kernel32", "CreateFileW", _H, *_OPEN)
_close = _api("kernel32", "CloseHandle", _B, _H)
_info = _api("kernel32", "GetFileInformationByHandleEx", _B, _H, _D, _P, _D)
_ioctl = _api("kernel32", "DeviceIoControl", _B, _H, _D, _P, _D, _P, _D, _P, _P)
_transact = _api("ktmw32", "CreateTransaction", _H, _P, _P, _D, _D, _D, _D, _W)
_commit = _api("ktmw32", "CommitTransaction", _B, _H)
_rollback = _api("ktmw32", "RollbackTransaction", _B, _H)
_tx_open = _api("kernel32", "CreateFileTransactedW", _H, *_OPEN, _H, _P, _P)
_move = _api("kernel32", "MoveFileTransactedW", _B, _W, _W, _P, _P, _D, _H)
_busy = _api("kernel32", "LockFile", _B, _H, _D, _D, _D, _D)
_release = _api("kernel32", "UnlockFile", _B, _H, _D, _D, _D, _D)


def _check(ok, code, path=""):
    if not ok:
        raise CommitError(code, path) from ctypes.WinError(ctypes.get_last_error())


def _handle(stack, handle, path):
    _check(handle not in (None, _H(-1).value), "lock_failed", path)
    stack.callback(_close, handle)
    return handle


def _details(handle, kind, size):
    buf = ctypes.create_string_buffer(size)
    _check(_info(handle, kind, buf, size), "identity_unavailable")
    return buf.raw


def _usn(handle):
    # FSCTL_READ_FILE_USN_DATA, no input buffer requests USN_RECORD_V2.
    buf = ctypes.create_string_buffer(4096)
    count = _D()
    _require(_ioctl is not None, "usn_unavailable")
    _check(_ioctl(handle, 0x900EB, None, 0, buf, len(buf), ctypes.byref(count), None),
           "usn_unavailable")
    _require(count.value >= 60 and struct.unpack_from("<H", buf, 4)[0] == 2, "usn_unavailable")
    value = struct.unpack_from("<q", buf, 24)[0]
    _require(value > 0, "usn_unavailable")
    return value


def _identity(handle, raw=None):
    volume, file_id = struct.unpack("<Q16s", _details(handle, 18, 24))  # FileIdInfo
    created, _, modified, changed, _ = struct.unpack_from("<4qI", _details(handle, 0, 40))
    data = dict(volume=f"{volume:016x}", id=f"{int.from_bytes(file_id, 'little'):032x}",
                created=created, modified=modified, changed=changed, usn=_usn(handle))
    if raw is not None:
        data.update(size=len(raw), sha256=sha256(raw).hexdigest())
    return data


def _lock(stack, path, *, directory=False, tx=None, staging=False):
    # Deny DELETE on all path components and deny writes to inputs. A
    # transacted source of the rename must share DELETE with its own move.
    access = 0x81 if directory else 0x80000000  # LIST_DIRECTORY | READ_ATTRIBUTES / GENERIC_READ
    share = 3 if directory else (5 if staging else 1)
    args = (str(path), access, share, None, 3, 0x02200000, None)  # OPEN_REPARSE_POINT | BACKUP_SEMANTICS
    handle = _handle(stack, _open(*args) if tx is None else _tx_open(*args, tx, None, None), path)
    attrs = struct.unpack_from("<I", _details(handle, 0, 40), 32)[0]
    links, pending, folder = struct.unpack_from("<IBB", _details(handle, 1, 24), 16)
    _require(not (attrs & stat.FILE_ATTRIBUTE_REPARSE_POINT or pending)
             and folder == directory and (directory or links == 1), "unsafe_link", path)
    return handle


def _root(stack, path):
    _require(all((_open, _close, _info)), "windows_unavailable")
    path = Path(path).absolute()
    _require(re.fullmatch(r"[A-Za-z]:", path.drive) and path.parent != path
             and ".." not in path.parts, "invalid_root", path)
    for parent in reversed(path.parents):
        if parent.parent != parent:
            _lock(stack, parent, directory=True)
    handle = _lock(stack, path, directory=True)
    resolved = path.resolve(strict=True)
    _require(path == resolved, "unsafe_link", path)
    return resolved, handle


def _read(project, expected=None):
    try:
        config, files = _capture(project, expected)
        directories = set()
        _collect(project, config["assetRoots"], [HISTORY, config["declarations"]["path"]],
                 directories=directories)
        return files, directories
    except CookError as exc:
        raise CommitError(exc.diagnostic["code"], exc.diagnostic.get("path", project)) from exc


def _snapshot(stack, project, root, tx=None, target=None):
    files, inventory = _read(project)
    directories, handles = {project}, {}
    for name in sorted(files):
        path = project / name
        for parent in reversed(path.relative_to(project).parents):
            part = project / parent
            if part not in directories:
                _lock(stack, part, directory=True)
                directories.add(part)
        handles[name] = _lock(stack, path, tx=tx if name == target else None)

    def verify():
        _, current = _read(project, files)
        _require(inventory == current, "source_changed", project)
        return dict(project=_identity(root), files={k: _identity(h, files[k]) for k, h in handles.items()})

    return files, verify(), verify


def capture(project):
    """Lock and reread the complete declared inventory, including metadata."""
    with ExitStack() as stack:
        project, root = _root(stack, project)
        files, versions, _ = _snapshot(stack, project, root)
        return files, versions


def _encode(value):
    return json.dumps(value, sort_keys=True, ensure_ascii=False, allow_nan=False, separators=(",", ":")).encode()


def _pin(value):
    return sha256(_encode(value)).hexdigest()


def _checkpoint(stage):
    """Test seam for process termination. No external dispatch or automatic retry."""


def _persist(path, data):
    with path.open("xb") as output:
        output.write(data)
        output.flush()
        os.fsync(output.fileno())


def _load(stack, path, *, canonical=True, writing=False):
    handle = _lock(stack, path)
    with path.open("rb") as src:
        raw = src.read(MAX_METADATA_BYTES + 1)
    _require(len(raw) <= MAX_METADATA_BYTES, "invalid_record", path)

    def unique(pairs):
        result = dict(pairs)
        _require(len(pairs) == len(result), "invalid_record", path)
        return result

    data = json.loads(raw.decode("utf-8"), object_pairs_hook=unique)
    _require(type(data) is dict and (not canonical or raw == _encode(data)), "invalid_record", path)
    if writing:
        # A concurrent query must not mistake an in-flight intent for an
        # abandoned transaction just because the old bytes are still visible.
        _require(_busy and _release, "lock_unavailable")
        _check(_busy(handle, 0, 0, 1, 0), "lock_failed", path)
        stack.callback(_release, handle, 0, 0, 1, 0)
    return data


def _roots(stack, project, journal, operation):
    _require(type(operation) is str and re.fullmatch("[0-9a-f]{64}", operation), "invalid_operation")
    project, root = _root(stack, project)
    journal, store = _root(stack, journal)
    repo = Path(__file__).resolve().parents[3]
    for a, b in ((repo, project), (repo, journal), (project, journal)):
        _require(not a.is_relative_to(b) and not b.is_relative_to(a), "invalid_root", a)
    identity = _identity(root)
    _require(identity["volume"] == _identity(store)["volume"], "different_volume")
    marker = _load(stack, journal / "test-copy.json", canonical=False)
    expected = dict(scope="test-copy", project=str(project),
                    identity={k: identity[k] for k in ("volume", "id", "created")})
    _require(_encode(marker) == _encode(expected), "wrong_project", project)
    return project, root, journal / operation


def _authorize(operation, before, record, path, checksum):
    review, grant = record["review"], record["approval"]
    actor = grant["actor"]
    _require(type(actor) is str and actor.isprintable() and actor.strip() == actor and 0 < len(actor) <= 128
             and grant == dict(action="approve", operation=operation, actor=actor, reviewPin=_pin(review))
             and set(record) == {"review", "approval"} and review["action"] == "apply"
             and review["scope"] == "test-copy" and review["operation"] == operation
             and operation == _pin({k: v for k, v in review.items() if k != "operation"})
             and _encode(review["versions"]) == _encode(before)
             and review["writeSet"] == {path: checksum}, "invalid_approval", path)


@contextmanager
def _transaction():
    _require(all((_transact, _rollback, _commit, _tx_open, _move)), "transaction_unavailable")
    handle = _transact(None, None, 0, 0, 0, 0, None)
    _check(handle not in (None, _H(-1).value), "transaction_unavailable")
    try:
        yield handle
        _check(_commit(handle), "commit_failed")
    except BaseException:
        _rollback(handle)
        raise
    finally:
        _close(handle)


def _receipt(intent, state, after=None, *, recovered):
    return dict(operation=intent["operation"], state=state, path=intent["path"],
                before=intent["before"], after=after, record=intent["record"], recovered=recovered)


def _matches(intent, versions):
    """The staged file ID distinguishes our move from an independent same-value edit."""
    path = intent["path"]
    before, stage = intent["before"], intent["staged"]
    after = versions["files"]
    return (versions["project"] == before["project"] and after.keys() == before["files"].keys()
            and all(before["files"][k] == after[k] for k in after if k != path)
            and all(stage[key] == after[path][key] for key in ("volume", "id", "created", "size", "sha256")))


def query(project, journal, operation):
    """Never complete, undo or reissue a write when inspecting an interrupted operation."""
    with ExitStack() as stack:
        project, root, folder = _roots(stack, project, journal, operation)
        try:
            folder.lstat()
        except FileNotFoundError:
            return dict(operation=operation, state="missing")
        try:
            _lock(stack, folder, directory=True)
            intent = _load(stack, folder / "intent.json")
            before, path = intent["before"], intent["path"]
            _authorize(operation, before, intent["record"], path, intent["staged"]["sha256"])
            _require(intent["operation"] == operation and intent["project"] == str(project)
                     and intent["pin"] == _pin({k: v for k, v in intent.items() if k != "pin"}),
                     "invalid_record")
            if (folder / "result.json").exists():
                result = _load(stack, folder / "result.json")
                expected = _receipt(intent, "committed", result["after"], recovered=False)
                _require(_encode(result) == _encode(expected)
                         and _matches(intent, result["after"]), "invalid_record")
                return result
            _, versions = capture(project)
            if versions == before:
                return _receipt(intent, "not_committed", recovered=True)
            if _matches(intent, versions):
                return _receipt(intent, "committed", versions, recovered=True)
        except (KeyError, TypeError, ValueError, OSError, RecursionError):
            pass
        return dict(operation=operation, state="unknown")


def commit(project, journal, operation, versions, files, path, payload, *, recheck, record):
    """Submit an approved patch once. The journal and staging file stay outside the project."""
    with ExitStack() as stack:
        project, root, folder = _roots(stack, project, journal, operation)
        if folder.exists():
            return query(project, journal, operation)
        _require(type(path) is str and type(payload) is bytes and callable(recheck), "invalid_request")
        record = json.loads(_encode(record))
        _authorize(operation, versions, record, path, sha256(payload).hexdigest())
        with _transaction() as tx:
            locked, before, verify = _snapshot(stack, project, root, tx, path)
            _require(path in locked and locked == files and _encode(before) == _encode(versions),
                     "source_changed", path)
            report = record["review"]["proposal"]
            request = report["request"]
            candidate = locked | {path: payload}
            edit = verify_patch(locked, candidate, request["target"], expected=request["expected"],
                                raw_value=_encode(request["write"]))
            _require(_encode(edit) == _encode(report["edit"]), "unexpected_edit", path)
            folder.mkdir()
            _lock(stack, folder, directory=True)
            staging = folder / "payload"
            _persist(staging, payload)
            stage_handle = _lock(stack, staging, tx=tx, staging=True)
            with staging.open("rb") as src:
                _require(src.read(len(payload) + 1) == payload, "unexpected_edit", staging)
            intent = dict(operation=operation, project=str(project), path=path, before=before,
                          record=record, staged=_identity(stage_handle, payload))
            intent["pin"] = _pin(intent)
            proof = folder / "intent.json"
            _persist(proof, _encode(intent))
            _require(_load(stack, proof, writing=True) == intent, "invalid_record", proof)
            _checkpoint("intent")
            recheck()
            _require(verify() == before, "source_changed", path)
            _require(_identity(stage_handle, payload) == intent["staged"], "source_changed", staging)
            # Both the original and the stage remain open in this transaction
            # until CommitTransaction. A normal rename here would require
            # sharing DELETE on the original, admitting a concurrent replace.
            _check(_move(str(staging), str(project / path), None, None, 1, tx), "move_failed", path)
        _checkpoint("replaced")
        actual, after = capture(project)
        if actual != candidate or not _matches(intent, after):
            return dict(operation=operation, state="unknown")
        result = _receipt(intent, "committed", after, recovered=False)
        _persist(folder / "result.json", _encode(result))
        _checkpoint("committed")
        return result
