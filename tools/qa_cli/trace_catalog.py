"""Read one complete, relocated development delivery for a local trace.

The caller selects the directory. No source-map path is ever opened. Match BOTH
delivery and sourceMap against the original submission before using the index.
A content revision alone cannot distinguish a source move from its predecessor.
"""
from pathlib import Path
import re
import stat
import sys


# Use the same 09 readers in the checkout and in a relocated tools tree.
_TOOLS = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(_TOOLS / "asset_baker"), str(_TOOLS / "project_builder")]
try:
    from nova_baker.registry import CookError, _validate_rel_path, canonical, digest, document
    from nova_baker.source_index import _DEVICE_STEM, _key
    from nova_builder.library_project import _read, inspect_delivery
finally:
    del sys.path[:2]


def _readonly(*args, **kwargs):
    raise TypeError("immutable trace catalog")


class _Record(dict):
    __slots__ = ()
    __init__ = __setitem__ = __delitem__ = __ior__ = _readonly
    clear = pop = popitem = setdefault = update = _readonly


class _Rows(list):
    __slots__ = ()
    __init__ = __setitem__ = __delitem__ = __iadd__ = __imul__ = _readonly
    append = clear = extend = insert = pop = remove = reverse = sort = _readonly


def _freeze(value):
    # Keep native JSON shapes. Only populate the new containers here, before
    # publishing them, so an explicit second __init__ cannot mutate a snapshot.
    if isinstance(value, dict):
        record = dict.__new__(_Record)
        dict.update(record, ((key, _freeze(item)) for key, item in value.items()))
        return record
    if isinstance(value, list):
        rows = list.__new__(_Rows)
        list.extend(rows, map(_freeze, value))
        return rows
    return value


def _require(condition, field):
    if not condition:
        raise ValueError(field)


def _reparse(info):
    return getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT


def _stamps(root):
    """Only fixed delivery filenames, including the optional demand pack."""
    stamps = []
    for name in ("delivery.json", "catalog.json", "sources.json", "startup.pack", "onDemand.pack"):
        try:
            info = (root / name).lstat()
        except FileNotFoundError:
            if name == "onDemand.pack":
                continue
            raise ValueError(f"missing {name}") from None
        _require(stat.S_ISREG(info.st_mode) and not _reparse(info), f"invalid {name}")
        stamps.append((name, info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns, info.st_ctime_ns))
    return stamps


def _location(value, used):
    # These strings refer to the historical project. Never resolve them against
    # the current project. The Baker's full _check_path also opens that project.
    path = _validate_rel_path(value)
    folded = path.casefold()
    _require(folded not in used, "sources.json duplicate path")
    for part in path.split("/"):
        stem = part.partition(".")[0].rstrip(" ").upper()
        _require(not part.endswith((" ", ".")) and not re.search(r'[<>?"*|]', part)
                 and not _DEVICE_STEM.fullmatch(stem), "sources.json invalid path")
    used.add(folded)
    return path


def _validate_nodes(row, nodes):
    expected = []
    for i, node in enumerate(nodes):
        base = f"nodes[{i}]"
        fields = []
        # Catalog component zero stores the intrinsic image / prefab fields.
        for j, component in enumerate(node["components"][1:]):
            for fid in sorted(field["stableFieldId"] for field in component["fields"]):
                fields.append({"typeGuid": component["typeGuid"], "stableFieldId": fid,
                               "field": f"{base}.components[{j}].fields.{fid}"})
        expected.append({"field": base, "localId": node["localId"], "componentFields": fields})
    _require(row["nodes"] == expected, "sources.json nodes")


def _validate_slices(row, slices):
    # The authoring order need not be the numeric order of the cooked table.
    remaining = {item["localId"]: item["rect"] for item in slices}
    _require(isinstance(row["slices"], list), "sources.json slices")
    for i, item in enumerate(row["slices"]):
        local = item["localId"]
        rect = remaining.pop(local, None)
        _require(rect is not None, f"sources.json slices[{i}].localId")
        _require(canonical(item) == canonical({"field": f"import.slices[{i}]", "localId": local,
                                               "rect": rect}), "sources.json slice")
    _require(not remaining, "sources.json missing slice")


def _validate_reference(original, edge, owner, keys, short_names):
    local = edge["localId"]
    _require(isinstance(original, dict) and ("guid" in original) != ("key" in original),
             "sources.json original")
    expected = {"localId": local} if local is not None else {}
    if "guid" in original:
        expected["guid"] = edge["target"]
    else:
        value = original["key"]
        if owner is None and isinstance(value, str) and ":" not in value:
            # Private assets don't carry the project namespace. Only an
            # unambiguous match can establish an unqualified spelling here.
            _require(short_names.get(value) == {edge["target"]}, "sources.json ambiguous key")
        else:
            qualified = _key(value, owner, edge["field"])
            _require(keys.get(qualified) == edge["target"], "sources.json original key")
        expected["key"] = value
    _require(original == expected, "sources.json original identity")


def _validate_mapping(mapping, catalog):
    _require(set(mapping) == {"assets", "buildId", "contentRevision", "groups", "historyFiles", "keys"},
             "sources.json fields")
    assets = catalog["assets"]
    _require(assets, "sources.json assets")  # 09 already checked the exact GUID set.
    used = {"nova.project.json"}
    history = mapping["historyFiles"]
    _require(isinstance(history, list) and history, "sources.json historyFiles")
    for shard in history:
        _require(set(shard) == {"path", "sha256"} and re.fullmatch("[0-9a-f]{64}", shard["sha256"]),
                 "sources.json historyFiles")
        _location(shard["path"], used)

    keys, short_names = {}, {}
    for guid, item in assets.items():
        for name in [item["key"], *item["aliases"]]:
            if name is not None:
                keys[name] = guid
                short_names.setdefault(name.partition(":")[2], set()).add(guid)
    _require(mapping["keys"] == keys, "sources.json keys")
    pending = {(edge["source"], edge["field"]): edge for edge in catalog["graph"]["edges"]}
    for guid, item in assets.items():
        row = mapping["assets"][guid]
        kind = item["type"]
        locations = "slices" if kind == "Texture" else "nodes"
        _require(set(row) == {"path", "declaredAt", "sha256", "declarationSha256", "type", "key",
                              "localIds", "references", locations}, "sources.json asset fields")
        path = _location(row["path"], used)
        declaration = path if path.endswith(".json") else path + ".meta"
        _require(row["declaredAt"] == declaration and row["type"] == kind and row["key"] == item["key"],
                 "sources.json declaration")
        _require(all(re.fullmatch("[0-9a-f]{64}", row[name]) for name in ("sha256", "declarationSha256"))
                 and (declaration != path or row["sha256"] == row["declarationSha256"]),
                 "sources.json source digest")
        _require(row["localIds"] == sorted(value["localId"] for value in item[locations]),
                 "sources.json localIds")
        if kind == "Texture":
            _validate_slices(row, item["slices"])
        else:
            _validate_nodes(row, item["nodes"])
        owner = item["key"].partition(":")[0] if item["key"] else None
        _require(isinstance(row["references"], list), "sources.json references")
        for reference in row["references"]:
            edge = pending.pop((guid, reference["field"]), None)
            _require(edge is not None, f"sources.json {guid} reference field")
            original = reference["original"]
            _require(reference == {**edge, "original": original}, "sources.json reference")
            _validate_reference(original, edge, owner, keys, short_names)
    _require(not pending, "sources.json missing reference")


def load(root: Path, *, target: str) -> dict:
    """Return an independent read-only JSON snapshot. Reject invalid input with ValueError."""
    _require(isinstance(root, Path) and ".." not in root.parts and not root.drive.startswith("\\\\"),
             "invalid delivery directory")
    _require(target in ("windows", "web", "android", "ios"), "invalid target")
    try:
        root = root.absolute()
        for parent in (*reversed(root.parents), root):
            info = parent.lstat()
            _require(stat.S_ISDIR(info.st_mode) and not _reparse(info), "invalid delivery directory")
        before = _stamps(root)
        # The 09 reader validates canonical delivery bytes, target, compatibility,
        # revision, graph closure, pack headers, all blocks and the mapping digest.
        delivery = inspect_delivery(root, target=target)
        _require(delivery["profile"] == "development", "development delivery required")
        revision, map_hash = delivery["contentRevision"], delivery["sourceMap"]["sha256"]
        raw_catalog = _read(root, "catalog.json")
        raw_map = _read(root, "sources.json")
        _require(digest(raw_catalog) == revision and digest(raw_map) == map_hash, "delivery changed")
        catalog = document(raw_catalog, "catalog.json")
        mapping = document(raw_map, "sources.json")
        _require(canonical(mapping) == raw_map, "sources.json noncanonical")
        _validate_mapping(mapping, catalog)
        _require(_stamps(root) == before, "delivery changed")
        result = {k: delivery[k] for k in ("target", "profile", "abi", "compatibility", "buildId", "contentRevision")}
        return _freeze(dict(result, delivery=digest(canonical(delivery)), sourceMap=map_hash,
                            mapping=mapping, catalog=catalog))
    except CookError as exc:
        error = exc.diagnostic
        raise ValueError(f"{error['code']} {error.get('path', '')} {error.get('field', '')}".strip()) from exc
    except (OSError, KeyError, TypeError, IndexError, AttributeError, OverflowError, RecursionError) as exc:
        raise ValueError("invalid trace delivery or source mapping") from exc
