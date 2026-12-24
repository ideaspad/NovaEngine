"""Canonical P24 test fixtures for V01, V12, V17, Spine+RmlUi+Compute, and Shipping profiles."""
from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import hashlib
from types import MappingProxyType
from typing import Any, Mapping

from .enhanced_routing import (
    DependencyGroupSpec,
    DeviceCapabilitySnapshot,
    EffectRoutingSpec,
    FallbackAssetDecl,
    HEX64_RE,
    SimMode,
    strict_json_dumps,
)


FOUR_NODE_ASSET_GUID = "ab00000000000001"
FALLBACK_ASSET_GUID = "ab00000000000002"
SPINE_HERO_GUID = "0000000000000011"
SPINE_PAGE1_GUID = "0000000000000021"
SPINE_PAGE2_GUID = "0000000000000022"


def canonical_sha256(obj: Any) -> str:
    raw = strict_json_dumps(obj, indent=None, ensure_ascii=True).encode("utf-8")
    return hashlib.sha256(raw).hexdigest()


def _require_non_empty_str(name: str, value: Any) -> str:
    if not isinstance(value, str) or not value.strip() or "\x00" in value:
        raise ValueError(f"{name} must be a non-empty string without NUL characters")
    return value


def _require_hex64(name: str, value: Any) -> str:
    if not isinstance(value, str) or not HEX64_RE.fullmatch(value):
        raise ValueError(f"{name} must be a 64-character lowercase hex digest")
    return value


# ---------------------------------------------------------------------------
# Platform / Device Capability Presets (VFX_ACCEPTANCE §5, ADR-0028)
# ---------------------------------------------------------------------------

DEVICE_PRESETS: Mapping[str, DeviceCapabilitySnapshot] = MappingProxyType({
    "WebGL2Desktop": DeviceCapabilitySnapshot(
        platform="web",
        backend="WebGL2",
        has_vertex_texture_fetch=True,
        has_integer_vertex_attrib=True,
        has_compute_shader=False,
        has_storage_buffer=False,
        has_compute_vertex_storage_read=False,
        has_draw_indexed_indirect=False,
        has_async_completion_receipt=False,
        compute_pipeline_verified=False,
        analytic_pipeline_verified=True,
        has_spine_bridge=False,
        has_gpu_timestamp_query=False,
    ),
    "WebGL2Mobile": DeviceCapabilitySnapshot(
        platform="web",
        backend="WebGL2",
        has_vertex_texture_fetch=True,
        has_integer_vertex_attrib=True,
        has_compute_shader=False,
        has_storage_buffer=False,
        has_compute_vertex_storage_read=False,
        has_draw_indexed_indirect=False,
        has_async_completion_receipt=False,
        compute_pipeline_verified=False,
        analytic_pipeline_verified=True,
        has_spine_bridge=False,
        has_gpu_timestamp_query=False,
    ),
    "AndroidGLES3": DeviceCapabilitySnapshot(
        platform="android",
        backend="GLES3",
        has_vertex_texture_fetch=True,
        has_integer_vertex_attrib=True,
        has_compute_shader=False,
        has_storage_buffer=False,
        has_compute_vertex_storage_read=False,
        has_draw_indexed_indirect=False,
        has_async_completion_receipt=False,
        compute_pipeline_verified=False,
        analytic_pipeline_verified=True,
        has_spine_bridge=True,
        spine_runtime_version=(4, 2, 43),
        has_gpu_timestamp_query=False,
    ),
    "AndroidVulkan11Base": DeviceCapabilitySnapshot(
        platform="android",
        backend="Vulkan",
        vulkan_version="1.1-base",
        has_vertex_texture_fetch=True,
        has_integer_vertex_attrib=True,
        has_compute_shader=True,
        has_storage_buffer=True,
        has_compute_vertex_storage_read=True,
        has_draw_indexed_indirect=False,
        has_async_completion_receipt=True,
        compute_pipeline_verified=True,
        analytic_pipeline_verified=True,
        has_spine_bridge=True,
        spine_runtime_version=(4, 2, 43),
        has_gpu_timestamp_query=True,
    ),
    "AndroidVulkan13Partial": DeviceCapabilitySnapshot(
        platform="android",
        backend="Vulkan",
        vulkan_version="1.3-partial",
        has_vertex_texture_fetch=True,
        has_integer_vertex_attrib=True,
        has_compute_shader=True,
        has_storage_buffer=True,
        has_compute_vertex_storage_read=False,  # Incomplete vertex-stage storage read!
        has_draw_indexed_indirect=False,
        has_async_completion_receipt=False,
        compute_pipeline_verified=False,
        analytic_pipeline_verified=True,
        has_spine_bridge=True,
        spine_runtime_version=(4, 2, 43),
        has_gpu_timestamp_query=False,
    ),
    "AndroidVulkan13Full": DeviceCapabilitySnapshot(
        platform="android",
        backend="Vulkan",
        vulkan_version="1.3-full",
        has_vertex_texture_fetch=True,
        has_integer_vertex_attrib=True,
        has_compute_shader=True,
        has_storage_buffer=True,
        has_compute_vertex_storage_read=True,
        has_draw_indexed_indirect=True,
        has_async_completion_receipt=True,
        compute_pipeline_verified=True,
        analytic_pipeline_verified=True,
        has_spine_bridge=True,
        spine_runtime_version=(4, 2, 43),
        has_gpu_timestamp_query=True,
    ),
    "WindowsD3D12": DeviceCapabilitySnapshot(
        platform="windows",
        backend="D3D12",
        has_vertex_texture_fetch=True,
        has_integer_vertex_attrib=True,
        has_compute_shader=True,
        has_storage_buffer=True,
        has_compute_vertex_storage_read=True,
        has_draw_indexed_indirect=True,
        has_async_completion_receipt=True,
        compute_pipeline_verified=True,
        analytic_pipeline_verified=True,
        has_spine_bridge=True,
        spine_runtime_version=(4, 2, 43),
        has_gpu_timestamp_query=True,
    ),
    "WindowsD3D12DirectOnly": DeviceCapabilitySnapshot(
        platform="windows",
        backend="D3D12",
        has_vertex_texture_fetch=True,
        has_integer_vertex_attrib=True,
        has_compute_shader=True,
        has_storage_buffer=True,
        has_compute_vertex_storage_read=True,
        has_draw_indexed_indirect=False,
        has_async_completion_receipt=True,
        compute_pipeline_verified=True,
        analytic_pipeline_verified=True,
        has_spine_bridge=True,
        spine_runtime_version=(4, 2, 43),
        has_gpu_timestamp_query=True,
    ),
    "IosMetal": DeviceCapabilitySnapshot(
        platform="ios",
        backend="Metal",
        has_vertex_texture_fetch=True,
        has_integer_vertex_attrib=True,
        has_compute_shader=True,
        has_storage_buffer=True,
        has_compute_vertex_storage_read=True,
        has_draw_indexed_indirect=True,
        has_async_completion_receipt=True,
        compute_pipeline_verified=True,
        analytic_pipeline_verified=True,
        has_spine_bridge=True,
        spine_runtime_version=(4, 2, 43),
        has_gpu_timestamp_query=True,
    ),
    "HeadlessNull": DeviceCapabilitySnapshot(
        platform="headless",
        backend="None",
        has_vertex_texture_fetch=False,
        has_integer_vertex_attrib=False,
        has_compute_shader=False,
        has_storage_buffer=False,
        has_compute_vertex_storage_read=False,
        has_draw_indexed_indirect=False,
        has_async_completion_receipt=False,
        compute_pipeline_verified=False,
        analytic_pipeline_verified=False,
        has_spine_bridge=False,
        has_gpu_timestamp_query=False,
    ),
})


def make_four_node_effect(
    mode: SimMode = SimMode.AUTO,
    *,
    has_compute_variants: bool = True,
    has_analytic_variant: bool = True,
    has_cpu_equivalent: bool = True,
    fallback_asset: FallbackAssetDecl | None = None,
    requires_spine: bool = False,
    spine_pages_available: bool = True,
    recovery_history_bounded: bool = True,
) -> EffectRoutingSpec:
    """Build the canonical V01 four-node effect (ab00000000000001):
    - Group G10: emitter 10 (halo, analytic-capable)
    - Group G20_30: emitters 20 (smoke) + 30 (death-velocity sparks, history/cascade dependent)
    - Group G40: emitter 40 (trail, history-dependent)
    """
    if not isinstance(mode, SimMode):
        raise TypeError("mode must be a SimMode")
    if fallback_asset is not None and not isinstance(fallback_asset, FallbackAssetDecl):
        raise TypeError("fallback_asset must be a FallbackAssetDecl or None")
    return EffectRoutingSpec(
        asset_guid=FOUR_NODE_ASSET_GUID,
        requested_mode=mode,
        groups=(
            DependencyGroupSpec(
                group_id="G10_halo",
                emitter_ids=(10,),
                analytic_eligible=True,
                requires_history_or_cascade=False,
                requires_trail_history=False,
                has_analytic_shader_variant=has_analytic_variant,
                has_compute_shader_variant=has_compute_variants,
                has_cpu_equivalent=has_cpu_equivalent,
                requires_continuous_recovery=True,
                recovery_history_bounded=recovery_history_bounded,
            ),
            DependencyGroupSpec(
                group_id="G20_30_smoke_sparks",
                emitter_ids=(20, 30),
                analytic_eligible=False,
                requires_history_or_cascade=True,
                requires_trail_history=False,
                has_analytic_shader_variant=False,
                has_compute_shader_variant=has_compute_variants,
                has_cpu_equivalent=has_cpu_equivalent,
                requires_continuous_recovery=True,
                recovery_history_bounded=recovery_history_bounded,
            ),
            DependencyGroupSpec(
                group_id="G40_trail",
                emitter_ids=(40,),
                analytic_eligible=False,
                requires_history_or_cascade=True,
                requires_trail_history=True,
                has_analytic_shader_variant=False,
                has_compute_shader_variant=has_compute_variants,
                has_cpu_equivalent=has_cpu_equivalent,
                requires_continuous_recovery=True,
                recovery_history_bounded=recovery_history_bounded,
            ),
        ),
        fallback_asset=fallback_asset,
        requires_spine=requires_spine,
        spine_pages_available=spine_pages_available,
    )


def make_clean_shipping_linker_map(
    *,
    spine_enabled: bool = False,
    compute_enabled: bool = False,
    nano_aot: bool = True,
) -> str:
    lines = [
        "00000100 00001200 libnova_foundation.a(memory.cpp.o): nova::Allocator::Allocate",
        "00001300 00002400 libnova_kernel.a(kernel.cpp.o): nova::Kernel::StepFixed",
        "00003700 00003000 libnova_runtime_2d.a(runtime_app.cpp.o): nova::runtime2d::Runtime2DApp::Initialize",
        "00006700 00001800 libnova_ui.a(rmlui_context.cpp.o): nova::ui::RmlContext::Render",
        "00007f00 00001000 libnova_vfx.a(vfx_system.cpp.o): nova::vfx::VfxSystem::StepFixed",
        "00008f00 00000800 libnova_diagnostics.a(log_crash.cpp.o): nova::diag::FailureCaptureBuffer::CaptureSignalSafe",
    ]
    if nano_aot:
        lines.append("00009700 00001000 libnova_das_nano.a(nano_ctx.cpp.o): das::nano::Context::Run")
    if spine_enabled:
        lines.append("0000a700 00002000 libnova_extension_spine.a(spine_bridge.cpp.o): spine::Skeleton::updateWorldTransform")
        lines.append("0000c700 00001000 libnova_spine_2d.a(spine_2d_bridge.cpp.o): nova::spine2d::SpineBridge::EvaluatePose")
    if compute_enabled:
        lines.append("0000d700 00001400 libnova_vfx_compute.a(compute_sim.cpp.o): nova::vfx::VfxComputeDispatcher::Dispatch")
    return "\n".join(lines) + "\n"


def make_common_subset_manifest(
    *,
    target: str = "web",
    backend: str = "WebGL2",
    profile: str = "release-2d-web-static",
    source_revision: str = "7a737b2cc6a06e6b2f9a20aa33ccbf18d2ce3c23",
    gameplay_fingerprint: str = "a" * 64,
) -> dict[str, Any]:
    _require_non_empty_str("target", target)
    _require_non_empty_str("backend", backend)
    _require_non_empty_str("profile", profile)
    _require_non_empty_str("source_revision", source_revision)
    _require_hex64("gameplay_fingerprint", gameplay_fingerprint)
    artifacts = [
        {"path": "content/bootstrap.pak", "role": "logic_content", "sha256": "1" * 64, "sizeBytes": 1024},
        {"path": "content/catalog.npac", "role": "logic_content", "sha256": "2" * 64, "sizeBytes": 4096},
        {"path": f"shaders/{target}/{backend}/pso_prewarm.json", "role": "derived", "sha256": "3" * 64, "sizeBytes": 2048},
    ]
    ui_mod = "ui_rmlui_nofreetype" if target == "web" else "ui_rmlui"
    rhi_mod = f"rhi_{backend.lower()}"
    return {
        "schemaVersion": 2,
        "profileTier": "common-subset",
        "projectName": "nova_pres_sample",
        "sourceRevision": source_revision,
        "gameplayFingerprint": gameplay_fingerprint,
        "target": target,
        "profile": profile,
        "enabledModules": [
            "foundation",
            "kernel",
            "scene",
            "asset_runtime",
            "packaging_runtime",
            "dascript_aot_nano",
            rhi_mod,
            "graphics_2d",
            "vfx_2d_cpu",
            ui_mod,
        ],
        "capabilityTable": {
            "gpuBackend": backend,
            "actualBackend": backend,
            "scriptProfile": "standalone-aot-static",
            "hasDebugDraw": False,
            "hasAiProbe": False,
            "hasValidationLayer": False,
            "hasMockPlatformSdk": False,
        },
        "compileDefines": {
            "NOVA_DIAG_PROFILE_MODE": "SHIPPING",
            "NOVA_SHIPPING": 1,
            "NOVA_DIAG_ENABLE_DEBUG_DRAW": 0,
            "NOVA_DIAG_ENABLE_HEAVY_TRACE": 0,
        },
        "computeProfile": {
            "enabled": False,
            "directDrawVerified": False,
            "indirectDrawVerified": False,
            "asyncReceiptVerified": False,
        },
        "spineProfile": {
            "enabled": False,
            "assets": [],
        },
        "shaderPackage": {
            "schemaVersion": 2,
            "target": target,
            "backend": backend,
            "graphicsUses": [
                {"origin": "builtin", "materialId": "vfx_analytic_quad", "passId": "main", "layoutSha256": "4" * 64}
            ],
            "computeKernels": [],
            "computeUses": [],
        },
        "thirdPartyLicenses": [
            {"name": "nova_foundation", "license": "MIT (Godot Engine)"},
            {"name": "RmlUi", "license": "MIT"},
            {"name": "daScript", "license": "BSD-3-Clause"},
        ],
        "scriptBinding": {
            "expectedOpTableSha256": "5" * 64,
            "actualOpTableSha256": "5" * 64,
            "expectedAotModuleSha256": "6" * 64,
            "actualAotModuleSha256": "6" * 64,
        },
        "artifacts": artifacts,
        "digests": {
            "shellDigest": "7" * 64,
            "logicContentDigest": "8" * 64,
            "derivedDigest": "9" * 64,
            "manifestContentSha256": canonical_sha256(artifacts),
        },
        "linkMapSymbols": make_clean_shipping_linker_map(spine_enabled=False, compute_enabled=False).splitlines(),
    }


def make_enhanced_manifest(
    *,
    target: str = "windows",
    backend: str = "D3D12",
    profile: str = "release-2d-windows-static",
    vulkan_tier: str | None = None,
    indirect_verified: bool = True,
    spine_enabled: bool = True,
    source_revision: str = "7a737b2cc6a06e6b2f9a20aa33ccbf18d2ce3c23",
    gameplay_fingerprint: str = "a" * 64,
) -> dict[str, Any]:
    _require_non_empty_str("target", target)
    _require_non_empty_str("backend", backend)
    _require_non_empty_str("profile", profile)
    _require_non_empty_str("source_revision", source_revision)
    _require_hex64("gameplay_fingerprint", gameplay_fingerprint)
    artifacts = [
        {"path": "content/bootstrap.pak", "role": "logic_content", "sha256": "1" * 64, "sizeBytes": 1024},
        {"path": "content/catalog.npac", "role": "logic_content", "sha256": "2" * 64, "sizeBytes": 8192},
        {"path": f"shaders/{target}/{backend}/pso_prewarm.json", "role": "derived", "sha256": "b" * 64, "sizeBytes": 4096},
        {"path": f"shaders/{target}/{backend}/vfx_compute.nvsh", "role": "derived", "sha256": "c" * 64, "sizeBytes": 6144},
    ]
    rhi_mod = f"rhi_{backend.lower()}"
    enabled_mods = [
        "foundation",
        "kernel",
        "scene",
        "asset_runtime",
        "packaging_runtime",
        "dascript_aot_nano",
        rhi_mod,
        "graphics_2d",
        "vfx_2d_cpu",
        "vfx_2d_compute",
        "ui_rmlui",
        "window_shell",
    ]
    licenses = [
        {"name": "nova_foundation", "license": "MIT (Godot Engine)"},
        {"name": "RmlUi", "license": "MIT"},
        {"name": "daScript", "license": "BSD-3-Clause"},
    ]
    spine_profile: dict[str, Any] = {"enabled": False, "assets": []}
    if spine_enabled:
        enabled_mods.extend(["spine_extension", "spine_2d"])
        licenses.append({"name": "Spine Runtime 4.2", "license": "Esoteric Software Spine Runtimes License"})
        spine_profile = {
            "enabled": True,
            "runtimeVersion": "4.2.43",
            "rmluiSpineBranchVerified": True,
            "claimFullCharacterPass": True,
            "assets": [
                {
                    "assetGuid": SPINE_HERO_GUID,
                    "magic": "SPN1",
                    "version": 1,
                    "pages": [
                        {"textureGuid": SPINE_PAGE1_GUID, "width": 512, "height": 512},
                        {"textureGuid": SPINE_PAGE2_GUID, "width": 512, "height": 512},
                    ],
                    "capacityTable": [64, 32, 256, 512, 32, 2048, 4096, 16],
                }
            ],
        }

    cap_table: dict[str, Any] = {
        "gpuBackend": backend,
        "actualBackend": backend,
        "scriptProfile": "standalone-aot-static",
        "hasDebugDraw": False,
        "hasAiProbe": False,
        "hasValidationLayer": False,
        "hasMockPlatformSdk": False,
    }
    if backend == "Vulkan":
        cap_table["vulkanTier"] = vulkan_tier or "1.3-full"

    draw_mode = "indirect" if indirect_verified else "direct"
    return {
        "schemaVersion": 2,
        "profileTier": "enhanced",
        "projectName": "nova_pres_sample",
        "sourceRevision": source_revision,
        "gameplayFingerprint": gameplay_fingerprint,
        "target": target,
        "profile": profile,
        "enabledModules": enabled_mods,
        "capabilityTable": cap_table,
        "compileDefines": {
            "NOVA_DIAG_PROFILE_MODE": "SHIPPING",
            "NOVA_SHIPPING": 1,
            "NOVA_DIAG_ENABLE_DEBUG_DRAW": 0,
            "NOVA_DIAG_ENABLE_HEAVY_TRACE": 0,
        },
        "computeProfile": {
            "enabled": True,
            "directDrawVerified": True,
            "indirectDrawVerified": indirect_verified,
            "asyncReceiptVerified": True,
            "cpuFallbackMasquerade": False,
        },
        "spineProfile": spine_profile,
        "shaderPackage": {
            "schemaVersion": 2,
            "target": target,
            "backend": backend,
            "graphicsUses": [
                {"origin": "builtin", "materialId": "vfx_analytic_quad", "passId": "main", "layoutSha256": "4" * 64}
            ],
            "computeKernels": [
                {
                    "id": "vfx_state_age_compact_v1",
                    "backend": backend,
                    "workgroupSize": [64, 1, 1],
                    "reflectionSha256": "d" * 64,
                },
                {
                    "id": "vfx_cascade_spawn_v1",
                    "backend": backend,
                    "workgroupSize": [64, 1, 1],
                    "reflectionSha256": "e" * 64,
                },
            ],
            "computeUses": [
                {
                    "groupId": "G20_30_smoke_sparks",
                    "kernelId": "vfx_state_age_compact_v1",
                    "stateLayoutSha256": "f" * 64,
                    "drawMode": draw_mode,
                },
                {
                    "groupId": "G40_trail",
                    "kernelId": "vfx_cascade_spawn_v1",
                    "stateLayoutSha256": "f" * 64,
                    "drawMode": draw_mode,
                },
            ],
        },
        "thirdPartyLicenses": licenses,
        "scriptBinding": {
            "expectedOpTableSha256": "5" * 64,
            "actualOpTableSha256": "5" * 64,
            "expectedAotModuleSha256": "6" * 64,
            "actualAotModuleSha256": "6" * 64,
        },
        "artifacts": artifacts,
        "digests": {
            "shellDigest": "0" * 64,
            "logicContentDigest": "8" * 64,
            "derivedDigest": "e" * 64,
            "manifestContentSha256": canonical_sha256(artifacts),
        },
        "linkMapSymbols": make_clean_shipping_linker_map(spine_enabled=spine_enabled, compute_enabled=True).splitlines(),
    }


def make_valid_v01_compute_evidence(
    *,
    backend: str = "D3D12",
    selected_path: str = "ComputeIndirect",
    step: int = 32,
) -> dict[str, Any]:
    _require_non_empty_str("backend", backend)
    _require_non_empty_str("selected_path", selected_path)
    if not isinstance(step, int) or isinstance(step, bool) or step < 0:
        raise ValueError("step must be a non-negative integer")
    return {
        "case": "V01",
        "build": "Development",
        "group": [20, 30],
        "request": "Auto",
        "claimedPath": selected_path,
        "selectedPath": selected_path,
        "declaredBackend": backend,
        "actualBackend": backend,
        "worldPlayDeviceGeneration": "w1:p1:d1",
        "submitId": 32,
        "capture": {
            "computeDispatchCount": 4,
            "storageBarrierVerified": True,
            "drawConsumesWrittenStatePage": True,
            "cpuSyncReadbackDriven": False,
            "indirectArgsVerified": selected_path == "ComputeIndirect",
            "indirectDrawCount": 1 if selected_path == "ComputeIndirect" else 0,
        },
        "stateAndPixels": {
            "missingFile": False,
            "pixelDiffExceeded": False,
            "maxChannelDelta": 0,
        },
        "observed": {
            "step": step,
            "parentX": 1.5,
            "parentY": -2.9,
            "childBirths": [0, 1],
            "dropped20": 1,
            "newSmokeX": 31.5,
        },
        "status": "PASS",
    }
