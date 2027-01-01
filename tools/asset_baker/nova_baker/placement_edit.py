"""Bind one placement edit to a project snapshot and an optional live scope.

Offline edits require source authorization. For live edits the caller enumerates
all matching instances and supplies fresh observations to the transaction's
recheck callback. Planning, committing and authorizing undo are separate steps.
"""
from copy import deepcopy
from dataclasses import asdict, dataclass
from hashlib import sha256
import json

from . import edit_transaction, placement_patch
from .asset_identity import IdentityError
from .asset_impact import ImpactError, _inventory, _pointer, analyze_source
from .placement_patch import PatchError
from .ref_delivery import _validate
from .source_json import SourceError


@dataclass(frozen=True)
class LiveSelection:
    """Opaque instance keys must include the session, world, load and generation."""
    selected: str
    instances: tuple[str, ...]
    scope: str
    masked: bool = False
    complete: bool = True


_NOT_OBSERVED = object()


def validate_live(live, observed=_NOT_OBSERVED):
    """Reject ambiguous, disappearing or masked instances even for source edits."""
    if type(live) is not LiveSelection or live.complete is not True:
        raise PatchError("incomplete_instances", "live.instances")
    if type(live.scope) is not str or live.scope not in ("instance", "source"):
        raise PatchError("invalid_scope", "live.scope")
    if live.masked is not False:
        raise PatchError("masked", "live.masked")
    keys = live.instances
    if (type(keys) is not tuple or not keys
            or any(type(key) is not str or not key.strip() for key in keys)
            or len(set(keys)) != len(keys)):
        raise PatchError("ambiguous_instance", "live.instances")
    if type(live.selected) is not str or live.selected not in keys:
        raise PatchError("stale_instance", "live.selected")
    if live.scope == "instance" and len(keys) != 1:
        raise PatchError("shared_instance", "live.instances")
    if observed is not _NOT_OBSERVED:
        validate_live(observed)
        if (live.scope != observed.scope or live.selected != observed.selected
                or set(keys) != set(observed.instances)):
            raise PatchError("stale_instance", "live")


def _removal_span(asset, current):
    """The row and its separator, or the whole member when the row was last."""
    path = current.location.path
    rows, index = path[:-2], path[-2]
    doc = asset.document
    if len(asset.at(rows)) == 1:
        owner = rows[:-1]
        keys = list(asset.at(owner))
        index = keys.index("overrides")
        starts = doc.key_spans
    else:
        owner = rows
        keys = range(len(asset.at(rows)))
        starts = doc.spans
    # Both a placement and a multi-row collection have a neighbouring token.
    if index:
        return doc.spans[owner + (keys[index - 1],)][1], doc.spans[owner + (keys[index],)][1]
    return starts[owner + (keys[0],)][0], starts[owner + (keys[1],)][0]


def restore_candidate(files, address, *, expected):
    """Remove one outer override, preserving nested layers and unrelated bytes."""
    keys = {"rootGuid", "placements", "node", "component", "typeGuid", "stableId", "field"}
    if type(address) is not dict or address.keys() != keys:
        raise PatchError("invalid_address", "address")
    if type(files) is not dict:
        raise PatchError("invalid_snapshot")
    source, address = files.copy(), deepcopy(address)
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
    placement_patch._check_expected(facts, expected)
    if not site["supplied"]:
        raise PatchError("missing_override", site["file"] + site["path"])

    path, root, ids = site["file"], site["rootGuid"], site["placements"]
    target = (root, ids, site["node"], site["component"], site["field"])
    project, selected = _inventory(source)
    graph, _ = _validate(project, selected, project["declarations"]["sha256"])
    before = graph.resolve(*target)
    start, end = _removal_span(graph.assets[root], before)
    try:
        updated = graph.edit_override(*target, None)
        after = updated.resolve(*target)
        raw = updated.assets[root].document.raw
        candidate = source | {path: raw}
        text = analyze_source(candidate, address)["authoredText"]
    except SourceError as exc:
        raise PatchError(exc.code, getattr(exc, "file", path) + _pointer(exc.path)) from exc
    except (IdentityError, ImpactError) as exc:
        raise PatchError(exc.code, exc.path or path) from exc
    if raw != source[path][:start] + source[path][end:] or after.layers != before.layers[:-1]:
        raise PatchError("unexpected_edit", path)
    edit = dict(file=path, start=start, end=end, replacement="", address=address,
                outer=ids[0], relativePlacements=ids[1:],
                before=placement_patch._semantic(before, facts["authoredText"], True),
                after=placement_patch._semantic(after, text, False))
    return candidate, edit


def verify_restore(files, candidate_files, address, *, expected):
    """Recompute the deletion from authorized input and compare the complete read set."""
    allowed, edit = restore_candidate(files, address, expected=expected)
    if (type(candidate_files) is not dict or any(type(k) is not str for k in candidate_files)
            or candidate_files.keys() != allowed.keys()):
        raise PatchError("unexpected_files")
    for name, data in allowed.items():
        if type(candidate_files[name]) is not bytes or candidate_files[name] != data:
            raise PatchError("unexpected_edit", name)
    return edit


def plan_value(snapshot, address, *, expected, raw_value, live=None):
    """Preview a single add or change. Missing or null bytes never delete a row."""
    return _plan(snapshot, address, expected, live, restore=False, raw_value=raw_value)


def plan_restore(snapshot, address, *, expected, live=None):
    """Preview removing just this placement's outer override."""
    return _plan(snapshot, address, expected, live, restore=True)


def _plan(snapshot, address, expected, live, *, restore, raw_value=None):
    if live is not None:
        validate_live(live)
    if not isinstance(snapshot, edit_transaction.Snapshot):
        raise PatchError("invalid_snapshot")
    files = snapshot.files
    address, expected = deepcopy(address), deepcopy(expected)
    if restore:
        operation = "placement.restore"
        planner, verifier = restore_candidate, verify_restore
        request = dict(expected=expected)
    else:
        operation = "placement.update"
        planner, verifier = placement_patch.plan_patch, placement_patch.verify_patch
        request = dict(expected=expected, raw_value=raw_value)
    candidate, edit = planner(files, address, **request)
    path = edit["file"]
    # The transaction covers the full versioned read set and proposed bytes.
    # Bind the same byte change separately for source and single-instance consent.
    scope = asdict(live) if live is not None else None
    if scope is not None:
        scope["instances"] = sorted(live.instances)
    intent = json.dumps([edit["address"], scope], sort_keys=True, separators=(",", ":"))
    action = operation + ":" + sha256(intent.encode()).hexdigest()

    def validate(proposed):
        verifier(files, proposed, address, **request)

    return edit_transaction.plan(snapshot, {path: candidate[path]}, action=action, validate=validate,
                                 require_recheck=live is not None)
