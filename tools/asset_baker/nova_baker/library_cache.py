"""Content-addressed SPEC-010 import blocks independent of package placement."""
from collections import defaultdict
import hashlib
from pathlib import Path
import stat
import struct
import time

from .registry import (CookError, MAX_FILE_BYTES, MAX_METADATA_BYTES, atomic_write,
                       canonical, digest, document)
from .source_index import SourceIndex


_HEADER = struct.Struct("<4s32sII")
_CHECKSUM_SIZE = hashlib.sha256().digest_size
_IMPORTERS = ("atlas.py", "library_cache.py", "library_catalog.py", "library_types.py",
              "registry.py", "source_index.py")


def _fingerprints():
    result = {}
    for name in _IMPORTERS:
        try:
            result[name] = digest(Path(__file__).with_name(name).read_bytes())
        except OSError as error:
            raise CookError("source_changed", path=name, errno=error.errno) from error
    return result


# Pin the installed files at cache module import. A long-running worker must never label
# its earlier Python implementation with fingerprints from a later installation.
_INSTALLED = _fingerprints()


def _keys(index, graph, target, compatibility, tool_hashes):
    importers = _fingerprints()
    for name, expected in _INSTALLED.items():
        if importers[name] != expected:
            raise CookError("source_changed", path=name)
    context = digest(canonical({"target": target, "compatibility": compatibility,
                                "tools": tool_hashes, "importers": importers}))
    edges = defaultdict(list)
    for edge in graph["edges"]:
        edges[edge["source"]].append(edge)
    keys = {}
    for guid in graph["order"]:
        asset = index.assets[guid]
        params = asset.metadata.get("import", {})
        if asset.kind == "Texture" and "slices" in params:
            # The block and catalog both sort slices by stable ID. Node order is significant.
            slices = sorted(params["slices"], key=lambda row: (len(row["localId"]), row["localId"]))
            params = {**params, "slices": slices}
        # Preserve the exact authored component fields, even for a separate sidecar.
        source = digest(asset.data)
        nodes = None
        if asset.kind == "Prefab":
            nodes = source if asset.declaration is asset.data else digest(asset.declaration)
        # The planner already sorted every field and unique dependency list. Include each
        # child's key once, so a diamond propagates changes without expanding its paths.
        keys[guid] = digest(canonical({
            "context": context, "guid": guid, "type": asset.kind, "source": source, "nodes": nodes,
            "import": params, "locals": sorted(asset.local_ids), "edges": edges[guid],
            "dependencies": [(dep, keys[dep]) for dep in graph["dependencies"][guid]],
        }))
    return keys


def _path(root, key):
    # Nothing outside this one versioned slot is ever replaced or cleaned up.
    directory = root / "imports-v1"
    path = directory / (key + ".cache")
    for entry in (root, directory, path):
        try:
            info = entry.lstat()
        except FileNotFoundError:
            break
        reparse = getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
        if entry == path:
            allowed = stat.S_ISREG(info.st_mode) and info.st_nlink == 1
        else:
            allowed = stat.S_ISDIR(info.st_mode)
        if reparse or not allowed:
            raise OSError(f"unsafe import cache path: {entry}")
    return path


def _checksum(header, metadata, data):
    result = hashlib.sha256(header)
    result.update(metadata)
    result.update(data)
    return result.digest()


def _read(path, key):
    with path.open("rb") as stream:
        header = stream.read(_HEADER.size)
        if len(header) != _HEADER.size:
            raise CookError("invalid_cache_header")
        magic, stored_key, n, size = _HEADER.unpack(header)
        if (magic != b"NIC1" or stored_key.hex() != key
                or not 0 < n <= MAX_METADATA_BYTES or not 0 < size <= MAX_FILE_BYTES):
            raise CookError("invalid_cache_header")
        if stream.seek(0, 2) != _HEADER.size + n + size + _CHECKSUM_SIZE:
            raise CookError("invalid_cache_length")
        stream.seek(_HEADER.size)
        metadata = stream.read(n)
        data = stream.read(size)
        if (len(metadata) != n or len(data) != size
                or stream.read(_CHECKSUM_SIZE + 1) != _checksum(header, metadata, data)):
            raise CookError("invalid_cache_checksum")
    return document(metadata, path.name), data


def _write(path, key, info, data):
    metadata = canonical(info)
    if (not isinstance(info, dict) or not 0 < len(metadata) <= MAX_METADATA_BYTES
            or not isinstance(data, bytes) or not 0 < len(data) <= MAX_FILE_BYTES):
        raise CookError("invalid_cache_block")
    header = _HEADER.pack(b"NIC1", bytes.fromhex(key), len(metadata), len(data))
    record = b"".join((header, metadata, data, _checksum(header, metadata, data)))
    try:
        atomic_write(path, record)
    except PermissionError:
        # Windows can veto replacement during a concurrent rename. An identical winner
        # already published this block. Never accept a different or overlong record.
        for delay in (0, 0.002, 0.008, 0.032):
            if delay:
                time.sleep(delay)
            try:
                with path.open("rb") as stream:
                    if stream.read(len(record) + 1) == record:
                        return
                break
            except PermissionError:
                # A third writer can hold the same slot briefly during this readback.
                continue
        raise


class ImportCache:
    """One build's import decisions. Publish staged entries only after the build succeeds."""

    def __init__(self, root: Path, index: SourceIndex, graph: dict, *, target: str,
                 compatibility: str, tool_hashes: dict[str, str], staging: Path | None = None):
        self._root = Path(root)
        self._staging = Path(staging) if staging is not None else None
        self._keys = _keys(index, graph, target, compatibility, tool_hashes)
        self._hits = set()
        self._misses = set()
        self._repaired = set()
        self._pending = []
        self._warning = None

    @property
    def keys(self):
        return self._keys.copy()

    def load(self, guid, factory, *, validate=None):
        key = self._keys[guid]
        damaged = False
        try:
            info, data = _read(_path(self._root, key), key)
            if validate is not None:
                validate(info, data)
        except FileNotFoundError:
            pass
        except CookError:
            damaged = True
        except OSError as error:
            self._warning = str(error)
        else:
            self._hits.add(guid)
            return info, data

        # A source error must fail the build, even when replacing a damaged record.
        info, data = factory()
        self._misses.add(guid)
        if damaged:
            self._repaired.add(guid)
        try:
            _write(_path(self._staging or self._root, key), key, info, data)
            if self._staging is not None:
                self._pending.append(key)
        except (OSError, CookError) as error:
            self._warning = str(error)
        return info, data

    def commit(self) -> str | None:
        """Promote verified entries atomically, including across volumes. Caches are optional."""
        for key in self._pending:
            try:
                info, data = _read(_path(self._staging, key), key)
                _write(_path(self._root, key), key, info, data)
            except (OSError, CookError) as error:
                self._warning = str(error)
        self._pending.clear()
        return self._warning

    def report(self):
        # Startup and on-demand blocks are emitted separately, possibly out of graph order.
        return {"keys": self.keys,
                "hits": [guid for guid in self._keys if guid in self._hits],
                "misses": [guid for guid in self._keys if guid in self._misses],
                "repaired": [guid for guid in self._keys if guid in self._repaired]}
