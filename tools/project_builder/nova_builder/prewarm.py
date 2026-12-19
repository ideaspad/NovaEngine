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
from .prewarm_metal import verify_nvsh_v2_bytes
from .profiles import ResolveError

SUPPORTED_BACKENDS = ("Vulkan", "WebGL2", "Metal")
TIERS = ("bootstrap", "scene", "optional")
VALID_STAGES = ("vertex", "fragment", "compute")
VALID_ORIENTATIONS = {
    "default_fb": "default_fb",
    "direct": "default_fb",
    "fbo": "fbo",
    "offscreen_fbo": "fbo",
}
HEX64_RE = re.compile(r"^[0-9a-fA-F]{64}$")

# Built-in Runtime2D pipelines must be accounted independently even when the project table is empty (C08-01 §6.4).
RUNTIME2D_BUILTIN_PIPELINES: tuple[dict[str, Any], ...] = (
    {"name": "Runtime2D.QuadAlpha", "vertexStrideBytes": 48, "blendMode": "alpha"},
    {"name": "Runtime2D.QuadPremul", "vertexStrideBytes": 48, "blendMode": "premultiplied"},
    {"name": "Runtime2D.MeshAlpha", "vertexStrideBytes": 20, "blendMode": "alpha"},
    {"name": "Runtime2D.MeshPremul", "vertexStrideBytes": 20, "blendMode": "premultiplied"},
)


def _resolve_variant_key(variant: dict[str, Any], target: str, gpu_backend: str) -> str:
    """Resolve full canonical variant identity (C08-01 §5.1), rejecting truncated identities."""
    identities = variant.get("variantIdentities")
    if identities is not None:
        if not isinstance(identities, dict):
            raise ResolveError(
                "invalid_shader_variant",
                "Shader variant 'variantIdentities' must be a JSON object",
                {"target": target, "backend": gpu_backend},
            )
        if gpu_backend in identities:
            full_id = identities[gpu_backend]
            if not isinstance(full_id, str) or not HEX64_RE.fullmatch(full_id):
                raise ResolveError(
                    "invalid_shader_variant",
                    f"Shader variantIdentities['{gpu_backend}'] must be a full 64-hex SHA-256 identity (no truncation)",
                    {"target": target, "backend": gpu_backend, "variantKey": str(full_id)},
                )
            return full_id.lower()
    key = variant.get("variantKey")
    if not isinstance(key, str) or not key.strip():
        raise ResolveError("invalid_shader_variant", "Shader variant missing variantKey", {"variant": variant})
    return key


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
    cache_header = {
        "gpuVendorId": int(project_config.get("gpuVendorId", 0)),
        "deviceId": int(project_config.get("deviceId", 0)),
        "driverVersion": str(project_config.get("driverVersion", "0.0.0")),
        "backendType": gpu_backend,
        "engineCacheVersion": int(engine_cache_version),
        "buildId": build_id,
    }

    if gpu_backend == "None":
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
            "filteredOutCount": len(project_config.get("shaderVariants", [])),
        }

    if gpu_backend not in SUPPORTED_BACKENDS:
        raise ResolveError(
            "unsupported_shader_backend",
            f"Unsupported GPU backend '{gpu_backend}' for shader prewarm table",
            {"target": target, "backend": gpu_backend},
        )

    raw_required = list(project_config.get("requiredShaderVariants", []))
    required_keys: list[str] = []
    seen_required: set[str] = set()
    for rk in raw_required:
        if not isinstance(rk, str) or not rk.strip():
            raise ResolveError(
                "invalid_shader_variant",
                "requiredShaderVariants entries must be non-empty strings",
                {"target": target, "backend": gpu_backend},
            )
        if rk not in seen_required:
            seen_required.add(rk)
            required_keys.append(rk)
    raw_variants = list(project_config.get("shaderVariants", []))

    compiled_by_key: dict[str, dict[str, Any]] = {}
    filtered_out = 0
    uncompiled_required: list[dict[str, Any]] = []

    for variant in raw_variants:
        if not isinstance(variant, dict):
            raise ResolveError(
                "invalid_shader_variant",
                "Shader variant entry must be a JSON object",
                {"target": target, "backend": gpu_backend},
            )
        backend = variant.get("backend")
        if backend != gpu_backend:
            filtered_out += 1
            continue
        key = _resolve_variant_key(variant, target, gpu_backend)
        tier = variant.get("tier", "scene")
        if tier not in TIERS:
            raise ResolveError(
                "invalid_shader_variant",
                f"Shader variant '{key}' has unsupported tier '{tier}' (expected one of {', '.join(TIERS)})",
                {"target": target, "backend": gpu_backend, "variantKey": key, "tier": tier},
            )
        is_compiled = bool(variant.get("compiled", False))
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
        if not isinstance(binary_hash, str) or not HEX64_RE.fullmatch(binary_hash) or binary_hash == ("0" * 64):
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
        if stage is not None and stage not in VALID_STAGES:
            raise ResolveError(
                "invalid_shader_variant",
                f"Shader variant '{key}' has invalid stage '{stage}' (expected vertex, fragment, or compute)",
                {"target": target, "backend": gpu_backend, "variantKey": key, "stage": stage},
            )

        reflection_sha = variant.get("reflectionSha256")
        if reflection_sha is not None:
            if not isinstance(reflection_sha, str) or not HEX64_RE.fullmatch(reflection_sha) or reflection_sha == ("0" * 64):
                raise ResolveError(
                    "invalid_shader_variant",
                    f"Shader variant '{key}' requires a non-zero 64-hex SHA-256 reflectionSha256",
                    {"target": target, "backend": gpu_backend, "variantKey": key},
                )

        raw_orient = variant.get("outputOrientation", "default_fb")
        if not isinstance(raw_orient, str) or raw_orient not in VALID_ORIENTATIONS:
            raise ResolveError(
                "invalid_shader_variant",
                f"Shader variant '{key}' has unsupported outputOrientation '{raw_orient}'",
                {"target": target, "backend": gpu_backend, "variantKey": key},
            )
        norm_orient = VALID_ORIENTATIONS[raw_orient]

        shader_hash = variant.get("inputDigest") or variant.get("shaderHash") or binary_hash
        if not isinstance(shader_hash, str) or not shader_hash.strip():
            raise ResolveError(
                "invalid_shader_variant",
                f"Shader variant '{key}' has invalid shaderHash",
                {"target": target, "backend": gpu_backend, "variantKey": key},
            )

        layout = variant.get("layoutSha256") or variant.get("layout", "std140")
        if not isinstance(layout, str) or not layout.strip():
            raise ResolveError(
                "invalid_shader_variant",
                f"Shader variant '{key}' has invalid layout",
                {"target": target, "backend": gpu_backend, "variantKey": key},
            )

        entry: dict[str, Any] = {
            "variantKey": key,
            "shaderHash": shader_hash,
            "defines": sorted(variant.get("defines", [])),
            "layout": layout,
            "passRtFormats": list(variant.get("passRtFormats", ["RGBA8_UNORM"])),
            "vertexLayout": variant.get("vertexLayout", "pos2_uv2_col4"),
            "backend": gpu_backend,
            "compilerVersion": variant.get("compilerVersion", "slang-2026.1"),
            "outputOrientation": norm_orient,
            "samplerSlots": int(variant.get("samplerSlots", 1)),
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
        names = ", ".join(f"{u['variantKey']}({u['reason']})" for u in uncompiled_required)
        raise ResolveError(
            "uncompiled_shader_variant",
            f"Packaging blocked: required shader variants for backend '{gpu_backend}' are uncompiled/missing: {names}",
            {"target": target, "backend": gpu_backend, "missing": uncompiled_required},
        )

    tiers: dict[str, list[dict[str, Any]]] = {t: [] for t in TIERS}
    for key in sorted(compiled_by_key):
        entry = compiled_by_key[key]
        tiers[entry["tier"]].append(entry)

    return {
        "schemaVersion": 1,
        "target": target,
        "backendType": gpu_backend,
        "diskCacheHeader": cache_header,
        "builtinPipelines": [dict(p) for p in RUNTIME2D_BUILTIN_PIPELINES],
        "builtinPipelinesRequired": len(RUNTIME2D_BUILTIN_PIPELINES),
        "requiredVariants": sorted(seen_required),
        "tiers": tiers,
        "totalVariants": len(compiled_by_key),
        "filteredOutCount": filtered_out,
    }
