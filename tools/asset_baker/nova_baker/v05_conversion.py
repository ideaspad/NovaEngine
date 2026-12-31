"""Explicit V05 -> REF conversion of a frozen, independently checked snapshot.

This module is never used to open ordinary assets. The caller supplies the old
consumer, the pinned new Catalog and an independent NBL1 comparison. Only a
new sibling project may be published. No identifiers are generated here.
"""
from dataclasses import dataclass
from hashlib import sha256
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory

from .asset_identity import _local
from .registry import _validate_rel_path
from .source_index import _DEVICE_STEM
from .source_json import parse
from .structured_graph import Graph, build_graph


class ConversionError(ValueError):
    def __init__(self, code, file, path=(), offset=0):
        self.code, self.file, self.path, self.offset = code, file, path, offset
        super().__init__(f"{code}: {file} {path} at byte {offset}")


@dataclass(frozen=True)
class Conversion:
    destination: Path
    graph: Graph
    history: bytes
    report: dict


def _format(obj):
    return (json.dumps(obj, ensure_ascii=False, indent=2, allow_nan=False) + "\n").encode()


def _convert_source(name, raw, old_types, catalog, selected, remaining, additions):
    doc = parse(raw)
    original = doc.value

    def reject(code, path):
        marker = path
        while marker not in doc.spans:
            marker = marker[:-1]
        raise ConversionError(code, name, path, doc.spans[marker][0])

    def shape(obj, path, allowed, required):
        if not isinstance(obj, dict):
            reject("invalid_object", path)
        for field in obj:
            if field not in allowed:
                reject("unmapped_member", path + (field,))
        for field in required:
            if field not in obj:
                reject("missing_member", path + (field,))

    shape(original, (), {"type", "guid", "key", "nodes"}, ("type", "guid", "nodes"))
    if original["type"] != "Prefab" or not isinstance(original["nodes"], list):
        reject("expected_v05_prefab", ())
    converted = dict(schemaVersion=1, **{k: v for k, v in original.items() if k != "nodes"}, children=[])
    # Keep source number lexemes, even for exponents that binary64 cannot
    # distinguish. Splice them back into the new document once after formatting.
    tokens = {}
    for i, node in enumerate(original["nodes"]):
        at = ("nodes", i)
        shape(node, at, {"localId", "image", "prefab", "components"}, ("localId",))
        if not _local(node["localId"]):
            reject("invalid_local_id", at + ("localId",))
        child = {k: v for k, v in node.items() if k != "components"}
        converted["children"].append(child)
        if "components" not in node:
            continue
        if not isinstance(node["components"], list):
            reject("invalid_components", at + ("components",))
        child["components"] = []
        for j, comp in enumerate(node["components"]):
            site = at + ("components", j)
            shape(comp, site, {"typeGuid", "fields"}, ("typeGuid",))
            guid = comp["typeGuid"]
            if not isinstance(guid, str) or guid not in old_types or guid not in selected:
                reject("unmapped_type", site + ("typeGuid",))
            previous = old_types[guid]
            type_name = selected[guid]
            current = catalog.describe(type_name)
            if current["provider"] != previous["provider"] or current["guid"] != guid:
                reject("provider_mismatch", site + ("typeGuid",))
            source = comp.get("fields", {})
            if not isinstance(source, dict):
                reject("invalid_fields", site + ("fields",))
            old_fields = {f["stableId"]: f for f in previous["fields"] if "prefab" in f["permissions"]}
            fields = {f["stableId"]: f for f in current["fields"] if "prefab" in f["permissions"]}
            for fid in dict.fromkeys((*source, *old_fields, *fields)):
                field_path = site + ("fields", fid)
                if fid not in fields or fid not in old_fields:
                    reject("unmapped_field", field_path)
                before, after = old_fields[fid], fields[fid]
                if any(before[key] != after[key] for key in ("type", "unit", "required")):
                    reject("field_signature_mismatch", field_path)
            address = name, node["localId"], j
            if address not in remaining:
                reject("missing_component_id", site)
            local_id = remaining.pop(address)
            if not _local(local_id):
                reject("invalid_component_id", site)
            additions.append(dict(addLocal=original["guid"], localId=local_id))
            named = {fields[fid]["name"]: value for fid, value in source.items()}
            try:
                bound = catalog.validate_fields(type_name, named)
            except ValueError as exc:
                fid = getattr(exc, "stable_id", None)
                reject(getattr(exc, "code", "invalid_field"), site + ("fields", fid))
            for fid, value in bound.items():
                if not value.supplied and value.runtime != old_fields[fid]["default"]:
                    reject("default_mismatch", site + ("fields", fid))
            for fid in source:
                label = fields[fid]["name"]
                start, end = doc.spans[site + ("fields", fid)]
                tokens["children", i, "components", j, "fields", label] = raw[start:end]
                named[label] = None
            child["components"].append(dict(localId=local_id, type=type_name, fields=named))

    formatted = _format(converted)
    spans = parse(formatted).spans
    segments = []
    cursor = 0
    for path, token in tokens.items():
        start, end = spans[path]
        segments.extend((formatted[cursor:start], token))
        cursor = end
    segments.append(formatted[cursor:])
    return b"".join(segments)


def _check_files(old):
    """A conversion must not combine a later working tree with the frozen input."""
    seen = set()
    for name, raw in old.files.items():
        if not isinstance(name, str) or not isinstance(raw, bytes):
            raise ConversionError("invalid_input", str(name))
        _validate_rel_path(name.removesuffix(".meta"))
        target = old.root / name
        for part in name.split("/"):
            if (part.endswith((" ", ".")) or _DEVICE_STEM.fullmatch(part.partition(".")[0].rstrip(" ").upper())
                    or any(c in part for c in '<>?"*|')):
                raise ConversionError("invalid_input_path", name)
        if name.casefold() in seen or target.resolve() != target or target.read_bytes() != raw:
            raise ConversionError("stale_source", name)
        seen.add(name.casefold())
    if "types.json" in seen or "declarations" in old.project:
        raise ConversionError("occupied_declaration", "types.json")
    if old.files.get("assets.ids.json") != old.history:
        raise ConversionError("stale_source", "assets.ids.json")
    if (parse(old.files["nova.project.json"]).value != old.project or old.namespace != old.project["namespace"]
            or old.project.get("identityFiles") != ["assets.ids.json"]):
        raise ConversionError("stale_source", "nova.project.json")
    for name, raw in (*old.sources.items(), *old.metadata.items()):
        if old.files.get(name) != raw:
            raise ConversionError("stale_source", name)


def convert_v05(old, destination: Path, *, catalog, catalog_bytes: bytes,
                component_ids: dict[tuple[str, str, int], str], compare) -> Conversion:
    """Write only to a new directory. Caller holds exclusive output reservation.

    component_ids maps (project-relative file, LocalId, zero-based component
    position) in this particular frozen input to a caller-allocated LocalId.
    compare verifies the legacy readback and must return its comparison report.
    """
    destination = Path(destination)
    if destination.exists() or destination.is_symlink():
        raise FileExistsError(destination)
    destination = destination.resolve()
    if destination.is_relative_to(old.root.resolve()) or not destination.parent.is_dir():
        raise ConversionError("invalid_destination", str(destination))
    if sha256(catalog_bytes).hexdigest() != catalog.digest:
        raise ConversionError("catalog_digest_mismatch", "types.json")
    _check_files(old)
    selected = {item["guid"]: item["name"] for item in parse(catalog_bytes).value["types"]}
    remaining = dict(component_ids)
    for address in remaining:
        if (not isinstance(address, tuple) or len(address) != 3 or not isinstance(address[0], str)
                or not isinstance(address[1], str) or type(address[2]) is not int):
            raise ConversionError("invalid_component_address", str(address))
    additions = []
    sources = {name: _convert_source(name, old.sources[name], old.types, catalog, selected, remaining, additions)
               for name in sorted(old.sources)}
    if remaining:
        raise ConversionError("unused_component_id", str(next(iter(remaining))))
    history = old.history
    if additions:
        ledger = parse(history).value
        ledger["events"].extend(additions)
        history = _format(ledger)
    graph = build_graph(sources, old.metadata, history, catalog, old.namespace)
    report = compare(old, graph, history, component_ids)
    if not isinstance(report, dict) or not report:
        raise ConversionError("comparison_failed", "nova.project.json")
    project = dict(old.project, declarations=dict(path="types.json", version=catalog.version, sha256=catalog.digest))
    files = old.files | sources | {"types.json": catalog_bytes, "assets.ids.json": history,
                                   "nova.project.json": _format(project)}
    with TemporaryDirectory(dir=destination.parent, prefix=".convert-") as temporary:
        stage = Path(temporary) / "candidate"
        for name, data in files.items():
            file = stage / name
            file.parent.mkdir(exist_ok=True, parents=True)
            with file.open("xb") as stream:
                stream.write(data)
        _check_files(old)
        if destination.exists() or destination.is_symlink():
            raise FileExistsError(destination)
        os.rename(stage, destination)
    return Conversion(destination, graph, history, report)
