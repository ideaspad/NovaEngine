"""Plan edits for a field selected by an integer state on a scene placement.

The game supplies the meaning of each state and its fallback. This tool only
resolves static sources. The caller verifies the active runtime binding and
approves each plan separately through edit_transaction.
"""
from dataclasses import asdict, dataclass
from hashlib import sha256
import json

from . import edit_transaction, placement_edit, scene_edits
from .asset_impact import _inventory, analyze_source
from .placement_patch import PatchError, _check_expected, plan_patch, verify_patch
from .ref_delivery import _validate


@dataclass(frozen=True)
class StateBinding:
    scene: str
    prefab: str
    prefab_guid: str
    node: str
    component: str
    type_guid: str
    selector: str
    selector_id: str
    field: str
    field_id: str
    fallback: int = 0

    def __post_init__(self):
        for name, value in vars(self).items():
            if name == "fallback":
                if type(value) is not int:
                    raise PatchError("invalid_state", "binding.fallback")
            elif type(value) is not str or not value:
                raise PatchError("invalid_binding", "binding." + name)

    def address(self, local_id, *, selector=False):
        return dict(rootGuid=self.scene, placements=[local_id], node=self.node, component=self.component,
                    typeGuid=self.type_guid, stableId=self.selector_id if selector else self.field_id,
                    field=self.selector if selector else self.field)


def _placements(files, binding):
    project, selected = _inventory(files)
    graph, _ = _validate(project, selected, project["declarations"]["sha256"])
    scene = graph.assets.get(binding.scene)
    if scene is None or scene.at(("type",)) != "Scene":
        raise PatchError("missing_scene", "binding.scene")
    guid = graph.identities.resolve({"key": binding.prefab}, "Prefab", owner=binding.scene)
    if guid != binding.prefab_guid:
        raise PatchError("prefab_identity_mismatch", "binding.prefab")
    # Selection is scoped to direct placements in this scene, independent of
    # their display names and array positions.
    rows = {row["localId"]: row for index, row in enumerate(scene.document.value.get("children", []))
            if graph.targets.get((binding.scene, ("children", index, "prefab"))) == guid}
    return graph, rows


def _inspect(files, binding, state):
    if type(state) is not int:
        raise PatchError("invalid_state", "state")
    if binding.selector_id == binding.field_id or binding.selector == binding.field:
        raise PatchError("selector_is_target", "binding.field")
    graph, rows = _placements(files, binding)
    routes = {}
    for local_id in rows:
        hit = graph.resolve(binding.scene, [local_id], binding.node, binding.component, binding.selector)
        if (hit.type_guid, hit.stable_id, hit.name) != (binding.type_guid, binding.selector_id, binding.selector):
            raise PatchError("field_identity_mismatch", "binding.selector")
        if type(hit.value) is not int:
            raise PatchError("invalid_state", "binding.selector")
        if hit.value in routes:
            raise PatchError("ambiguous_state", f"state.{hit.value}")
        routes[hit.value] = local_id
    if binding.fallback not in routes:
        raise PatchError("missing_fallback", "binding.fallback")

    resolved = state if state in routes else binding.fallback
    local_id = routes[resolved]
    address = binding.address(local_id)
    selector = analyze_source(files, binding.address(local_id, selector=True))
    if selector["fieldType"] not in ("int32", "uint32"):
        raise PatchError("invalid_state", "binding.selector")
    source = analyze_source(files, address)
    if source["override"]["field"] != binding.field:
        raise PatchError("field_identity_mismatch", "binding.field")
    if source["references"]["inRoot"] != len(rows):
        # A nested use of the same prefab may supply another matching
        # selector. A root-only edit cannot establish unique ownership.
        raise PatchError("nested_state", "binding.prefab")
    return dict(state=state, resolvedState=resolved, shared=resolved == binding.fallback,
                placement=local_id, routes=routes, address=address, selector=selector, source=source), rows


def inspect_state(snapshot, binding, state):
    """Return the source address, static references, layers and read set."""
    return _inspect(snapshot.files, binding, state)[0]


def plan_split(snapshot, binding, state, *, expected, live=None):
    """Allocate a dedicated source while preserving the inherited value."""
    if live is not None:
        placement_edit.validate_live(live)
    before, rows = _inspect(snapshot.files, binding, state)
    if state == binding.fallback or not before["shared"]:
        raise PatchError("cannot_split_state", "state")
    _check_expected(before["source"], expected)
    # Adding a fresh prefab must not silently discard any shared overrides.
    if rows[before["placement"]].get("overrides"):
        raise PatchError("shared_overrides", "state")
    addition = scene_edits.plan_add(snapshot, binding.scene, binding.prefab)
    staged = snapshot.files | addition.updates
    _, expanded = _placements(staged, binding)
    added = expanded.keys() - rows.keys()
    if len(added) != 1 or not rows.keys() <= expanded.keys():
        raise PatchError("unexpected_edit", "state")
    local_id = added.pop()
    # The temporary duplicate fallback never reaches disk. Only the final
    # placement with its selector and the matching addLocal are committed.
    address = binding.address(local_id, selector=True)
    request = dict(expected=dict(effective=binding.fallback, overrideExists=False),
                   raw_value=str(state).encode("ascii"))
    candidate, edit = plan_patch(staged, address, **request)
    after, _ = _inspect(candidate, binding, state)
    if after["routes"] != before["routes"] | {state: local_id}:
        raise PatchError("unexpected_edit", "state")
    _check_expected(after["source"], expected)
    updates = addition.updates | {edit["file"]: candidate[edit["file"]]}
    scope = asdict(live) if live is not None else None
    intent = json.dumps([asdict(binding), state, scope], sort_keys=True, separators=(",", ":"))
    action = "split_state:" + sha256(intent.encode()).hexdigest()

    def validate(proposed):
        verify_patch(staged, proposed, address, **request)

    return edit_transaction.plan(snapshot, updates, action=action, validate=validate,
                                 require_recheck=live is not None)


def _exclusive(snapshot, binding, state):
    current = inspect_state(snapshot, binding, state)
    if current["shared"]:
        raise PatchError("shared_state", "state")
    return current["address"]


def plan_value(snapshot, binding, state, *, expected, raw_value, live=None):
    """Change a field only if the state already owns an independent source."""
    return placement_edit.plan_value(snapshot, _exclusive(snapshot, binding, state),
                                     expected=expected, raw_value=raw_value, live=live)


def plan_restore(snapshot, binding, state, *, expected, live=None):
    """Remove just the field override. Keep the state selector and identity."""
    return placement_edit.plan_restore(snapshot, _exclusive(snapshot, binding, state), expected=expected, live=live)
