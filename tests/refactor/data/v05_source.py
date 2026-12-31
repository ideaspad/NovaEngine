"""RFDATA-03. Freeze a V05 input and compare a candidate with its checked NBL1.

The legacy Builder and its tools only run here, outside the REF reader.
Instance counts describe expanded placements. World objects require a native run.
"""
from collections import defaultdict
from dataclasses import dataclass
import json
from pathlib import Path
import shutil
import struct
import sys


ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / name) for name in
                ("tests/library/build", "tools/asset_baker", "tools/project_builder")]
try:
    from project_fixture import write_project
    from nova_baker.library_catalog import read_catalog, write_catalog
    from nova_baker.registry import CookError, MAX_FILE_BYTES, digest
    from nova_baker.source_json import parse
    from nova_builder.library_project import plan_project, _read
finally:
    del sys.path[:3]


@dataclass(frozen=True)
class V05Source:
    root: Path
    project: dict
    namespace: str
    files: dict[str, bytes]
    sources: dict[str, bytes]
    metadata: dict[str, bytes]
    history: bytes
    types: dict
    catalog: dict


def stage_tools(root: Path) -> Path:
    """Stage the two original generators in the installed SDK layout."""
    root.mkdir(parents=True)
    for name, source in (("NovaModules", "engine/bridges/registration/generate.py"),
                         ("NovaMetadata", "tools/binding_generator/library_metadata.py")):
        directory = root / "share" / name
        directory.mkdir(parents=True)
        shutil.copyfile(ROOT / source, directory / Path(source).name)
    return root


def write_halo_project(root: Path) -> Path:
    """Make the two-consumer variant from tests/library/build/test_schema_changes.py."""
    def save(path, value):
        path.write_bytes((json.dumps(value, indent=2) + "\n").encode())

    write_project(root)
    config = root / "nova.project.json"
    project = json.loads(config.read_bytes())
    project["modules"].append("Glow")
    project["metadata"] = {"project": "types/halo.json", "history": "types/history.json"}
    (root / "types").mkdir()
    for name in ("halo.json", "history.json"):
        shutil.copyfile(ROOT / "tests/library/metadata" / name, root / "types" / name)
    save(config, project)
    for stem, fields in (("main", {}), ("preview", {"2": 0.25})):
        path = root / f"prefabs/{stem}.json"
        data = json.loads(path.read_bytes())
        node, = data["nodes"]
        node["components"] = [{"typeGuid": "a001002003004005", "fields": {"1": node["image"], **fields}}]
        save(path, data)
    return root


def read_v05(root: Path, *, tools: Path, out: Path) -> V05Source:
    """Keep the original source untouched. Use a fresh output for each run."""
    root, tools, out = root.resolve(), tools.resolve(), out.resolve()
    if out.is_relative_to(root) or out.is_relative_to(tools):
        raise ValueError("NBL1 output must be outside the project and tools")
    plan = plan_project(root, target="windows", tools=tools)
    index = plan["index"]
    project = index.project
    if project.get("identityFiles") != ["assets.ids.json"]:
        raise ValueError("V05 sample requires the assets.ids.json event stream")
    # Use the files selected by the planner, including the original declaration,
    # field history and application. Check re-reads against the exact input hashes.
    sources = {a.path: a.declaration for a in index.assets.values() if a.kind == "Prefab"}
    metadata = {a.path + ".meta": a.declaration for a in index.assets.values() if a.kind == "Texture"}
    files = {a.path: a.data for a in index.assets.values()}
    files.update(metadata)
    files["nova.project.json"] = index.project_bytes
    for inputs in (index.inputs, plan["extra"]):
        for path, expected in inputs.items():
            if path not in files:
                files[path] = _read(root, path, MAX_FILE_BYTES)
            if digest(files[path]) != expected:
                raise CookError("source_changed", path=path)
    out.mkdir(parents=True)
    compatibility = plan["compatibility"]
    write_catalog(out, index, plan["graph"], target="windows", compatibility=compatibility,
                  descriptions=plan["descriptions"], normalized=plan["normalized"])
    catalog = read_catalog(out, target="windows", compatibility=compatibility)
    return V05Source(root, project, project["namespace"], files, sources, metadata, files["assets.ids.json"],
                     plan["descriptions"]["types"], catalog)


def _same(site, expected, actual):
    if expected != actual:
        raise ValueError(f"V05 mismatch at {site}: expected {expected!r}, got {actual!r}")


def _expand(order, sizes, placements):
    """Count each occurrence in dependency order, without materializing a large tree."""
    instances, nodes = {}, {}
    for guid in order:
        if guid in sizes:
            instances[guid] = 1 + sum(instances[child] for child in placements[guid])
            nodes[guid] = sizes[guid] + sum(nodes[child] for child in placements[guid])
    return instances, nodes


def _source_defaults(old):
    """The public V05 description has already rounded float32 defaults."""
    if not old.types:
        return {}
    schema = parse(old.files[old.project["metadata"]["project"]]).value
    values = {}
    for item in schema["types"]:
        guid = item["guid"].lower()
        if guid in old.types and item["provider"] == old.types[guid]["provider"]:
            for field in item["fields"]:
                if "default" in field:
                    values[guid, str(field["id"])] = field["default"]
    return values


def _fields(description, packed, original, bound, source_defaults, site):
    """NBL1 stores only supplied slots. Compare omission separately from numeric equality."""
    declared = {f["stableId"]: f for f in description["fields"] if "prefab" in f["permissions"]}
    slots = {f["stableFieldId"]: f for f in packed["fields"]}
    _same(site, declared.keys(), bound.keys())
    _same(site, slots.keys(), {fid for fid, value in bound.items() if value.supplied})
    for fid, value in bound.items():
        at = f"{site}.fields.{fid}"
        if not value.supplied:
            _same(at, source_defaults[description["guid"], fid], value.value)
            _same(at, declared[fid]["default"], value.runtime)
            continue
        _same(at, original["fields"][fid], value.value)
        slot = slots[fid]
        if slot["type"] != "Texture":
            bits = value.runtime
            if slot["type"] == "float32":
                bits = int.from_bytes(struct.pack("<f", bits), "little")
            _same(at, slot["bits"], bits)
    return len(declared) - len(slots)


def compare_v05(old: V05Source, graph, history: bytes, component_ids: dict) -> dict:
    """Check the candidate independently of the conversion, before exposing its project."""
    assets, legacy = old.catalog["assets"], old.catalog["graph"]
    paths = graph.identities.paths
    _same("asset closure", assets.keys(), paths.keys())
    _same("prefab files", old.sources.keys(), {paths[g] for g in graph.assets})
    keys = {key: guid for guid, item in assets.items() for key in [item["key"], *item["aliases"]] if key}
    _same("public keys and redirects", keys, graph.identities.keys)
    _same("namespace", old.namespace, graph.identities.namespace)
    _same("dependencies", legacy["dependencies"], {g: sorted(row) for g, row in graph.dependencies.items()})
    # A graph exposes targets, but the original event stream, rectangles and
    # provider declarations live on the input snapshots retained by the reader.
    _same("identity snapshot", history, graph._history)
    _same("texture sidecars", old.metadata, graph._metadata)
    events = parse(old.history).value["events"]
    source_defaults = _source_defaults(old)
    sites = set()
    defaults = 0
    edges = {}
    sizes, placements = {}, defaultdict(list)
    for guid in sorted(assets, key=paths.get):
        packed, name = assets[guid], paths[guid]
        if packed["type"] == "Texture":
            rows = parse(old.metadata[name]).value.get("import", {}).get("slices", [])
            _same(name, packed["slices"], sorted(rows, key=lambda r: int(r["localId"])))
            continue
        asset = graph.assets[guid]
        previous, current = parse(old.sources[name]).value, asset.document.value
        _same(name, ("Prefab", previous.get("key")), (current["type"], current.get("key")))
        children = current["children"]
        sizes[guid] = len(children)
        _same(name, [n["localId"] for n in packed["nodes"]], [n["localId"] for n in children])
        for i, (node, child) in enumerate(zip(packed["nodes"], children)):
            local = child["localId"]
            at, original = f"{name}:nodes[{i}]", previous["nodes"][i]
            _same(at, ("children", i), asset.entries[local].path)
            if child.get("children") or child.get("overrides"):
                raise ValueError(f"unexpected hierarchy or override at {at}")
            intrinsic, *components = node["components"]
            for field, fid in (("image", "1"), ("prefab", "2")):
                _same(f"{at}.{field}", original.get(field), child.get(field))
                if field in child:
                    target = graph.targets[guid, ("children", i, field)]
                    edges[guid, local, intrinsic["typeGuid"], fid] = target, child[field].get("localId")
                    if field == "prefab":
                        placements[guid].append(target)
            typed = child.get("components", [])
            _same(at, len(components), len(typed))
            for j, (component, entry) in enumerate(zip(components, typed)):
                site = f"{at}.components[{j}]"
                address = name, local, j
                sites.add(address)
                cid = entry["localId"]
                _same(site, component_ids.get(address), cid)
                events.append({"addLocal": guid, "localId": cid})
                type_guid = component["typeGuid"]
                desc = old.types[type_guid]
                declared = graph._catalog.describe(entry["type"])
                _same(site, (type_guid, desc["provider"]), (declared["guid"], declared["provider"]))
                bound = asset.fields[cid]
                defaults += _fields(desc, component, original["components"][j], bound, source_defaults, site)
                for fid, value in bound.items():
                    if isinstance(value.value, dict):
                        path = asset.entries[cid].path + ("fields", value.source_name)
                        edges[guid, local, type_guid, fid] = graph.targets[guid, path], value.value.get("localId")

    _same("component registrations", sites, component_ids.keys())
    _same("identity history", events, parse(history).value["events"])
    old_edges = {}
    old_placements = defaultdict(list)
    for edge in legacy["edges"]:
        source = edge["source"]
        key = source, edge["nodeLocalId"], edge["typeGuid"], edge["stableFieldId"]
        old_edges[key] = edge["target"], edge["localId"]
        if edge["expectedType"] == "Prefab":
            old_placements[source].append(edge["target"])
    _same("reference sites", old_edges, edges)
    _same("references", len(legacy["edges"]), len(graph.targets))
    old_sizes = {guid: len(item["nodes"]) for guid, item in assets.items() if item["type"] == "Prefab"}
    expanded = _expand(graph.order, sizes, placements)
    _same("instances and nodes", _expand(legacy["order"], old_sizes, old_placements), expanded)
    return dict(assets=len(assets), edges=len(edges), defaults=defaults, instances=expanded[0], nodes=expanded[1])
