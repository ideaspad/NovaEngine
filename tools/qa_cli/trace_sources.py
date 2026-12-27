"""Resolve a captured draw against the development map of its original submission."""

from __future__ import annotations

from copy import deepcopy
import re


_TEXTURE = "b500000000000001"
_PREFAB = "b500000000000002"


def _guid(value):
    return isinstance(value, str) and value != "0" * 16 and re.fullmatch("[0-9a-f]{16}", value) is not None


def _texture(assets, guid, local_id):
    row = assets.get(guid)
    if not row or row["type"] != "Texture":
        return None, "texture_missing"
    part = None
    if local_id is not None:
        part = next((s for s in row["slices"] if s["localId"] == local_id), None)
        if part is None:
            return None, "slice_missing"
        part = {**part, "rect": list(part["rect"])}
    return {
        "guid": guid, "localId": local_id, "key": row.get("key"), "slice": part,
        "path": row["path"], "declaredAt": row["declaredAt"],
        "sha256": row["sha256"], "declarationSha256": row["declarationSha256"],
    }, "ok"


def _placement(assets, root, sites):
    """Follow the outer-to-inner chain by stable IDs, never by node ordinals."""
    guid = root
    for site in sites:
        parent = assets.get(guid)
        if not parent or parent["type"] != "Prefab":
            return None
        edges = [r for r in parent["references"]
                 if r["nodeLocalId"] == site and r["expectedType"] == "Prefab"]
        if len(edges) != 1:
            return None
        guid = edges[0]["target"]
    return guid


def _fields(asset, node, source_type, source_field):
    return [
        {**edge, "original": dict(edge["original"]), "key": asset.get("key"),
         "path": asset["path"], "sha256": asset["sha256"]}
        for edge in asset["references"]
        if edge["expectedType"] == "Texture" and edge["nodeLocalId"] == node
        and edge["typeGuid"] == source_type and edge["stableFieldId"] == source_field
    ]


def _decimal(value, *, nonzero=False):
    if not isinstance(value, str) or not 1 <= len(value) <= 20:
        return False
    if value == "0":
        return not nonzero
    return value[0] != "0" and value.isascii() and value.isdecimal() and int(value) < (1 << 64)


def _matches(frame, catalog):
    # Catalog bytes and file digests were verified once by trace_catalog.load.
    # A path-only edit can leave buildId AND contentRevision unchanged.
    return (catalog["profile"] == "development" and frame.get("platform") == catalog["target"]
            and all(frame.get(k) == catalog[k] for k in ("buildId", "contentRevision", "delivery", "sourceMap")))


def resolve(frame: dict, record: dict, catalog: dict | None) -> dict:
    """Explain one submitted draw, with no fallback to a live World or a newer catalog.

    The caller supplies the frame and record from the same retained reply, and
    either its trace_catalog.load result or None. Keep owner evidence even when
    the static source is unavailable. Each region hit is independent.
    """
    owner = deepcopy(record)
    texture = None

    def result(status, reason, candidates=None):
        return {"status": status, "reason": reason, "owner": owner, "texture": texture,
                "candidates": candidates or []}

    if catalog is None:
        return result("missing", "map_missing")
    if not _matches(frame, catalog):
        return result("mismatch", "map_mismatch")

    assets = catalog["mapping"]["assets"]
    actual = record.get("texture")
    if not isinstance(actual, dict) or not isinstance(actual.get("guid"), str):
        return result("missing", "texture_missing")
    if type(actual.get("variant")) is not int or actual["variant"] != 0:
        return result("mismatch", "owner_mismatch")
    if "localId" not in actual or (actual["localId"] is not None and not _decimal(actual["localId"])):
        return result("missing", "slice_missing")
    texture, reason = _texture(assets, actual["guid"], actual["localId"])
    if texture is None:
        return result("missing", reason)

    kind, component, origin = record.get("kind"), record.get("component"), record.get("origin")
    if kind in ("direct", "ui"):
        # Tags and ranges belong to the submitted item. A shared image is
        # insufficient evidence that any particular entity emitted this draw.
        if component is not None or origin is not None:
            return result("mismatch", "owner_mismatch")
        return result("resolved", "ok")
    # World rejects both intrinsic asset types as runtime components.
    if (kind != "scene" or not isinstance(component, dict)
            or not _guid(component.get("type")) or component["type"] in (_TEXTURE, _PREFAB)
            or not _decimal(record.get("localId"), nonzero=True)
            or not _decimal(record.get("field"), nonzero=True)):
        return result("mismatch", "owner_mismatch")

    source = record.get("source")
    if source not in ("image", "component") or origin is None:
        return result("missing", "field_missing")
    if (not isinstance(origin, dict) or not _guid(origin.get("root")) or not _guid(origin.get("asset"))
            or not _decimal(origin.get("node")) or not isinstance(origin.get("sites"), list)
            or not all(_decimal(site) for site in origin["sites"])
            or _placement(assets, origin["root"], origin["sites"]) != origin["asset"]):
        return result("mismatch", "owner_mismatch")

    asset = assets.get(origin["asset"])
    if not asset or asset["type"] != "Prefab":
        return result("missing", "field_missing")
    # PrefabSource::Image remaps the intrinsic image to the application's
    # component type and imageField. Component fields keep their declared IDs.
    if source == "image":
        candidates = _fields(asset, origin["node"], _PREFAB, "1")
    else:
        candidates = _fields(asset, origin["node"], component["type"], record["field"])
    if not candidates:
        return result("missing", "field_missing")
    if len(candidates) != 1:
        return result("ambiguous", "ambiguous_field", candidates)
    ref = candidates[0]
    if ref["target"] != actual["guid"] or ref["localId"] != actual["localId"]:
        return result("mismatch", "owner_mismatch")
    return result("resolved", "ok", candidates)
