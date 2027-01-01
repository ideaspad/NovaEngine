"""RFDATA-01. Read one source, preserving member order, exact values and offsets.

The caller supplies the pinned RFTYPE catalog. No filesystem traversal, asset
compilation or reference resolution happens here. Source paths in this module
are token paths within one snapshot, never persistent object identities.
"""
from dataclasses import dataclass
from decimal import Decimal
from pathlib import Path
import re

from .registry import atomic_write
from .source_json import Document, SourceError, parse


TokenPath = tuple[str | int, ...]
_ID = re.compile("[1-9][0-9]{0,19}")
_GUID = re.compile("[0-9a-f]{16}")
_KEY = re.compile("(?:[a-z0-9_-]+:)?[a-z0-9_-]+(?:/[a-z0-9_-]+)*")
_HEADER = {"schemaVersion", "guid", "key", "type"}
_NODE = {"localId", "name", "children", "components", "prefab", "overrides", "image"}
_UI = {"type", "layout", "text", "action", "effect"}


@dataclass(frozen=True)
class Entry:
    kind: str
    parent: str | None
    path: TokenPath


@dataclass(frozen=True)
class Reference:
    kind: str
    path: TokenPath


@dataclass(frozen=True)
class Asset:
    document: Document
    catalog_digest: str
    entries: dict[str, Entry]
    # Component LocalId -> stable field ID -> RFTYPE FieldValue. The root
    # of a shared data asset uses None instead of allocating a fake LocalId.
    fields: dict
    references: tuple[Reference, ...]

    def at(self, path: TokenPath):
        value = self.document.value
        for token in path:
            value = value[token]
        return value


class _Reader:
    def __init__(self, doc, catalog):
        self.doc, self.catalog = doc, catalog
        self.entries, self.fields, self.references = {}, {}, []

    def fail(self, code, path, *, key=False):
        marker = path
        while marker not in self.doc.spans:
            marker = marker[:-1]
        span = self.doc.key_spans.get(marker) if key else None
        raise SourceError(code, path, (span or self.doc.spans[marker])[0])

    def obj(self, value, path, allowed, required=()):
        if not isinstance(value, dict):
            self.fail("expected_object", path)
        for name in value:
            if name not in allowed:
                self.fail("unknown_field", path + (name,), key=True)
        for name in required:
            if name not in value:
                self.fail("missing_field", path + (name,))

    def items(self, owner, path, key):
        values = owner.get(key, [])
        if not isinstance(values, list):
            self.fail("expected_array", path + (key,))
        for i, value in enumerate(values):
            yield value, path + (key, i)

    def text(self, value, path, *, empty=False):
        if not isinstance(value, str) or (not empty and not value.strip()):
            self.fail("invalid_text", path)

    def local(self, value, path):
        if not isinstance(value, str) or not _ID.fullmatch(value) or int(value) >= 2**64:
            self.fail("invalid_local_id", path)

    def register(self, owner, path, kind, parent):
        local = owner["localId"]
        self.local(local, path + ("localId",))
        if local in self.entries:
            self.fail("duplicate_local_id", path + ("localId",))
        self.entries[local] = Entry(kind, parent, path)
        if "name" in owner:
            self.text(owner["name"], path + ("name",))
        return local

    def identity(self, value, path):
        if "guid" in value:
            guid = value["guid"]
            if not isinstance(guid, str) or not _GUID.fullmatch(guid) or guid == "0" * 16:
                self.fail("invalid_guid", path + ("guid",))
        if "key" in value:
            key = value["key"]
            if not isinstance(key, str) or not _KEY.fullmatch(key):
                self.fail("invalid_key", path + ("key",))

    def reference(self, value, path, kind):
        allowed = {"key", "guid", "localId"} if kind == "Texture" else {"key", "guid"}
        self.obj(value, path, allowed)
        if ("key" in value) == ("guid" in value):
            self.fail("invalid_reference", path)
        self.identity(value, path)
        if "localId" in value:
            self.local(value["localId"], path + ("localId",))
        self.references.append(Reference(kind, path))

    def typed(self, owner, path, local, type_key):
        type_name = owner[type_key]
        self.text(type_name, path + (type_key,))
        try:
            fields = self.catalog.validate_fields(type_name, owner.get("fields", {}))
        except ValueError as error:
            # Catalog reports a logical key. Translate it back to its actual
            # byte position, including aliases, escaped keys and missing fields.
            code = getattr(error, "code", "invalid_fields")
            location = path + (type_key if code == "unknown_type" else "fields",)
            label = getattr(error, "path", "")
            if code != "unknown_type" and label.startswith("fields."):
                location += (label[len("fields."):],)
            self.fail(code, location, key=code in {"unknown_field", "duplicate_field"})
        self.fields[local] = fields
        for field in fields.values():
            if field.supplied and isinstance(field.value, dict):
                ref = self.catalog.field(type_name, field.name)["referenceType"]
                self.reference(field.value, path + ("fields", field.source_name), ref)

    def override(self, value, path):
        keys = ("placements", "node", "component", "field", "value")
        self.obj(value, path, keys, keys)
        for local, at in self.items(value, path, "placements"):
            self.local(local, at)
        for name in ("node", "component"):
            self.local(value[name], path + (name,))
        self.text(value["field"], path + ("field",))
        # The target type is known only after resolving nested placements.
        if isinstance(value["value"], dict):
            self.reference(value["value"], path + ("value",), "Texture")
        elif type(value["value"]) not in (int, Decimal):
            self.fail("invalid_field_value", path + ("value",))

    def ui(self, node, path):
        for key in ("type", "action", "text"):
            if key in node:
                self.text(node[key], path + (key,), empty=key == "text")
        if "effect" in node:
            self.reference(node["effect"], path + ("effect",), "VFX")
        if "layout" in node:
            layout, at = node["layout"], path + ("layout",)
            self.obj(layout, at, {"x", "y", "width", "height"})
            for name, number in layout.items():
                if (type(number) not in (int, Decimal)
                        or (name in ("width", "height") and number < 0)
                        or Decimal(number).copy_abs() >= 2**128 - 2**103):
                    self.fail("invalid_layout", at + (name,))

    def children(self, owner, path, parent, ui):
        for node, at in self.items(owner, path, "children"):
            self.obj(node, at, _NODE | _UI if ui else _NODE, ("localId",))
            local = self.register(node, at, "node", parent)
            if ui:
                self.ui(node, at)
            # V05 image is a texture-valued node field. A project may project
            # it into a native component, but that choice is not in the source.
            if "image" in node:
                self.reference(node["image"], at + ("image",), "Texture")
            if "prefab" in node:
                self.reference(node["prefab"], at + ("prefab",), "Prefab")
            elif "overrides" in node:
                self.fail("missing_placement", at + ("overrides",))
            for item, target in self.items(node, at, "overrides"):
                self.override(item, target)
            for component, cp in self.items(node, at, "components"):
                self.obj(component, cp, {"localId", "type", "fields"}, ("localId", "type"))
                cid = self.register(component, cp, "component", local)
                self.typed(component, cp, cid, "type")
            self.children(node, at, local, ui)

    def emitters(self, root):
        if root["emitters"] == []:
            self.fail("empty_emitters", ("emitters",))
        numbers = ("count", "lifetimeMs", "capacity", "seed")
        for value, path in self.items(root, (), "emitters"):
            self.obj(value, path, {"localId", "name", "texture", "dependencies", *numbers},
                     ("localId", "count", "lifetimeMs", "capacity", "seed"))
            self.register(value, path, "emitter", None)
            for name in numbers:
                number = value[name]
                field = path + (name,)
                minimum = 1 if name in ("lifetimeMs", "capacity") else 0
                # int("-0") loses the sign that the effect reader sees in the packed token.
                start, _ = self.doc.spans[field]
                if (type(number) is not int or not minimum <= number < 2**32
                        or self.doc.raw[start] == ord("-")):
                    self.fail("invalid_emitter_parameter", field)
            if "texture" in value:
                self.reference(value["texture"], path + ("texture",), "Texture")
            for local, at in self.items(value, path, "dependencies"):
                self.local(local, at)

    def read(self):
        root = self.doc.value
        kind = root.get("type")
        if type(root.get("schemaVersion")) is not int or root["schemaVersion"] != 1:
            self.fail("unsupported_schema", ("schemaVersion",))
        if kind in ("UI", "Scene", "Prefab"):
            body = ("children",)
        elif kind == "VFX":
            body = ("emitters",)
        elif kind == "Data":
            body = ("dataType", "fields")
        else:
            self.fail("unknown_asset_type", ("type",))
        self.obj(root, (), _HEADER.union(body), ("guid", *body))
        self.identity(root, ())
        if kind == "VFX":
            self.emitters(root)
        elif kind == "Data":
            self.typed(root, (), None, "dataType")
        else:
            self.children(root, (), None, kind == "UI")
        return Asset(self.doc, self.catalog.digest, self.entries, self.fields, tuple(self.references))


def read_asset(raw: bytes, catalog) -> Asset:
    """Parse a single definition, indexing entries in ordered depth-first order."""
    return _Reader(parse(raw), catalog).read()


def replace_value(asset: Asset, catalog, local_id: str | None, member: TokenPath, raw_value: bytes) -> Asset:
    """Replace one existing authored value, never an identity, collection or whole object."""
    if asset.catalog_digest != catalog.digest:
        raise SourceError("catalog_digest_mismatch", (), 0)
    if local_id is None and asset.document.value["type"] == "Data":
        base, kind = (), "data"
    elif isinstance(local_id, str) and local_id in asset.entries:
        entry = asset.entries[local_id]
        base, kind = entry.path, entry.kind
    else:
        raise SourceError("unknown_local_id", (), 0)
    if not isinstance(member, tuple) or not all(isinstance(key, str) for key in member):
        raise SourceError("invalid_path", base, asset.document.spans[base][0])
    allowed = (
        (kind in ("component", "data") and len(member) == 2 and member[0] == "fields")
        or (kind == "node" and (member in (("text",), ("action",), ("effect",), ("image",))
                               or (len(member) == 2 and member[0] == "layout")))
        or (kind == "emitter" and member in (("count",), ("capacity",), ("seed",), ("lifetimeMs",), ("texture",)))
    )
    if not allowed:
        raise SourceError("invalid_path", base + member, asset.document.spans[base][0])
    candidate = asset.document.replace(base + member, raw_value)
    return _Reader(candidate, catalog).read()


def save_value(path: Path, expected: bytes, catalog, local_id: str | None,
               member: TokenPath, raw_value: bytes) -> Asset:
    """Single-writer local edit. Caller holds the project write reservation.

    This operation checks the complete original bytes, not mtimes. Multi-file
    graph edits and competing writers require the separate proposal protocol.
    """
    candidate = replace_value(read_asset(expected, catalog), catalog, local_id, member, raw_value)
    if path.is_symlink() or path.read_bytes() != expected:
        raise SourceError("stale_source", (), 0)
    atomic_write(path, candidate.document.raw)
    return candidate
