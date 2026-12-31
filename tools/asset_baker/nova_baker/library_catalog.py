"""V1 content catalog. Blocks are little-endian and independent of pack placement."""
from collections import defaultdict
from functools import partial
import hashlib
import math
from pathlib import Path
import re
import struct
from types import SimpleNamespace

from . import atlas
from .library_graph import build_import_graph
from .library_groups import resolve_groups
from .registry import (Asset, CookError, MAX_ASSETS, MAX_FILE_BYTES, MAX_MANIFEST_BYTES,
                       _read_bounded, canonical, digest, document)
from .source_index import SourceIndex, _check_path, _guid, _key, _local


_NAME = "catalog.json"
_SCHEMA = "nova.library.catalog"
_TARGET = {"windows": 1, "web": 2, "android": 3, "ios": 4}
_GROUP = {"startup": 1, "onDemand": 2}
_TYPE = {"Texture": 1, "Prefab": 2, "float32": 3, "uint32": 4}
_RESOURCE = {"Texture": "b500000000000001", "Prefab": "b500000000000002"}
_BUILTIN = {"1": ("image", "Texture"), "2": ("prefab", "Prefab")}
_PACK = struct.Struct("<4sHBBII32s32s")
_BLOCK = struct.Struct("<4sHBBQII")
_ROW = struct.Struct("<QII")
_FIELD = struct.Struct("<QQQBB6x")
_INVALID = (KeyError, TypeError, ValueError, AttributeError, OverflowError, struct.error, RecursionError)


def _require(condition, field, path=_NAME):
    if not condition:
        raise CookError("catalog_invalid", path=path, field=field)


def _u64(value):
    _local(value, _NAME)
    _require(len(value) <= 20 and int(value) < 2**64, "localId")
    return int(value)


def _sha(value):
    return isinstance(value, str) and re.fullmatch("[0-9a-f]{64}", value)


def _bits(value, kind, path, field):
    if kind == "uint32":
        _require(type(value) is int and 0 <= value < 2**32, field, path)
        return value
    # The installed provider has already rounded the exact source decimal once.
    _require(kind == "float32" and type(value) is float and math.isfinite(value), field, path)
    raw = struct.pack("<f", value)
    _require(struct.unpack("<f", raw)[0] == value, field, path)
    return int.from_bytes(raw, "little")


def _nodes(asset, metadata, refs, index, namespace, fields):
    """Keep node/component order. JSON key order does not define stable field identity."""
    result = []
    owner = asset.key.split(":")[0] if asset.key else namespace

    def reference(path, value, fid, kind):
        edge = refs.get(path)
        target = value.get("guid")
        if "key" in value:
            target = index.keys.get(_key(value["key"], owner, asset.path))
        _require(edge and edge["target"] == target and edge["localId"] == value.get("localId"),
                 path, asset.path)
        return {"stableFieldId": fid, "type": kind}

    for i, node in enumerate(metadata.get("nodes", [])):
        base = f"nodes[{i}]"
        builtin = [reference(f"{base}.{name}", node[name], fid, kind)
                   for fid, (name, kind) in _BUILTIN.items() if name in node]
        components = [{"typeGuid": _RESOURCE["Prefab"], "fields": builtin}]
        for j, component in enumerate(node.get("components", [])):
            prefix = f"{base}.components[{j}]"
            guid = component["typeGuid"]
            _require(guid in fields, prefix + ".typeGuid", asset.path)
            values = component.get("fields", {})
            rows = []
            for fid in sorted(values, key=_u64):
                path = f"{prefix}.fields.{fid}"
                kind = fields[guid].get(fid)
                if kind == "Texture":
                    rows.append(reference(path, values[fid], fid, kind))
                else:
                    bits = _bits(values[fid], kind, asset.path, path)
                    rows.append({"stableFieldId": fid, "type": kind, "bits": bits})
            components.append({"typeGuid": guid, "fields": rows})
        result.append({"localId": node["localId"], "components": components})
    return result


def _prefab(nodes, refs):
    # A node starts with one intrinsic Prefab row even if its field list is empty.
    node_table, components, fields = bytearray(), bytearray(), bytearray()
    pending = dict(refs)
    for i, node in enumerate(nodes):
        base = f"nodes[{i}]"
        rows = node["components"]
        _require(set(node) == {"localId", "components"} and isinstance(rows, list) and rows, base)
        node_table += _ROW.pack(_u64(node["localId"]), len(components) // _ROW.size, len(rows))
        seen = set()
        for j, component in enumerate(rows):
            guid = component["typeGuid"]
            slots = component["fields"]
            _require(set(component) == {"typeGuid", "fields"} and isinstance(slots, list)
                     and (guid == _RESOURCE["Prefab"] if j == 0 else guid not in _RESOURCE.values()), base)
            _require(guid not in seen, f"{base}.components[{j}].typeGuid")
            seen.add(guid)
            components += _ROW.pack(int(_guid(guid, _NAME), 16), len(fields) // _FIELD.size, len(slots))
            previous = 0
            for slot in slots:
                fid, kind = slot["stableFieldId"], slot["type"]
                number = _u64(fid)
                _require(previous < number, base)
                previous = number
                if j == 0:
                    name, expected = _BUILTIN[fid]
                    _require(kind == expected, base)
                    path = f"{base}.{name}"
                else:
                    _require(kind in ("Texture", "float32", "uint32"), base)
                    path = f"{base}.components[{j - 1}].fields.{fid}"
                if kind in _RESOURCE:
                    edge = pending.pop(path, None)
                    _require(set(slot) == {"stableFieldId", "type"} and edge
                             and (edge["nodeLocalId"], edge["typeGuid"], edge["stableFieldId"],
                                  edge["expectedType"]) == (node["localId"], guid, fid, kind), path)
                    local = edge["localId"]
                    present = int(local is not None)
                    _require(j or present == (kind == "Texture"), path)
                    target = int(_guid(edge["target"], _NAME), 16)
                    value = _u64(local) if present else 0
                else:
                    target = present = 0
                    value = slot["bits"]
                    _require(set(slot) == {"stableFieldId", "type", "bits"}
                             and type(value) is int and 0 <= value < 2**32, path)
                    if kind == "float32":
                        _require(value & 0x7f800000 != 0x7f800000, path)
                fields += _FIELD.pack(number, target, value, _TYPE[kind], present)
    _require(not pending, "edges")
    counts = struct.pack("<IIII", len(nodes), len(components) // _ROW.size, len(fields) // _FIELD.size, 0)
    return b"".join((counts, node_table, components, fields)), 0


def _slice_issue(item, width, height):
    unknown = set(item) - {"localId", "name", "rect"}
    if unknown:
        return "unsupported_import", min(unknown)
    if not isinstance(item.get("name", ""), str):
        return "invalid_import", "name"
    rect = item.get("rect")
    if isinstance(rect, list) and len(rect) == 4 and all(type(v) is int for v in rect):
        x, y, w, h = rect
        if 0 <= x < x + w <= width and 0 <= y < y + h <= height:
            return None
    return "invalid_import", "rect"


def _texture(row):
    width, height, slices = row["width"], row["height"], row["slices"]
    _require(all(type(x) is int and 0 < x <= atlas.MAX_DIMENSION for x in (width, height)), "size")
    pixels = width * height * 4
    table = bytearray(struct.pack("<IIII", width, height, len(slices), pixels))
    previous = -1
    for i, item in enumerate(slices):
        local = _u64(item["localId"])
        _require(previous < local and not _slice_issue(item, width, height), f"slices[{i}]")
        table += struct.pack("<QIIII", local, *item["rect"])
        previous = local
    return table, pixels


def _layout(guid, row, refs):
    """Reconstruct the exact expected block tables from the logical catalog."""
    kind = row["type"]
    if kind == "Texture":
        _require(not refs, "edges")
        table, pixels = _texture(row)
    else:
        table, pixels = _prefab(row["nodes"], refs)
    size = _BLOCK.size + len(table) + pixels
    padding = (-size) % 8
    _require(size + padding <= MAX_FILE_BYTES, "size")
    header = _BLOCK.pack(b"NBL1", 1, _TYPE[kind], 0, int(guid, 16), size + padding, 0)
    return header + table, pixels, bytes(padding)


def _description(asset, refs, index, namespace, fields, normalized):
    """Derive directory fields from this build's immutable inputs, including on cache hits."""
    info = {"type": asset.kind, "typeGuid": _RESOURCE[asset.kind], "version": 1}
    meta = normalized.get(asset.guid) or asset.metadata
    params = meta.get("import", {})
    unknown = params.keys() - ({"slices"} if asset.kind == "Texture" else set())
    if unknown:
        raise CookError("unsupported_import", path=asset.path, source=asset.guid,
                        field=f"import.{min(unknown)}")
    if asset.kind == "Texture":
        info["slices"] = params.get("slices", [])
    else:
        info["nodes"] = _nodes(asset, meta, refs, index, namespace, fields)
    return info


def _dimensions(asset, info, width, height):
    # Report authoring positions before sorting by identity for runtime lookup.
    rows = info["slices"]
    for i, item in enumerate(rows):
        issue = _slice_issue(item, width, height)
        if issue:
            raise CookError(issue[0], path=asset.path, source=asset.guid,
                            field=f"import.slices[{i}].{issue[1]}")
    info.update(width=width, height=height, slices=sorted(rows, key=lambda s: _u64(s["localId"])))


def _import_block(asset, refs, index, namespace, fields, normalized):
    """Produce type metadata and one reusable block independent of the pack and its offset."""
    info = _description(asset, refs, index, namespace, fields, normalized)
    pixels = b""
    if asset.kind == "Texture":
        try:
            rgba = atlas.texture(Asset(asset.guid, asset.path, asset.kind, asset.data, (), {}))
        except CookError as exc:
            raise CookError(**exc.diagnostic, source=asset.guid, field="data") from exc
        magic, width, height = struct.unpack_from("<4sHH", rgba)
        _require(magic == b"NRG1", "type", asset.path)
        pixels = memoryview(rgba)[8:]
        _dimensions(asset, info, width, height)
    try:
        prefix, length, padding = _layout(asset.guid, info, refs)
    except CookError as exc:
        raise CookError("invalid_import", path=asset.path, source=asset.guid,
                        field=exc.diagnostic.get("field", "type")) from exc
    _require(len(pixels) == length, "pixels", asset.path)
    return info, b"".join((prefix, pixels, padding))


def _matches_block(data, size, prefix, padding):
    return len(data) == size and data.startswith(prefix) and data.endswith(padding)


def _validate_import(asset, refs, index, namespace, fields, normalized, info, data):
    """ImportCache checks the input key and digests. Check semantics without decoding pixels."""
    expected = _description(asset, refs, index, namespace, fields, normalized)
    if asset.kind == "Texture":
        # IHDR must be first. A different PNG, including its compressed data, changes the key.
        _require(len(asset.data) >= 33 and asset.data.startswith(atlas.PNG + b"\0\0\0\rIHDR"),
                 "data", asset.path)
        _dimensions(asset, expected, *struct.unpack_from(">II", asset.data, 16))
    _require(isinstance(info, dict) and info == expected and type(info["version"]) is int,
             "description", asset.path)
    # _layout also enforces exact numeric types (e.g. a bool must not stand in for a rect value).
    prefix, length, padding = _layout(asset.guid, info, refs)
    _require(isinstance(data, bytes) and _matches_block(data, len(prefix) + length + len(padding),
                                                       prefix, padding), "block", asset.path)


def _binding(catalog):
    # Pack digests depend on the header. Bind all independent block digests instead.
    packs = {k: {"file": p["file"], "size": p["size"]} for k, p in catalog["packs"].items()}
    return hashlib.sha256(canonical({**catalog, "packs": packs})).digest()


def _header(catalog, group, binding):
    return _PACK.pack(b"NPK1", 1, _TARGET[catalog["target"]], _GROUP[group],
                      len(catalog["graph"][group]), 0, bytes.fromhex(catalog["compatibility"]), binding)


def _references(graph):
    refs = defaultdict(dict)
    for edge in graph["edges"]:
        _require(set(edge) == {"source", "field", "target", "localId", "expectedType", "typeGuid",
                               "stableFieldId", "nodeLocalId"}, "edges")
        refs[edge["source"]][edge["field"]] = edge
    return refs


def _write(directory, index, graph, target, compatibility, descriptions, normalized, cache, created):
    _require(target in _TARGET and _sha(compatibility), "target/compatibility")
    # graph contains only reachable edges. Disconnected references were checked by the planner.
    reached = set(graph["order"])
    snapshot = SimpleNamespace(assets=index.assets, references=[r for r in index.references if r.source in reached])
    _require(build_import_graph(snapshot, resolve_groups(index), graph["edges"]) == graph, "graph")
    refs = _references(graph)
    aliases = defaultdict(list)
    for key, guid in index.keys.items():
        if key != index.assets[guid].key:
            aliases[guid].append(key)
    namespace = index.project.get("namespace")
    fields = {guid: {f["stableId"]: f["type"] for f in desc["fields"]}
              for guid, desc in descriptions.get("types", {}).items()}
    catalog = {"schema": _SCHEMA, "version": 1, "target": target, "compatibility": compatibility,
               "graph": graph, "assets": {}, "packs": {}}
    for group in _GROUP:
        if group == "onDemand" and not graph[group]:
            continue
        name = group + ".pack"
        path = directory / name
        with path.open("xb") as stream:
            created.append(path)
            stream.write(bytes(_PACK.size))
            for guid in graph[group]:
                asset = index.assets[guid]
                inputs = (asset, refs[guid], index, namespace, fields, normalized)
                if cache is None:
                    info, data = _import_block(*inputs)
                else:
                    info, data = cache.load(guid, partial(_import_block, *inputs),
                                            validate=partial(_validate_import, *inputs))
                catalog["assets"][guid] = dict(info, key=asset.key, aliases=sorted(aliases[guid]),
                                               pack=group, offset=stream.tell(), size=len(data),
                                               sha256=digest(data))
                stream.write(data)
                del data
            catalog["packs"][group] = {"file": name, "size": stream.tell()}

    binding = _binding(catalog)
    for group, pack in catalog["packs"].items():
        with (directory / pack["file"]).open("r+b") as stream:
            stream.write(_header(catalog, group, binding))
            stream.seek(0)
            pack["sha256"] = hashlib.file_digest(stream, "sha256").hexdigest()
    encoded = canonical(catalog)
    _require(len(encoded) <= MAX_MANIFEST_BYTES, "size")
    path = directory / _NAME
    with path.open("xb") as stream:
        created.append(path)
        stream.write(encoded)
    return catalog


def write_catalog(directory: Path, index: SourceIndex, graph: dict, *, target: str, compatibility: str,
                  descriptions=None, normalized=None, cache=None) -> dict:
    """Write an empty private staging directory. The caller owns current.json and promotion."""
    directory = Path(directory)
    created = []
    try:
        directory.mkdir(parents=True, exist_ok=True)
        _require(not directory.is_symlink() and not any(directory.iterdir()), "directory")
        return _write(directory, index, graph, target, compatibility,
                      descriptions or {}, normalized or {}, cache, created)
    except Exception as exc:
        for path in reversed(created):
            path.unlink(missing_ok=True)
        if isinstance(exc, CookError):
            raise
        if isinstance(exc, OSError):
            raise CookError("catalog_io", path=_NAME, field="write", errno=exc.errno) from exc
        if isinstance(exc, _INVALID):
            raise CookError("catalog_invalid", path=_NAME, field="import") from exc
        raise


def _validate_graph(catalog):
    graph = catalog["graph"]
    assets = catalog["assets"]
    _require(isinstance(assets, dict) and len(assets) <= MAX_ASSETS and set(assets) == set(graph["order"]),
             "assets")
    keys, sources = set(), {}
    for guid, row in assets.items():
        _guid(guid, _NAME)
        kind = row["type"]
        _require(type(row["version"]) is int and row["version"] == 1 and row["typeGuid"] == _RESOURCE[kind],
                 "typeGuid")
        basic = {"type", "typeGuid", "version", "key", "aliases", "pack", "offset", "size", "sha256"}
        _require(set(row) == basic | ({"width", "height", "slices"} if kind == "Texture" else {"nodes"}),
                 guid)
        aliases = row["aliases"]
        _require(aliases == sorted(aliases) and (not aliases or row["key"] is not None), "aliases")
        for key in aliases + ([row["key"]] if row["key"] is not None else []):
            _require(_key(key, None, _NAME) not in keys, "key")
            keys.add(key)
        items = row["slices" if kind == "Texture" else "nodes"]
        ids = {item["localId"] for item in items}
        _require(isinstance(items, list) and len(ids) == len(items), "localId")
        sources[guid] = SimpleNamespace(kind=kind, local_ids=ids, path=_NAME)

    groups = graph["groups"]
    _require(set(groups) == set(_GROUP), "groups")
    for group, roots in groups.items():
        _require(isinstance(roots, list) and len(roots) <= MAX_ASSETS, group)
        for root in roots:
            field = root["field"]
            prefix = f"groups.{group}"
            if "collection" in root:
                name = root["collection"]
                _require(isinstance(name, str) and name.strip(), group)
                prefix = f"collections.{name}"
            _require(root["source"] == "nova.project.json" and isinstance(field, str)
                     and field.startswith(prefix) and re.fullmatch(r"\[(0|[1-9][0-9]*)\]", field[len(prefix):])
                     and not set(root) - {"guid", "source", "field", "collection"}, group)
    # Reuse the planner for the closure, multiplicity, expected types, sub-IDs and order.
    snapshot = SimpleNamespace(assets=sources, references=())
    _require(build_import_graph(snapshot, groups, graph["edges"]) == graph, "graph")
    expected = set(_GROUP) if graph["onDemand"] else {"startup"}
    _require(set(catalog["packs"]) == expected, "packs")


def _check_pack(catalog, group, refs, stream, binding):
    pack = catalog["packs"][group]
    name = group + ".pack"
    _require(set(pack) == {"file", "size", "sha256"} and pack["file"] == name
             and type(pack["size"]) is int and _sha(pack["sha256"]), name)
    if stream:
        head = stream.read(_PACK.size)
        if head != _header(catalog, group, binding):
            raise CookError("pack_mismatch", path=name, field="header")
        sha = hashlib.sha256(head)
    offset = _PACK.size
    for guid in catalog["graph"][group]:
        row = catalog["assets"][guid]
        prefix, pixels, padding = _layout(guid, row, refs[guid])
        size = len(prefix) + pixels + len(padding)
        _require(row["pack"] == group and type(row["offset"]) is int and row["offset"] == offset
                 and type(row["size"]) is int and row["size"] == size and _sha(row["sha256"]), guid)
        if stream:
            data = stream.read(size)
            if not _matches_block(data, size, prefix, padding) or digest(data) != row["sha256"]:
                raise CookError("pack_invalid", path=name, field=guid, offset=offset)
            sha.update(data)
            del data
        offset += size
    _require(offset == pack["size"], name)
    if stream and (stream.read(1) or sha.hexdigest() != pack["sha256"]):
        raise CookError("pack_mismatch", path=name, field="sha256")


def read_catalog(directory: Path, *, startup_only=False, target=None, compatibility=None) -> dict:
    """Validate canonical bytes and physical blocks. Startup-only never opens the on-demand pack."""
    directory = Path(directory)
    try:
        _require(type(startup_only) is bool, "startup_only")
        _require(not directory.is_symlink(), "directory")
        directory = directory.resolve()
        path = _check_path(directory, _NAME)
        _require(path.is_file(), "directory")
        raw = _read_bounded(path, MAX_MANIFEST_BYTES, MAX_MANIFEST_BYTES, "catalog_invalid", _NAME)
        catalog = document(raw, _NAME)
        _require(canonical(catalog) == raw and set(catalog) == {
            "schema", "version", "target", "compatibility", "assets", "packs", "graph"
        }, "schema")
        _require(catalog["schema"] == _SCHEMA and type(catalog["version"]) is int
                 and catalog["version"] == 1 and catalog["target"] in _TARGET
                 and _sha(catalog["compatibility"]), "version")
        for field, expected in (("target", target), ("compatibility", compatibility)):
            if expected is not None and expected != catalog[field]:
                raise CookError("catalog_mismatch", path=_NAME, field=field)
        _validate_graph(catalog)
        if not startup_only:
            # A relocated package may overlay an older delivery that had more packs.
            expected_files = {group + ".pack" for group in catalog["packs"]}
            for entry in directory.iterdir():
                if entry.name.casefold().endswith(".pack") and entry.name not in expected_files:
                    raise CookError("unexpected_pack", path=entry.name, field="packs")
        refs = _references(catalog["graph"])
        binding = _binding(catalog)
        for group in catalog["packs"]:
            if startup_only and group == "onDemand":
                _check_pack(catalog, group, refs, None, binding)
                continue
            name = group + ".pack"
            path = _check_path(directory, name)
            if not path.is_file():
                raise CookError("pack_missing", path=name, field="file")
            with path.open("rb") as stream:
                _check_pack(catalog, group, refs, stream, binding)
        return catalog
    except CookError:
        raise
    except OSError as exc:
        raise CookError("catalog_io", path=_NAME, field="read", errno=exc.errno) from exc
    except _INVALID as exc:
        raise CookError("catalog_invalid", path=_NAME, field="read") from exc
