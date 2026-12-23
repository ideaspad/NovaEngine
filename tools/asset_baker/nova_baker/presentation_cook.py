"""Unified Presentation Asset Catalog (NPAC v1) deterministic cooker.

Coordinates Texture (NRG1), Atlas (NAT2), SpriteMap (NSM1+NAT2), PrefabTree (NPTR),
Material (NMT1), Effect (NEF1 via P12 native host hook), Mesh, and Spine (gated)
into an atomically published NPAC/NBL1 bundle with closure-keyed rebuild caching
and mandatory readback verification before activation.
"""
from __future__ import annotations

from dataclasses import dataclass
import hashlib
import heapq
import json
import os
from pathlib import Path
import struct
import tempfile
from typing import Iterable

from .atlas import atlas as legacy_atlas, texture as cook_texture
from .catalog import (
    DEFAULT_BODY_VERSION,
    KIND_ATLAS,
    KIND_EFFECT,
    KIND_MATERIAL,
    KIND_MESH,
    KIND_PREFAB_TREE,
    KIND_SPINE,
    KIND_SPRITE_MAP,
    KIND_TEXTURE,
    NAME_TO_CATALOG_KIND,
    NBL1_KINDS,
    NPAC_MAJOR,
    NPAC_MINOR,
    CatalogInput,
    DecodedCatalog,
    decode_and_validate_catalog,
    encode_catalog,
    format_guid,
    parse_guid_u64,
    unwrap_nbl1,
    wrap_nbl1,
)
from .effect_hook import (
    EffectCompilerTool,
    EffectScanResult,
    compile_effect_source,
    effect_cli_mode,
    scan_effect_source,
    validate_nef1_envelope,
    verify_catalog_readback,
)
from .material import bake_material, decode_and_validate_nmt1
from .prefab_tree import bake_prefab_tree, decode_and_validate_nptr
from .registry import (
    MAX_FILE_BYTES,
    MAX_MANIFEST_BYTES,
    TARGETS,
    Asset,
    CookError,
    atomic_write,
    canonical,
    digest,
    document,
    scan,
)
from .sprite_map import bake_sprite_map, decode_and_validate_nsm1, validate_nat2

PRESENTATION_BAKER_VERSION = "nova-presentation-baker-1"
CATALOG_PROTOCOL_VERSION = 1
MIN_READER_VERSION = 1

PRESENTATION_ASSET_KINDS = frozenset(NAME_TO_CATALOG_KIND.keys())


@dataclass(frozen=True)
class PresentationCookReport:
    manifest: dict
    catalog_path: Path
    payload_path: Path
    manifest_path: Path
    catalog_sha256: str
    payload_sha256: str
    closure_digests: dict[tuple[int, int], str]
    rebuilt: tuple[str, ...]
    hits: tuple[str, ...]
    decoded: DecodedCatalog


def _validate_nrg1(data: bytes, guid_hex: str) -> None:
    if len(data) < 8 or data[:4] != b"NRG1":
        raise CookError("corrupt_nrg1_payload", guid=guid_hex, size=len(data))
    w, h = struct.unpack_from("<HH", data, 4)
    if w == 0 or h == 0 or len(data) != 8 + w * h * 4:
        raise CookError("corrupt_nrg1_payload", guid=guid_hex, width=w, height=h, size=len(data))


def _validate_record_body(kind: int, payload: bytes, guid_hex: str, *, nat2_lookup=None) -> None:
    """Validate structural integrity of a single catalog payload before activation."""
    if kind == KIND_TEXTURE:
        _validate_nrg1(payload, guid_hex)
    elif kind == KIND_ATLAS:
        validate_nat2(payload)
    elif kind == KIND_SPRITE_MAP:
        body = unwrap_nbl1(payload, guid_hex=guid_hex)
        info = decode_and_validate_nsm1(body)
        if nat2_lookup is not None and info["atlas_guid"] != 0:
            nat2_bytes = nat2_lookup(info["atlas_guid"])
            decode_and_validate_nsm1(body, nat2_bytes)
    elif kind == KIND_PREFAB_TREE:
        body = unwrap_nbl1(payload, guid_hex=guid_hex)
        decode_and_validate_nptr(body)
    elif kind == KIND_MATERIAL:
        body = unwrap_nbl1(payload, guid_hex=guid_hex)
        decode_and_validate_nmt1(body)
    elif kind == KIND_EFFECT:
        body = unwrap_nbl1(payload, guid_hex=guid_hex)
        validate_nef1_envelope(body)
    elif kind in (KIND_MESH, KIND_SPINE):
        body = unwrap_nbl1(payload, guid_hex=guid_hex)
        if not body:
            raise CookError("empty_payload_body", guid=guid_hex, kind=kind)
    else:
        raise CookError("unknown_catalog_kind", guid=guid_hex, kind=kind)


def validate_catalog_deep(catalog_bytes: bytes, payload_blob: bytes, *, allow_empty: bool = False) -> DecodedCatalog:
    """Full structural readback: NPAC envelope + every record's module body + cross-checks."""
    decoded = decode_and_validate_catalog(catalog_bytes, payload_blob, allow_empty=allow_empty)
    by_idx = decoded.records

    for rec in decoded.records:
        raw = decoded.payload_for(rec, payload_blob)

        def _lookup_nat2(atlas_guid_u64: int) -> bytes:
            dep_key = (atlas_guid_u64, rec.variant)
            target = decoded.by_key.get(dep_key)
            if target is None or target.kind != KIND_ATLAS or target.index not in rec.dependencies:
                raise CookError(
                    "spritemap_missing_nat2_edge",
                    guid=rec.guid_hex,
                    atlasGuid=format_guid(atlas_guid_u64),
                    variant=rec.variant,
                )
            return decoded.payload_for(target, payload_blob)

        _validate_record_body(rec.kind, raw, rec.guid_hex, nat2_lookup=_lookup_nat2)

        # Cross-check declared NPAC dependency edge set against body references for Effect/SpriteMap/Material.
        if rec.kind == KIND_EFFECT:
            eff_info = validate_nef1_envelope(decoded.body_for(rec, payload_blob))
            body_deps = {(dg, dv, dk) for dg, dv, dk in eff_info["dependencies"]}
            edge_deps = {(by_idx[di].guid, by_idx[di].variant, by_idx[di].kind) for di in rec.dependencies}
            if body_deps != edge_deps:
                raise CookError(
                    "effect_catalog_edge_mismatch",
                    guid=rec.guid_hex,
                    bodyDeps=sorted((format_guid(g), v, k) for g, v, k in body_deps),
                    edgeDeps=sorted((format_guid(g), v, k) for g, v, k in edge_deps),
                )
        elif rec.kind == KIND_SPRITE_MAP:
            sm_info = decode_and_validate_nsm1(decoded.body_for(rec, payload_blob))
            nat2_edges = [by_idx[di] for di in rec.dependencies if by_idx[di].kind == KIND_ATLAS]
            if sm_info["atlas_guid"] == 0:
                if nat2_edges:
                    raise CookError("transparent_spritemap_has_nat2_edge", guid=rec.guid_hex)
            else:
                if len(nat2_edges) != 1 or nat2_edges[0].guid != sm_info["atlas_guid"]:
                    raise CookError("spritemap_nat2_edge_mismatch", guid=rec.guid_hex)
        elif rec.kind == KIND_MATERIAL:
            mat_info = decode_and_validate_nmt1(decoded.body_for(rec, payload_blob))
            body_deps = {(dg, dv) for dg, dv, _ in mat_info["dependencies"]}
            edge_deps = {(by_idx[di].guid, by_idx[di].variant) for di in rec.dependencies}
            if not body_deps.issubset(edge_deps):
                raise CookError(
                    "material_missing_catalog_edge",
                    guid=rec.guid_hex,
                    missing=sorted((format_guid(g), v) for g, v in body_deps - edge_deps),
                )
    return decoded


def _read_cache_blob(cache_file: Path, cache_key: str) -> bytes | None:
    if not cache_file.is_file() or cache_file.is_symlink():
        return None
    try:
        with cache_file.open("rb") as stream:
            size = os.fstat(stream.fileno()).st_size
            if size <= 32 or size > MAX_FILE_BYTES + 32:
                return None
            raw = stream.read(size + 1)
    except OSError:
        return None
    if len(raw) != size or len(raw) <= 32:
        return None
    expected_mac = hashlib.sha256(cache_key.encode("utf-8") + raw[32:]).digest()
    if expected_mac != raw[:32]:
        return None
    return raw[32:]


def _write_cache_blob(cache_file: Path, cache_key: str, payload: bytes) -> None:
    mac = hashlib.sha256(cache_key.encode("utf-8") + payload).digest()
    atomic_write(cache_file, mac + payload)


def _load_version_store(path: Path) -> dict[str, dict]:
    if not path.is_file():
        return {}
    try:
        obj = document(path.read_bytes(), str(path))
    except (CookError, OSError):
        return {}
    return obj if isinstance(obj, dict) else {}


def _next_content_version(store: dict[str, dict], key_str: str, fingerprint: str) -> int:
    prev = store.get(key_str)
    if isinstance(prev, dict) and prev.get("fingerprint") == fingerprint:
        ver = prev.get("contentVersion", 1)
        if isinstance(ver, int) and ver >= 1:
            return ver
    if isinstance(prev, dict) and isinstance(prev.get("contentVersion"), int) and prev["contentVersion"] >= 1:
        ver = prev["contentVersion"] + 1
    else:
        ver = 1
    store[key_str] = {"fingerprint": fingerprint, "contentVersion": ver}
    return ver


def _collect_prefab_source_closure(
    root_guid: int,
    prefab_docs: dict[int, tuple[dict, bytes]],
    visited: set[int] | None = None,
) -> list[tuple[int, str]]:
    """Collect deterministic (guid, raw_sha256) pairs of all transitive PrefabTree source docs."""
    if visited is None:
        visited = set()
    if root_guid in visited or root_guid not in prefab_docs:
        return []
    visited.add(root_guid)
    doc, raw_bytes = prefab_docs[root_guid]
    out = [(root_guid, digest(raw_bytes))]
    if "base" in doc and doc["base"] is not None:
        out.extend(_collect_prefab_source_closure(parse_guid_u64(doc["base"]), prefab_docs, visited))
    for inc in doc.get("includes", []):
        if isinstance(inc, dict) and "asset" in inc:
            out.extend(_collect_prefab_source_closure(parse_guid_u64(inc["asset"]), prefab_docs, visited))
    out.sort(key=lambda item: item[0])
    return out


def _compute_single_closure_digest(
    guid_u64: int,
    variant: int,
    kind: int,
    body_version: int,
    content_version: int,
    payload: bytes,
    dep_keys_sorted: list[tuple[int, int]],
    closure_by_key: dict[tuple[int, int], bytes],
) -> bytes:
    """Compute NPAC-closure-v1 digest for a single cooked record."""
    h = hashlib.sha256()
    h.update(b"NPAC-closure-v1")
    h.update(struct.pack("<QIHHQ", guid_u64, variant, kind, body_version, content_version))
    h.update(hashlib.sha256(payload).digest())
    h.update(struct.pack("<I", len(dep_keys_sorted)))
    for dk in dep_keys_sorted:
        h.update(closure_by_key[dk])
    return h.digest()


def _topo_order_keys(keys: Iterable[tuple[int, int]], deps_map: dict[tuple[int, int], set[tuple[int, int]]]) -> list[tuple[int, int]]:
    key_list = sorted(set(keys))
    remaining = {k: len(deps_map.get(k, set())) for k in key_list}
    users: dict[tuple[int, int], list[tuple[int, int]]] = {k: [] for k in key_list}
    for k in key_list:
        for d in deps_map.get(k, set()):
            if d not in users:
                raise CookError("missing_dependency", guid=format_guid(k[0]), variant=k[1],
                                dependencyGuid=format_guid(d[0]), dependencyVariant=d[1])
            users[d].append(k)
    heap = [k for k in key_list if remaining[k] == 0]
    heapq.heapify(heap)
    order: list[tuple[int, int]] = []
    while heap:
        cur = heapq.heappop(heap)
        order.append(cur)
        for u in users[cur]:
            remaining[u] -= 1
            if remaining[u] == 0:
                heapq.heappush(heap, u)
    if len(order) != len(key_list):
        unresolved = sorted(k for k in key_list if remaining[k] > 0)
        raise CookError(
            "dependency_cycle",
            guids=[format_guid(k[0]) for k in unresolved],
            chain=" -> ".join(format_guid(k[0]) for k in unresolved),
        )
    return order


def cook_presentation(
    source: Path | str,
    output: Path | str,
    cache: Path | str,
    profile: str,
    *,
    variant: int = 0,
    quality_tier: int = 0,
    roots: Iterable[str | int | tuple[str | int, int]] | None = None,
    effect_tool: EffectCompilerTool | None = None,
    shader_reflection: dict | None = None,
    target_capabilities: dict | None = None,
    effect_limits: dict | None = None,
    shader_package_digest: str = "",
    allow_spine: bool = False,
    allow_empty: bool = False,
    clean: bool = False,
    verify_native_readback: bool = True,
    fail_last: bool = False,
    version: str = PRESENTATION_BAKER_VERSION,
    work_root: Path | str | None = None,
) -> PresentationCookReport:
    """Cook presentation assets into an atomically published NPAC/NBL1 catalog."""
    source_dir, output_dir, cache_dir = (Path(p).resolve() for p in (source, output, cache))
    if profile not in TARGETS or not version:
        raise CookError("bad_target", profile=profile)
    if isinstance(variant, bool) or not isinstance(variant, int) or not 0 <= variant <= 0xFFFFFFFF:
        raise CookError("invalid_variant", variant=variant)
    if isinstance(quality_tier, bool) or not isinstance(quality_tier, int) or not 0 <= quality_tier <= 3:
        raise CookError("invalid_quality_tier", qualityTier=quality_tier)
    if any(a.is_relative_to(b) or b.is_relative_to(a)
           for a, b in ((source_dir, output_dir), (source_dir, cache_dir), (cache_dir, output_dir))):
        raise CookError("overlapping_directories")

    refl = shader_reflection if shader_reflection is not None else {}
    caps = target_capabilities if target_capabilities is not None else {"profile": profile}
    limits = effect_limits if effect_limits is not None else {"maxParentEventsPerStep": 64}
    refl_digest = digest(canonical(refl))
    caps_digest = digest(canonical(caps))
    limits_digest = digest(canonical(limits))

    hook_work_root = Path(work_root).resolve() if work_root is not None else (cache_dir / "work")
    cache_dir.mkdir(parents=True, exist_ok=True)
    output_dir.mkdir(parents=True, exist_ok=True)

    # Scan registered assets (or handle explicit empty catalog).
    try:
        all_assets = scan(source_dir)
    except CookError as exc:
        if exc.diagnostic.get("code") == "empty_registry" and allow_empty:
            all_assets = {}
        else:
            raise

    # Filter to presentation catalog kinds.
    pres_assets: dict[int, Asset] = {}
    for g_hex, asset in all_assets.items():
        if asset.kind not in PRESENTATION_ASSET_KINDS:
            continue
        if asset.kind == "Spine" and not allow_spine:
            raise CookError("spine_extension_disabled", guid=g_hex, path=asset.name)
        pres_assets[parse_guid_u64(g_hex)] = asset

    if not pres_assets:
        if not allow_empty:
            raise CookError("empty_catalog", root=str(source_dir))
        cat_bytes, pay_bytes, _ = encode_catalog([], [], allow_empty=True)
        decoded = validate_catalog_deep(cat_bytes, pay_bytes, allow_empty=True)
        manifest = {
            "buildId": digest(cat_bytes + pay_bytes)[:16],
            "catalog": {"bytes": len(cat_bytes), "path": "catalog.npac", "sha256": digest(cat_bytes)},
            "catalogProtocolVersion": CATALOG_PROTOCOL_VERSION,
            "enabled": False,
            "minReaderVersion": MIN_READER_VERSION,
            "payload": {"bytes": 0, "path": "payloads.nbl", "sha256": digest(pay_bytes)},
            "profile": profile,
            "qualityTier": quality_tier,
            "records": [],
            "roots": [],
            "shaderPackageDigest": shader_package_digest or refl_digest,
            "toolVersion": version,
        }
        encoded_manifest = canonical(manifest) + b"\n"
        with tempfile.TemporaryDirectory(prefix=".pres-staging-", dir=output_dir) as tmp:
            st = Path(tmp)
            (st / "catalog.npac").write_bytes(cat_bytes)
            (st / "payloads.nbl").write_bytes(pay_bytes)
            (st / "presentation_manifest.json").write_bytes(encoded_manifest)
            atomic_write(output_dir / "catalog.npac", cat_bytes)
            atomic_write(output_dir / "payloads.nbl", pay_bytes)
            atomic_write(output_dir / "presentation_manifest.json", encoded_manifest)
        return PresentationCookReport(
            manifest=manifest,
            catalog_path=output_dir / "catalog.npac",
            payload_path=output_dir / "payloads.nbl",
            manifest_path=output_dir / "presentation_manifest.json",
            catalog_sha256=digest(cat_bytes),
            payload_sha256=digest(pay_bytes),
            closure_digests={},
            rebuilt=(),
            hits=(),
            decoded=decoded,
        )

    # Pre-parse PrefabTree docs and SpriteMap specs; run P12 native scan on Effects.
    prefab_docs: dict[int, tuple[dict, bytes]] = {}
    sprite_map_specs: dict[int, dict] = {}
    material_specs: dict[int, dict] = {}
    effect_scans: dict[int, EffectScanResult] = {}

    for g_u64 in sorted(pres_assets):
        asset = pres_assets[g_u64]
        if asset.kind == "PrefabTree":
            prefab_docs[g_u64] = (document(asset.data, asset.name), asset.data)
        elif asset.kind == "SpriteMap":
            spec = document(asset.data, asset.name)
            merged = dict(spec)
            merged.update(asset.params)
            sprite_map_specs[g_u64] = merged
        elif asset.kind == "Material":
            material_specs[g_u64] = document(asset.data, asset.name)
        elif asset.kind == "Effect":
            if effect_tool is None:
                raise CookError("missing_effect_compiler_tool", guid=asset.id, path=asset.name)
            effect_scans[g_u64] = scan_effect_source(
                effect_tool, asset.data, g_u64, work_root=hook_work_root
            )

    # Determine catalog keys and dependency graph (including synthesized NAT2 for SpriteMaps).
    # Each source asset gets key (g_u64, asset_variant).
    asset_variants: dict[int, int] = {}
    for g_u64, asset in pres_assets.items():
        v = asset.params.get("variant", variant)
        if asset.kind == "SpriteMap":
            v = sprite_map_specs[g_u64].get("variant", v)
        if isinstance(v, bool) or not isinstance(v, int) or not 0 <= v <= 0xFFFFFFFF:
            raise CookError("invalid_asset_variant", guid=asset.id, variant=v)
        asset_variants[g_u64] = v

    # Map source textures needed by SpriteMap (build-time inputs; only included in catalog if root or dep of another asset).
    # Determine which source keys enter the catalog and their build/catalog dependencies.
    key_by_guid: dict[int, tuple[int, int]] = {g: (g, asset_variants[g]) for g in pres_assets}
    build_deps: dict[tuple[int, int], set[tuple[int, int]]] = {key_by_guid[g]: set() for g in pres_assets}
    catalog_deps: dict[tuple[int, int], set[tuple[int, int]]] = {key_by_guid[g]: set() for g in pres_assets}

    for g_u64 in sorted(pres_assets):
        asset = pres_assets[g_u64]
        my_key = key_by_guid[g_u64]
        for dep_hex in asset.deps:
            dg = parse_guid_u64(dep_hex)
            if dg not in key_by_guid:
                raise CookError("missing_dependency", parent=asset.name, guid=dep_hex)
            dk = key_by_guid[dg]
            build_deps[my_key].add(dk)
            # For SpriteMap, source Texture PNGs are build inputs, NOT runtime catalog edges (runtime edge is NAT2).
            # For PrefabTree, base/include PrefabTrees are expanded at bake time into self-contained NPTR.
            if asset.kind not in ("SpriteMap", "PrefabTree"):
                catalog_deps[my_key].add(dk)

        if asset.kind == "SpriteMap":
            spec = sprite_map_specs[g_u64]
            for sp in spec.get("sprites", []):
                if isinstance(sp, dict) and "sourceTexture" in sp:
                    sg = parse_guid_u64(sp["sourceTexture"])
                    if sg not in key_by_guid or pres_assets[sg].kind != "Texture":
                        raise CookError("missing_source_texture", path=asset.name, sourceTexture=format_guid(sg))
                    build_deps[my_key].add(key_by_guid[sg])
        elif asset.kind == "Material":
            mspec = material_specs[g_u64]
            for dep in mspec.get("dependencies", []):
                dg = parse_guid_u64(dep["guid"] if isinstance(dep, dict) else dep)
                dv = dep.get("variant", 0) if isinstance(dep, dict) else 0
                if dg not in key_by_guid:
                    raise CookError("missing_material_dependency", path=asset.name, dependencyGuid=format_guid(dg))
                dk = (dg, dv)
                build_deps[my_key].add(dk)
                catalog_deps[my_key].add(dk)
            for fld in mspec.get("fields", []):
                if isinstance(fld, dict) and fld.get("type") == "texture" and "defaultTexture" in fld:
                    dt = fld["defaultTexture"]
                    dg = parse_guid_u64(dt["guid"] if isinstance(dt, dict) else dt)
                    dv = dt.get("variant", 0) if isinstance(dt, dict) else 0
                    if dg not in key_by_guid:
                        raise CookError("missing_material_dependency", path=asset.name, dependencyGuid=format_guid(dg))
                    dk = (dg, dv)
                    build_deps[my_key].add(dk)
                    catalog_deps[my_key].add(dk)
        elif asset.kind == "PrefabTree":
            # Ensure referenced PrefabTree base/includes and asset-ref fields build before this PrefabTree.
            pdoc = prefab_docs[g_u64][0]
            if isinstance(pdoc.get("base"), str):
                bg = parse_guid_u64(pdoc["base"])
                if bg in key_by_guid:
                    build_deps[my_key].add(key_by_guid[bg])
            for inc in pdoc.get("includes", []):
                if isinstance(inc, dict) and isinstance(inc.get("asset"), str):
                    ig = parse_guid_u64(inc["asset"])
                    if ig in key_by_guid:
                        build_deps[my_key].add(key_by_guid[ig])
            for node_obj in pdoc.get("nodes", []):
                if not isinstance(node_obj, dict):
                    continue
                for comp_obj in node_obj.get("components", []):
                    if not isinstance(comp_obj, dict):
                        continue
                    for fv in comp_obj.get("fields", {}).values():
                        if isinstance(fv, dict) and "asset" in fv:
                            ag = parse_guid_u64(fv["asset"])
                            av = fv.get("variant", 0)
                            if ag in key_by_guid:
                                build_deps[my_key].add((ag, av))
                                catalog_deps[my_key].add((ag, av))
            for ov_obj in pdoc.get("overrides", []):
                if isinstance(ov_obj, dict):
                    val = ov_obj.get("value")
                    if isinstance(val, dict) and "asset" in val:
                        ag = parse_guid_u64(val["asset"])
                        av = val.get("variant", 0)
                        if ag in key_by_guid:
                            build_deps[my_key].add((ag, av))
                            catalog_deps[my_key].add((ag, av))
        elif asset.kind == "Effect":
            scan_res = effect_scans[g_u64]
            for dep_ref in scan_res.dependencies:
                if dep_ref.guid not in pres_assets:
                    raise CookError(
                        "missing_effect_dependency",
                        guid=asset.id,
                        path=asset.name,
                        dependencyGuid=format_guid(dep_ref.guid),
                        fieldPath=dep_ref.field_path,
                        byteOffset=dep_ref.byte_offset,
                    )
                actual_kind = NAME_TO_CATALOG_KIND[pres_assets[dep_ref.guid].kind]
                if actual_kind != dep_ref.kind:
                    raise CookError(
                        "effect_dependency_kind_mismatch",
                        guid=asset.id,
                        dependencyGuid=format_guid(dep_ref.guid),
                        expectedKind=dep_ref.kind,
                        actualKind=actual_kind,
                        fieldPath=dep_ref.field_path,
                    )
                dk = (dep_ref.guid, dep_ref.variant)
                if key_by_guid[dep_ref.guid] != dk:
                    raise CookError(
                        "effect_dependency_variant_mismatch",
                        guid=asset.id,
                        dependencyGuid=format_guid(dep_ref.guid),
                        expectedVariant=dep_ref.variant,
                        actualVariant=key_by_guid[dep_ref.guid][1],
                    )
                build_deps[my_key].add(dk)
                catalog_deps[my_key].add(dk)

    # Topological build order across all source assets.
    build_order = _topo_order_keys(key_by_guid.values(), build_deps)

    version_store_path = cache_dir / "content_versions.json"
    version_store = {} if clean else _load_version_store(version_store_path)

    cooked_payloads: dict[tuple[int, int], bytes] = {}
    cooked_kinds: dict[tuple[int, int], int] = {}
    cooked_body_versions: dict[tuple[int, int], int] = {}
    cooked_content_versions: dict[tuple[int, int], int] = {}
    cooked_closures: dict[tuple[int, int], bytes] = {}
    synthesized_nat2_keys: set[tuple[int, int]] = set()
    rebuilt_ids: list[str] = []
    hit_ids: list[str] = []

    for key in build_order:
        g_u64, a_var = key
        asset = pres_assets[g_u64]
        cat_kind = NAME_TO_CATALOG_KIND[asset.kind]
        body_ver = DEFAULT_BODY_VERSION[cat_kind]

        # Build cache key from normalized inputs + dependency closure digests + tool + target.
        dep_closures_for_key = [
            [format_guid(dk[0]), dk[1], cooked_closures[dk].hex()]
            for dk in sorted(build_deps[key])
        ]
        extra_factors: dict = {}
        if asset.kind == "PrefabTree":
            extra_factors["prefabClosure"] = [
                [format_guid(pg), psha]
                for pg, psha in _collect_prefab_source_closure(g_u64, prefab_docs)
            ]
        elif asset.kind == "Effect":
            assert effect_tool is not None
            extra_factors["compilerBuildDigest"] = effect_tool.build_digest
            extra_factors["compilerProtocol"] = effect_tool.protocol_version
            # One host binary may be called through different protocols and
            # may synthesize reflection in fixture builds. Neither that
            # output nor a pre-migration entry may serve a production cook.
            extra_factors["compilerTransport"] = effect_tool.protocol
            extra_factors["useTestReflection"] = effect_tool.use_test_reflection
            extra_factors["effectCliMode"] = effect_cli_mode(effect_tool, profile, caps)
            extra_factors["limitsDigest"] = limits_digest
            extra_factors["capabilitiesDigest"] = caps_digest

        cache_key = digest(canonical({
            "tool": version,
            "profile": profile,
            "qualityTier": quality_tier,
            "reflectionDigest": refl_digest,
            "guid": asset.id,
            "variant": a_var,
            "kind": asset.kind,
            "import": asset.params,
            "sourceSha256": digest(asset.data),
            "dependencyClosures": dep_closures_for_key,
            **extra_factors,
        }))
        cache_file = cache_dir / (cache_key + ".pcache")

        if asset.kind == "SpriteMap":
            # Cache envelope for SpriteMap holds JSON header + NSM1 + optional NAT2.
            cached_raw = None if clean else _read_cache_blob(cache_file, cache_key)
            nsm1_payload: bytes | None = None
            nat2_bytes: bytes | None = None
            atlas_guid_u64 = 0
            hit = False
            if cached_raw is not None and len(cached_raw) >= 16:
                try:
                    c_ag, c_nsm_len, c_nat_len = struct.unpack_from("<QII", cached_raw, 0)
                    if 16 + c_nsm_len + c_nat_len == len(cached_raw):
                        c_nsm = cached_raw[16:16 + c_nsm_len]
                        c_nat = cached_raw[16 + c_nsm_len:] if c_nat_len > 0 else None
                        # Mandatory structural validation on cache hit!
                        decode_and_validate_nsm1(unwrap_nbl1(c_nsm, guid_hex=asset.id), c_nat)
                        atlas_guid_u64 = c_ag
                        nsm1_payload = c_nsm
                        nat2_bytes = c_nat
                        hit = True
                except CookError:
                    hit = False

            if hit:
                assert nsm1_payload is not None
                hit_ids.append(asset.id)
            else:
                nrg1_map = {
                    dk[0]: cooked_payloads[dk]
                    for dk in build_deps[key]
                    if cooked_kinds[dk] == KIND_TEXTURE
                }
                res = bake_sprite_map(sprite_map_specs[g_u64], nrg1_map, variant=a_var, path=asset.name)
                nsm1_payload = wrap_nbl1(res.nsm1_body)
                nat2_bytes = res.nat2_bytes
                atlas_guid_u64 = res.atlas_guid
                decode_and_validate_nsm1(res.nsm1_body, nat2_bytes)
                packed_cache = (struct.pack("<QII", atlas_guid_u64, len(nsm1_payload),
                                            len(nat2_bytes) if nat2_bytes else 0)
                                + nsm1_payload + (nat2_bytes or b""))
                _write_cache_blob(cache_file, cache_key, packed_cache)
                rebuilt_ids.append(asset.id)

            if nat2_bytes is not None and atlas_guid_u64 != 0:
                nat2_key = (atlas_guid_u64, a_var)
                if nat2_key in cooked_payloads and cooked_payloads[nat2_key] != nat2_bytes:
                    raise CookError("duplicate_atlas_guid", atlasGuid=format_guid(atlas_guid_u64), variant=a_var)
                nat2_fp = digest(canonical({"payload": digest(nat2_bytes), "deps": []}))
                nat2_cv = _next_content_version(version_store, f"{format_guid(atlas_guid_u64)}:{a_var}", nat2_fp)
                cooked_payloads[nat2_key] = nat2_bytes
                cooked_kinds[nat2_key] = KIND_ATLAS
                cooked_body_versions[nat2_key] = DEFAULT_BODY_VERSION[KIND_ATLAS]
                cooked_content_versions[nat2_key] = nat2_cv
                catalog_deps[nat2_key] = set()
                cooked_closures[nat2_key] = _compute_single_closure_digest(
                    atlas_guid_u64, a_var, KIND_ATLAS, DEFAULT_BODY_VERSION[KIND_ATLAS],
                    nat2_cv, nat2_bytes, [], cooked_closures,
                )
                synthesized_nat2_keys.add(nat2_key)
                catalog_deps[key].add(nat2_key)

            payload = nsm1_payload
        else:
            cached_raw = None if clean else _read_cache_blob(cache_file, cache_key)
            hit = False
            payload = b""
            if cached_raw is not None:
                try:
                    _validate_record_body(cat_kind, cached_raw, asset.id)
                    if asset.kind == "Effect":
                        # Verify cached NEF1 dependencies match current scan result!
                        nef_info = validate_nef1_envelope(unwrap_nbl1(cached_raw, guid_hex=asset.id))
                        scanned_set = {(d.guid, d.variant, d.kind) for d in effect_scans[g_u64].dependencies}
                        if set(nef_info["dependencies"]) != scanned_set:
                            raise CookError("cached_effect_deps_stale", guid=asset.id)
                    payload = cached_raw
                    hit = True
                except CookError:
                    hit = False

            if hit:
                hit_ids.append(asset.id)
                # Populate runtime catalog deps from cached body where applicable.
                if asset.kind == "PrefabTree":
                    nptr_info = decode_and_validate_nptr(unwrap_nbl1(payload, guid_hex=asset.id))
                    for comp in nptr_info["components"]:
                        for fld in comp["fields"]:
                            if fld["type"] == 7:
                                ag, av = fld["value"]
                                catalog_deps[key].add((ag, av))
                elif asset.kind == "Material":
                    mat_info = decode_and_validate_nmt1(unwrap_nbl1(payload, guid_hex=asset.id))
                    for dg, dv, _ in mat_info["dependencies"]:
                        catalog_deps[key].add((dg, dv))
            else:
                if asset.kind == "Texture":
                    payload = cook_texture(asset)
                elif asset.kind == "Atlas":
                    # Presentation catalog requires NAT2; force multiPage=True for NAT2 header.
                    nrg1_outputs = {
                        format_guid(dk[0]): cooked_payloads[dk]
                        for dk in build_deps[key]
                        if cooked_kinds[dk] == KIND_TEXTURE
                    }
                    forced_params = dict(asset.params)
                    forced_params["multiPage"] = True
                    wrapped_asset = Asset(asset.id, asset.name, asset.kind, asset.data, asset.deps, forced_params)
                    payload = legacy_atlas(wrapped_asset, all_assets, nrg1_outputs, lambda sz: None)
                elif asset.kind == "PrefabTree":
                    docs_only = {pg: pd for pg, (pd, _) in prefab_docs.items()}
                    res = bake_prefab_tree(g_u64, docs_only)
                    payload = wrap_nbl1(res.nptr_body)
                    for dep_key in res.asset_dependencies:
                        catalog_deps[key].add(dep_key)
                elif asset.kind == "Material":
                    res = bake_material(g_u64, material_specs[g_u64], path=asset.name)
                    payload = wrap_nbl1(res.nmt1_body)
                    for dep_key in res.dependencies:
                        catalog_deps[key].add(dep_key)
                elif asset.kind == "Effect":
                    assert effect_tool is not None
                    scan_res = effect_scans[g_u64]
                    dep_descs = []
                    for dep_key in sorted(catalog_deps[key]):
                        dep_descs.append({
                            "guid": format_guid(dep_key[0]),
                            "variant": dep_key[1],
                            "kind": cooked_kinds[dep_key],
                            "contentVersion": cooked_content_versions[dep_key],
                            "payloadSha256": digest(cooked_payloads[dep_key]),
                            "closureSha256": cooked_closures[dep_key].hex(),
                        })
                    comp_res = compile_effect_source(
                        effect_tool,
                        asset.data,
                        g_u64,
                        target_profile=profile,
                        quality_tier=quality_tier,
                        variant=a_var,
                        limits=limits,
                        dependencies=dep_descs,
                        reflection=refl,
                        capabilities=caps,
                        scan_result=scan_res,
                        work_root=hook_work_root,
                    )
                    payload = comp_res.nbl1_payload
                elif asset.kind in ("Mesh", "Spine"):
                    if not asset.data:
                        raise CookError("empty_payload_body", guid=asset.id, kind=asset.kind)
                    payload = wrap_nbl1(asset.data)
                else:
                    raise CookError("unsupported_presentation_kind", guid=asset.id, kind=asset.kind)

                _validate_record_body(cat_kind, payload, asset.id)
                _write_cache_blob(cache_file, cache_key, payload)
                rebuilt_ids.append(asset.id)

        sorted_cat_deps = sorted(catalog_deps[key])
        fp = digest(canonical({
            "payloadSha256": digest(payload),
            "depClosures": [[format_guid(dk[0]), dk[1], cooked_closures[dk].hex()] for dk in sorted_cat_deps],
        }))
        cv = _next_content_version(version_store, f"{asset.id}:{a_var}", fp)

        cooked_payloads[key] = payload
        cooked_kinds[key] = cat_kind
        cooked_body_versions[key] = body_ver
        cooked_content_versions[key] = cv
        cooked_closures[key] = _compute_single_closure_digest(
            g_u64, a_var, cat_kind, body_ver, cv, payload, sorted_cat_deps, cooked_closures,
        )

    # Determine explicit root keys and reachable subgraph for the NPAC catalog.
    if roots is not None:
        root_keys: list[tuple[int, int]] = []
        for r_item in roots:
            if isinstance(r_item, tuple):
                rk = (parse_guid_u64(r_item[0]), int(r_item[1]))
            else:
                rg = parse_guid_u64(r_item)
                rk = key_by_guid.get(rg, (rg, variant))
            if rk not in cooked_payloads:
                raise CookError("unknown_root", guid=format_guid(rk[0]), variant=rk[1])
            root_keys.append(rk)
    else:
        # Default roots: all source assets that are not build-only texture inputs of SpriteMaps
        # (unless also referenced or standalone). Specifically, all non-synthesized keys that
        # are not solely source PNGs for SpriteMaps, or all non-synthesized keys if none excluded.
        spritemap_only_sources: set[tuple[int, int]] = set()
        used_in_catalog: set[tuple[int, int]] = set()
        for k, deps in catalog_deps.items():
            used_in_catalog.update(deps)
        for g_u64, asset in pres_assets.items():
            if asset.kind == "SpriteMap":
                for dk in build_deps[key_by_guid[g_u64]]:
                    if dk not in used_in_catalog:
                        spritemap_only_sources.add(dk)
        root_keys = sorted(
            k for k in cooked_payloads
            if k not in synthesized_nat2_keys and k not in spritemap_only_sources
        )
        if not root_keys:
            root_keys = sorted(k for k in cooked_payloads if k not in synthesized_nat2_keys)

    # Collect transitive closure reachable from root_keys.
    included: set[tuple[int, int]] = set()
    stack = list(root_keys)
    while stack:
        cur = stack.pop()
        if cur in included:
            continue
        if cur not in cooked_payloads:
            raise CookError("missing_catalog_dependency", guid=format_guid(cur[0]), variant=cur[1])
        included.add(cur)
        for dep in catalog_deps.get(cur, set()):
            if dep not in included:
                stack.append(dep)

    entries: list[CatalogInput] = []
    for k in sorted(included):
        entries.append(CatalogInput(
            guid=k[0],
            variant=k[1],
            kind=cooked_kinds[k],
            body_version=cooked_body_versions[k],
            content_version=cooked_content_versions[k],
            payload=cooked_payloads[k],
            dependencies=tuple(sorted(catalog_deps.get(k, set()))),
        ))

    catalog_bytes, payload_bytes, final_closures = encode_catalog(entries, root_keys)

    # Mandatory deep readback verification BEFORE atomic activation (both fresh & cached builds).
    decoded = validate_catalog_deep(catalog_bytes, payload_bytes)
    if effect_tool is not None and verify_native_readback and any(r.kind == KIND_EFFECT for r in decoded.records):
        verify_catalog_readback(
            effect_tool,
            catalog_bytes,
            payload_bytes,
            target_profile=profile,
            reflection=refl,
            work_root=hook_work_root,
        )

    if fail_last:
        raise CookError("interrupted_before_commit", phase="presentation_publish")

    cat_sha = digest(catalog_bytes)
    pay_sha = digest(payload_bytes)
    manifest = {
        "buildId": digest(catalog_bytes + payload_bytes)[:16],
        "catalog": {"bytes": len(catalog_bytes), "path": "catalog.npac", "sha256": cat_sha},
        "catalogProtocolVersion": CATALOG_PROTOCOL_VERSION,
        "enabled": True,
        "minReaderVersion": MIN_READER_VERSION,
        "payload": {"bytes": len(payload_bytes), "path": "payloads.nbl", "sha256": pay_sha},
        "profile": profile,
        "qualityTier": quality_tier,
        "records": [
            {
                "bodyVersion": r.body_version,
                "closureSha256": final_closures[r.key].hex(),
                "contentVersion": r.content_version,
                "dependencies": [
                    {"guid": decoded.records[di].guid_hex, "variant": decoded.records[di].variant}
                    for di in r.dependencies
                ],
                "guid": r.guid_hex,
                "kind": r.kind,
                "payloadBytes": r.payload_bytes,
                "payloadOffset": r.payload_offset,
                "sha256": r.sha256.hex(),
                "variant": r.variant,
            }
            for r in decoded.records
        ],
        "roots": [
            {
                "closureSha256": final_closures[decoded.records[ri].key].hex(),
                "guid": decoded.records[ri].guid_hex,
                "variant": decoded.records[ri].variant,
            }
            for ri in decoded.roots
        ],
        "shaderPackageDigest": shader_package_digest or refl_digest,
        "toolVersion": version,
    }
    encoded_manifest = canonical(manifest) + b"\n"
    if len(encoded_manifest) > MAX_MANIFEST_BYTES:
        raise CookError("manifest_budget", limit=MAX_MANIFEST_BYTES)

    # Atomic commit: persist version store & write publication files.
    atomic_write(version_store_path, canonical(version_store) + b"\n")
    atomic_write(output_dir / "catalog.npac", catalog_bytes)
    atomic_write(output_dir / "payloads.nbl", payload_bytes)
    atomic_write(output_dir / "presentation_manifest.json", encoded_manifest)

    return PresentationCookReport(
        manifest=manifest,
        catalog_path=output_dir / "catalog.npac",
        payload_path=output_dir / "payloads.nbl",
        manifest_path=output_dir / "presentation_manifest.json",
        catalog_sha256=cat_sha,
        payload_sha256=pay_sha,
        closure_digests={k: v.hex() for k, v in final_closures.items()},
        rebuilt=tuple(rebuilt_ids),
        hits=tuple(hit_ids),
        decoded=decoded,
    )
