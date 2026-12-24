"""EXPORT-08 / C08-01 / G12: Shader prewarm table v2 (formal) & v1 (legacy regression only)."""
from __future__ import annotations

import re
from typing import Any

from .prewarm_v2 import (
    MAX_MATERIAL_ID_BYTES,
    MAX_PASS_ID_BYTES,
    MAX_PREWARM_V2_BYTES,
    MAX_PREWARM_V2_TABLE_ENTRIES,
    MAX_PROJECT_SHADER_PASSES,
    NVSH_MAGIC,
    NVSH_V1_VERSION,
    PREWARM_V2_ENGINE_CACHE_VERSION,
    PREWARM_V2_SCHEMA_VERSION,
    SHADER_ERROR_CODES,
    SHADER_PACKAGE_TARGETS,
    ShaderPackageError,
    build_default_builtin_prewarm_v2,
    build_pso_prewarm_v2,
    canonical_json_v2_bytes,
    canonical_sha256_v2,
    compute_pipeline_key,
    compute_program_key,
    compute_stage_variant_key,
    extract_project_material_bindings,
    merge_program_reflection,
    serialize_nvsh_v1_bytes,
    validate_package_rel_path,
    validate_project_shader_passes_package,
    validate_pso_prewarm_v2,
    validate_shader_passes_config,
    validate_stage_reflection,
    verify_nvsh_v1_bytes,
)
from .prewarm_metal import probe_apple_metal_sdk, verify_nvsh_v2_bytes
from .profiles import PLATFORM_POLICIES, ResolveError, check_retired_target

SUPPORTED_BACKENDS = ("Vulkan", "WebGL2", "Metal")
TIERS = ("bootstrap", "scene", "optional")
VALID_STAGES = ("vertex", "fragment", "compute")
VALID_ORIENTATIONS = {
    "default_fb": "default_fb",
    "direct": "default_fb",
    "fbo": "fbo",
    "offscreen_fbo": "fbo",
}
HEX64_RE = re.compile(r"\A[0-9a-fA-F]{64}\Z")
_UINT32_MAX = 0xFFFFFFFF

# Built-in Runtime2D pipelines must be accounted independently even when the project table is empty (C08-01 §6.4).
RUNTIME2D_BUILTIN_PIPELINES: tuple[dict[str, Any], ...] = (
    {"name": "Runtime2D.QuadAlpha", "vertexStrideBytes": 48, "blendMode": "alpha"},
    {"name": "Runtime2D.QuadPremul", "vertexStrideBytes": 48, "blendMode": "premultiplied"},
    {"name": "Runtime2D.MeshAlpha", "vertexStrideBytes": 20, "blendMode": "alpha"},
    {"name": "Runtime2D.MeshPremul", "vertexStrideBytes": 20, "blendMode": "premultiplied"},
)


def _check_clean_str(val: Any, field: str, *, allow_empty: bool = False, details: dict[str, Any] | None = None) -> str:
    if type(val) is not str:
        raise ResolveError("invalid_shader_variant", f"{field} must be a string", {**(details or {}), "field": field})
    if not allow_empty and not val.strip():
        raise ResolveError("invalid_shader_variant", f"{field} must be a non-empty string", {**(details or {}), "field": field})
    for ch in val:
        cp = ord(ch)
        if cp < 0x20 or cp == 0x7F or 0xD800 <= cp <= 0xDFFF:
            raise ResolveError(
                "invalid_shader_variant",
                f"{field} contains forbidden control character or lone surrogate U+{cp:04X}",
                {**(details or {}), "field": field},
            )
    return val


def _check_u32(val: Any, field: str, *, min_value: int = 0, details: dict[str, Any] | None = None) -> int:
    if type(val) is not int or val < min_value or val > _UINT32_MAX:
        raise ResolveError(
            "invalid_shader_variant",
            f"{field} must be an integer in {min_value}..{_UINT32_MAX} (got {val!r})",
            {**(details or {}), "field": field},
        )
    return val


def _resolve_variant_key(variant: dict[str, Any], target: str, gpu_backend: str) -> str:
    """Resolve full canonical variant identity (C08-01 §5.1), rejecting truncated identities."""
    identities = variant.get("variantIdentities")
    if identities is not None:
        if type(identities) is not dict:
            raise ResolveError(
                "invalid_shader_variant",
                "Shader variant 'variantIdentities' must be a JSON object",
                {"target": target, "backend": gpu_backend},
            )
        if gpu_backend in identities:
            full_id = identities[gpu_backend]
            if type(full_id) is not str or not HEX64_RE.fullmatch(full_id) or full_id == ("0" * 64):
                raise ResolveError(
                    "invalid_shader_variant",
                    f"Shader variantIdentities['{gpu_backend}'] must be a non-zero full 64-hex SHA-256 identity (no truncation)",
                    {"target": target, "backend": gpu_backend, "variantKey": str(full_id)},
                )
            return full_id.lower()
    key = variant.get("variantKey")
    if type(key) is not str or not key.strip():
        raise ResolveError("invalid_shader_variant", "Shader variant missing variantKey", {"variant": variant})
    return _check_clean_str(key, "variantKey", details={"target": target, "backend": gpu_backend})


def build_pso_prewarm_table(
    *,
    project_config: dict[str, Any],
    target: str,
    gpu_backend: str,
    build_id: str,
    engine_cache_version: int = 1,
) -> dict[str, Any]:
    """Filter valid compiled shader variants for target backend and bind disk cache header.

    Blocks packaging if any required variant for the target backend is uncompiled, missing,
    duplicated, or carries malformed digests/fields (EXPORT-08 + C08-01 §5).
    """
    if type(project_config) is not dict:
        raise ResolveError("invalid_shader_variant", "project_config must be a JSON object", {"field": "project_config"})
    if type(target) is not str or not target:
        raise ResolveError("unknown_target", f"Unknown export target: {target!r}", {"target": target})
    check_retired_target(target)
    if target not in PLATFORM_POLICIES:
        raise ResolveError("unknown_target", f"Unknown export target: {target}", {"target": target})
    if type(gpu_backend) is not str or not gpu_backend:
        raise ResolveError(
            "unsupported_shader_backend",
            f"Unsupported GPU backend '{gpu_backend!r}' for shader prewarm table",
            {"target": target, "backend": gpu_backend},
        )

    base_details = {"target": target, "backend": gpu_backend}
    clean_build_id = _check_clean_str(build_id, "buildId", details=base_details)
    if len(clean_build_id.encode("utf-8")) > 63:
        raise ResolveError(
            "invalid_shader_variant",
            f"buildId UTF-8 byte length must be in 1..63 (got {len(clean_build_id.encode('utf-8'))})",
            {**base_details, "field": "buildId"},
        )
    vendor_id = _check_u32(project_config.get("gpuVendorId", 0), "gpuVendorId", details=base_details)
    device_id = _check_u32(project_config.get("deviceId", 0), "deviceId", details=base_details)
    driver_version = _check_clean_str(project_config.get("driverVersion", "0.0.0"), "driverVersion", details=base_details)
    cache_ver = _check_u32(engine_cache_version, "engineCacheVersion", min_value=1, details=base_details)

    cache_header = {
        "gpuVendorId": vendor_id,
        "deviceId": device_id,
        "driverVersion": driver_version,
        "backendType": gpu_backend,
        "engineCacheVersion": cache_ver,
        "buildId": clean_build_id,
    }

    raw_variants_val = project_config.get("shaderVariants", [])
    if type(raw_variants_val) is not list:
        raise ResolveError("invalid_shader_variant", "shaderVariants must be a JSON array", base_details)

    if gpu_backend == "None":
        if target != "headless":
            raise ResolveError(
                "unsupported_shader_backend",
                f"GPU backend 'None' is only valid for headless target (got target '{target}')",
                base_details,
            )
        return {
            "schemaVersion": 1,
            "target": target,
            "backendType": "None",
            "diskCacheHeader": cache_header,
            "builtinPipelines": [],
            "builtinPipelinesRequired": 0,
            "requiredVariants": [],
            "tiers": {"bootstrap": [], "scene": [], "optional": []},
            "totalVariants": 0,
            "filteredOutCount": len(raw_variants_val),
        }

    if gpu_backend not in SUPPORTED_BACKENDS:
        raise ResolveError(
            "unsupported_shader_backend",
            f"Unsupported GPU backend '{gpu_backend}' for shader prewarm table",
            base_details,
        )
    policy = PLATFORM_POLICIES[target]
    allowed_backends = () if target == "headless" else (policy["backends"] if "backends" in policy else (policy["gpuBackend"],))
    if gpu_backend not in allowed_backends:
        raise ResolveError(
            "unsupported_shader_backend",
            f"GPU backend '{gpu_backend}' is not supported for target '{target}'",
            {**base_details, "supportedBackends": list(allowed_backends)},
        )

    raw_required_val = project_config.get("requiredShaderVariants", [])
    if type(raw_required_val) is not list:
        raise ResolveError("invalid_shader_variant", "requiredShaderVariants must be a JSON array", base_details)
    required_keys: list[str] = []
    seen_required: set[str] = set()
    for rk in raw_required_val:
        if type(rk) is not str or not rk.strip():
            raise ResolveError(
                "invalid_shader_variant",
                "requiredShaderVariants entries must be non-empty strings",
                base_details,
            )
        clean_rk = _check_clean_str(rk, "requiredShaderVariants", details=base_details)
        if clean_rk not in seen_required:
            seen_required.add(clean_rk)
            required_keys.append(clean_rk)
    raw_variants = list(raw_variants_val)

    compiled_by_key: dict[str, dict[str, Any]] = {}
    filtered_out = 0
    uncompiled_required: list[dict[str, Any]] = []

    for variant in raw_variants:
        if type(variant) is not dict:
            raise ResolveError(
                "invalid_shader_variant",
                "Shader variant entry must be a JSON object",
                base_details,
            )
        backend = variant.get("backend")
        if type(backend) is not str or not backend.strip():
            raise ResolveError(
                "invalid_shader_variant",
                "Shader variant entry must specify a non-empty string 'backend'",
                base_details,
            )
        if backend != gpu_backend:
            filtered_out += 1
            continue
        key = _resolve_variant_key(variant, target, gpu_backend)
        tier = variant.get("tier", "scene")
        if type(tier) is not str or tier not in TIERS:
            raise ResolveError(
                "invalid_shader_variant",
                f"Shader variant '{key}' has unsupported tier '{tier}' (expected one of {', '.join(TIERS)})",
                {"target": target, "backend": gpu_backend, "variantKey": key, "tier": tier},
            )
        raw_compiled = variant.get("compiled", False)
        if type(raw_compiled) is not bool:
            raise ResolveError(
                "invalid_shader_variant",
                f"Shader variant '{key}' field 'compiled' must be a boolean",
                {"target": target, "backend": gpu_backend, "variantKey": key},
            )
        is_compiled = raw_compiled
        binary_hash = variant.get("binaryHash")
        if binary_hash is None:
            if gpu_backend == "WebGL2":
                binary_hash = variant.get("glslEs300Sha256", "")
            elif gpu_backend == "Vulkan":
                binary_hash = variant.get("spirvSha256", "")
            else:
                binary_hash = ""
        if not is_compiled or binary_hash is None or binary_hash == "":
            if key in seen_required or tier in ("bootstrap", "scene"):
                uncompiled_required.append(
                    {"variantKey": key, "backend": gpu_backend, "reason": "uncompiled_or_missing_binary"}
                )
            continue
        # Match WarmupManifest's digest and cross-tier uniqueness checks before export.
        if type(binary_hash) is not str or not HEX64_RE.fullmatch(binary_hash) or binary_hash == ("0" * 64):
            raise ResolveError(
                "invalid_shader_variant",
                f"Shader variant '{key}' requires a non-zero 64-hex SHA-256 binaryHash",
                {"target": target, "backend": gpu_backend, "variantKey": key},
            )
        if key in compiled_by_key:
            raise ResolveError(
                "duplicate_shader_variant",
                f"Duplicate shader variant '{key}' for backend '{gpu_backend}'",
                {"target": target, "backend": gpu_backend, "variantKey": key},
            )

        stage = variant.get("stage")
        if stage is not None and (type(stage) is not str or stage not in VALID_STAGES):
            raise ResolveError(
                "invalid_shader_variant",
                f"Shader variant '{key}' has invalid stage '{stage}' (expected vertex, fragment, or compute)",
                {"target": target, "backend": gpu_backend, "variantKey": key, "stage": stage},
            )

        reflection_sha = variant.get("reflectionSha256")
        if reflection_sha is not None:
            if type(reflection_sha) is not str or not HEX64_RE.fullmatch(reflection_sha) or reflection_sha == ("0" * 64):
                raise ResolveError(
                    "invalid_shader_variant",
                    f"Shader variant '{key}' requires a non-zero 64-hex SHA-256 reflectionSha256",
                    {"target": target, "backend": gpu_backend, "variantKey": key},
                )

        raw_orient = variant.get("outputOrientation", "default_fb")
        if type(raw_orient) is not str or raw_orient not in VALID_ORIENTATIONS:
            raise ResolveError(
                "invalid_shader_variant",
                f"Shader variant '{key}' has unsupported outputOrientation '{raw_orient}'",
                {"target": target, "backend": gpu_backend, "variantKey": key},
            )
        norm_orient = VALID_ORIENTATIONS[raw_orient]

        shader_hash = variant.get("inputDigest") or variant.get("shaderHash") or binary_hash
        if type(shader_hash) is not str or not shader_hash.strip():
            raise ResolveError(
                "invalid_shader_variant",
                f"Shader variant '{key}' has invalid shaderHash",
                {"target": target, "backend": gpu_backend, "variantKey": key},
            )
        _check_clean_str(shader_hash, "shaderHash", details={"target": target, "backend": gpu_backend, "variantKey": key})

        layout = variant.get("layoutSha256") or variant.get("layout", "std140")
        if type(layout) is not str or not layout.strip():
            raise ResolveError(
                "invalid_shader_variant",
                f"Shader variant '{key}' has invalid layout",
                {"target": target, "backend": gpu_backend, "variantKey": key},
            )
        _check_clean_str(layout, "layout", details={"target": target, "backend": gpu_backend, "variantKey": key})

        raw_defines = variant.get("defines", [])
        if type(raw_defines) is not list:
            raise ResolveError(
                "invalid_shader_variant",
                f"Shader variant '{key}' field 'defines' must be a list of strings",
                {"target": target, "backend": gpu_backend, "variantKey": key},
            )
        clean_defines = sorted(
            {_check_clean_str(d, "defines", details={"target": target, "backend": gpu_backend, "variantKey": key}) for d in raw_defines},
            key=lambda s: s.encode("utf-8"),
        )

        raw_rt_formats = variant.get("passRtFormats", ["RGBA8_UNORM"])
        if type(raw_rt_formats) is not list or not raw_rt_formats:
            raise ResolveError(
                "invalid_shader_variant",
                f"Shader variant '{key}' field 'passRtFormats' must be a non-empty list of strings",
                {"target": target, "backend": gpu_backend, "variantKey": key},
            )
        clean_rt_formats = [
            _check_clean_str(fmt, "passRtFormats", details={"target": target, "backend": gpu_backend, "variantKey": key})
            for fmt in raw_rt_formats
        ]

        vlayout = _check_clean_str(
            variant.get("vertexLayout", "pos2_uv2_col4"),
            "vertexLayout",
            details={"target": target, "backend": gpu_backend, "variantKey": key},
        )
        cver = _check_clean_str(
            variant.get("compilerVersion", "slang-2026.1"),
            "compilerVersion",
            details={"target": target, "backend": gpu_backend, "variantKey": key},
        )
        sampler_slots = _check_u32(
            variant.get("samplerSlots", 1),
            "samplerSlots",
            details={"target": target, "backend": gpu_backend, "variantKey": key},
        )

        entry: dict[str, Any] = {
            "variantKey": key,
            "shaderHash": shader_hash,
            "defines": clean_defines,
            "layout": layout,
            "passRtFormats": clean_rt_formats,
            "vertexLayout": vlayout,
            "backend": gpu_backend,
            "compilerVersion": cver,
            "outputOrientation": norm_orient,
            "samplerSlots": sampler_slots,
            "binaryHash": binary_hash,
            "tier": tier,
        }
        if stage is not None:
            entry["stage"] = stage
        if reflection_sha is not None:
            entry["reflectionSha256"] = reflection_sha
        compiled_by_key[key] = entry

    for req_key in required_keys:
        if req_key not in compiled_by_key:
            if not any(item["variantKey"] == req_key for item in uncompiled_required):
                uncompiled_required.append(
                    {"variantKey": req_key, "backend": gpu_backend, "reason": "missing_required_variant"}
                )

    if uncompiled_required:
        uncompiled_required.sort(key=lambda u: (u["variantKey"].encode("utf-8"), u["reason"]))
        names = ", ".join(f"{u['variantKey']}({u['reason']})" for u in uncompiled_required)
        raise ResolveError(
            "uncompiled_shader_variant",
            f"Packaging blocked: required shader variants for backend '{gpu_backend}' are uncompiled/missing: {names}",
            {"target": target, "backend": gpu_backend, "missing": uncompiled_required},
        )

    tiers: dict[str, list[dict[str, Any]]] = {t: [] for t in TIERS}
    for key in sorted(compiled_by_key, key=lambda s: s.encode("utf-8")):
        entry = compiled_by_key[key]
        tiers[entry["tier"]].append(entry)

    return {
        "schemaVersion": 1,
        "target": target,
        "backendType": gpu_backend,
        "diskCacheHeader": cache_header,
        "builtinPipelines": [dict(p) for p in RUNTIME2D_BUILTIN_PIPELINES],
        "builtinPipelinesRequired": len(RUNTIME2D_BUILTIN_PIPELINES),
        "requiredVariants": sorted(seen_required, key=lambda s: s.encode("utf-8")),
        "tiers": tiers,
        "totalVariants": len(compiled_by_key),
        "filteredOutCount": filtered_out,
    }
