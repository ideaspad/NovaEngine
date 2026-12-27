"""Development-only locations for one immutable Builder input and import graph."""
from copy import deepcopy
import re

from .registry import CookError, _validate_rel_path
from .source_index import SourceIndex, _key


def _map_error(path, field):
    return CookError("source_map_mismatch", path=path, field=field)


def _reference(asset, field, node, value, pending, index, namespace):
    edge = pending.pop((asset.guid, field), None)
    if edge is None:
        raise _map_error(asset.path, field)
    target = value.get("guid")
    if "key" in value:
        target = index.keys.get(_key(value["key"], namespace, field))
    if (target != edge["target"] or value.get("localId") != edge["localId"]
            or node["localId"] != edge["nodeLocalId"]):
        raise _map_error(asset.path, field)
    # Preserve the exact Key (including redirects) or GUID used by this field.
    return {**edge, "original": value}


def _nodes(asset, metadata, refs, pending, index, namespace):
    owner = asset.key.split(":")[0] if asset.key else namespace
    result = []
    for i, node in enumerate(metadata.get("nodes", [])):
        prefix = f"nodes[{i}]"
        fields = []
        for name in ("image", "prefab"):
            if name in node:
                field = f"{prefix}.{name}"
                refs.append(_reference(asset, field, node, node[name], pending, index, owner))
        for j, component in enumerate(node.get("components", [])):
            for fid, value in sorted(component.get("fields", {}).items()):
                field = f"{prefix}.components[{j}].fields.{fid}"
                site = {"field": field, "stableFieldId": fid, "typeGuid": component["typeGuid"]}
                if isinstance(value, dict):
                    ref = _reference(asset, field, node, value, pending, index, owner)
                    if ref["stableFieldId"] != fid or ref["typeGuid"] != site["typeGuid"]:
                        raise _map_error(asset.path, field)
                    refs.append(ref)
                fields.append(site)
        result.append({"localId": node["localId"], "field": prefix, "componentFields": fields})
    return result


def source_map(index: SourceIndex, graph: dict, *, content_revision: str, build_id: str) -> dict:
    """Project a checked import graph to source locations without opening files.

    This map accompanies the development receipt. It must never be included
    in a catalog digest, import key, or shipping directory. History entries
    point to the exact ordered input shards, not a guess at previous names.
    """
    for label, digest in (("contentRevision", content_revision), ("buildId", build_id)):
        if not isinstance(digest, str) or not re.fullmatch("[0-9a-f]{64}", digest):
            raise _map_error("nova.project.json", label)

    cfg = index.project
    history = [{"path": _validate_rel_path(name), "sha256": index.inputs[name]}
               for name in cfg.get("identityFiles", [])]
    pending = {}
    members = set(graph["order"])
    for edge in graph["edges"]:
        location = edge["source"], edge["field"]
        if location in pending or edge["source"] not in members or edge["target"] not in members:
            raise _map_error("nova.project.json", edge["field"])
        pending[location] = edge

    assets = {}
    for guid in graph["order"]:
        if guid in assets or guid not in index.assets:
            raise _map_error("nova.project.json", "groups")
        asset = index.assets[guid]
        path = _validate_rel_path(asset.path)
        declaration = path if path.endswith(".json") else path + ".meta"
        row = {
            "path": path, "declaredAt": declaration, "sha256": index.inputs[path],
            "declarationSha256": index.inputs[declaration], "type": asset.kind,
            "key": asset.key, "localIds": sorted(asset.local_ids), "references": [],
        }
        metadata = asset.metadata
        if asset.kind == "Texture":
            row["slices"] = [
                {"field": f"import.slices[{i}]", "localId": item["localId"], "rect": item["rect"]}
                for i, item in enumerate(metadata.get("import", {}).get("slices", []))
            ]
        elif asset.kind == "Prefab":
            row["nodes"] = _nodes(asset, metadata, row["references"], pending, index, cfg.get("namespace"))
        else:
            raise _map_error(path, "type")
        assets[guid] = row
    if pending:
        guid, field = next(iter(pending))
        raise _map_error(assets[guid]["path"], field)

    return {
        "buildId": build_id, "contentRevision": content_revision,
        "assets": assets, "historyFiles": history,
        "keys": {key: guid for key, guid in index.keys.items() if guid in members},
        "groups": deepcopy(graph["groups"]),
    }
