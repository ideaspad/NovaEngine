"""Resolve the V07 project's explicit texture assignments at their recorded version.

A parent image is data on the parent. Only the project's layout/20 rule makes
it a placement override on preview/1. Equal texture keys cannot establish that
a write happened, who issued it, or which layer supplied it.
"""
from copy import deepcopy
from hashlib import sha256
import json


_MAIN = "c300000000000021"
_PREVIEW = "c300000000000022"
_LAYOUT = "c300000000000023"
_BLADE = "c300000000000012"
_GREEN = "c300000000000013"
_SPRITE = "b720000000000010"
_INTRINSIC = "b500000000000002"

_BLADE_KEY = {"guid": _BLADE, "localId": "7", "variant": 0}
_GREEN_KEY = {"guid": _GREEN, "localId": "8", "variant": 0}
_TICKET = {"frame": "hFrame", "submission": "hSubmission", "target": "hTarget",
           "targetGeneration": "hTargetGen", "device": "hDevice", "epoch": "hEpoch", "value": "hValue"}
_PREVIEW_FIELDS = (
    "store world worldGen collection collectionGen entity entityGen type component componentGen revision "
    "localId field root asset node siteCount site lease guid slice variant write layer "
    "mainState previewState siblingState"
).split()
_HANDLES = "world worldGen collection collectionGen entity entityGen component componentGen".split()


class _Issue(Exception):
    def __init__(self, status, reason):
        self.status = status
        self.reason = reason


def _require(condition):
    if not condition:
        raise _Issue("mismatch", "owner_mismatch")


def _decimal(text, nonzero=False):
    return (isinstance(text, str) and 1 <= len(text) <= 20 and text.isascii() and text.isdecimal()
            and (text[0] != "0" or text == "0" and not nonzero) and int(text) < (1 << 64))


def _edge(assets, guid, node, field):
    """Count declarations before comparing values. A matching texture cannot break a tie."""
    item = assets.get(guid)
    if not item or item["type"] != "Prefab":
        raise _Issue("missing", "field_missing")
    refs = [r for r in item["references"] if r["nodeLocalId"] == node and
            r["typeGuid"] == _INTRINSIC and r["stableFieldId"] == field]
    if not refs:
        raise _Issue("missing", "field_missing")
    if len(refs) != 1:
        raise _Issue("ambiguous", "ambiguous_field")
    edge = refs[0]
    kind = "Texture" if field == "1" else "Prefab"
    if edge["source"] != guid or edge["expectedType"] != kind:
        raise _Issue("mismatch", "owner_mismatch")
    return {**edge, "original": dict(edge["original"]), "key": item.get("key"),
            "path": item["path"], "sha256": item["sha256"]}


def _reference_key(row):
    return {"guid": row["target"], "localId": row["localId"], "variant": 0}


def _project_edges(assets, nested):
    main = _edge(assets, _MAIN, "1", "1")
    preview = _edge(assets, _PREVIEW, "1", "1")
    if not nested:
        return main, preview, None, None
    sibling = _edge(assets, _LAYOUT, "10", "2")
    include = _edge(assets, _LAYOUT, "20", "2")
    placement = _edge(assets, _LAYOUT, "20", "1")
    for edge in (sibling, include):
        if edge["target"] != _PREVIEW or edge["localId"] is not None:
            raise _Issue("mismatch", "owner_mismatch")
    return main, preview, include, placement


def _version(version, catalog):
    if catalog is None:
        raise _Issue("missing", "map_missing")
    fields = ("buildId", "contentRevision", "delivery", "sourceMap")
    if (catalog.get("profile") != "development" or version.get("platform") != catalog["target"]
            or any(version.get(k) != catalog[k] for k in fields)):
        raise _Issue("mismatch", "map_mismatch")
    mapping = catalog.get("mapping")
    if not mapping:
        raise _Issue("missing", "map_missing")
    if any(mapping.get(k) != catalog[k] for k in ("buildId", "contentRevision")):
        raise _Issue("mismatch", "map_mismatch")
    return mapping["assets"]


def _number(project, name):
    if name not in project:
        raise _Issue("missing", "assignment_missing")
    text = project[name]
    _require(_decimal(text))
    return int(text)


def _prefixed(prefix, name):
    return prefix + name[0].upper() + name[1:] if prefix else name


def _check_handles(row):
    for name in _HANDLES:
        _require(row[name] < (1 << 32))
        if name.endswith("Gen"):
            _require(row[name] > 0)


def _proof(version, project, nested, historical):
    if not isinstance(project, dict):
        raise _Issue("missing", "assignment_missing")
    _require(_number(project, "nested") == int(nested))
    _require(_decimal(version.get("mount"), nonzero=True))
    if historical:
        for name, key in _TICKET.items():
            _require(_decimal(version.get(name), nonzero=True))
            _require(_number(project, key) == int(version[name]))
    # No mutable live field may fill a missing historical property.
    prefix = "h" if historical else ""
    row = {k: _number(project, _prefixed(prefix, k)) for k in _PREVIEW_FIELDS}
    _check_handles(row)
    _require(row["store"] and row["lease"] and row["revision"] and row["write"])
    _require(row["type"] == int(_SPRITE, 16) and row["localId"] == 11 and row["field"] == 1)
    _require(row["root"] == int(_LAYOUT if nested else _PREVIEW, 16) and row["asset"] == int(_PREVIEW, 16))
    _require(row["node"] == 1 and row["siteCount"] == int(nested) and row["site"] == (20 if nested else 0))
    _require(row["variant"] == 0 and row["layer"] in (2 if nested else 1, 3))
    _require(all(row[k] < (1 << 32) for k in ("mainState", "previewState", "siblingState")))
    _require(nested or row["siblingState"] == 0)
    return row


def _identity(project, row, nested, main):
    # The fixed main World must coexist with the selected live or frozen preview.
    # Two generations of the same World slot cannot coexist in this store.
    main_handles = {k: _number(project, _prefixed("main", k)) for k in _HANDLES}
    _check_handles(main_handles)
    _require(main_handles["world"] != row["world"])
    handles = main_handles if main else row
    component = dict(type=_SPRITE, store=str(row["store"]), world=handles["world"],
                     worldGeneration=handles["worldGen"], entity=handles["entity"],
                     entityGeneration=handles["entityGen"], slot=handles["component"],
                     generation=handles["componentGen"])
    collection = dict(slot=handles["collection"], generation=handles["collectionGen"])
    asset = _MAIN if main else _PREVIEW
    placed = nested and not main
    origin = dict(root=_LAYOUT if placed else asset, asset=asset, node="1", sites=["20"] if placed else [])
    key = dict(_BLADE_KEY) if main else dict(guid=f'{row["guid"]:016x}', localId=str(row["slice"]), variant=0)
    owner = dict(kind="scene", source="image", component=component, origin=origin,
                 localId="11", field="1", texture=key)
    return owner, collection


def _check_record(frame, record, expected, main):
    # V07 submits main first, then the visible preview. The sibling never draws.
    _require(isinstance(record, dict) and record.get("batch") is None)
    slot = 0 if main else 1
    _require(type(frame.get("records")) is int and slot < frame["records"] < (1 << 32))
    for name, value in (("index", slot), ("view", 0), ("span", slot), ("item", 0)):
        _require(type(record.get(name)) is int and record[name] == value)
    for name, value in expected.items():
        _require(record.get(name) == value)
        if isinstance(value, dict):
            # bools and floats can compare equal to integer handle fields in Python.
            _require(all(type(record[name][k]) is type(v) for k, v in value.items()))


def _texture(assets, key):
    source = assets.get(key["guid"])
    if not source or source["type"] != "Texture":
        raise _Issue("missing", "texture_missing")
    parts = [part for part in source["slices"] if part["localId"] == key["localId"]]
    if not parts:
        raise _Issue("missing", "slice_missing")
    if len(parts) != 1:
        raise _Issue("ambiguous", "ambiguous_field")
    return dict(guid=key["guid"], localId=key["localId"], key=source["key"], path=source["path"],
                declaredAt=source["declaredAt"], sha256=source["sha256"],
                declarationSha256=source["declarationSha256"], slice={**parts[0], "rect": list(parts[0]["rect"])})


def _check_mapping(catalog):
    # load() validates the development files. Also guard against an altered JSON copy.
    body = json.dumps(catalog["mapping"], sort_keys=True, ensure_ascii=False,
                      allow_nan=False, separators=(",", ":")).encode("utf-8")
    if sha256(body).hexdigest() != catalog["sourceMap"]:
        raise _Issue("mismatch", "map_mismatch")


def _resolve(version, record, project, catalog, historical):
    assets = _version(version, catalog)
    nested = _LAYOUT in assets
    row = _proof(version, project, nested, historical)
    main = historical and isinstance(record, dict) and record.get("span") == 0
    owner, collection = _identity(project, row, nested, main)
    if historical:
        _check_record(version, record, owner, main)
        owner = deepcopy(record)

    main_edge, preview, include, placement = _project_edges(assets, nested)
    _require(_reference_key(main_edge) == _reference_key(preview) == _BLADE_KEY)
    if placement:
        _require(_reference_key(placement) in (_BLADE_KEY, _GREEN_KEY))
    preview_key = dict(guid=f'{row["guid"]:016x}', localId=str(row["slice"]), variant=0)
    if row["layer"] == 3:
        # A runtime writer is recorded even when it wrote the previous value.
        _require(row["write"] > 1 and preview_key in (_BLADE_KEY, _GREEN_KEY))
    else:
        _require(preview_key == _reference_key(placement if nested else preview))
    texture = _texture(assets, preview_key)
    if not nested:
        # A/B changes only the image bytes. Preserve missing-asset diagnostics above.
        _require(row["layer"] == 1 and row["write"] == 1)
    if main:
        texture = _texture(assets, owner["texture"])
    _check_mapping(catalog)
    layer = "template" if main else {1: "template", 2: "placement", 3: "runtime"}[row["layer"]]
    template = main_edge if main else preview
    assignment = dict(layer=layer, write="1" if main else str(row["write"]), template=template,
                      include=None if main else include, collection=collection)
    winner = placement if layer == "placement" else template
    return dict(status="resolved", reason="ok", owner=owner, texture=texture, assignment=assignment,
                candidates=[] if layer == "runtime" else [deepcopy(winner)])


def _query(version, record, project, catalog, *, historical):
    try:
        return _resolve(version, record, project, catalog, historical)
    except _Issue as issue:
        status, reason = issue.status, issue.reason
    except (KeyError, TypeError, AttributeError, IndexError, ValueError):
        status, reason = "mismatch", "owner_mismatch"
    return dict(status=status, reason=reason, owner=deepcopy(record),
                texture=None, candidates=[], assignment=None)


def resolve(frame: dict, record: dict, project: dict, catalog: dict | None) -> dict:
    """Inspect one image sprite from a verified region reply and its own retained map.

    Pass frame, record and project from the same reply. Use the submission's
    catalog even when the current mount has changed. An unsubmitted sibling
    and a direct or UI draw cannot supply a scene assignment.
    """
    return _query(frame, record, project, catalog, historical=True)


def resolve_live(version: dict, project: dict, catalog: dict | None) -> dict:
    """Inspect the current preview assignment without claiming it was submitted.

    Use the current version and project properties from one live query.
    The result has no frame coordinates or original draw indices.
    """
    return _query(version, None, project, catalog, historical=False)
