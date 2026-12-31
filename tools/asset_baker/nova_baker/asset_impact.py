"""RFEDIT-01. Locate one outer placement in a complete, read-only REF snapshot.

The CLI checks the snapshot against the observation, including the active
instances. Static occurrences in a project are independent of live counts.
"""
from type_catalog import CatalogError

from .asset_identity import IdentityError
from .ref_delivery import HISTORY, PROJECT, _groups, _validate
from .registry import (CookError, MAX_ASSETS, MAX_FILE_BYTES, MAX_METADATA_BYTES,
                       MAX_SOURCE_BYTES, _validate_rel_path, digest)
from .source_index import _DEVICE_STEM
from .source_json import SourceError, parse
from .structured_graph import GraphError


class ImpactError(ValueError):
    def __init__(self, code, path=PROJECT):
        self.code, self.path = code, path
        super().__init__(f"{code} at {path}")


def _pointer(parts):
    return "".join("/" + str(key).replace("~", "~0").replace("/", "~1") for key in parts)


def _path(name):
    _validate_rel_path(name.removesuffix(".meta"))
    for part in name.split("/"):
        stem = part.partition(".")[0].rstrip(" ").upper()
        if part.endswith((" ", ".")) or any(c in part for c in '<>?"*|') or _DEVICE_STEM.fullmatch(stem):
            raise ImpactError("invalid_path", name)


def _under_root(name, roots):
    # Match complete directories. A second spelling of a root cannot be
    # silently ignored on one platform and included on another.
    parent = name
    while "/" in parent:
        parent = parent.rsplit("/", 1)[0]
        root = roots.get(parent.casefold())
        if root is not None:
            if parent != root:
                raise ImpactError("invalid_path", name)
            return True
    return False


def _inventory(files):
    """Select inputs by declared roots, without enumerating the working tree."""
    if (not isinstance(files, dict) or PROJECT not in files
            or any(type(k) is not str or type(v) is not bytes for k, v in files.items())):
        raise ImpactError("invalid_snapshot")
    if len(files[PROJECT]) > MAX_METADATA_BYTES:
        raise ImpactError("metadata_budget")
    project = parse(files[PROJECT]).value
    required = {"namespace", "assetRoots", "identityFiles", "declarations", "groups"}
    roots, decl = project.get("assetRoots"), project.get("declarations")
    if (not required <= project.keys() <= required | {"application", "host", "metadata", "modules"}
            or project["identityFiles"] != [HISTORY]
            or not isinstance(roots, list) or not roots or not all(isinstance(r, str) for r in roots)
            or not isinstance(decl, dict) or decl.keys() != {"path", "version", "sha256"}
            or not isinstance(decl["path"], str) or not decl["path"].endswith(".json")):
        raise ImpactError("invalid_project")

    pins = (PROJECT, HISTORY, decl["path"])
    selected = {}
    names = set()
    for name in (*roots, *files):
        _path(name)
        folded = name.casefold()
        if folded in names:
            raise ImpactError("duplicate_path", name)
        names.add(folded)
    if len(set(pins)) != len(pins):
        raise ImpactError("duplicate_path", decl["path"])
    directories = {name.casefold(): name for name in roots}
    if any(_under_root(name, directories) for name in roots):
        raise ImpactError("duplicate_path", "assetRoots")
    for name in pins:
        if name not in files:
            raise ImpactError("missing_input", name)
    groups = project["groups"]
    if (not isinstance(groups, dict) or any(not isinstance(items, list) or
            not all(isinstance(k, str) for k in items) for items in groups.values())):
        raise ImpactError("invalid_project", "groups")

    # The source graph cannot establish that an orphaned sidecar represents
    # a live texture. Require the PNG and the metadata in this same revision.
    budget = {True: MAX_METADATA_BYTES, False: MAX_SOURCE_BYTES}
    for name, data in files.items():
        if len(data) > MAX_FILE_BYTES:
            raise ImpactError("source_too_large", name)
        meta = name in pins or name.endswith(".meta")
        budget[meta] -= len(data)
        if budget[meta] < 0:
            raise ImpactError("metadata_budget" if meta else "source_budget", name)
        member = _under_root(name, directories)
        if member and name in pins:
            raise ImpactError("duplicate_path", name)
        if member:
            if not name.endswith((".json", ".png", ".png.meta")):
                raise ImpactError("unsupported_source", name)
            if ((name.endswith(".png") and name + ".meta" not in files)
                    or (name.endswith(".meta") and name[:-5] not in files)):
                raise ImpactError("unpaired_source", name)
        if member or name in pins:
            selected[name] = data
    if sum(not name.endswith(".meta") for name in selected) - len(pins) > MAX_ASSETS:
        raise ImpactError("asset_limit")
    return project, selected


def _references(graph, roots, root, leaf):
    # Unlike the deduplicated dependency list, references retain every
    # placement. Count bottom-up without materializing an instance tree.
    counts = {}
    direct = 0
    for guid in graph.order:
        if guid not in graph.assets:
            continue
        count = int(guid == leaf)
        for ref in graph.assets[guid].references:
            if ref.kind == "Prefab":
                target = graph.targets[guid, ref.path]
                direct += target == leaf
                count += counts[target]
        counts[guid] = count
    total = sum(counts.get(g, 0) for g in roots)
    try:
        str(total)  # A shared DAG can exceed Python's JSON integer digit limit.
    except ValueError as exc:
        raise ImpactError("reference_count_overflow") from exc
    return dict(direct=direct, inRoot=counts[root], project=total, placement=roots.count(root))


def _analyze(files, address):
    required = ("rootGuid", "node", "component", "typeGuid", "stableId", "field")
    if (not isinstance(address, dict) or any(type(address.get(k)) is not str for k in required)
            or type(address.get("placements")) is not list
            or any(type(k) is not str for k in address["placements"])):
        raise ImpactError("invalid_address", "address")
    root, node, component = address["rootGuid"], address["node"], address["component"]
    ids = address["placements"].copy()
    if not ids:
        raise ImpactError("missing_placement", "address.placements")
    if address.get("dynamic", False) is not False or address.get("runtimeOverride", False) is not False:
        raise ImpactError("masked", "address")

    project, selected = _inventory(files)
    # Use the same pure snapshot checks as the REF delivery tool, including
    # declaration pins, image dimensions, ledger, graph and declared groups.
    graph, _ = _validate(project, selected, project["declarations"]["sha256"])
    groups, _ = _groups(project, graph)
    # A redirected key can put the same root in startup and onDemand.
    # Export groups are not instance boundaries. Count each root GUID once.
    roots = tuple(dict.fromkeys(guid for group in groups.values() for guid in group))
    if root not in graph.assets:
        raise ImpactError("missing_root", "address.rootGuid")
    owner = graph.assets[root]
    root_type = owner.at(("type",))
    if root_type not in ("Scene", "UI"):
        raise ImpactError("shared_template", "address.rootGuid")
    if address.get("view", root_type) != root_type:
        raise ImpactError("root_type_mismatch", "address.rootGuid")
    if root not in roots:
        raise ImpactError("undeclared_root", "address.rootGuid")
    hit = graph.resolve(root, ids, node, component, address["field"])
    if (hit.type_guid, hit.stable_id) != (address["typeGuid"], address["stableId"]):
        raise ImpactError("field_identity_mismatch", "address")
    leaf = graph.assets[hit.chain[-1]]
    kind = leaf.at(leaf.entries[component].path + ("type",))
    spec = graph._catalog.field(kind, hit.name, permission="read")
    source_text = spec["defaultText"] if hit.layer == "default" else (
        files[hit.location.file][slice(*hit.location.span)].decode("utf-8"))

    def authored(value):
        return float(value) if spec["type"] == "float32" else value

    layers = [dict(layer=v.layer, guid=v.location.guid, file=v.location.file,
                   path=_pointer(v.location.path), span=list(v.location.span), value=authored(v.value))
              for v in hit.layers]
    at = owner.entries[ids[0]].path
    override = dict(file=graph.identities.paths[root], path=_pointer(at), span=list(owner.document.spans[at]),
                    rootGuid=root, placements=ids, node=node, component=component, field=hit.name,
                    stableId=hit.stable_id, supplied=hit.layer == "placement" and hit.location.guid == root)
    return dict(rootType=root_type, fieldType=spec["type"], authoredText=source_text,
                chain=list(hit.chain), layers=layers, layer=hit.layer, file=hit.location.file,
                path=_pointer(hit.location.path), authored=authored(hit.value), runtime=hit.runtime,
                override=override, permissions=spec["permissions"],
                references=_references(graph, roots, root, hit.chain[-1]),
                readSet={name: digest(files[name]) for name in sorted(files)})


def analyze_source(files: dict[str, bytes], address: dict) -> dict:
    """Resolve a stable address. The returned override is a source site, not authorization.

    files contains project-relative slash paths and exact bytes. The caller
    verifies the complete readSet plus session, generation and live bindings.
    """
    try:
        return _analyze(files, address)
    except GraphError as exc:
        raise ImpactError(exc.code, exc.file + _pointer(exc.path)) from exc
    except IdentityError as exc:
        raise ImpactError(exc.code, (exc.path or PROJECT) + _pointer(exc.field)) from exc
    except SourceError as exc:
        raise ImpactError(exc.code, PROJECT + _pointer(exc.path)) from exc
    except CatalogError as exc:
        raise ImpactError(exc.code, exc.path) from exc
    except CookError as exc:
        info = exc.diagnostic
        raise ImpactError(info["code"], info.get("path", PROJECT)) from exc
