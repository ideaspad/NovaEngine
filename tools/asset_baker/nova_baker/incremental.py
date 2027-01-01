"""Read a development project directly, without baking or writing a cache.

One SourceSession belongs to one preview caller. Only a fully checked graph
becomes current. Index eviction leaves existing users of the snapshot intact.
"""
from dataclasses import dataclass
import os
from pathlib import Path
import re
from types import MappingProxyType

from type_catalog import CatalogError

from .asset_identity import IdentityError
from .ref_delivery import HISTORY, PROJECT, _capture, _groups, _project_root, _validate
from .registry import CookError, _read_bounded, digest
from .structured_graph import GraphError


if os.name == "nt":
    import ctypes
    from ctypes import wintypes as win

    _kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    _open = _kernel.CreateFileW
    _open.argtypes = (win.LPCWSTR, win.DWORD, win.DWORD, win.LPVOID, win.DWORD, win.DWORD, win.HANDLE)
    _open.restype = win.HANDLE
    _info = _kernel.GetFileInformationByHandleEx
    _info.argtypes = (win.HANDLE, win.DWORD, win.LPVOID, win.DWORD)
    _info.restype = win.BOOL
    _close = _kernel.CloseHandle
    _close.argtypes = (win.HANDLE,)
    _close.restype = win.BOOL


def _stamp(path):
    """Inventory hint for inactive files only. None always requires a body read."""
    info = path.lstat()
    common = info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns
    if os.name != "nt":
        return *common, info.st_ctime_ns
    # Python on Windows exposes creation time as ctime. Use FILE_BASIC_INFO
    # ChangeTime too, so restoring the last-write time cannot hide a rewrite.
    # FILE_READ_ATTRIBUTES only, shared access, OPEN_EXISTING, no link traversal.
    handle = _open(str(path), 0x80, 7, None, 3, 0x00200000, None)
    if handle in (None, win.HANDLE(-1).value):
        return None
    try:
        basic = (ctypes.c_int64 * 5)()
        if not _info(handle, 0, basic, ctypes.sizeof(basic)) or not basic[3]:
            return None
        return *common, basic[0], basic[3]
    finally:
        _close(handle)


@dataclass(frozen=True)
class _Snapshot:
    files: dict
    hashes: dict
    stamps: dict
    directories: set


@dataclass(frozen=True)
class _Index:
    snapshot: _Snapshot
    roots: tuple
    declarations: str
    definitions: dict  # Relative path -> GUID, excluding textures and control files.

    def active(self, graph, root):
        pending = list(self.roots) if root is None else [root]
        names = {PROJECT, HISTORY, self.declarations}
        while pending:
            guid = pending.pop()
            if not isinstance(guid, str) or guid not in graph.dependencies:
                raise GraphError("missing_root", str(guid), (), 0)
            name = graph.identities.paths[guid]
            if name not in names:
                names.add(name)
                if name.endswith(".meta"):
                    names.add(name.removesuffix(".meta"))
                pending.extend(graph.dependencies[guid])
        return names


class _Expand(Exception):
    """The previous index cannot prove correctness for this kind of change."""


def _tokens(field):
    if isinstance(field, (tuple, list)):
        return tuple(field)
    return tuple(name or int(index) for name, index in re.findall(r"([^.\[\]]+)|\[(\d+)\]", field or ""))


class SourceSession:
    """Validate all definitions once, then reread a root closure and the project pins.

    The directory inventory still covers every declared root. stats records
    actual body reads (including verification and retries), separate metadata
    checks, structured JSON decode attempts and rebuilt outgoing link indexes.
    """

    def __init__(self, root):
        self.root = Path(root).absolute()
        self.graph = self._index = None
        self.inputs = MappingProxyType({})
        self.stats = {}

    def clear_index(self):
        """Force the next attempt through full validation, retaining the old view."""
        self._index = None

    def _trace(self, kind, file):
        self.stats[kind + "Files"].append(file)

    def _capture(self, previous=None, active=None, *, verify=False):
        stamps, hashes, directories = {}, {}, set()

        def read(path, remaining, limit, code, name):
            self.stats["inventoryCount"] += 1
            if previous and name not in previous.files:
                raise _Expand("inventory_changed")
            marker = stamps[name] = _stamp(path)
            if (active is not None and name not in active and marker is not None
                    and marker == previous.stamps[name]):
                raw = previous.files[name]
                if len(raw) > remaining:
                    raise CookError(code, path=name, limit=limit)
                hashes[name] = previous.hashes[name]
                return raw
            self._trace("read", name)
            raw = _read_bounded(path, remaining, limit, code, name)
            self.stats["bytesRead"] += len(raw)
            if _stamp(path) != marker:
                raise GraphError("source_changed", name, (), 0)
            hashes[name] = digest(raw)
            if previous and hashes[name] == previous.hashes[name]:
                return previous.files[name]
            return raw

        try:
            expected = previous.files if verify else None
            project, files = _capture(_project_root(self.root), expected, read=read, directories=directories)
            if previous and (directories != previous.directories or files.keys() != previous.files.keys()):
                raise _Expand("inventory_changed")
        except _Expand as exc:
            if verify:
                raise GraphError("source_changed", PROJECT, (), 0) from exc
            raise
        return project, _Snapshot(files, hashes, stamps, directories)

    def _incremental(self, root):
        index = self._index
        active = index.active(self.graph, root)
        _, sample = self._capture(index.snapshot, active)
        updates = {}
        for name, raw in sample.files.items():
            if raw is index.snapshot.files[name]:
                continue
            if name not in active:
                raise _Expand("inactive_changed")
            if name not in index.definitions:
                raise _Expand("baseline_changed")
            updates[index.definitions[name]] = raw
        graph = self.graph._with_values(updates, self._trace)
        if graph is None:
            raise _Expand("links_changed")
        return graph, _Index(sample, index.roots, index.declarations, index.definitions), active

    def _full(self, root, reason):
        self.stats.update(mode="full", reason=reason)
        project, sample = self._capture()
        decl = project["declarations"]
        try:
            graph, _ = _validate(project, sample.files, decl["sha256"], trace=self._trace)
        except CatalogError as exc:
            field = exc.path.removeprefix("types.json")
            raise GraphError(exc.code, decl["path"], _tokens(field), 0) from exc
        roots, _ = _groups(project, graph)
        index = _Index(sample, tuple(g for group in roots.values() for g in group), decl["path"],
                       {graph.identities.paths[g]: g for g in graph.assets})
        index.active(graph, root)  # Reject an invalid selected root before publication.
        return graph, index, None

    def _candidate(self, root):
        if self._index is None:
            return self._full(root, "cold" if self.graph is None else "missing_index")
        try:
            return self._incremental(root)
        except _Expand as exc:
            reason = str(exc)
        except CookError:
            reason = "inventory_changed"
        except GraphError as exc:
            if exc.code in ("source_changed", "field_out_of_range", "invalid_field_value",
                            "invalid_layout", "invalid_emitter_parameter"):
                raise
            reason = "links_changed"
        return self._full(root, reason)

    def refresh(self, root_guid=None):
        """Return the checked graph for a GUID, defaulting to all project group roots."""
        self.stats = dict(mode="incremental", reason="values", bytesRead=0, inventoryCount=0,
                          readFiles=[], parsedFiles=[], linkedFiles=[])
        try:
            graph, index, active = self._candidate(root_guid)
            self._capture(index.snapshot, active, verify=True)
        except IdentityError as exc:
            raise GraphError(exc.code, exc.path or HISTORY, exc.field, exc.offset) from exc
        except CookError as exc:
            info = exc.diagnostic
            raise GraphError(info["code"], info.get("path", PROJECT), _tokens(info.get("field")),
                             info.get("offset", 0)) from exc
        except OSError as exc:
            raise GraphError("source_unavailable", exc.filename or PROJECT, (), 0) from exc
        finally:
            for kind in ("read", "parsed", "linked"):
                self.stats[kind + "Count"] = len(self.stats[kind + "Files"])
        self.graph, self._index = graph, index
        self.inputs = MappingProxyType(index.snapshot.hashes)
        return graph
