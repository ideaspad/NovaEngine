"""Explain an existing rejection. Never decide whether a project imports."""
from collections import deque
from pathlib import Path
from types import SimpleNamespace

from .library_groups import resolve_groups
from .library_types import _resolve
from .registry import CookError, MAX_ASSETS, MAX_METADATA_BYTES, _read_bounded, canonical, document
from .source_index import History, _check_path, _collect, _declare, _references


def _declarations(root, diagnostic):
    """08 failed before returning its snapshot. Recheck only declaration evidence.

    Share one metadata budget, including JSON assets. Do not read image payloads,
    infer missing sidecars, or manufacture a SourceIndex usable by an importer.
    """
    root = root.resolve()
    remaining = MAX_METADATA_BYTES

    def read(path):
        nonlocal remaining
        name = path.relative_to(root).as_posix()
        data = _read_bounded(path, remaining, MAX_METADATA_BYTES, "metadata_budget", name)
        remaining -= len(data)
        return data

    project = document(read(_check_path(root, "nova.project.json")), "nova.project.json")
    roots, records = project["assetRoots"], project["identityFiles"]
    if not isinstance(roots, list) or not isinstance(records, list):
        return None
    files, orphan, missing = _collect(root, roots, records)
    if orphan != diagnostic.get("orphan", []) or missing != diagnostic.get("missing", []):
        return None
    history = History()
    for name in records:
        history.replay(document(read(root / name), name), name)

    assets, pending = {}, []
    affected = {row["path"] for row in diagnostic["errors"]}
    namespace = project["namespace"]
    for name in sorted(files.keys() - set(missing)):
        if name.endswith(".meta"):
            continue
        if name.endswith(".json") and name + ".meta" in files:
            return None
        _check_path(root, name)
        declaration = read(files[name if name.endswith(".json") else name + ".meta"])
        asset, rows = _declare(name, b"", declaration, namespace)
        guid = asset.guid
        if (guid in assets or len(assets) >= MAX_ASSETS or guid not in history.alive
                or history.alive[guid] != asset.key or history.locals[guid] != asset.local_ids):
            return None
        assets[guid] = asset
        if asset.kind == "Prefab" and name in affected:
            owner = asset.key.split(":")[0] if asset.key else namespace
            pending.extend((asset, f"nodes[{i}].image", node["image"], owner)
                           for i, node in enumerate(rows) if "image" in node)
    if not (orphan or missing) and len(assets) != len(history.alive):
        return None
    keys = {a.key: a.guid for a in assets.values() if a.key}
    keys.update((key, guid) for key, guid in history.redirects.items() if guid in assets)
    _, failures = _references(assets, keys, pending)
    if canonical(failures) != canonical(diagnostic["errors"]):
        return None  # The source may already have changed since the rejection.
    return SimpleNamespace(project=project, assets=assets, keys=keys, references=())


def _parents(index, roots, wanted):
    """One predecessor per GUID, even for cycles, diamonds and deep nesting."""
    parents = {}
    for group in ("startup", "onDemand"):
        for item in roots[group]:
            guid = item["guid"]
            if guid in index.assets:
                parents.setdefault(guid, (None, {"path": item["source"], "field": item["field"], "target": guid}))
    images = {}
    for ref in index.references:
        if ref.target in wanted:
            images.setdefault(ref.source, []).append((ref.field, ref.target))
    namespace = index.project.get("namespace")
    queue = deque(parents)
    wanted.difference_update(parents)
    while queue and wanted:
        guid = queue.popleft()
        asset = index.assets[guid]
        if asset.kind != "Prefab":
            continue
        owner = asset.key.split(":")[0] if asset.key else namespace
        links = images.get(guid, [])
        for i, node in enumerate(asset.metadata.get("nodes", [])):
            if "prefab" not in node:
                continue
            field = f"nodes[{i}].prefab"
            site = dict(source=guid, path=asset.path, field=field)
            try:
                target, _ = _resolve(index, owner, site, node["prefab"], allow_local=False)
            except CookError:
                continue
            if target in index.assets and index.assets[target].kind == "Prefab":
                links.append((field, target))
        for field, target in links:
            if target not in parents:
                parents[target] = (guid, dict(path=asset.path, field=field, target=target))
                wanted.discard(target)
                queue.append(target)
    return parents


def explain_error(root: Path, error: CookError, *, index=None, roots=None) -> CookError:
    """Add verified entry-to-field chains without changing the original error."""
    diagnostic = error.diagnostic
    if diagnostic.get("chain"):
        return error
    try:
        rows = diagnostic.get("errors", [diagnostic])
        if not rows or not any(row.get("path") and row.get("field") for row in rows):
            return error
        if index is None:
            if diagnostic["code"] not in ("invalid_references", "unpaired_source"):
                return error
            index = _declarations(root, diagnostic)
            if index is None:
                return error
            roots = None  # Resolve against the same declarations just rechecked.
        paths = {a.path: g for g, a in index.assets.items()}
        wanted = {paths[r["path"]] for r in rows if r.get("path") in paths and not r.get("chain")}
        if not wanted:
            return error
        parents = _parents(index, resolve_groups(index) if roots is None else roots, wanted)
        enriched = list(rows)
        first = None
        # Many failures can share one deep prefix. Bound added diagnostic size.
        remaining = MAX_ASSETS * 2
        for i, row in enumerate(rows):
            source = paths.get(row.get("path"))
            if (row.get("chain") or source not in parents or not row.get("field")
                    or row.get("source", source) != source):
                continue
            last = dict(path=row["path"], field=row["field"])
            if "target" in row:
                last["target"] = row["target"]
            elif row.get("reason") in ("missing_target", "missing_slice", "wrong_type"):
                asset = index.assets[source]
                owner = asset.key.split(":")[0] if asset.key else index.project.get("namespace")
                try:
                    last["target"], _ = _resolve(index, owner, dict(last, source=source),
                                                  row["value"], allow_local=True)
                except CookError:
                    pass  # Missing Key or invalid LocalId does not establish a target.
            chain = [last]
            while source is not None and len(chain) < remaining:
                source, step = parents[source]
                chain.append(step)
            if source is not None:
                break  # Never attach a partial chain.
            chain.reverse()
            remaining -= len(chain)
            enriched[i] = dict(row, chain=chain)
            if first is None:
                first = chain
        if first is not None:
            result = dict(diagnostic, chain=first)
            if "errors" in diagnostic:
                result["errors"] = enriched
            return CookError(**result)
    except (OSError, ValueError, TypeError, KeyError, AttributeError, RecursionError):
        # A secondary failure while tracing cannot replace the importer error.
        pass
    return error
