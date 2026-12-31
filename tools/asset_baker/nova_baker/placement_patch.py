"""RFEDIT-02. Plan or verify one outer placement edit in an isolated snapshot.

The caller binds the address, expected value and requested bytes to the live
observation and authorization. Neither function reads or writes a working tree.
"""
from decimal import Decimal
import math

from .asset_identity import IdentityError
from .asset_impact import ImpactError, _inventory, _pointer, analyze_source
from .ref_delivery import PROJECT, _validate
from .source_json import SourceError


class PatchError(ValueError):
    def __init__(self, code, path=PROJECT):
        self.code, self.path = code, path
        super().__init__(f"{code} at {path}")


def _check_expected(facts, expected):
    if (type(expected) is not dict or expected.keys() != {"effective", "overrideExists"}
            or type(expected["overrideExists"]) is not bool):
        raise PatchError("invalid_expected", "expected")
    if expected["overrideExists"] != facts["override"]["supplied"]:
        raise PatchError("override_mismatch", "expected.overrideExists")
    value = expected["effective"]
    if facts["fieldType"] == "float32":
        # An authored 0.99999999999999999999 also projects to a runtime 1.
        if type(value) is float and math.isfinite(value):
            value = Decimal(str(value))
        valid = type(value) is int or (type(value) is Decimal and value.is_finite())
        same = valid and value == Decimal(facts["authoredText"])
    else:
        same = type(value) is type(facts["authored"]) and value == facts["authored"]
    if not same:
        raise PatchError("value_mismatch", "expected.effective")


def _span(asset, outer, supplied, current):
    """Original UTF-8 extent. Use token boundaries even if the bytes repeat."""
    if supplied:
        return current.location.span
    at = asset.entries[outer].path
    owner = asset.at(at)
    spans = asset.document.spans
    if "overrides" not in owner:
        pos = spans[at + (next(reversed(owner)),)][1]
    else:
        items = at + ("overrides",)
        size = len(owner["overrides"])
        pos = spans[items + (size - 1,)][1] if size else spans[items][0] + 1
    return pos, pos


def _semantic(hit, text, supplied):
    value = float(hit.value) if isinstance(hit.value, Decimal) else hit.value
    return dict(effective=value, overrideExists=supplied, authoredText=text, runtime=hit.runtime,
                layer=hit.layer, file=hit.location.file, path=_pointer(hit.location.path))


def plan_patch(files, address, *, expected, raw_value):
    """Return (complete candidate, JSON edit). A missing value never means removal."""
    keys = {"rootGuid", "placements", "node", "component", "typeGuid", "stableId", "field"}
    if type(address) is not dict or address.keys() != keys:
        raise PatchError("invalid_address", "address")
    if type(raw_value) is not bytes or not raw_value:
        raise PatchError("invalid_replacement", "raw_value")
    if type(files) is not dict:
        raise PatchError("invalid_snapshot")
    source = files.copy()
    address = address.copy()
    try:
        facts = analyze_source(source, address)
    except ImpactError as exc:
        raise PatchError(exc.code, exc.path) from exc
    site = facts["override"]
    if address["field"] != site["field"]:
        raise PatchError("field_identity_mismatch", "address.field")
    if not {"read", "update", "prefab"} <= set(facts["permissions"]):
        raise PatchError("read_only", "address.field")
    if facts["references"]["placement"] != 1:
        raise PatchError("shared_placement", "address.placements")
    _check_expected(facts, expected)

    path, root, ids = site["file"], site["rootGuid"], site["placements"]
    target = (root, ids, site["node"], site["component"], site["field"])
    project, selected = _inventory(source)
    graph, _ = _validate(project, selected, project["declarations"]["sha256"])
    before = graph.resolve(*target)
    start, end = _span(graph.assets[root], ids[0], site["supplied"], before)
    try:
        updated = graph.edit_override(*target, raw_value)
        after = updated.resolve(*target)
        raw = updated.assets[root].document.raw
        candidate = source | {path: raw}
        _inventory(candidate)  # Also count inputs outside the asset graph against the budget.
    except SourceError as exc:
        raise PatchError(exc.code, getattr(exc, "file", path) + _pointer(exc.path)) from exc
    except (IdentityError, ImpactError) as exc:
        raise PatchError(exc.code, exc.path or path) from exc

    original = source[path]
    stop = end + len(raw) - len(original)
    a, b = after.location.span
    if (after.layer != "placement" or after.location.guid != root
            or not start <= a < b <= stop or raw[a:b] != raw_value
            or raw[:start] != original[:start] or raw[stop:] != original[end:]):
        raise PatchError("unexpected_edit", path)
    if original == raw:
        raise PatchError("no_change", path)
    edit = dict(file=path, start=start, end=end, replacement=raw[start:stop].decode("utf-8"),
                address={**address, "placements": ids}, outer=ids[0], relativePlacements=ids[1:],
                before=_semantic(before, facts["authoredText"], site["supplied"]),
                after=_semantic(after, raw_value.decode("utf-8"), True))
    return candidate, edit


def verify_patch(files, candidate_files, address, *, expected, raw_value):
    """Recompute from independent inputs. Never trust a candidate's own diff."""
    allowed, edit = plan_patch(files, address, expected=expected, raw_value=raw_value)
    if (type(candidate_files) is not dict or any(type(k) is not str for k in candidate_files)
            or candidate_files.keys() != allowed.keys()):
        raise PatchError("unexpected_files")
    for name, data in allowed.items():
        if type(candidate_files[name]) is not bytes or candidate_files[name] != data:
            raise PatchError("unexpected_edit", name)
    return edit
