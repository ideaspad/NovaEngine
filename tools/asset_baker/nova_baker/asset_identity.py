"""Join one REF source snapshot with its ordered V05 identity history.

The caller pairs files with texture sidecars. This layer needs no file I/O,
import, cache or build. It verifies the current snapshot, not the ancestry of
the history file. The graph resolves each reference at its own source site.
"""
from collections.abc import Mapping
from dataclasses import dataclass
import re
from types import MappingProxyType

from .atlas import MAX_DIMENSION
from .registry import CookError, MAX_ASSETS, MAX_METADATA_BYTES, MAX_SOURCE_BYTES, _validate_rel_path
from .source_index import History, _DEVICE_STEM, _guid, _key, _qualify
from .source_json import SourceError, parse
from .structured_asset import Asset


_HISTORY = "assets.ids.json"


class IdentityError(ValueError):
    """Declaration file, token path and zero-based byte position, when available."""

    def __init__(self, code, path=None, field=(), offset=0, *, paths=()):
        self.code, self.path, self.field, self.offset = code, path, field, offset
        self.paths = tuple(paths)
        super().__init__(f"{code} at {path} byte {offset}" if path else code)


def _fail(code, path, doc, field, *, paths=()):
    marker = field
    while marker not in doc.spans:
        marker = marker[:-1]
    raise IdentityError(code, path, field, doc.spans[marker][0], paths=paths)


def _parse(path, raw):
    try:
        return parse(raw)
    except SourceError as exc:
        raise IdentityError(exc.code, path, exc.path, exc.offset) from exc


def _local(value):
    # V05 also accepts zero and unbounded decimal text. REF requires uint64 > 0.
    return (isinstance(value, str) and re.fullmatch("[1-9][0-9]{0,19}", value)
            and int(value) < 2**64)


def _history(raw):
    doc = _parse(_HISTORY, raw)
    events = doc.value.get("events")
    if set(doc.value) != {"events"} or not isinstance(events, list):
        _fail("invalid_history", _HISTORY, doc, ())
    history = History()
    retired_keys = set()
    for i, event in enumerate(events):
        field = ("events", i)
        if not isinstance(event, dict):
            _fail("invalid_event", _HISTORY, doc, field)
        # Check raw scalar types before forwarding them to V05 diagnostics,
        # which cannot serialize REF's exact Decimal values.
        for name in ("allocate", "rename", "retire", "addLocal", "retireLocal"):
            if name in event and not isinstance(event[name], str):
                _fail("invalid_guid", _HISTORY, doc, field + (name,))
        for name in ("key", "old", "new"):
            if name in event and not isinstance(event[name], str):
                _fail("invalid_key", _HISTORY, doc, field + (name,))
        if "localId" in event and not _local(event["localId"]):
            _fail("invalid_local_id", _HISTORY, doc, field + ("localId",))
        if isinstance(event.get("locals"), list):
            for j, local in enumerate(event["locals"]):
                if not _local(local):
                    _fail("invalid_local_id", _HISTORY, doc, field + ("locals", j))
        retired_key = history.alive.get(event.get("retire"))
        try:
            history.append(event, f"{_HISTORY}/events/{i}")
        except CookError as exc:
            _fail(exc.diagnostic["code"], _HISTORY, doc, field, paths=exc.diagnostic.get("paths", ()))
        if retired_key:
            retired_keys.add(retired_key)
    retired_keys.update(key for key, guid in history.redirects.items() if guid not in history.alive)
    return history, doc, frozenset(retired_keys)


def _slices(path, doc):
    root = doc.value
    if root.get("type") != "Texture":
        _fail("wrong_type", path, doc, ("type",))
    unknown = root.keys() - {"guid", "key", "type", "import"}
    if unknown:
        _fail("unsupported_import", path, doc, (min(unknown),))
    options = root.get("import", {})
    if not isinstance(options, dict) or options.keys() - {"slices"}:
        _fail("unsupported_import", path, doc, ("import",))
    rows = options.get("slices", [])
    if not isinstance(rows, list):
        _fail("invalid_locals", path, doc, ("import", "slices"))
    ids = set()
    for i, row in enumerate(rows):
        field = ("import", "slices", i)
        if not isinstance(row, dict) or row.keys() - {"localId", "name", "rect"}:
            _fail("unsupported_import", path, doc, field)
        local = row.get("localId")
        if not _local(local):
            _fail("invalid_local_id", path, doc, field + ("localId",))
        if local in ids:
            _fail("duplicate_local", path, doc, field + ("localId",))
        ids.add(local)
        if not isinstance(row.get("name", ""), str):
            _fail("invalid_import", path, doc, field + ("name",))
        # The image reader checks the actual dimensions once it has pixels.
        rect = row.get("rect")
        if (not isinstance(rect, list) or len(rect) != 4 or any(type(v) is not int for v in rect)
                or not 0 <= rect[0] < rect[0] + rect[2] <= MAX_DIMENSION
                or not 0 <= rect[1] < rect[1] + rect[3] <= MAX_DIMENSION):
            _fail("invalid_import", path, doc, field + ("rect",))
    return frozenset(ids)


@dataclass(frozen=True)
class _Definition:
    path: str
    key: str | None
    kind: str
    local_ids: frozenset[str]


@dataclass(frozen=True)
class Identities:
    namespace: str
    paths: Mapping[str, str]
    keys: Mapping[str, str]
    _definitions: Mapping[str, _Definition]
    _retired: frozenset[str]
    _retired_keys: frozenset[str]
    _retired_slices: Mapping[str, frozenset[str]]

    def resolve(self, ref: dict, kind: str, *, owner: str | None = None) -> str:
        """Select a live target, qualifying relative keys in the owner's package."""
        namespace = self.namespace
        if owner is not None:
            if not isinstance(owner, str) or owner not in self._definitions:
                raise IdentityError("unknown_owner")
            key = self._definitions[owner].key
            if key:
                namespace = key.partition(":")[0]
        if (not isinstance(ref, dict) or ref.keys() - {"localId"} not in ({"key"}, {"guid"})
                or ("localId" in ref and kind != "Texture")):
            raise IdentityError("invalid_reference")
        if "localId" in ref and not _local(ref["localId"]):
            raise IdentityError("invalid_local_id")
        try:
            if "guid" in ref:
                if not isinstance(ref["guid"], str):
                    raise IdentityError("invalid_guid")
                guid = _guid(ref["guid"], "guid")
            else:
                if not isinstance(ref["key"], str):
                    raise IdentityError("invalid_key")
                key = _key(ref["key"], namespace, "key")
                if key in self._retired_keys:
                    raise IdentityError("retired_asset")
                guid = self.keys.get(key)
        except CookError as exc:
            raise IdentityError(exc.diagnostic["code"]) from exc
        if guid in self._retired:
            raise IdentityError("retired_asset")
        if guid not in self._definitions:
            raise IdentityError("missing_target")
        definition = self._definitions[guid]
        if definition.kind != kind:
            raise IdentityError("wrong_type", definition.path)
        if "localId" in ref and ref["localId"] not in definition.local_ids:
            retired = ref["localId"] in self._retired_slices[guid]
            raise IdentityError("retired_slice" if retired else "missing_slice", definition.path)
        return guid


def _paths(assets, metadata):
    reserved = {_HISTORY: _HISTORY, "nova.project.json": "nova.project.json"}
    for collection, sidecar in ((assets, False), (metadata, True)):
        for name in collection:
            if not isinstance(name, str) or not name.endswith(".meta" if sidecar else ".json"):
                raise IdentityError("invalid_path", name)
            source = name.removesuffix(".meta")
            if sidecar and source.lower().endswith(".json"):
                raise IdentityError("duplicate_declaration", name)
            try:
                _validate_rel_path(source)
            except CookError as exc:
                raise IdentityError("invalid_path", name) from exc
            for part in source.split("/"):
                stem = part.partition(".")[0].rstrip(" ").upper()
                if part.endswith((" ", ".")) or re.search(r'[<>?"*|]', part) or _DEVICE_STEM.fullmatch(stem):
                    raise IdentityError("invalid_path", name)
            folded = source.casefold()
            if folded in reserved:
                raise IdentityError("duplicate_path", name, paths=(reserved[folded], name))
            reserved[folded] = name


def check_identities(assets: Mapping[str, Asset], metadata: Mapping[str, bytes],
                     history: bytes, namespace: str) -> Identities:
    """Validate all definitions, including unreferenced entries, before resolving edges."""
    if not isinstance(namespace, str) or not re.fullmatch("[a-z0-9_-]+", namespace):
        raise IdentityError("invalid_namespace", "nova.project.json")
    if len(assets) + len(metadata) > MAX_ASSETS:
        raise IdentityError("asset_limit")
    _paths(assets, metadata)
    if not isinstance(history, bytes) or any(not isinstance(raw, bytes) for raw in metadata.values()):
        raise IdentityError("invalid_json")
    if len(history) + sum(map(len, metadata.values())) > MAX_METADATA_BYTES:
        raise IdentityError("metadata_budget")
    if sum(len(asset.document.raw) for asset in assets.values()) > MAX_SOURCE_BYTES:
        raise IdentityError("source_budget")
    ledger, events, retired_keys = _history(history)
    definitions, keys = {}, {}
    for name in sorted((*assets, *metadata)):
        if name in assets:
            doc = assets[name].document
            locals_ = frozenset(assets[name].entries)
        else:
            doc = _parse(name, metadata[name])
            locals_ = _slices(name, doc)
        root = doc.value
        if not isinstance(root.get("guid"), str):
            _fail("invalid_guid", name, doc, ("guid",))
        try:
            guid = _guid(root["guid"], name)
        except CookError:
            _fail("invalid_guid", name, doc, ("guid",))
        if guid in definitions:
            _fail("duplicate_guid", name, doc, ("guid",), paths=(definitions[guid].path, name))
        key = None
        if "key" in root:
            key = _qualify(root["key"], namespace)
            if not isinstance(key, str):
                _fail("invalid_key", name, doc, ("key",))
            folded = key.casefold()
            if folded in keys:
                other = definitions[keys[folded]].path
                _fail("duplicate_key", name, doc, ("key",), paths=(other, name))
            keys[folded] = guid
        definitions[guid] = _Definition(name, key, root["type"], locals_)
    # Report both conflicting files before rejecting a noncanonical spelling.
    for item in definitions.values():
        if item.key is not None:
            try:
                _key(item.key, None, item.path)
            except CookError as exc:
                raise IdentityError("invalid_key", item.path, ("key",)) from exc
    try:
        ledger.validate(definitions)
    except CookError as exc:
        info = exc.diagnostic
        if info["code"] == "missing_asset":
            index = int(info["path"].rsplit("/", 1)[1])
            _fail("missing_asset", _HISTORY, events, ("events", index, "allocate"))
        raise IdentityError(info["code"], info["path"]) from exc
    keys.update((key, guid) for key, guid in ledger.redirects.items() if guid in definitions)
    paths = {guid: item.path for guid, item in definitions.items()}
    retired = frozenset(ledger.allocated.keys() - definitions.keys())
    slices = {guid: frozenset(ledger.used[guid] - item.local_ids)
              for guid, item in definitions.items() if item.kind == "Texture"}
    return Identities(namespace, MappingProxyType(paths), MappingProxyType(keys),
                      MappingProxyType(definitions), retired, retired_keys, MappingProxyType(slices))
