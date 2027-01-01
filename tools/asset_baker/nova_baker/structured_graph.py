"""Resolve REF source snapshots without a filesystem or a layout/runtime dependency.

Inputs and output indexes are read-only for the lifetime of a graph. Only the
outer placement is writable through edit_override. A candidate is revalidated
in isolation and never writes files or changes the previous graph.
"""
from collections import deque
from copy import copy
from dataclasses import dataclass
import json

from .asset_identity import check_identities, IdentityError
from .registry import MAX_SOURCE_BYTES
from .source_json import SourceError
from .structured_asset import read_asset, TokenPath


@dataclass(frozen=True)
class Location:
    guid: str
    file: str
    path: TokenPath
    span: tuple[int, int]


class GraphError(SourceError):
    def __init__(self, code, file, path, offset, chain=()):
        super().__init__(code, path, offset)
        self.file, self.chain = file, chain

    def __str__(self):
        location = ""
        if self.code == "invalid_emitter_parameter":
            location = " /" + "/".join(map(str, self.path))
        return f"{self.file}: {super().__str__()}{location}"


@dataclass(frozen=True)
class Layer:
    layer: str
    location: Location
    value: object
    runtime: object
    target: str | None  # Resolved resource GUID, if this is a reference.


@dataclass(frozen=True)
class Effective(Layer):
    type_guid: str
    stable_id: str
    name: str
    chain: tuple[str, ...]  # Asset GUIDs, from root through the final template.
    layers: tuple[Layer, ...]  # Least to most specific authored values.


def _order(edges, fail):
    """Check all edges, including unreachable definitions. Avoid recursive expansion."""
    done, pending, order = set(), {}, []
    for start in edges:
        if start in done:
            continue
        todo = [(start, iter(edges[start]))]
        pending[start] = 0
        while todo:
            owner, children = todo[-1]
            edge = next(children, None)
            if edge is None:
                done.add(owner)
                del pending[owner]
                order.append(owner)
                todo.pop()
                continue
            target, path = edge
            if target in pending:
                cycle = tuple(k for k, _ in todo[pending[target]:]) + (target,)
                fail(owner, path, cycle)
            elif target not in done:
                pending[target] = len(todo)
                todo.append((target, iter(edges[target])))
    return tuple(order)


def _route(edges, goal):
    """Show one shortest root-to-owner route without expanding shared subgraphs."""
    targets = {target for rows in edges.values() for target, _ in rows}
    seen = {guid: None for guid in edges if guid not in targets}
    pending = deque(seen)
    while pending:
        owner = pending.popleft()
        if owner == goal:
            route = []
            while owner is not None:
                route.append(owner)
                owner = seen[owner]
            return tuple(reversed(route))
        for target, _ in edges[owner]:
            if target not in seen:
                seen[target] = owner
                pending.append(target)
    return (goal,)


def _without_item(doc, container, key):
    """Remove an array item or object member, preserving other tokens verbatim."""
    values = doc.value
    for part in container:
        values = values[part]
    keys = list(values) if isinstance(values, dict) else list(range(len(values)))
    index = keys.index(key)
    start, end = doc.spans[container + (key,)]
    if isinstance(values, dict):
        start = doc.key_spans[container + (key,)][0]
    if index:
        start = doc.spans[container + (keys[index - 1],)][1]
    elif len(keys) > 1:
        spans = doc.key_spans if isinstance(values, dict) else doc.spans
        end = spans[container + (keys[1],)][0]
    return doc.raw[:start] + doc.raw[end:]


def _insert(doc, placement, override, raw_value):
    """Append a known object then use the lexical writer for the caller's value."""
    key = placement + ("overrides",)
    item = json.dumps(override, ensure_ascii=False, separators=(", ", ": ")).encode()
    if key in doc.spans:
        values = doc.value
        for part in key:
            values = values[part]
        index = len(values)
        end = doc.spans[key + (index - 1,)][1] if index else doc.spans[key][0] + 1
        addition = (b", " if index else b"") + item
    else:
        owner = doc.value
        for part in placement:
            owner = owner[part]
        index = 0
        end = doc.spans[placement + (next(reversed(owner)),)][1]
        addition = b', "overrides": [' + item + b"]"
    start, stop = doc.spans[placement]
    candidate = doc.replace(placement, doc.raw[start:end] + addition + doc.raw[end:stop])
    return candidate.replace(key + (index, "value"), raw_value).raw


def _decode(file, raw, catalog, trace):
    if trace:
        trace("parsed", file)
    try:
        return read_asset(raw, catalog)
    except SourceError as exc:
        raise GraphError(exc.code, file, exc.path, exc.offset) from exc


def _same_links(old, new):
    """Prove the identity table, incoming placements and all graph edges still apply."""
    a, b = old.document.value, new.document.value
    if (any(a.get(k) != b.get(k) for k in ("guid", "key", "type", "dataType"))
            or old.entries != new.entries or old.references != new.references):
        return False
    for ref in old.references:
        if old.at(ref.path) != new.at(ref.path):
            return False
    for entry in old.entries.values():
        if entry.kind == "component" and old.at(entry.path)["type"] != new.at(entry.path)["type"]:
            return False  # May invalidate an override in a different owner.
        if entry.kind == "emitter":
            if old.at(entry.path).get("dependencies", []) != new.at(entry.path).get("dependencies", []):
                return False
    return True


class Graph:
    def __init__(self, sources, metadata, history, catalog, namespace):
        self._load(sources, metadata, history, catalog, namespace)

    @classmethod
    def _traced(cls, sources, metadata, history, catalog, namespace, trace):
        graph = cls.__new__(cls)
        graph._load(sources, metadata, history, catalog, namespace, trace)
        return graph

    def _load(self, sources, metadata, history, catalog, namespace, trace=None):
        self._catalog, self._namespace = catalog, namespace
        self._metadata, self._history = dict(metadata), history
        if any(not isinstance(path, str) for path in sources):
            raise GraphError("invalid_path", "", (), 0)
        by_path = {file: _decode(file, sources[file], catalog, trace) for file in sorted(sources)}
        self.identities = check_identities(by_path, self._metadata, history, namespace)
        self.assets = {a.document.value["guid"]: a for a in by_path.values()}
        self._source_bytes = sum(len(asset.document.raw) for asset in self.assets.values())
        self.targets, self._placements, self._overrides = {}, {}, {}
        self.emitter_order = {}
        edges = {g: [] for g in sorted(self.identities.paths)}
        failure = None
        for guid, asset in self.assets.items():
            if trace:
                trace("linked", self.identities.paths[guid])
            for ref in asset.references:
                try:
                    target = self.identities.resolve(asset.at(ref.path), ref.kind, owner=guid)
                except IdentityError as exc:
                    if failure is None:
                        failure = guid, ref.path, exc.code
                    continue
                self.targets[guid, ref.path] = target
                edges[guid].append((target, ref.path))
                if ref.kind == "Prefab":
                    local = asset.at(ref.path[:-1])["localId"]
                    self._placements[guid, local] = target
            if asset.document.value["type"] == "VFX":
                self._check_emitters(guid, asset)
        if failure:
            self._fail(*failure, _route(edges, failure[0]))
        self.order = _order(edges, lambda g, p, c: self._fail(g, p, "asset_cycle", c))
        # Keep distinct reference sites above, even if dependencies coalesce.
        self.dependencies = {g: tuple(dict.fromkeys(t for t, _ in row)) for g, row in edges.items()}
        for guid, local in self._placements:
            self._index_overrides(guid, local)
        self._override_owners = {key[0] for key in self._overrides}

    def _with_values(self, updates, trace=None):
        """Replace changed definitions in a private snapshot, or request a full load.

        Callers must first verify the same project, catalog, history, sidecars
        and inventory. No shared object, including a previously returned layer,
        is mutated here. A new byte span is needed even for a same-value edit.
        """
        if not updates:
            return self
        changed, placements = {}, []
        size = self._source_bytes
        for guid in sorted(updates, key=self.identities.paths.__getitem__):
            file, old = self.identities.paths[guid], self.assets[guid]
            new = _decode(file, updates[guid], self._catalog, trace)
            if not _same_links(old, new):
                return None
            changed[guid] = new
            size += len(new.document.raw) - len(old.document.raw)
            for ref in new.references:
                if ref.kind == "Prefab":
                    placements.append((guid, new.at(ref.path[:-1])["localId"]))
        if size > MAX_SOURCE_BYTES:
            return None
        candidate = copy(self)
        candidate.assets = self.assets | changed
        candidate._source_bytes = size
        if placements:
            candidate._overrides = {k: v for k, v in self._overrides.items() if k[0] not in changed}
            previous = None
            for guid, local in placements:
                if trace and previous != guid:
                    trace("linked", self.identities.paths[guid])
                previous = guid
                candidate._index_overrides(guid, local)
            candidate._override_owners = {key[0] for key in candidate._overrides}
        return candidate

    def _location(self, guid, path):
        return Location(guid, self.identities.paths[guid], path, self.assets[guid].document.spans[path])

    def _fail(self, guid, path, code, chain=()):
        here = self._location(guid, path)
        raise GraphError(code, here.file, path, here.span[0], chain)

    def _check_emitters(self, guid, asset):
        edges = {}
        for local, entry in asset.entries.items():
            row = edges[local] = []
            seen = set()
            for index, target in enumerate(asset.at(entry.path).get("dependencies", [])):
                path = entry.path + ("dependencies", index)
                if target not in asset.entries:
                    self._fail(guid, path, "missing_emitter")
                if target in seen:
                    self._fail(guid, path, "duplicate_dependency")
                seen.add(target)
                row.append((target, path))
        self.emitter_order[guid] = _order(edges, lambda _, p, c: self._fail(guid, p, "emitter_cycle", c))

    def _lookup(self, root, placements, node, component, field, source=()):
        if not isinstance(root, str) or root not in self.assets:
            raise GraphError("missing_root", str(root), (), 0)
        if not isinstance(placements, (list, tuple)):
            self._fail(root, source, "invalid_placements")
        chain = [root]
        for i, local in enumerate(placements):
            if not isinstance(local, str) or (chain[-1], local) not in self._placements:
                path = source + ("placements", i - 1) if source and i else source
                self._fail(root, path, "missing_placement", tuple(chain))
            chain.append(self._placements[chain[-1], local])
        asset = self.assets[chain[-1]]
        for name, local in (("node", node), ("component", component)):
            if not isinstance(local, str) or local not in asset.entries or asset.entries[local].kind != name:
                self._fail(root, source + (name,) if source else (), "missing_" + name, tuple(chain))
        entry = asset.entries[component]
        if entry.parent != node:
            self._fail(root, source + ("component",) if source else (), "wrong_component_owner", tuple(chain))
        type_name = asset.at(entry.path)["type"]
        try:
            if not isinstance(field, str):
                raise ValueError("invalid field")
            spec = self._catalog.field(type_name, field)
        except ValueError as exc:
            self._fail(root, source + ("field",) if source else (), getattr(exc, "code", "unknown_field"),
                       tuple(chain))
        return tuple(chain), type_name, spec

    def _index_overrides(self, root, local):
        asset = self.assets[root]
        at = asset.entries[local].path
        for index, row in enumerate(asset.at(at).get("overrides", [])):
            path = at + ("overrides", index)
            placements = (local, *row["placements"])
            node, component, field = row["node"], row["component"], row["field"]
            chain, type_name, spec = self._lookup(root, placements, node, component, field, path)
            fid = spec["stableId"]
            key = (root, placements, node, component, fid)
            if key in self._overrides:
                self._fail(root, path, "duplicate_override", chain)
            value_path = path + ("value",)
            try:
                value = self._catalog.validate_fields(type_name, {field: row["value"]}, partial=True)[fid]
            except ValueError as exc:
                self._fail(root, value_path, getattr(exc, "code", "invalid_override"), chain)
            self._overrides[key] = Layer("placement", self._location(root, value_path),
                                         value.value, value.runtime, self.targets.get((root, value_path)))

    def resolve(self, root, placements, node, component, field):
        """Resolve authored layers. Runtime arguments are owned by the consumer."""
        chain, kind, spec = self._lookup(root, placements, node, component, field)
        fid, leaf = spec["stableId"], chain[-1]
        asset = self.assets[leaf]
        value = asset.fields[component][fid]
        path = asset.entries[component].path
        if value.supplied:
            path += ("fields", value.source_name)
        layers = [Layer("field" if value.supplied else "default", self._location(leaf, path),
                        value.value, value.runtime, self.targets.get((leaf, path)))]
        placements = tuple(placements)
        for i in reversed(range(len(placements))):
            if chain[i] not in self._override_owners:
                continue
            override = self._overrides.get((chain[i], placements[i:], node, component, fid))
            if override:
                layers.append(override)
        top = layers[-1]
        return Effective(top.layer, top.location, top.value, top.runtime, top.target,
                         self._catalog.describe(kind)["guid"], fid, spec["name"], chain, tuple(layers))

    def edit_override(self, root, placements, node, component, field, raw_value):
        """Return a candidate snapshot. None clears just the outer layer."""
        current = self.resolve(root, placements, node, component, field)
        if not placements:
            self._fail(root, (), "missing_placement")
        ids = tuple(placements)
        existing = self._overrides.get((root, ids, node, component, current.stable_id))
        asset = self.assets[root]
        doc = asset.document
        placement = asset.entries[ids[0]].path
        if raw_value is None:
            if not existing:
                self._fail(root, placement, "missing_override")
            path = existing.location.path
            collection = path[:-2]
            if len(asset.at(collection)) == 1:
                updated = _without_item(doc, placement, "overrides")
            else:
                updated = _without_item(doc, collection, path[-2])
        elif existing:
            updated = doc.replace(existing.location.path, raw_value).raw
        else:
            override = dict(placements=ids[1:], node=node, component=component, field=current.name, value=0)
            updated = _insert(doc, placement, override, raw_value)
        candidate = self._with_values({root: updated})
        if candidate is not None:
            return candidate
        sources = {self.identities.paths[g]: a.document.raw for g, a in self.assets.items()}
        sources[self.identities.paths[root]] = updated
        return build_graph(sources, self._metadata, self._history, self._catalog, self._namespace)


def build_graph(sources, metadata, history, catalog, namespace="game") -> Graph:
    """Validate all definitions and edges before returning a publishable source snapshot."""
    return Graph(sources, metadata, history, catalog, namespace)
