"""Resolve declared project roots against the same snapshot the importer uses."""
from .registry import CookError, MAX_ASSETS
from .source_index import SourceIndex, _key


_PROJECT = "nova.project.json"


def _error(code, field, *parents, **context):
    chain = [{"path": _PROJECT, "field": position} for position in (*parents, field)]
    chain[-1].update(context)
    return CookError(code, path=_PROJECT, field=field, chain=chain, **context)


def _member(index, namespace, key, field, *parents):
    try:
        qualified = _key(key, namespace, field)
    except CookError as error:
        raise _error("invalid_key", field, *parents, key=key) from error
    guid = index.keys.get(qualified)
    if guid not in index.assets:
        raise _error("missing_target", field, *parents, key=qualified)
    return {"guid": guid, "source": _PROJECT, "field": field}


def resolve_groups(index: SourceIndex) -> dict[str, list[dict]]:
    """Expand explicit Key lists in declaration order, preserving every use.

    Collections are named lists of Keys, not patterns or nested groups. Check
    unused declarations too, but do not add them to the reachable asset set.
    Imports and cross-group promotion are handled by the dependency graph.
    """
    project = index.project
    namespace = project.get("namespace")
    groups = project.get("groups", {})
    declarations = project.get("collections", {})
    roots = {"startup": [], "onDemand": []}
    if not isinstance(groups, dict):
        raise _error("invalid_groups", "groups")
    if not isinstance(declarations, dict):
        raise _error("invalid_collections", "collections")
    for name, entries in groups.items():
        if name not in roots or not isinstance(entries, list):
            raise _error("invalid_group", f"groups.{name}")

    resolved = {}

    def collection(name, *parents):
        field = f"collections.{name}"
        if name not in resolved:
            members = declarations[name]
            if not name.strip() or not isinstance(members, list):
                raise _error("invalid_collection", field, *parents)
            if len(members) > MAX_ASSETS:
                raise _error("group_limit", field, *parents, limit=MAX_ASSETS)
            resolved[name] = [
                dict(_member(index, namespace, key, f"{field}[{i}]", *parents), collection=name)
                for i, key in enumerate(members)
            ]
        return resolved[name]

    for name, result in roots.items():
        for i, entry in enumerate(groups.get(name, [])):
            field = f"groups.{name}[{i}]"
            if isinstance(entry, str):
                members = [_member(index, namespace, entry, field)]
            elif (isinstance(entry, dict) and set(entry) == {"collection"}
                  and isinstance(entry["collection"], str) and entry["collection"]):
                selected = entry["collection"]
                if selected not in declarations:
                    raise _error("undeclared_collection", field, collection=selected)
                members = collection(selected, field)
            else:
                raise _error("invalid_group_member", field)
            # A repeated collection must not turn a small source document
            # into an unbounded number of graph roots.
            if len(members) > MAX_ASSETS - len(result):
                raise _error("group_limit", field, limit=MAX_ASSETS)
            result.extend(member.copy() for member in members)
    for name in declarations:
        collection(name)
    return roots
