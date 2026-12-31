"""Resolve V05 and public component fields from one validated SourceIndex."""
from decimal import Decimal, InvalidOperation
import json
import struct

from .registry import CookError, MAX_DEPS
from .source_index import SourceIndex, _guid, _key, _local


_UINT64_MAX = "18446744073709551615"
_FLOAT32_MAX = 2**128 - 2**104


def _schema_error(code, **details):
    return CookError(code, path="nova.project.json", field="metadata.project", **details)


def _component_fields(guid, desc):
    if (not isinstance(desc, dict) or desc.get("guid") != guid or not isinstance(desc.get("fields"), list)
            or not isinstance(desc.get("provider"), str) or not isinstance(desc.get("name"), str)):
        raise _schema_error("invalid_description", typeGuid=guid)
    fields = {}
    for spec in desc["fields"]:
        if (not isinstance(spec, dict) or type(spec.get("id")) is not int or not 0 < spec["id"] < 2**64
                or spec.get("stableId") != str(spec["id"]) or not isinstance(spec.get("permissions"), list)
                or type(spec.get("required")) is not bool or spec.get("direction") != "inout"
                or spec.get("development") or spec.get("type") not in ("float32", "uint32", "Texture")):
            raise _schema_error("invalid_description", typeGuid=guid)
        fid = spec["stableId"]
        if fid in fields:
            raise _schema_error("duplicate_field", typeGuid=guid, stableFieldId=fid)
        if spec["type"] == "float32":
            bounds = spec.get("range")
            if (not isinstance(bounds, list) or len(bounds) != 2 or spec.get("finite") is not True
                    or not all(type(v) in (int, float) and abs(v) <= _FLOAT32_MAX for v in bounds)
                    or bounds[0] > bounds[1]):
                raise _schema_error("invalid_description", typeGuid=guid, stableFieldId=fid)
            if "sourceRange" in spec:
                # Parse once per field, without mutating the serializable build description.
                raw = spec["sourceRange"]
                if (not isinstance(raw, list) or len(raw) != 2
                        or not all(isinstance(v, str) for v in raw)):
                    raise _schema_error("invalid_description", typeGuid=guid, stableFieldId=fid)
                try:
                    limits = [Decimal(v) for v in raw]
                except InvalidOperation as exc:
                    raise _schema_error("invalid_description", typeGuid=guid, stableFieldId=fid) from exc
                if not all(v.is_finite() for v in limits) or limits[0] > limits[1]:
                    raise _schema_error("invalid_description", typeGuid=guid, stableFieldId=fid)
                spec = dict(spec, sourceRange=limits)
        fields[fid] = spec
    return {fid: f for fid, f in fields.items() if "prefab" in f["permissions"]}


class _Bindings:
    """Check the join between tool providers and public descriptions once per build."""

    def __init__(self, plan, descriptions, float32):
        self.float32 = float32
        if (not isinstance(plan, dict) or plan.get("target") != "tool"
                or not isinstance(plan.get("types"), list) or not isinstance(plan.get("modules"), list)
                or not all(isinstance(m, str) for m in plan["modules"])):
            raise CookError("invalid_tool_plan", path="nova.project.json", field="modules")
        if (not isinstance(descriptions, dict) or not isinstance(descriptions.get("types"), dict)
                or not isinstance(descriptions.get("resourceTypes"), dict)):
            raise _schema_error("invalid_description")
        self.modules = set(plan["modules"])
        self.resources = descriptions["resourceTypes"]
        self.providers = {}
        self.types = descriptions["types"]
        reserved = set()
        for spec in self.resources.values():
            if (not isinstance(spec, dict) or not isinstance(spec.get("typeGuid"), str)
                    or not isinstance(spec.get("module"), str) or not isinstance(spec.get("fields"), dict)):
                raise _schema_error("invalid_description")
            guid = spec["typeGuid"]
            if guid in reserved or guid in self.types:
                raise _schema_error("duplicate_type", typeGuid=guid)
            reserved.add(guid)
            for field in spec["fields"].values():
                if (not isinstance(field, dict) or not isinstance(field.get("stableFieldId"), str)
                        or field.get("target") not in ("Texture", "Prefab")
                        or type(field.get("requireLocal")) is not bool):
                    raise _schema_error("invalid_description", typeGuid=guid)
        for item in plan["types"]:
            if (not isinstance(item, dict)
                    or not all(isinstance(item.get(k), str) for k in ("guid", "module", "name"))):
                raise _schema_error("invalid_tool_plan")
            guid = item["guid"]
            if guid in reserved or guid in self.providers:
                raise _schema_error("duplicate_type", typeGuid=guid)
            self.providers[guid] = item
        self.fields = {guid: _component_fields(guid, desc) for guid, desc in self.types.items()}


def _error(code, site, **details):
    source = site["source"]
    guids = [source]
    if details.get("target"):
        guids.append(details["target"])
    return CookError(code, **site, **details, guids=guids)


def _check_local(value, site):
    try:
        _local(value, site["field"])
    except CookError as exc:
        raise _error("invalid_local_id", site, localId=value) from exc
    # 08 accepts unbounded decimal identities. The 04 and package boundary is uint64.
    if len(value) > 20 or (len(value) == 20 and value > _UINT64_MAX):
        raise _error("local_id_overflow", site, localId=value)


def _resolve(index, namespace, site, value, *, allow_local):
    if not isinstance(value, dict):
        raise _error("invalid_reference", site)
    keys = set(value)
    local = None
    if allow_local and "localId" in keys:
        keys.remove("localId")
        local = value["localId"]
        _check_local(local, site)
    if keys not in ({"guid"}, {"key"}):
        raise _error("invalid_reference", site)
    try:
        if "guid" in keys:
            return _guid(value["guid"], site["field"]), local
        name = _key(value["key"], namespace, site["field"])
    except CookError as exc:
        raise _error(exc.diagnostic["code"], site, value=value) from exc
    guid = index.keys.get(name)
    if guid is None:
        raise _error("missing_target", site, key=name)
    return guid, local


def _edge(index, references, site, target, local, expected):
    details = dict(target=target, localId=local, expectedType=expected)
    asset = index.assets.get(target)
    if asset is None:
        raise _error("missing_target", site, **details)
    if asset.kind != expected:
        raise _error("wrong_type", site, **details, actualType=asset.kind)
    if local is not None and local not in asset.local_ids:
        raise _error("missing_slice", site, **details)
    ref = references.pop((site["source"], site["field"]), None)
    if ref is None:
        raise _error("missing_reference", site, **details)
    if (target, local) != (ref.target, ref.local_id):
        raise _error("reference_mismatch", site, expectedTarget=ref.target,
                     expectedLocalId=ref.local_id, **details)
    # Source paths are diagnostics, never part of a logical edge.
    return {key: value for key, value in site.items() if key != "path"} | details


def _rounds_into_range(value, low, high):
    """Validation without the generator or source declaration, given public binary32 bounds."""
    if low <= value <= high:
        return True
    # Compare only the violated endpoint's rounding interval. Its midpoint
    # with the adjacent binary32 is exact in binary64, including subnormals.
    bound = low if value < low else high
    if not bound:
        return False  # Nonzero values that would round to zero are invalid.
    bits, = struct.unpack("<I", struct.pack("<f", abs(bound)))
    outward = (value > high) == (bound > 0)
    neighbor = bits + (1 if outward else -1)
    adjacent = (2**128 if neighbor == 0x7f800000
                else struct.unpack("<f", struct.pack("<I", neighbor))[0])
    midpoint = (abs(bound) + adjacent) / 2
    if bound < 0:
        midpoint = -midpoint
    if value == midpoint:
        return bits % 2 == 0
    return value > midpoint if value < low else value < midpoint


def _scalar(site, value, spec, float32):
    if spec["type"] == "uint32":
        if type(value) is not int:
            raise _error("invalid_field_value", site)
        if not 0 <= value < 2**32:
            raise _error("field_out_of_range", site, value=str(value))
        return value
    if type(value) not in (Decimal, int):
        raise _error("invalid_field_value", site)
    # Match metadata defaults: check decimal against decimal, binary32 against binary32.
    limits = spec.get("sourceRange")
    if limits is not None and not limits[0] <= value <= limits[1]:
        raise _error("field_out_of_range", site, value=str(value))
    low, high = spec["range"]
    if float32 is None:
        # Validation-only callers have no output. Half the smallest binary32
        # subnormal rounds to zero and is rejected by 04 for a nonzero input.
        if (value and Decimal(value).copy_abs() <= 2**-150) or not _rounds_into_range(value, low, high):
            raise _error("field_out_of_range", site, value=str(value))
        return value
    try:
        rounded = float32(value, site["field"])
    except (ValueError, InvalidOperation) as exc:
        raise _error("field_out_of_range", site, value=str(value)) from exc
    if not low <= rounded <= high:
        raise _error("field_out_of_range", site, value=str(value))
    return rounded


def _component(index, namespace, origin, component, exact, bindings, references, seen):
    if not isinstance(component, dict):
        raise _error("invalid_component", origin)
    guid = component.get("typeGuid")
    prefix = origin["field"]
    site = dict(origin, field=prefix + ".typeGuid", typeGuid=guid)
    desc = bindings.types.get(guid) if isinstance(guid, str) else None
    if desc is None:
        raise _error("missing_type", site)
    # NBL1 identifies components by node and type, with no instance ordinal.
    if guid in seen:
        raise _error("duplicate_component_type", site, firstField=seen[guid])
    seen[guid] = site["field"]
    provider = bindings.providers.get(guid)
    if (not provider or provider["name"] != desc["name"] or provider["module"] != desc["provider"]
            or desc["provider"] not in bindings.modules):
        raise _error("missing_provider", site, provider=desc["provider"])

    unknown = component.keys() - {"typeGuid", "fields"}
    if unknown:
        raise _error("invalid_field", dict(site, field=f"{prefix}.{min(unknown)}"))
    values = component.get("fields", {})
    if not isinstance(values, dict):
        raise _error("invalid_component", dict(site, field=prefix + ".fields"))
    fields = bindings.fields[guid]
    for fid in sorted(fields.keys() | values.keys()):
        slot = dict(site, field=f"{prefix}.fields.{fid}", stableFieldId=fid)
        if fid not in fields:
            raise _error("invalid_field", slot)
        spec = fields[fid]
        if fid not in values:
            if spec["required"]:
                raise _error("missing_field", slot)
            # Defaults are owned by the selected 04 description. Omission stays observable.
            continue
        if spec["type"] == "Texture":
            target, local = _resolve(index, namespace, slot, values[fid], allow_local=True)
            yield _edge(index, references, slot, target, local, spec["type"])
        else:
            values[fid] = _scalar(slot, exact["fields"][fid], spec, bindings.float32)


def _prefab(index, origin, rows, exact, fields, namespace, references, bindings):
    for pos, node in enumerate(rows):
        prefix = f"nodes[{pos}]"
        base = dict(origin, nodeLocalId=node["localId"])
        _check_local(node["localId"], dict(base, field=prefix + ".localId"))
        unknown = node.keys() - {"localId", "image", "prefab", "components"}
        if unknown:
            raise _error("invalid_field", dict(base, field=f"{prefix}.{min(unknown)}"))
        for name in ("image", "prefab"):
            if name not in node:
                continue
            site = dict(base, field=f"{prefix}.{name}")
            spec = fields.get(name)
            if not spec:
                raise _error("invalid_field", site)
            site["stableFieldId"] = spec["stableFieldId"]
            target, local = _resolve(index, namespace, site, node[name], allow_local=name == "image")
            if spec["requireLocal"] and local is None:
                raise _error("missing_slice", site, target=target)
            yield _edge(index, references, site, target, local, spec["target"])

        components = node.get("components", [])
        if not isinstance(components, list):
            raise _error("invalid_components", dict(base, field=prefix + ".components"))
        seen = {}
        for j, component in enumerate(components):
            location = dict(base, field=f"{prefix}.components[{j}]")
            yield from _component(index, namespace, location, component, exact[pos]["components"][j],
                                  bindings, references, seen)


def check_resources(index: SourceIndex, tool_plan: dict, descriptions: dict, *,
                    float32=None, normalized=None) -> list[dict]:
    """Validate selected importers and emit one strong edge per source field.

    tool_plan and descriptions come from the same 03/04 tool invocation. Asset
    bytes, identities and resolved references come exclusively from index. Pass
    the generator's float32 function when requesting normalized Prefab data.
    """
    bindings = _Bindings(tool_plan, descriptions, float32)
    pending = {}
    references = {(ref.source, ref.field): ref for ref in index.references}
    namespace = index.project.get("namespace")
    edges = []
    for guid in sorted(index.assets):
        asset = index.assets[guid]
        origin = dict(source=guid, path=asset.path, field="type")
        spec = bindings.resources.get(asset.kind)
        if not spec or asset.kind not in ("Texture", "Prefab"):
            raise _error("missing_type", origin, name=asset.kind)
        origin["typeGuid"] = spec["typeGuid"]
        if spec["module"] not in bindings.modules:
            raise _error("missing_provider", origin, provider=spec["module"])
        metadata = asset.metadata
        if asset.kind == "Texture":
            for pos, row in enumerate(metadata.get("import", {}).get("slices", [])):
                _check_local(row["localId"], dict(origin, field=f"import.slices[{pos}].localId"))
            continue
        rows = metadata.get("nodes", [])
        exact = []
        if any(row.get("components") for row in rows):
            # 08 has checked duplicate keys and JSON shape. Read *its frozen bytes*
            # to retain exact decimal values until the installed 04 conversion.
            try:
                exact = json.loads(asset.declaration, parse_float=Decimal)["nodes"]
            except (InvalidOperation, ValueError) as exc:
                raise _error("invalid_field_value", dict(origin, field="nodes")) from exc
            if normalized is not None:
                if not callable(float32):
                    raise _error("missing_converter", dict(origin, field="nodes"))
                pending[guid] = metadata
        owner = asset.key.split(":")[0] if asset.key else namespace
        start = len(edges)
        for edge in _prefab(index, origin, rows, exact, spec["fields"], owner, references, bindings):
            if len(edges) - start >= MAX_DEPS:
                site = dict(origin, field=edge["field"])
                raise _error("dependency_limit", site, limit=MAX_DEPS)
            edges.append(edge)
    if references:
        source, field = next(iter(references))
        raise CookError("unexpected_reference", path=index.assets[source].path, field=field, source=source)
    if normalized is not None:
        # Replace a reused output only after the whole project passes. Removed
        # components must not be supplied from a previous successful check.
        normalized.clear()
        normalized.update(pending)
    return edges
