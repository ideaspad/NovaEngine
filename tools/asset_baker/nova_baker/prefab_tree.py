"""PrefabTree (NPTR v1) expansion, nested includes, variant overrides, and binary codec.

Strictly follows docs/architecture/presentation/components.md.
"""
from __future__ import annotations

from dataclasses import dataclass
import math
import re
import struct
from typing import Any

from .catalog import format_guid, parse_guid_u64
from .registry import CookError, document

NPTR_MAGIC = b"NPTR"
NPTR_VERSION = 1
NPTR_HEADER_SIZE = 64
NPTR_NO_PARENT = 0xFFFFFFFF

HEADER_STRUCT = struct.Struct("<4sHHII12I")  # 64 bytes
SITE_STRUCT = struct.Struct("<QQ")  # 16 bytes
NODE_STRUCT = struct.Struct("<QQIIII6fII")  # 64 bytes
COMP_STRUCT = struct.Struct("<IIQQIIII")  # 40 bytes
FIELD_STRUCT = struct.Struct("<QHHIII")  # 24 bytes
REF_STRUCT = struct.Struct("<IIQQQ")  # 32 bytes

FIELD_TYPE_BOOL = 1
FIELD_TYPE_I64 = 2
FIELD_TYPE_F64 = 3
FIELD_TYPE_STRING = 4
FIELD_TYPE_VEC4 = 5
FIELD_TYPE_REF = 6
FIELD_TYPE_ASSET_REF = 7
VALID_FIELD_TYPES = frozenset({1, 2, 3, 4, 5, 6, 7})

NODE_FLAG_ACTIVE = 1 << 0
NODE_FLAG_VISIBLE = 1 << 1
NODE_VALID_FLAGS = NODE_FLAG_ACTIVE | NODE_FLAG_VISIBLE

COMP_FLAG_ENABLED = 1 << 0
COMP_VALID_FLAGS = COMP_FLAG_ENABLED

REF_DOMAIN_INTERNAL = 0
REF_DOMAIN_EXTERNAL = 1

MAX_PREFAB_NODES = 16_384
MAX_PREFAB_DEPTH = 64
MAX_SITE_CHAIN_LEN = 64
MAX_PREFAB_COMPONENTS = 65_536
MAX_PREFAB_FIELDS = 262_144
MAX_PREFAB_REFS = 262_144
MAX_VALUE_BLOB_BYTES = 16 * 1024 * 1024

_UUID_RE = re.compile(r"^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$")
_FIELD_ID_RE = re.compile(r"^[1-9][0-9]{0,19}$")
_IDENTITY_MATRIX = (1.0, 0.0, 0.0, 0.0, 1.0, 0.0)


def parse_uuid128(value: str, *, field: str = "uuid", **ctx) -> tuple[int, int]:
    """Parse a non-zero 128-bit UUID string into (high_u64, low_u64)."""
    if not isinstance(value, str) or not _UUID_RE.fullmatch(value):
        raise CookError("invalid_uuid", field=field, value=value, **ctx)
    raw_hex = value.replace("-", "").lower()
    hi = int(raw_hex[:16], 16)
    lo = int(raw_hex[16:], 16)
    if hi == 0 and lo == 0:
        raise CookError("zero_uuid", field=field, value=value, **ctx)
    return hi, lo


def format_uuid128(hi: int, lo: int) -> str:
    s = f"{hi:016x}{lo:016x}"
    return f"{s[0:8]}-{s[8:12]}-{s[12:16]}-{s[16:20]}-{s[20:32]}"


def _parse_field_id(key: str, **ctx) -> int:
    if not isinstance(key, str) or not _FIELD_ID_RE.fullmatch(key):
        raise CookError("invalid_field_id", fieldId=key, **ctx)
    val = int(key)
    if not 1 <= val <= 0xFFFFFFFFFFFFFFFF:
        raise CookError("invalid_field_id", fieldId=key, **ctx)
    return val


def _clean_f32(v: Any, field: str, **ctx) -> float:
    if isinstance(v, bool) or not isinstance(v, (int, float)):
        raise CookError("invalid_float", field=field, value=v, **ctx)
    try:
        f = float(v)
    except OverflowError as exc:
        raise CookError("non_finite_float", field=field, value=v, **ctx) from exc
    if not math.isfinite(f):
        raise CookError("non_finite_float", field=field, value=v, **ctx)
    try:
        f32 = struct.unpack("<f", struct.pack("<f", f))[0]
    except OverflowError as exc:
        raise CookError("non_finite_float", field=field, value=v, **ctx) from exc
    if not math.isfinite(f32):
        raise CookError("non_finite_float", field=field, value=v, **ctx)
    return 0.0 if f32 == 0.0 else f32


def _clean_f64(v: Any, field: str, **ctx) -> float:
    if isinstance(v, bool) or not isinstance(v, (int, float)):
        raise CookError("invalid_float", field=field, value=v, **ctx)
    try:
        f = float(v)
    except OverflowError as exc:
        raise CookError("non_finite_float", field=field, value=v, **ctx) from exc
    if not math.isfinite(f):
        raise CookError("non_finite_float", field=field, value=v, **ctx)
    return 0.0 if f == 0.0 else f


def _parse_matrix(raw: Any, **ctx) -> tuple[float, float, float, float, float, float]:
    if raw is None:
        return _IDENTITY_MATRIX
    if not isinstance(raw, list) or len(raw) != 6:
        raise CookError("invalid_matrix", value=raw, **ctx)
    return tuple(_clean_f32(v, f"matrix[{i}]", **ctx) for i, v in enumerate(raw))  # type: ignore[return-value]


def _parse_typed_value(raw: Any, site_prefix: tuple[tuple[int, int], ...], **ctx) -> tuple[int, Any]:
    """Parse a JSON field value into (value_type, normalized_value)."""
    if type(raw) is bool:
        return FIELD_TYPE_BOOL, raw
    if type(raw) is int:
        if not -(1 << 63) <= raw < (1 << 63):
            raise CookError("i64_out_of_range", value=raw, **ctx)
        return FIELD_TYPE_I64, raw
    if type(raw) is float:
        return FIELD_TYPE_F64, _clean_f64(raw, "field", **ctx)
    if type(raw) is str:
        if "\x00" in raw:
            raise CookError("nul_in_string", **ctx)
        return FIELD_TYPE_STRING, raw
    if isinstance(raw, list) and len(raw) == 4:
        return FIELD_TYPE_VEC4, tuple(_clean_f32(x, f"vec4[{i}]", **ctx) for i, x in enumerate(raw))
    if isinstance(raw, dict):
        if "local" in raw:
            if set(raw) - {"local", "component"}:
                raise CookError("invalid_ref_field", value=raw, **ctx)
            target_node = parse_uuid128(raw["local"], field="local", **ctx)
            comp_key = parse_guid_u64(raw["component"]) if "component" in raw and raw["component"] is not None else 0
            return FIELD_TYPE_REF, ("internal", site_prefix, target_node, comp_key)
        if "sites" in raw or "node" in raw:
            if "node" not in raw or (set(raw) - {"sites", "node", "component"}):
                raise CookError("invalid_ref_field", value=raw, **ctx)
            raw_sites = raw.get("sites", [])
            if not isinstance(raw_sites, list) or len(raw_sites) > MAX_SITE_CHAIN_LEN:
                raise CookError("invalid_ref_sites", **ctx)
            rel_sites = tuple(parse_uuid128(s, field="sites", **ctx) for s in raw_sites)
            target_node = parse_uuid128(raw["node"], field="node", **ctx)
            comp_key = parse_guid_u64(raw["component"]) if "component" in raw and raw["component"] is not None else 0
            return FIELD_TYPE_REF, ("internal", site_prefix + rel_sites, target_node, comp_key)
        if "external" in raw:
            if set(raw) - {"external", "component"}:
                raise CookError("invalid_ref_field", value=raw, **ctx)
            ext_uuid = parse_uuid128(raw["external"], field="external", **ctx)
            comp_key = parse_guid_u64(raw["component"]) if "component" in raw and raw["component"] is not None else 0
            return FIELD_TYPE_REF, ("external", ext_uuid, comp_key)
        if "asset" in raw:
            if set(raw) - {"asset", "variant"}:
                raise CookError("invalid_asset_ref", value=raw, **ctx)
            a_guid = parse_guid_u64(raw["asset"])
            a_var = raw.get("variant", 0)
            if isinstance(a_var, bool) or not isinstance(a_var, int) or not 0 <= a_var <= 0xFFFFFFFF:
                raise CookError("invalid_asset_ref_variant", variant=a_var, **ctx)
            return FIELD_TYPE_ASSET_REF, (a_guid, a_var)
        if set(raw) == {"f64"}:
            return FIELD_TYPE_F64, _clean_f64(raw["f64"], "f64", **ctx)
        if set(raw) == {"i64"}:
            v = raw["i64"]
            if type(v) is not int or not -(1 << 63) <= v < (1 << 63):
                raise CookError("i64_out_of_range", value=v, **ctx)
            return FIELD_TYPE_I64, v
    raise CookError("invalid_prefab_field_value", value=raw, **ctx)


def _prefix_ref_value(vtype: int, val: Any, site_prefix: tuple[tuple[int, int], ...]) -> Any:
    if vtype == FIELD_TYPE_REF and val[0] == "internal":
        _, sites, node_uuid, comp_key = val
        return ("internal", site_prefix + sites, node_uuid, comp_key)
    return val


@dataclass
class _ExpandedComp:
    key: int
    type_guid: int
    version: int
    enabled: bool
    fields: dict[int, tuple[int, Any]]  # field_id -> (value_type, value)
    author_order: int


@dataclass
class _ExpandedNode:
    site_chain: tuple[tuple[int, int], ...]
    node_uuid: tuple[int, int]
    parent_key: tuple[tuple[tuple[int, int], ...], tuple[int, int]] | None
    sibling_order: int
    matrix: tuple[float, float, float, float, float, float]
    active: bool
    visible: bool
    components: list[_ExpandedComp]

    @property
    def full_key(self) -> tuple[tuple[tuple[int, int], ...], tuple[int, int]]:
        return (self.site_chain, self.node_uuid)


def _parse_component(raw: dict, site_prefix: tuple[tuple[int, int], ...], author_order: int, **ctx) -> _ExpandedComp:
    allowed = {"key", "type", "version", "enabled", "fields"}
    if not isinstance(raw, dict) or (set(raw) - allowed):
        raise CookError("invalid_component", **ctx)
    comp_key = parse_guid_u64(raw.get("key"))
    type_guid = parse_guid_u64(raw.get("type"))
    version = raw.get("version")
    if isinstance(version, bool) or not isinstance(version, int) or not 1 <= version <= 0xFFFFFFFF:
        raise CookError("invalid_component_version", component=format_guid(comp_key), version=version, **ctx)
    enabled = raw.get("enabled", True)
    if not isinstance(enabled, bool):
        raise CookError("invalid_component_enabled", component=format_guid(comp_key), **ctx)
    raw_fields = raw.get("fields", {})
    if not isinstance(raw_fields, dict):
        raise CookError("invalid_component_fields", component=format_guid(comp_key), **ctx)
    fields: dict[int, tuple[int, Any]] = {}
    for fk, fv in raw_fields.items():
        fid = _parse_field_id(fk, component=format_guid(comp_key), **ctx)
        fields[fid] = _parse_typed_value(fv, site_prefix, component=format_guid(comp_key), fieldId=fid, **ctx)
    return _ExpandedComp(comp_key, type_guid, version, enabled, fields, author_order)


def _expand_prefab_doc(
    asset_guid: int,
    docs_by_guid: dict[int, dict],
    active_stack: list[int],
    *,
    base_depth: int = 0,
    include_depth: int = 0,
    memo: dict[int, tuple[dict[tuple[tuple[tuple[int, int], ...], tuple[int, int]], _ExpandedNode], set[tuple[int, int]]]] | None = None,
) -> tuple[dict[tuple[tuple[tuple[int, int], ...], tuple[int, int]], _ExpandedNode], set[tuple[int, int]]]:
    """Recursively expand a PrefabTree document, returning (nodes_by_full_key, prefab_asset_deps)."""
    if asset_guid in active_stack:
        cycle = [format_guid(g) for g in active_stack[active_stack.index(asset_guid):]] + [format_guid(asset_guid)]
        raise CookError("prefab_cycle", guids=cycle, chain=" -> ".join(cycle))
    ctx = {"asset": format_guid(asset_guid)}
    if include_depth > MAX_SITE_CHAIN_LEN:
        raise CookError("site_chain_limit", depth=include_depth, limit=MAX_SITE_CHAIN_LEN, **ctx)
    if base_depth > MAX_PREFAB_DEPTH:
        raise CookError("prefab_depth_limit", depth=base_depth, limit=MAX_PREFAB_DEPTH, **ctx)
    if memo is not None and asset_guid in memo:
        return memo[asset_guid]
    if asset_guid not in docs_by_guid:
        raise CookError("missing_prefab_dependency", guid=format_guid(asset_guid))

    doc = docs_by_guid[asset_guid]
    if not isinstance(doc, dict):
        raise CookError("prefab_invalid_document", **ctx)
    allowed_top = {"asset", "schema", "base", "nodes", "includes", "overrides"}
    if set(doc) - allowed_top:
        raise CookError("prefab_unknown_fields", fields=sorted(set(doc) - allowed_top), **ctx)
    declared_asset = parse_guid_u64(doc.get("asset"))
    if declared_asset != asset_guid:
        raise CookError("prefab_guid_mismatch", declared=format_guid(declared_asset), **ctx)
    if type(doc.get("schema")) is not int or doc.get("schema") != 1:
        raise CookError("prefab_unsupported_schema", schema=doc.get("schema"), **ctx)

    active_stack.append(asset_guid)
    direct_prefab_deps: set[tuple[int, int]] = set()
    nodes: dict[tuple[tuple[tuple[int, int], ...], tuple[int, int]], _ExpandedNode] = {}

    try:
        if "base" in doc and doc["base"] is not None:
            base_guid = parse_guid_u64(doc["base"])
            direct_prefab_deps.add((base_guid, 0))
            base_nodes, _ = _expand_prefab_doc(
                base_guid,
                docs_by_guid,
                active_stack,
                base_depth=base_depth + 1,
                include_depth=include_depth,
                memo=memo,
            )
            # Deep-clone base nodes so base cache/expansion is never mutated.
            for k, bn in base_nodes.items():
                cloned_comps = [
                    _ExpandedComp(c.key, c.type_guid, c.version, c.enabled, dict(c.fields), c.author_order)
                    for c in bn.components
                ]
                nodes[k] = _ExpandedNode(
                    bn.site_chain, bn.node_uuid, bn.parent_key, bn.sibling_order,
                    bn.matrix, bn.active, bn.visible, cloned_comps,
                )

        # Process local nodes declared in this prefab.
        raw_nodes = doc.get("nodes", [])
        if not isinstance(raw_nodes, list):
            raise CookError("prefab_invalid_nodes", **ctx)
        if not raw_nodes and doc.get("base") is None:
            raise CookError("prefab_empty_nodes", **ctx)

        allowed_node = {"id", "parent", "order", "matrix", "active", "visible", "components"}
        local_node_uuids: set[tuple[int, int]] = set()
        pending_parents: list[tuple[tuple[tuple[tuple[int, int], ...], tuple[int, int]], tuple[int, int] | None]] = []

        for n_idx, rn in enumerate(raw_nodes):
            if not isinstance(rn, dict) or (set(rn) - allowed_node):
                raise CookError("prefab_invalid_node", nodeIndex=n_idx, **ctx)
            nu = parse_uuid128(rn.get("id"), field="nodes.id", **ctx)
            if nu in local_node_uuids or ((), nu) in nodes:
                raise CookError("duplicate_node_uuid", node=format_uuid128(*nu), **ctx)
            local_node_uuids.add(nu)
            parent_uuid = parse_uuid128(rn["parent"], field="nodes.parent", **ctx) if rn.get("parent") is not None else None
            order = rn.get("order", 0)
            if isinstance(order, bool) or not isinstance(order, int) or not 0 <= order <= 0xFFFFFFFF:
                raise CookError("invalid_sibling_order", node=format_uuid128(*nu), order=order, **ctx)
            matrix = _parse_matrix(rn.get("matrix"), node=format_uuid128(*nu), **ctx)
            active = rn.get("active", True)
            visible = rn.get("visible", True)
            if not isinstance(active, bool) or not isinstance(visible, bool):
                raise CookError("invalid_node_flags", node=format_uuid128(*nu), **ctx)
            raw_comps = rn.get("components", [])
            if not isinstance(raw_comps, list):
                raise CookError("invalid_components", node=format_uuid128(*nu), **ctx)
            comps: list[_ExpandedComp] = []
            seen_comp_keys: set[int] = set()
            for c_idx, rc in enumerate(raw_comps):
                comp = _parse_component(rc, (), c_idx, node=format_uuid128(*nu), **ctx)
                if comp.key in seen_comp_keys:
                    raise CookError("duplicate_component_key", node=format_uuid128(*nu),
                                    component=format_guid(comp.key), **ctx)
                seen_comp_keys.add(comp.key)
                comps.append(comp)
            full_key = ((), nu)
            nodes[full_key] = _ExpandedNode((), nu, None, order, matrix, active, visible, comps)
            if len(nodes) > MAX_PREFAB_NODES:
                raise CookError("prefab_node_limit", limit=MAX_PREFAB_NODES, **ctx)
            pending_parents.append((full_key, parent_uuid))

        for full_key, p_uuid in pending_parents:
            if p_uuid is not None:
                p_key = ((), p_uuid)
                if p_key == full_key:
                    raise CookError("prefab_hierarchy_cycle", node=format_uuid128(*full_key[1]), **ctx)
                if p_key not in nodes:
                    raise CookError("missing_parent_node", node=format_uuid128(*full_key[1]),
                                    parent=format_uuid128(*p_uuid), **ctx)
                nodes[full_key].parent_key = p_key

        # Detect any cycle in the parent-pointer graph before expanding includes.
        parent_state: dict[tuple, int] = {}
        for k in nodes:
            if k in parent_state:
                continue
            walk: list[tuple] = []
            cur: tuple | None = k
            while cur is not None:
                st = parent_state.get(cur, 0)
                if st == 1:
                    raise CookError("prefab_hierarchy_cycle", node=format_uuid128(*cur[1]), **ctx)
                if st == 2:
                    break
                parent_state[cur] = 1
                walk.append(cur)
                cur = nodes[cur].parent_key if cur in nodes else None
            for w in walk:
                parent_state[w] = 2

        # Process nested includes.
        raw_includes = doc.get("includes", [])
        if not isinstance(raw_includes, list):
            raise CookError("prefab_invalid_includes", **ctx)
        seen_sites: set[tuple[int, int]] = set()
        allowed_inc = {"site", "parent", "order", "asset"}
        for i_idx, inc in enumerate(raw_includes):
            if not isinstance(inc, dict) or (set(inc) - allowed_inc):
                raise CookError("prefab_invalid_include", includeIndex=i_idx, **ctx)
            site_uuid = parse_uuid128(inc.get("site"), field="includes.site", **ctx)
            if site_uuid in seen_sites:
                raise CookError("duplicate_include_site", site=format_uuid128(*site_uuid), **ctx)
            seen_sites.add(site_uuid)
            parent_uuid = parse_uuid128(inc.get("parent"), field="includes.parent", **ctx)
            parent_key = ((), parent_uuid)
            if parent_key not in nodes:
                raise CookError("missing_include_parent", site=format_uuid128(*site_uuid),
                                parent=format_uuid128(*parent_uuid), **ctx)
            order = inc.get("order", 0)
            if isinstance(order, bool) or not isinstance(order, int) or not 0 <= order <= 0xFFFFFFFF:
                raise CookError("invalid_include_order", site=format_uuid128(*site_uuid), order=order, **ctx)
            inc_guid = parse_guid_u64(inc.get("asset"))
            direct_prefab_deps.add((inc_guid, 0))
            sub_nodes, _ = _expand_prefab_doc(
                inc_guid,
                docs_by_guid,
                active_stack,
                base_depth=base_depth,
                include_depth=include_depth + 1,
                memo=memo,
            )

            sub_roots = [k for k, sn in sub_nodes.items() if sn.parent_key is None]
            if len(sub_roots) != 1:
                raise CookError("included_prefab_multiple_roots", included=format_guid(inc_guid),
                                rootCount=len(sub_roots), **ctx)

            for sub_key, sn in sub_nodes.items():
                new_chain = (site_uuid,) + sn.site_chain
                if len(new_chain) > MAX_SITE_CHAIN_LEN:
                    raise CookError("site_chain_limit", limit=MAX_SITE_CHAIN_LEN, **ctx)
                new_key = (new_chain, sn.node_uuid)
                if new_key in nodes:
                    raise CookError("duplicate_expanded_node", site=format_uuid128(*site_uuid),
                                    node=format_uuid128(*sn.node_uuid), **ctx)
                if sn.parent_key is None:
                    new_parent = parent_key
                    new_order = order
                else:
                    new_parent = ((site_uuid,) + sn.parent_key[0], sn.parent_key[1])
                    new_order = sn.sibling_order
                new_comps = []
                for c in sn.components:
                    prefixed_fields = {
                        fid: (vt, _prefix_ref_value(vt, vv, (site_uuid,)))
                        for fid, (vt, vv) in c.fields.items()
                    }
                    new_comps.append(_ExpandedComp(c.key, c.type_guid, c.version, c.enabled,
                                                   prefixed_fields, c.author_order))
                nodes[new_key] = _ExpandedNode(
                    new_chain, sn.node_uuid, new_parent, new_order,
                    sn.matrix, sn.active, sn.visible, new_comps,
                )
                if len(nodes) > MAX_PREFAB_NODES:
                    raise CookError("prefab_node_limit", limit=MAX_PREFAB_NODES, **ctx)

        # Apply this layer's overrides: structural deletions/additions first, then field overrides.
        raw_overrides = doc.get("overrides", [])
        if not isinstance(raw_overrides, list):
            raise CookError("prefab_invalid_overrides", **ctx)

        structural_ops = []
        field_ops = []
        for ov_idx, ov in enumerate(raw_overrides):
            if not isinstance(ov, dict):
                raise CookError("invalid_override", index=ov_idx, **ctx)
            op = ov.get("op", "set")
            if op in ("remove_node", "remove_component", "add_component"):
                structural_ops.append((ov_idx, op, ov))
            elif op in ("set", "set_node", "set_enabled"):
                field_ops.append((ov_idx, op, ov))
            else:
                raise CookError("unknown_override_op", index=ov_idx, op=op, **ctx)

        removed_nodes: set[tuple[tuple[tuple[int, int], ...], tuple[int, int]]] = set()
        seen_struct_targets: set[tuple] = set()

        for ov_idx, op, ov in structural_ops:
            raw_sites = ov.get("sites", [])
            if not isinstance(raw_sites, list) or len(raw_sites) > MAX_SITE_CHAIN_LEN:
                raise CookError("invalid_override_sites", index=ov_idx, **ctx)
            sites = tuple(parse_uuid128(s, field="overrides.sites", **ctx) for s in raw_sites)
            nu = parse_uuid128(ov.get("node"), field="overrides.node", **ctx)
            target_key = (sites, nu)
            if op == "remove_node":
                if set(ov) - {"op", "sites", "node"}:
                    raise CookError("invalid_override_keys", index=ov_idx,
                                    fields=sorted(set(ov) - {"op", "sites", "node"}), **ctx)
                t_id = ("remove_node", target_key)
                if t_id in seen_struct_targets:
                    raise CookError("duplicate_override", index=ov_idx, op=op, **ctx)
                seen_struct_targets.add(t_id)
                if target_key not in nodes or target_key in removed_nodes:
                    raise CookError("override_missing_node", index=ov_idx, node=format_uuid128(*nu), **ctx)
                if nodes[target_key].parent_key is None:
                    raise CookError("cannot_remove_root", index=ov_idx, **ctx)
                # Remove entire subtree rooted at target_key.
                to_drop = [target_key]
                while to_drop:
                    cur = to_drop.pop()
                    if cur in removed_nodes:
                        continue
                    removed_nodes.add(cur)
                    for ck, cn in list(nodes.items()):
                        if cn.parent_key == cur:
                            to_drop.append(ck)
                for rk in removed_nodes:
                    nodes.pop(rk, None)
            elif op == "remove_component":
                if set(ov) - {"op", "sites", "node", "component"}:
                    raise CookError("invalid_override_keys", index=ov_idx,
                                    fields=sorted(set(ov) - {"op", "sites", "node", "component"}), **ctx)
                c_key = parse_guid_u64(ov.get("component"))
                t_id = ("remove_component", target_key, c_key)
                if t_id in seen_struct_targets:
                    raise CookError("duplicate_override", index=ov_idx, op=op, **ctx)
                seen_struct_targets.add(t_id)
                if target_key in removed_nodes or target_key not in nodes:
                    raise CookError("override_missing_node", index=ov_idx, node=format_uuid128(*nu), **ctx)
                node_obj = nodes[target_key]
                before = len(node_obj.components)
                node_obj.components = [c for c in node_obj.components if c.key != c_key]
                if len(node_obj.components) == before:
                    raise CookError("override_missing_component", index=ov_idx, component=format_guid(c_key), **ctx)
            elif op == "add_component":
                if set(ov) - {"op", "sites", "node", "component"}:
                    raise CookError("invalid_override_keys", index=ov_idx,
                                    fields=sorted(set(ov) - {"op", "sites", "node", "component"}), **ctx)
                if target_key in removed_nodes or target_key not in nodes:
                    raise CookError("override_missing_node", index=ov_idx, node=format_uuid128(*nu), **ctx)
                node_obj = nodes[target_key]
                comp_raw = ov.get("component")
                if not isinstance(comp_raw, dict):
                    raise CookError("invalid_override_component", index=ov_idx, **ctx)
                comp = _parse_component(comp_raw, (), len(node_obj.components), **ctx)
                t_id = ("add_component", target_key, comp.key)
                if t_id in seen_struct_targets or any(c.key == comp.key for c in node_obj.components):
                    raise CookError("duplicate_component_key", index=ov_idx, component=format_guid(comp.key), **ctx)
                seen_struct_targets.add(t_id)
                node_obj.components.append(comp)

        seen_field_targets: set[tuple] = set()
        for ov_idx, op, ov in field_ops:
            raw_sites = ov.get("sites", [])
            if not isinstance(raw_sites, list) or len(raw_sites) > MAX_SITE_CHAIN_LEN:
                raise CookError("invalid_override_sites", index=ov_idx, **ctx)
            sites = tuple(parse_uuid128(s, field="overrides.sites", **ctx) for s in raw_sites)
            nu = parse_uuid128(ov.get("node"), field="overrides.node", **ctx)
            target_key = (sites, nu)
            if target_key in removed_nodes:
                raise CookError("override_deleted_node", index=ov_idx, node=format_uuid128(*nu), **ctx)
            if target_key not in nodes:
                raise CookError("override_missing_node", index=ov_idx, node=format_uuid128(*nu), **ctx)
            node_obj = nodes[target_key]

            if op == "set_node":
                allowed_set_node = {"op", "sites", "node", "active", "visible", "matrix", "order"}
                if set(ov) - allowed_set_node:
                    raise CookError("invalid_override_keys", index=ov_idx,
                                    fields=sorted(set(ov) - allowed_set_node), **ctx)
                t_id = ("set_node", target_key)
                if t_id in seen_field_targets:
                    raise CookError("duplicate_override", index=ov_idx, op=op, **ctx)
                seen_field_targets.add(t_id)
                if "active" in ov:
                    if not isinstance(ov["active"], bool):
                        raise CookError("invalid_override_value", index=ov_idx, field="active", **ctx)
                    node_obj.active = ov["active"]
                if "visible" in ov:
                    if not isinstance(ov["visible"], bool):
                        raise CookError("invalid_override_value", index=ov_idx, field="visible", **ctx)
                    node_obj.visible = ov["visible"]
                if "matrix" in ov:
                    node_obj.matrix = _parse_matrix(ov["matrix"], index=ov_idx, **ctx)
                if "order" in ov:
                    if isinstance(ov["order"], bool) or not isinstance(ov["order"], int) or not 0 <= ov["order"] <= 0xFFFFFFFF:
                        raise CookError("invalid_override_value", index=ov_idx, field="order", **ctx)
                    node_obj.sibling_order = ov["order"]
            elif op == "set_enabled":
                if set(ov) - {"op", "sites", "node", "component", "enabled"}:
                    raise CookError("invalid_override_keys", index=ov_idx,
                                    fields=sorted(set(ov) - {"op", "sites", "node", "component", "enabled"}), **ctx)
                c_key = parse_guid_u64(ov.get("component"))
                t_id = ("set_enabled", target_key, c_key)
                if t_id in seen_field_targets:
                    raise CookError("duplicate_override", index=ov_idx, op=op, **ctx)
                seen_field_targets.add(t_id)
                if not isinstance(ov.get("enabled"), bool):
                    raise CookError("invalid_override_value", index=ov_idx, field="enabled", **ctx)
                comp = next((c for c in node_obj.components if c.key == c_key), None)
                if comp is None:
                    raise CookError("override_missing_component", index=ov_idx, component=format_guid(c_key), **ctx)
                comp.enabled = ov["enabled"]
            else:
                # op == "set"
                allowed_set = {"op", "sites", "node", "component", "type", "field", "value"}
                if set(ov) - allowed_set:
                    raise CookError("invalid_override_keys", index=ov_idx, fields=sorted(set(ov) - allowed_set), **ctx)
                c_key = parse_guid_u64(ov.get("component"))
                t_guid = parse_guid_u64(ov.get("type"))
                fid = _parse_field_id(ov.get("field"), index=ov_idx, **ctx)
                t_id = ("set", target_key, c_key, fid)
                if t_id in seen_field_targets:
                    raise CookError("duplicate_override", index=ov_idx, component=format_guid(c_key), fieldId=fid, **ctx)
                seen_field_targets.add(t_id)
                comp = next((c for c in node_obj.components if c.key == c_key), None)
                if comp is None:
                    raise CookError("override_missing_component", index=ov_idx, component=format_guid(c_key), **ctx)
                if comp.type_guid != t_guid:
                    raise CookError("override_type_mismatch", index=ov_idx, component=format_guid(c_key),
                                    expectedType=format_guid(comp.type_guid), actualType=format_guid(t_guid), **ctx)
                if fid not in comp.fields:
                    raise CookError("override_missing_field", index=ov_idx, component=format_guid(c_key),
                                    fieldId=fid, **ctx)
                if "value" not in ov:
                    raise CookError("override_missing_value", index=ov_idx, component=format_guid(c_key),
                                    fieldId=fid, **ctx)
                new_vt, new_vv = _parse_typed_value(ov["value"], (), index=ov_idx, component=format_guid(c_key),
                                                    fieldId=fid, **ctx)
                old_vt, _ = comp.fields[fid]
                if new_vt != old_vt:
                    raise CookError(
                        "override_field_type_mismatch",
                        index=ov_idx,
                        component=format_guid(c_key),
                        fieldId=fid,
                        expectedValueType=old_vt,
                        actualValueType=new_vt,
                        **ctx,
                    )
                comp.fields[fid] = (new_vt, new_vv)

        result = (nodes, direct_prefab_deps)
        if memo is not None:
            memo[asset_guid] = result
        return result
    finally:
        active_stack.pop()


@dataclass(frozen=True)
class PrefabTreeBakeResult:
    nptr_body: bytes
    node_count: int
    component_count: int
    field_count: int
    ref_count: int
    asset_dependencies: tuple[tuple[int, int], ...]  # Referenced asset (guid, variant) from fields + base/includes


def bake_prefab_tree(
    root_guid: int,
    docs_by_guid: dict[int, dict],
    *,
    include_source_prefab_deps: bool = False,
) -> PrefabTreeBakeResult:
    """Expand and encode a PrefabTree (NPTR v1) binary body."""
    root_guid = parse_guid_u64(root_guid)
    memo: dict[int, tuple[dict[tuple[tuple[tuple[int, int], ...], tuple[int, int]], _ExpandedNode], set[tuple[int, int]]]] = {}
    nodes_map, source_prefab_deps = _expand_prefab_doc(root_guid, docs_by_guid, [], memo=memo)
    ctx = {"asset": format_guid(root_guid)}
    if len(nodes_map) > MAX_PREFAB_NODES:
        raise CookError("prefab_node_limit", limit=MAX_PREFAB_NODES, **ctx)

    roots = [k for k, n in nodes_map.items() if n.parent_key is None]
    if len(roots) != 1:
        raise CookError("prefab_root_count", count=len(roots), **ctx)
    root_key = roots[0]

    # Build parent -> children adjacency list.
    children_map: dict[tuple, list[tuple]] = {k: [] for k in nodes_map}
    for k, n in nodes_map.items():
        if n.parent_key is not None:
            if n.parent_key not in children_map:
                raise CookError("dangling_parent", node=format_uuid128(*n.node_uuid), **ctx)
            children_map[n.parent_key].append(k)

    # Sort children deterministically by (sibling_order, site_chain, node_uuid).
    for k in children_map:
        children_map[k].sort(key=lambda ck: (nodes_map[ck].sibling_order, ck[0], ck[1]))

    # Pre-order DFS traversal with depth limit check.
    ordered_keys: list[tuple] = []
    stack: list[tuple[tuple, int]] = [(root_key, 0)]
    visited: set[tuple] = set()
    while stack:
        cur, depth = stack.pop()
        if cur in visited:
            raise CookError("prefab_hierarchy_cycle", **ctx)
        if depth > MAX_PREFAB_DEPTH:
            raise CookError("prefab_depth_limit", depth=depth, limit=MAX_PREFAB_DEPTH, **ctx)
        visited.add(cur)
        ordered_keys.append(cur)
        for child in reversed(children_map[cur]):
            stack.append((child, depth + 1))

    if len(ordered_keys) != len(nodes_map):
        raise CookError("prefab_disconnected_nodes", reached=len(ordered_keys), total=len(nodes_map), **ctx)

    key_to_node_idx = {k: idx for idx, k in enumerate(ordered_keys)}

    site_blob = bytearray()
    site_count = 0
    node_blob = bytearray()
    comp_blob = bytearray()
    field_blob = bytearray()
    ref_blob = bytearray()
    value_blob = bytearray()

    total_comps = 0
    total_fields = 0
    total_refs = 0
    asset_deps: set[tuple[int, int]] = set()
    if include_source_prefab_deps:
        asset_deps.update(source_prefab_deps)

    for node_idx, key in enumerate(ordered_keys):
        node = nodes_map[key]
        chain_len = len(node.site_chain)
        chain_start = site_count if chain_len > 0 else 0
        for s_hi, s_lo in node.site_chain:
            site_blob.extend(SITE_STRUCT.pack(s_hi, s_lo))
            site_count += 1

        parent_idx = NPTR_NO_PARENT if node.parent_key is None else key_to_node_idx[node.parent_key]
        if parent_idx != NPTR_NO_PARENT and parent_idx >= node_idx:
            raise CookError("prefab_parent_not_before_child", nodeIndex=node_idx, parentIndex=parent_idx, **ctx)
        n_flags = (NODE_FLAG_ACTIVE if node.active else 0) | (NODE_FLAG_VISIBLE if node.visible else 0)
        node_blob.extend(NODE_STRUCT.pack(
            node.node_uuid[0],
            node.node_uuid[1],
            chain_start,
            chain_len,
            parent_idx,
            node.sibling_order,
            *node.matrix,
            n_flags,
            0,
        ))

        for author_idx, comp in enumerate(node.components):
            total_comps += 1
            if total_comps > MAX_PREFAB_COMPONENTS:
                raise CookError("prefab_component_limit", limit=MAX_PREFAB_COMPONENTS, **ctx)
            field_start = total_fields
            sorted_fids = sorted(comp.fields.keys())
            for fid in sorted_fids:
                vtype, vval = comp.fields[fid]
                val_off = len(value_blob)
                if vtype == FIELD_TYPE_BOOL:
                    encoded = struct.pack("<B", 1 if vval else 0)
                elif vtype == FIELD_TYPE_I64:
                    encoded = struct.pack("<q", vval)
                elif vtype == FIELD_TYPE_F64:
                    encoded = struct.pack("<d", vval)
                elif vtype == FIELD_TYPE_STRING:
                    encoded = vval.encode("utf-8")
                elif vtype == FIELD_TYPE_VEC4:
                    encoded = struct.pack("<4f", *vval)
                elif vtype == FIELD_TYPE_REF:
                    ref_idx = total_refs
                    total_refs += 1
                    if total_refs > MAX_PREFAB_REFS:
                        raise CookError("prefab_ref_limit", limit=MAX_PREFAB_REFS, **ctx)
                    if vval[0] == "internal":
                        _, t_sites, t_node_uuid, t_comp_key = vval
                        t_key = (t_sites, t_node_uuid)
                        if t_key not in key_to_node_idx:
                            raise CookError(
                                "dangling_internal_ref",
                                component=format_guid(comp.key),
                                fieldId=fid,
                                targetNode=format_uuid128(*t_node_uuid),
                                **ctx,
                            )
                        t_node_idx = key_to_node_idx[t_key]
                        if t_comp_key != 0:
                            if not any(c.key == t_comp_key for c in nodes_map[t_key].components):
                                raise CookError(
                                    "dangling_internal_component_ref",
                                    component=format_guid(comp.key),
                                    fieldId=fid,
                                    targetComponent=format_guid(t_comp_key),
                                    **ctx,
                                )
                        ref_blob.extend(REF_STRUCT.pack(REF_DOMAIN_INTERNAL, t_node_idx, t_comp_key, 0, 0))
                    else:
                        _, ext_uuid, t_comp_key = vval
                        ref_blob.extend(REF_STRUCT.pack(
                            REF_DOMAIN_EXTERNAL, NPTR_NO_PARENT, t_comp_key, ext_uuid[0], ext_uuid[1]
                        ))
                    encoded = struct.pack("<I", ref_idx)
                elif vtype == FIELD_TYPE_ASSET_REF:
                    a_guid, a_var = vval
                    asset_deps.add((a_guid, a_var))
                    encoded = struct.pack("<QI", a_guid, a_var)
                else:
                    raise CookError("unknown_field_type", valueType=vtype, **ctx)

                if len(value_blob) + len(encoded) > MAX_VALUE_BLOB_BYTES:
                    raise CookError("prefab_value_blob_limit", limit=MAX_VALUE_BLOB_BYTES, **ctx)
                value_blob.extend(encoded)
                field_blob.extend(FIELD_STRUCT.pack(fid, vtype, 0, val_off, len(encoded), 0))
                total_fields += 1
                if total_fields > MAX_PREFAB_FIELDS:
                    raise CookError("prefab_field_limit", limit=MAX_PREFAB_FIELDS, **ctx)

            c_flags = COMP_FLAG_ENABLED if comp.enabled else 0
            comp_blob.extend(COMP_STRUCT.pack(
                node_idx,
                author_idx,
                comp.key,
                comp.type_guid,
                comp.version,
                c_flags,
                field_start,
                len(sorted_fids),
            ))

    site_off = NPTR_HEADER_SIZE
    node_off = site_off + len(site_blob)
    comp_off = node_off + len(node_blob)
    field_off = comp_off + len(comp_blob)
    ref_off = field_off + len(field_blob)
    val_off = ref_off + len(ref_blob)
    body_bytes = val_off + len(value_blob)

    header = HEADER_STRUCT.pack(
        NPTR_MAGIC,
        NPTR_VERSION,
        NPTR_HEADER_SIZE,
        body_bytes,
        0,
        site_off, site_count,
        node_off, len(ordered_keys),
        comp_off, total_comps,
        field_off, total_fields,
        ref_off, total_refs,
        val_off, len(value_blob),
    )
    body = bytes(header + site_blob + node_blob + comp_blob + field_blob + ref_blob + value_blob)
    return PrefabTreeBakeResult(
        nptr_body=body,
        node_count=len(ordered_keys),
        component_count=total_comps,
        field_count=total_fields,
        ref_count=total_refs,
        asset_dependencies=tuple(sorted(asset_deps)),
    )


def decode_and_validate_nptr(body: bytes) -> dict:
    """Strictly decode and validate an NPTR v1 PrefabTree body per components.md."""
    if not isinstance(body, (bytes, bytearray, memoryview)):
        raise CookError("nptr_invalid_buffer")
    if len(body) < NPTR_HEADER_SIZE:
        raise CookError("nptr_truncated_header", size=len(body))
    unpacked = HEADER_STRUCT.unpack_from(body, 0)
    magic, ver, hdr_len, total_len, reserved = unpacked[:5]
    if magic != NPTR_MAGIC:
        raise CookError("nptr_bad_magic", magic=magic.hex())
    if ver != NPTR_VERSION or hdr_len != NPTR_HEADER_SIZE or reserved != 0:
        raise CookError("nptr_invalid_header", version=ver, headerSize=hdr_len, reserved=reserved)
    if total_len != len(body):
        raise CookError("nptr_length_mismatch", declared=total_len, actual=len(body))

    sections = [
        ("sites", unpacked[5], unpacked[6], 16),
        ("nodes", unpacked[7], unpacked[8], 64),
        ("components", unpacked[9], unpacked[10], 40),
        ("fields", unpacked[11], unpacked[12], 24),
        ("refs", unpacked[13], unpacked[14], 32),
        ("values", unpacked[15], unpacked[16], 1),
    ]
    cursor = NPTR_HEADER_SIZE
    for name, off, cnt, stride in sections:
        if off != cursor or off > total_len or cnt > (total_len - off) // stride:
            raise CookError("nptr_section_bounds", section=name, offset=off, expectedOffset=cursor,
                            count=cnt, stride=stride, total=total_len)
        cursor = off + cnt * stride
    if cursor != total_len:
        raise CookError("nptr_trailing_bytes", consumed=cursor, total=total_len)

    site_off, site_cnt = unpacked[5], unpacked[6]
    node_off, node_cnt = unpacked[7], unpacked[8]
    comp_off, comp_cnt = unpacked[9], unpacked[10]
    field_off, field_cnt = unpacked[11], unpacked[12]
    ref_off, ref_cnt = unpacked[13], unpacked[14]
    val_off, val_cnt = unpacked[15], unpacked[16]

    if node_cnt == 0:
        raise CookError("nptr_empty_nodes")
    if node_cnt > MAX_PREFAB_NODES:
        raise CookError("prefab_node_limit", count=node_cnt, limit=MAX_PREFAB_NODES)
    if comp_cnt > MAX_PREFAB_COMPONENTS:
        raise CookError("prefab_component_limit", count=comp_cnt, limit=MAX_PREFAB_COMPONENTS)
    if field_cnt > MAX_PREFAB_FIELDS:
        raise CookError("prefab_field_limit", count=field_cnt, limit=MAX_PREFAB_FIELDS)
    if ref_cnt > MAX_PREFAB_REFS:
        raise CookError("prefab_ref_limit", count=ref_cnt, limit=MAX_PREFAB_REFS)
    if val_cnt > MAX_VALUE_BLOB_BYTES:
        raise CookError("prefab_value_blob_limit", count=val_cnt, limit=MAX_VALUE_BLOB_BYTES)

    sites = []
    for i in range(site_cnt):
        hi, lo = SITE_STRUCT.unpack_from(body, site_off + i * 16)
        if hi == 0 and lo == 0:
            raise CookError("nptr_zero_site_uuid", index=i)
        sites.append((hi, lo))

    nodes = []
    node_depths: list[int] = []
    seen_node_keys: set[tuple[tuple[tuple[int, int], ...], tuple[int, int]]] = set()
    root_count = 0
    consumed_sites = 0
    for i in range(node_cnt):
        (u_hi, u_lo, sc_start, sc_cnt, parent_idx, sib_order,
         m0, m1, m2, m3, m4, m5, flags, n_res) = NODE_STRUCT.unpack_from(body, node_off + i * 64)
        if (u_hi == 0 and u_lo == 0) or n_res != 0 or (flags & ~NODE_VALID_FLAGS):
            raise CookError("nptr_invalid_node", index=i)
        if not all(math.isfinite(m) for m in (m0, m1, m2, m3, m4, m5)):
            raise CookError("nptr_non_finite_matrix", index=i)
        if sc_cnt > MAX_SITE_CHAIN_LEN:
            raise CookError("site_chain_limit", index=i, count=sc_cnt, limit=MAX_SITE_CHAIN_LEN)
        if sc_cnt > 0:
            if sc_start != consumed_sites or sc_start + sc_cnt > site_cnt:
                raise CookError("nptr_site_span_invalid", index=i, start=sc_start, count=sc_cnt)
            consumed_sites += sc_cnt
        elif sc_start != 0 and sc_start != consumed_sites:
            raise CookError("nptr_site_span_invalid", index=i, start=sc_start, count=sc_cnt)
        if parent_idx == NPTR_NO_PARENT:
            root_count += 1
            depth = 0
        elif parent_idx >= i:
            raise CookError("nptr_forward_parent", index=i, parent=parent_idx)
        else:
            depth = node_depths[parent_idx] + 1
            if depth > MAX_PREFAB_DEPTH:
                raise CookError("prefab_depth_limit", index=i, depth=depth, limit=MAX_PREFAB_DEPTH)
        node_depths.append(depth)
        node_sites = tuple(sites[sc_start:sc_start + sc_cnt])
        node_key = (node_sites, (u_hi, u_lo))
        if node_key in seen_node_keys:
            raise CookError("nptr_duplicate_node_key", index=i, node=format_uuid128(u_hi, u_lo))
        seen_node_keys.add(node_key)
        nodes.append({
            "uuid": (u_hi, u_lo),
            "sites": node_sites,
            "parent": None if parent_idx == NPTR_NO_PARENT else parent_idx,
            "order": sib_order,
            "matrix": (m0, m1, m2, m3, m4, m5),
            "active": bool(flags & NODE_FLAG_ACTIVE),
            "visible": bool(flags & NODE_FLAG_VISIBLE),
        })
    if root_count != 1:
        raise CookError("nptr_root_count", count=root_count)
    if consumed_sites != site_cnt:
        raise CookError("nptr_unconsumed_sites", consumed=consumed_sites, total=site_cnt)

    refs = []
    for i in range(ref_cnt):
        dom, int_idx, c_key, ext_hi, ext_lo = REF_STRUCT.unpack_from(body, ref_off + i * 32)
        if dom == REF_DOMAIN_INTERNAL:
            if int_idx >= node_cnt or ext_hi != 0 or ext_lo != 0:
                raise CookError("nptr_invalid_internal_ref", index=i, targetNode=int_idx)
        elif dom == REF_DOMAIN_EXTERNAL:
            if int_idx != NPTR_NO_PARENT or (ext_hi == 0 and ext_lo == 0):
                raise CookError("nptr_invalid_external_ref", index=i)
        else:
            raise CookError("nptr_unknown_ref_domain", index=i, domain=dom)
        refs.append({"domain": dom, "node": int_idx, "component": c_key, "external_uuid": (ext_hi, ext_lo)})

    fields = []
    val_cursor = 0
    for i in range(field_cnt):
        fid, vtype, r1, v_off, v_len, r2 = FIELD_STRUCT.unpack_from(body, field_off + i * 24)
        if fid == 0 or vtype not in VALID_FIELD_TYPES or r1 != 0 or r2 != 0:
            raise CookError("nptr_invalid_field", index=i, fieldId=fid, valueType=vtype)
        if v_off != val_cursor or v_off > val_cnt or v_len > val_cnt - v_off:
            raise CookError("nptr_field_value_oob", index=i, offset=v_off, length=v_len)
        raw_v = body[val_off + v_off:val_off + v_off + v_len]
        val_cursor += v_len
        if vtype == FIELD_TYPE_BOOL:
            if v_len != 1 or raw_v[0] not in (0, 1):
                raise CookError("nptr_invalid_bool", index=i)
            parsed: Any = bool(raw_v[0])
        elif vtype == FIELD_TYPE_I64:
            if v_len != 8:
                raise CookError("nptr_invalid_i64", index=i)
            parsed = struct.unpack("<q", raw_v)[0]
        elif vtype == FIELD_TYPE_F64:
            if v_len != 8:
                raise CookError("nptr_invalid_f64", index=i)
            parsed = struct.unpack("<d", raw_v)[0]
            if not math.isfinite(parsed):
                raise CookError("nptr_non_finite_f64", index=i)
        elif vtype == FIELD_TYPE_STRING:
            try:
                parsed = bytes(raw_v).decode("utf-8")
            except UnicodeDecodeError as exc:
                raise CookError("nptr_invalid_utf8", index=i) from exc
            if "\x00" in parsed:
                raise CookError("nptr_nul_in_string", index=i)
        elif vtype == FIELD_TYPE_VEC4:
            if v_len != 16:
                raise CookError("nptr_invalid_vec4", index=i)
            parsed = struct.unpack("<4f", raw_v)
            if not all(math.isfinite(x) for x in parsed):
                raise CookError("nptr_non_finite_vec4", index=i)
        elif vtype == FIELD_TYPE_REF:
            if v_len != 4:
                raise CookError("nptr_invalid_ref_index", index=i)
            (ri,) = struct.unpack("<I", raw_v)
            if ri >= ref_cnt:
                raise CookError("nptr_ref_index_oob", index=i, refIndex=ri, refCount=ref_cnt)
            parsed = ri
        else:  # FIELD_TYPE_ASSET_REF
            if v_len != 12:
                raise CookError("nptr_invalid_asset_ref", index=i)
            ag, av = struct.unpack("<QI", raw_v)
            if ag == 0:
                raise CookError("nptr_zero_asset_ref", index=i)
            parsed = (ag, av)
        fields.append({"id": fid, "type": vtype, "value": parsed})

    if val_cursor != val_cnt:
        raise CookError("nptr_unconsumed_values", consumed=val_cursor, total=val_cnt)

    components = []
    field_cursor = 0
    keys_per_node: list[set[int]] = [set() for _ in range(node_cnt)]
    for i in range(comp_cnt):
        n_idx, auth_ord, c_key, t_guid, schema_v, c_flags, f_start, f_cnt = COMP_STRUCT.unpack_from(
            body, comp_off + i * 40
        )
        if n_idx >= node_cnt or c_key == 0 or t_guid == 0 or schema_v == 0 or (c_flags & ~COMP_VALID_FLAGS):
            raise CookError("nptr_invalid_component", index=i)
        if c_key in keys_per_node[n_idx]:
            raise CookError("nptr_duplicate_component_key", index=i, nodeIndex=n_idx, component=format_guid(c_key))
        keys_per_node[n_idx].add(c_key)
        if f_start != field_cursor or f_start + f_cnt > field_cnt:
            raise CookError("nptr_component_field_span", index=i, start=f_start, count=f_cnt)
        prev_fid = 0
        for fi in range(f_start, f_start + f_cnt):
            if fields[fi]["id"] <= prev_fid:
                raise CookError("nptr_unsorted_fields", componentIndex=i, fieldIndex=fi)
            prev_fid = fields[fi]["id"]
        field_cursor += f_cnt
        components.append({
            "node": n_idx,
            "author_order": auth_ord,
            "key": c_key,
            "type": t_guid,
            "version": schema_v,
            "enabled": bool(c_flags & COMP_FLAG_ENABLED),
            "fields": fields[f_start:f_start + f_cnt],
        })
    if field_cursor != field_cnt:
        raise CookError("nptr_unconsumed_fields", consumed=field_cursor, total=field_cnt)

    for ri, ref in enumerate(refs):
        if ref["domain"] == REF_DOMAIN_INTERNAL and ref["component"] != 0:
            if ref["component"] not in keys_per_node[ref["node"]]:
                raise CookError(
                    "nptr_dangling_internal_component_ref",
                    index=ri,
                    targetNode=ref["node"],
                    targetComponent=format_guid(ref["component"]),
                )

    return {"nodes": nodes, "components": components, "refs": refs}


def mix64_v1(x: int) -> int:
    """SplitMix64 finalizer matching engine/foundation/hash/hash.hpp Mix64."""
    x &= 0xFFFFFFFFFFFFFFFF
    x = ((x ^ (x >> 30)) * 0xBF58476D1CE4E5B9) & 0xFFFFFFFFFFFFFFFF
    x = ((x ^ (x >> 27)) * 0x94D049BB133111EB) & 0xFFFFFFFFFFFFFFFF
    return (x ^ (x >> 31)) & 0xFFFFFFFFFFFFFFFF


def derive_instance_uuid(
    uuid_salt: int,
    instance_id: int,
    root_asset_guid: int,
    site_chain: list[tuple[int, int]] | tuple[tuple[int, int], ...],
    node_uuid: tuple[int, int],
) -> tuple[int, int]:
    """Derive deterministic EntityUUID (high, low) per components.md §UUID 推演与引用回填."""
    words = [uuid_salt, instance_id, root_asset_guid, len(site_chain)]
    for s_hi, s_lo in site_chain:
        words.append(s_hi)
        words.append(s_lo)
    words.append(node_uuid[0])
    words.append(node_uuid[1])

    h = 0x50544631
    l = 0x4E4F5641
    for word in words:
        w = word & 0xFFFFFFFFFFFFFFFF
        h = mix64_v1(h ^ w)
        l = mix64_v1((l + w + h) & 0xFFFFFFFFFFFFFFFF)
    return h, l


def prefab_tree_asset(asset, assets) -> PrefabTreeBakeResult:
    """Bake a PrefabTree Asset from the registry Asset map."""
    docs: dict[int, dict] = {}
    for g_hex, a in assets.items():
        if a.kind == "PrefabTree":
            docs[parse_guid_u64(g_hex)] = document(a.data, a.name)
    return bake_prefab_tree(parse_guid_u64(asset.id), docs)
