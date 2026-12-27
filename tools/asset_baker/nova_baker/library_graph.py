"""Build a typed, dependency-first import plan from one frozen source index."""
from copy import deepcopy

from .registry import CookError
from .source_index import SourceIndex


def _reject(code, stack, location, **details):
    chain = [frame[1] for frame in stack] + [location]
    guids = [step["target"] for step in chain]
    if code == "dependency_cycle":
        details["cycle"] = guids[guids.index(guids[-1]):]
    raise CookError(code, **location, guids=guids, chain=chain, **details)


def _walk(index, outgoing, discrepancies, root, levels):
    """Iterative postorder. Keep the incoming field on each open frame."""
    start = root["guid"]
    if start in levels:
        return
    origin = {"path": root["source"], "field": root["field"], "target": start}
    if start not in index.assets:
        _reject("missing_dependency", [], origin)

    stack = [(start, origin, iter(outgoing.get(start, ())))]
    active = {start}
    while stack:
        source, _, pending = stack[-1]
        edge = next(pending, None)
        if edge is None:
            # Prefer the actual bad target/type/slice above a snapshot mismatch.
            if source in discrepancies:
                ref, supplied = discrepancies[source]
                location = {"path": index.assets[source].path, "field": ref.field, "target": ref.target}
                if supplied is None:
                    _reject("missing_reference", stack, location, expectedLocalId=ref.local_id)
                _reject("reference_mismatch", stack, location, expectedLocalId=ref.local_id,
                        actualTarget=supplied["target"], localId=supplied["localId"])
            # A leaf is level zero. All direct dependencies now have levels.
            levels[source] = 1 + max((levels[e["target"]] for e in outgoing.get(source, ())), default=-1)
            active.remove(source)
            stack.pop()
            continue

        target = edge["target"]
        location = {"path": index.assets[source].path, "field": edge["field"], "target": target}
        asset = index.assets.get(target)
        local = edge["localId"]
        if asset is None:
            problem = "missing_dependency"
        elif asset.kind != edge["expectedType"]:
            problem = "wrong_type"
        elif local is not None and local not in asset.local_ids:
            problem = "missing_slice"
        elif target in active:
            problem = "dependency_cycle"
        else:
            # Even edges into a completed asset need their own type and slice checks.
            if target not in levels:
                active.add(target)
                stack.append((target, location, iter(outgoing.get(target, ()))))
            continue

        details = dict(localId=local, expectedType=edge["expectedType"])
        if problem == "wrong_type":
            details["actualType"] = asset.kind
        _reject(problem, stack, location, **details)


def build_import_graph(index: SourceIndex, roots: dict, edges: list[dict]) -> dict:
    """Validate every strong edge. Publish only assets reachable from declared roots.

    Multiple fields may name one dependency or different slices of that dependency.
    Keep the complete field records separate from the unique asset dependencies.
    The first package owns every asset shared with an on-demand closure.
    """
    outgoing = {}
    fields = {}
    for edge in edges:
        source, field = edge["source"], edge["field"]
        if source not in index.assets:
            raise CookError("missing_source", path="nova.project.json", field=field, source=source)
        if (source, field) in fields:
            raise CookError("duplicate_reference", path=index.assets[source].path, field=field)
        fields[source, field] = edge
        outgoing.setdefault(source, []).append(edge)
    for records in outgoing.values():
        records.sort(key=lambda edge: edge["field"])

    # The typed importer may add extension references. It must never drop or
    # silently retarget an existing field, even to another valid slice.
    discrepancies = {}
    for ref in index.references:
        supplied = fields.get((ref.source, ref.field))
        if supplied is None or (supplied["target"], supplied["localId"]) != (ref.target, ref.local_id):
            discrepancies.setdefault(ref.source, (ref, supplied))

    levels = {}
    for root in roots["startup"]:
        _walk(index, outgoing, discrepancies, root, levels)
    startup = set(levels)
    for root in roots["onDemand"]:
        _walk(index, outgoing, discrepancies, root, levels)
    order = sorted(levels, key=lambda guid: (levels[guid], guid))

    # A disconnected invalid component must not silently pass a project check.
    for guid in sorted((outgoing.keys() | discrepancies.keys()) - levels.keys()):
        root = {"guid": guid, "source": index.assets[guid].path, "field": "guid"}
        _walk(index, outgoing, discrepancies, root, levels)

    return {
        "order": order,
        "dependencies": {guid: sorted({edge["target"] for edge in outgoing.get(guid, ())}) for guid in order},
        "edges": [deepcopy(edge) for guid in order for edge in outgoing.get(guid, ())],
        "groups": deepcopy(roots),
        "startup": [guid for guid in order if guid in startup],
        "onDemand": [guid for guid in order if guid not in startup],
    }
