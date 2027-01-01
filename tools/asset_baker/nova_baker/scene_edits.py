"""PLEDIT-01. Plan edits to ordered children by stable local identity.

Only the changed ranges and append-only identity events enter a transaction.
The transaction checks the whole candidate graph (including incoming overrides)
before approval and binds commit and undo to their respective read sets.
"""
from dataclasses import dataclass
import json

from . import edit_transaction as tx
from .asset_identity import _history, _local
from .ref_delivery import HISTORY
from .source_json import Document, Path
from .structured_graph import _without_item


class StructureError(ValueError):
    def __init__(self, code, path):
        self.code, self.path = code, path
        super().__init__(f"{code} at {path}")


def _owner(snapshot, scene):
    graph = tx.graph(snapshot)
    asset = graph.assets.get(scene) if isinstance(scene, str) else None
    if not asset or asset.document.value["type"] not in ("Scene", "Prefab", "UI"):
        raise StructureError("invalid_owner", "scene")
    return graph, asset, graph.identities.paths[scene]


def _node(asset, local_id):
    entry = asset.entries.get(local_id) if _local(local_id) else None
    if not entry or entry.kind != "node":
        raise StructureError("missing_node", "local_id")
    return entry.path


def _placement(asset, local_id):
    path = _node(asset, local_id)
    node = asset.at(path)
    if "prefab" not in node:
        raise StructureError("missing_placement", "local_id")
    # This operation retires exactly one identity. Never discard a subtree
    # or locally authored components on the strength of a single placement ID.
    if node.get("children") or node.get("components"):
        raise StructureError("non_leaf_placement", "local_id")
    return path


def _fresh(used, requested):
    if requested is None:
        number = max(map(int, used), default=0) + 1
        if number >= 2**64:
            number = next(i for i in range(1, len(used) + 2) if str(i) not in used)
        return str(number)
    if not _local(requested):
        raise StructureError("invalid_local_id", "local_id")
    if requested in used:
        raise StructureError("reused_local", "local_id")
    return requested


def _encode(value):
    return json.dumps(value, ensure_ascii=False).encode("utf-8")


def _append(doc, path, item):
    """Reuse the last separator without serializing any existing value."""
    raw, spans = doc.raw, doc.spans
    parent = doc.value
    for token in path[:-1]:
        parent = parent[token]
    items = parent.get(path[-1])
    if items is None:  # First child of a node without a children member.
        end = spans[path[:-1] + (next(reversed(parent)),)][1]
        return raw[:end] + b', "children": [' + _encode(item) + b"]" + raw[end:]
    start = spans[path][0] + 1
    end, sep = start, b""
    if items:
        last, end = spans[path + (len(items) - 1,)]
        if len(items) == 1:
            sep = b"," + raw[start:last]
        else:
            sep = raw[spans[path + (len(items) - 2,)][1]:last]
    return raw[:end] + sep + _encode(item) + raw[end:]


def _event(ledger, operation, scene, local_id):
    return _append(ledger, ("events",), {operation: scene, "localId": local_id})


def plan_add(snapshot, scene, prefab, *, local_id=None, parent_id=None):
    """Append a placement by Prefab key or explicit key/GUID reference."""
    graph, asset, name = _owner(snapshot, scene)
    ref = {"key": prefab} if isinstance(prefab, str) else prefab
    graph.identities.resolve(ref, "Prefab", owner=scene)
    parent = () if parent_id is None else _node(asset, parent_id)
    history, ledger, _ = _history(snapshot.files[HISTORY])
    local = _fresh(history.used[scene], local_id)
    raw = _append(asset.document, parent + ("children",), {"localId": local, "prefab": ref})
    updates = {name: raw, HISTORY: _event(ledger, "addLocal", scene, local)}
    return tx.plan(snapshot, updates, action=f"add placement {scene}/{local}")


def plan_remove(snapshot, scene, local_id):
    """Remove a leaf placement. A surviving reference rejects the candidate."""
    _, asset, name = _owner(snapshot, scene)
    path = _placement(asset, local_id)
    _, ledger, _ = _history(snapshot.files[HISTORY])
    updates = {name: _without_item(asset.document, path[:-1], path[-1]),
               HISTORY: _event(ledger, "retireLocal", scene, local_id)}
    return tx.plan(snapshot, updates, action=f"remove placement {scene}/{local_id}")


def plan_reorder(snapshot, scene, order, *, parent_id=None):
    """Permute whole sibling tokens, keeping separators and the ledger intact."""
    _, asset, name = _owner(snapshot, scene)
    parent = () if parent_id is None else _node(asset, parent_id)
    previous = [node["localId"] for node in asset.at(parent).get("children", [])]
    if (not isinstance(order, (list, tuple)) or len(order) != len(previous)
            or not all(_local(local) for local in order) or set(order) != set(previous)):
        raise StructureError("invalid_sibling_order", "order")
    if list(order) == previous:
        raise StructureError("no_change", "order")
    doc = asset.document
    spans = {local: doc.spans[asset.entries[local].path] for local in previous}
    chunks, cursor = [], 0
    for old, new in zip(previous, order):
        start, end = spans[old]
        left, right = spans[new]
        chunks.extend((doc.raw[cursor:start], doc.raw[left:right]))
        cursor = end
    chunks.append(doc.raw[cursor:])
    return tx.plan(snapshot, {name: b"".join(chunks)}, action=f"reorder children {scene}/{parent_id or 'root'}")


@dataclass(frozen=True)
class _Delta:
    scene: str
    local: str
    file: str
    source: Document
    path: Path
    used: set[str]
    ledger: Document


def _delta(change, after, operation):
    """Require exactly one placement delta, even for a compound add with overrides."""
    if HISTORY not in change.updates:
        raise StructureError("wrong_operation", HISTORY)
    _, before, _ = _history(change.before.files[HISTORY])
    history, ledger, _ = _history(change.updates[HISTORY])
    events = ledger.value["events"]
    if not events or operation not in events[-1] or events[:-1] != before.value["events"]:
        raise StructureError("wrong_operation", HISTORY)
    tx.verify_after(change, after)
    scene, local = events[-1][operation], events[-1]["localId"]
    added = operation == "addLocal"
    _, asset, name = _owner(after if added else change.before, scene)
    if set(change.updates) != {name, HISTORY}:
        raise StructureError("wrong_operation", "updates")
    path = _placement(asset, local)
    other = change.before.files[name] if added else change.updates[name]
    if _without_item(asset.document, path[:-1], path[-1]) != other:
        # Undoing a first child can also remove a newly introduced array.
        if len(asset.at(path[:-1])) != 1 or _without_item(asset.document, path[:-2], "children") != other:
            raise StructureError("wrong_operation", name)
    return _Delta(scene, local, name, asset.document, path, history.used[scene], ledger)


def plan_undo_add(add_plan, after):
    """Restore the exact original source and retire the allocated ID forever."""
    delta = _delta(add_plan, after, "addLocal")
    updates = {delta.file: add_plan.before.files[delta.file],
               HISTORY: _event(delta.ledger, "retireLocal", delta.scene, delta.local)}
    return tx.undo_plan(add_plan, after, updates=updates)


def plan_reinsert(removal_plan, after, *, local_id=None):
    """Return (plan, old-to-new mapping), retaining the prior position and overrides."""
    delta = _delta(removal_plan, after, "retireLocal")
    local = _fresh(delta.used, local_id)
    raw = delta.source.replace(delta.path + ("localId",), _encode(local)).raw
    updates = {delta.file: raw, HISTORY: _event(delta.ledger, "addLocal", delta.scene, local)}
    return tx.undo_plan(removal_plan, after, updates=updates), {delta.local: local}
