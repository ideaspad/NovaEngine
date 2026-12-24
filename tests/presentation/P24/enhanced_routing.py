"""P24 Enhanced Profile Routing, Spine+RmlUi+Compute Manifest Verifier, and Shipping Stripping Auditor.

Implements verification contracts for:
- specs/presentation-plan.md & specs/presentation-work.md (P24)
- specs/vfx-plan.md (P24)
- docs/engineering/PRESENTATION_ACCEPTANCE.md (V01, V12, V17)
- docs/engineering/VFX_ACCEPTANCE.md (§2-§6)
- docs/architecture/presentation/vfx.md, particle-compute.md, spine.md, quality.md
- docs/diagnostics.md (Shipping profile compile-time stripping)

Strictly enforces:
- Auto vs CpuOnly vs ForceGpu per dependency group (never cross-reading GPU death events to CPU).
- Explicit fallback asset declarations (never silently dropping trails/cascades/modules).
- ForceGpu whole-instance rejection when Compute/Analytic GPU or Spine requirements are unmet.
- Never claiming Compute passed based on CPU fallback results or unverified capability bits.
- Shipping-profile stripping of Probe, DebugDraw, heavy trace, and test-only symbols.
- Common-subset vs Enhanced profile re-export comparison with identical gameplay fingerprints.
"""
from __future__ import annotations

import sys

sys.dont_write_bytecode = True

from dataclasses import dataclass
from enum import Enum
import hashlib
import json
import math
import re
from typing import Any


HEX16_RE = re.compile(r"^[0-9a-f]{16}$")
HEX64_RE = re.compile(r"^[0-9a-f]{64}$")
SPINE_LOCKED_MAJOR_MINOR = (4, 2)


def _is_strict_int(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def _is_finite_number(value: Any) -> bool:
    return isinstance(value, (int, float)) and not isinstance(value, bool) and math.isfinite(float(value))


def _unique_json_object(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    result: dict[str, Any] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"Duplicate JSON key not allowed: {key!r}")
        result[key] = value
    return result


def strict_json_loads(text: str) -> Any:
    """Strictly parse JSON, rejecting NUL bytes, duplicate keys, NaN/Infinity, and non-finite floats."""
    if not isinstance(text, str):
        raise ValueError("JSON input must be a string")
    if "\x00" in text:
        raise ValueError("NUL character not allowed in JSON")

    def _reject_constant(token: str) -> Any:
        raise ValueError(f"Non-standard JSON constant not allowed: {token}")

    def _strict_float(token: str) -> float:
        val = float(token)
        if not math.isfinite(val):
            raise ValueError(f"Non-finite JSON number not allowed: {token}")
        return val

    return json.loads(
        text,
        object_pairs_hook=_unique_json_object,
        parse_constant=_reject_constant,
        parse_float=_strict_float,
    )


def strict_json_dumps(obj: Any, *, indent: int | None = None, ensure_ascii: bool = True) -> str:
    """Deterministically serialize JSON with sorted keys and strict NaN/Infinity rejection."""
    separators = (",", ":") if indent is None else None
    return json.dumps(
        obj,
        indent=indent,
        sort_keys=True,
        separators=separators,
        ensure_ascii=ensure_ascii,
        allow_nan=False,
    )


def _sorted_unique(items: list[str]) -> list[str]:
    return sorted(dict.fromkeys(items))


class SimMode(str, Enum):
    CPU_ONLY = "CpuOnly"
    AUTO = "Auto"
    FORCE_GPU = "ForceGpu"


class ExecutionPath(str, Enum):
    ANALYTIC_GPU = "AnalyticGpu"
    COMPUTE_DIRECT = "ComputeDirect"
    COMPUTE_INDIRECT = "ComputeIndirect"
    CPU_SOA = "CpuSoa"
    REJECTED = "Rejected"


class DiagnosticCode(str, Enum):
    OK = "Ok"
    FALLBACK_TO_CPU = "FallbackToCpu"
    FALLBACK_ASSET_SELECTED = "FallbackAssetSelected"
    UNSUPPORTED_CAPABILITY = "UnsupportedCapability"
    UNSUPPORTED_PLATFORM = "UnsupportedPlatform"
    MISSING_DEPENDENCY = "MissingDependency"
    NO_EQUIVALENT_PATH = "NoEquivalentPath"
    INVALID_CONFIG = "InvalidConfig"
    COMPUTE_UNVERIFIED = "ComputeUnverified"


@dataclass(frozen=True)
class DeviceCapabilitySnapshot:
    platform: str          # web, android, windows, ios, macos, headless
    backend: str           # WebGL2, GLES3, Vulkan, D3D12, Metal, None
    vulkan_version: str | None = None   # e.g. "1.1-base", "1.2", "1.3-partial", "1.3-full"
    has_vertex_texture_fetch: bool = False
    has_integer_vertex_attrib: bool = False
    has_compute_shader: bool = False
    has_storage_buffer: bool = False
    has_compute_vertex_storage_read: bool = False
    has_draw_indexed_indirect: bool = False
    has_async_completion_receipt: bool = False
    compute_pipeline_verified: bool = False
    analytic_pipeline_verified: bool = False
    # Spine private bridge availability (P03/P16)
    has_spine_bridge: bool = False
    spine_runtime_version: tuple[int, int, int] | None = None
    # Quality/profiling capabilities
    has_gpu_timestamp_query: bool = False
    device_lost: bool = False


@dataclass(frozen=True)
class DependencyGroupSpec:
    group_id: str
    emitter_ids: tuple[int, ...]
    analytic_eligible: bool
    requires_history_or_cascade: bool
    requires_trail_history: bool = False
    has_analytic_shader_variant: bool = False
    has_compute_shader_variant: bool = False
    has_cpu_equivalent: bool = True
    requires_continuous_recovery: bool = True
    recovery_history_bounded: bool = True
    required_for_effect: bool = True


@dataclass(frozen=True)
class FallbackAssetDecl:
    asset_guid: str
    allow_switch: bool = True
    supports_cpu: bool = True
    supports_analytic_gpu: bool = False
    supports_compute: bool = False


@dataclass(frozen=True)
class EffectRoutingSpec:
    asset_guid: str
    requested_mode: SimMode
    groups: tuple[DependencyGroupSpec, ...]
    fallback_asset: FallbackAssetDecl | None = None
    requires_spine: bool = False
    required_spine_version: tuple[int, int] = SPINE_LOCKED_MAJOR_MINOR
    spine_pages_available: bool = True


@dataclass(frozen=True)
class GroupRoutingDecision:
    group_id: str
    emitter_ids: tuple[int, ...]
    selected_path: ExecutionPath
    rejected_candidates: tuple[tuple[str, str], ...]
    diagnostic: DiagnosticCode
    reason: str


@dataclass(frozen=True)
class EffectRoutingDecision:
    accepted: bool
    asset_guid: str
    active_asset_guid: str
    requested_mode: SimMode
    diagnostic: DiagnosticCode
    error_code: str | None
    reason: str
    used_fallback_asset: bool
    preserve_previous_instance: bool
    group_decisions: tuple[GroupRoutingDecision, ...]
    missing_capabilities: tuple[str, ...] = ()


COMPUTE_ELIGIBLE_BACKENDS = frozenset({"D3D12", "Metal", "Vulkan"})
NON_COMPUTE_BACKENDS = frozenset({"WebGL2", "GLES3", "None", "Null"})


def _check_analytic_candidate(
    group: DependencyGroupSpec,
    caps: DeviceCapabilitySnapshot,
) -> tuple[bool, str | None, list[str]]:
    missing: list[str] = []
    if not group.analytic_eligible:
        return False, "group semantics exclude analytic GPU (history/cascade/stateful)", missing
    if group.requires_history_or_cascade:
        return False, "dependency group requires per-particle history or death cascade", missing
    if group.requires_trail_history:
        return False, "trail history cannot be dropped for analytic GPU", missing
    if caps.backend in ("None", "Null"):
        missing.append("GraphicsBackend")
        return False, "headless/null backend cannot execute analytic GPU", missing
    if not group.has_analytic_shader_variant:
        missing.append("AnalyticShaderVariant")
        return False, "missing compiled analytic shader variant", missing
    if not caps.has_vertex_texture_fetch:
        missing.append("VertexTextureFetch")
        return False, "device lacks required vertex texture sampling for curve page", missing
    if not caps.has_integer_vertex_attrib:
        missing.append("IntegerVertexAttrib")
        return False, "device lacks unnormalized integer vertex attribute support", missing
    if not caps.analytic_pipeline_verified:
        missing.append("AnalyticPipelineVerified")
        return False, "analytic GPU pipeline not verified on this device", missing
    return True, None, missing


def _check_compute_candidate(
    group: DependencyGroupSpec,
    caps: DeviceCapabilitySnapshot,
) -> tuple[ExecutionPath | None, str | None, list[str]]:
    missing: list[str] = []
    if caps.backend in NON_COMPUTE_BACKENDS or caps.backend not in COMPUTE_ELIGIBLE_BACKENDS:
        missing.append("ComputeBackend")
        return None, f"backend {caps.backend} does not support enhanced Compute path", missing
    if not caps.has_compute_shader:
        missing.append("Compute")
    if not caps.has_storage_buffer:
        missing.append("StorageBuffer")
    if not caps.has_compute_vertex_storage_read:
        missing.append("VertexStorageRead")
    if missing:
        return None, f"device lacks required compute capabilities: {', '.join(missing)}", missing
    if not group.has_compute_shader_variant:
        missing.append("ComputeShaderVariant")
        return None, "missing compiled compute kernel variant for dependency group", missing
    if not caps.has_async_completion_receipt:
        missing.append("AsyncCompletionReceipt")
        return None, "device lacks bounded async completion receipt path", missing
    if group.requires_continuous_recovery and not group.recovery_history_bounded:
        missing.append("BoundedRecoveryHistory")
        return None, "continuous effect cannot prove bounded recovery history on Compute", missing
    if not caps.compute_pipeline_verified:
        missing.append("ComputePipelineVerified")
        return None, "compute pipeline not empirically verified on this build/device", missing
    if caps.has_draw_indexed_indirect:
        return ExecutionPath.COMPUTE_INDIRECT, None, []
    return ExecutionPath.COMPUTE_DIRECT, None, []


def _check_spine_requirements(
    spec: EffectRoutingSpec,
    caps: DeviceCapabilitySnapshot,
) -> tuple[bool, DiagnosticCode, str | None, str, tuple[str, ...]]:
    if not spec.requires_spine:
        return True, DiagnosticCode.OK, None, "", ()
    if not caps.has_spine_bridge:
        return (
            False,
            DiagnosticCode.UNSUPPORTED_CAPABILITY,
            "UnsupportedCapability",
            "Spine character assembly requested but Spine private bridge is unavailable",
            ("SpineBridge",),
        )
    if caps.spine_runtime_version is None:
        return (
            False,
            DiagnosticCode.MISSING_DEPENDENCY,
            "MissingDependency",
            "Spine runtime version lock missing",
            ("SpineVersionLock",),
        )
    if caps.spine_runtime_version[:2] != spec.required_spine_version:
        return (
            False,
            DiagnosticCode.UNSUPPORTED_CAPABILITY,
            "UnsupportedCapability",
            (
                f"Spine major.minor mismatch: runtime {caps.spine_runtime_version[0]}.{caps.spine_runtime_version[1]} "
                f"vs required {spec.required_spine_version[0]}.{spec.required_spine_version[1]}"
            ),
            ("SpineVersionMatch",),
        )
    if not spec.spine_pages_available:
        return (
            False,
            DiagnosticCode.MISSING_DEPENDENCY,
            "MissingDependency",
            "Required Spine atlas page dependency missing; preserving previous character instance",
            ("SpineAtlasPage",),
        )
    return True, DiagnosticCode.OK, None, "", ()


def evaluate_enhanced_routing(
    spec: EffectRoutingSpec,
    caps: DeviceCapabilitySnapshot,
) -> EffectRoutingDecision:
    """Evaluate per-dependency-group execution routing for Auto / CpuOnly / ForceGpu.

    Follows docs/architecture/presentation/vfx.md §2, effect-asset.md §3, particle-runtime.md §3:
    - Device lost blocks assembly/submission until full rebuild.
    - Spine requirements are checked atomically; failure preserves previous active instance.
    - Auto tries AnalyticGpu -> Compute -> CpuSoa per dependency group.
    - CpuOnly allows only CpuSoa (or explicit CPU fallback asset).
    - ForceGpu allows only AnalyticGpu / ComputeDirect / ComputeIndirect; ANY required group
      failing GPU causes whole-instance rejection (`UnsupportedPlatform` / `UnsupportedCapability`).
    - When Auto or CpuOnly cannot satisfy a group natively, it may switch ONLY to an explicitly
      declared fallback asset with `allow_switch=True`; otherwise fails cleanly.
    """
    if not isinstance(spec, EffectRoutingSpec):
        raise TypeError("spec must be an EffectRoutingSpec")
    if not isinstance(caps, DeviceCapabilitySnapshot):
        raise TypeError("caps must be a DeviceCapabilitySnapshot")
    if not isinstance(spec.requested_mode, SimMode):
        raise TypeError("spec.requested_mode must be a SimMode")
    if not isinstance(spec.asset_guid, str) or not HEX16_RE.fullmatch(spec.asset_guid) or spec.asset_guid == "0000000000000000":
        return EffectRoutingDecision(
            accepted=False,
            asset_guid=str(spec.asset_guid),
            active_asset_guid=str(spec.asset_guid),
            requested_mode=spec.requested_mode,
            diagnostic=DiagnosticCode.INVALID_CONFIG,
            error_code="InvalidArgument",
            reason="assetGuid must be non-zero 16-hex lowercase",
            used_fallback_asset=False,
            preserve_previous_instance=True,
            group_decisions=(),
        )
    if not isinstance(spec.groups, tuple) or not spec.groups:
        return EffectRoutingDecision(
            accepted=False,
            asset_guid=spec.asset_guid,
            active_asset_guid=spec.asset_guid,
            requested_mode=spec.requested_mode,
            diagnostic=DiagnosticCode.INVALID_CONFIG,
            error_code="InvalidArgument",
            reason="effect must declare at least one dependency group",
            used_fallback_asset=False,
            preserve_previous_instance=True,
            group_decisions=(),
        )
    seen_group_ids: set[str] = set()
    seen_emitters: set[int] = set()
    for group in spec.groups:
        if (
            not isinstance(group, DependencyGroupSpec)
            or not isinstance(group.group_id, str)
            or not group.group_id.strip()
            or group.group_id in seen_group_ids
            or not isinstance(group.emitter_ids, tuple)
            or not group.emitter_ids
            or not all(_is_strict_int(eid) and eid > 0 for eid in group.emitter_ids)
        ):
            return EffectRoutingDecision(
                accepted=False,
                asset_guid=spec.asset_guid,
                active_asset_guid=spec.asset_guid,
                requested_mode=spec.requested_mode,
                diagnostic=DiagnosticCode.INVALID_CONFIG,
                error_code="InvalidArgument",
                reason="dependency groups must have unique non-empty group_id and positive integer emitter_ids",
                used_fallback_asset=False,
                preserve_previous_instance=True,
                group_decisions=(),
            )
        seen_group_ids.add(group.group_id)
        for eid in group.emitter_ids:
            if eid in seen_emitters:
                return EffectRoutingDecision(
                    accepted=False,
                    asset_guid=spec.asset_guid,
                    active_asset_guid=spec.asset_guid,
                    requested_mode=spec.requested_mode,
                    diagnostic=DiagnosticCode.INVALID_CONFIG,
                    error_code="InvalidArgument",
                    reason=f"duplicate emitter_id {eid} across dependency groups",
                    used_fallback_asset=False,
                    preserve_previous_instance=True,
                    group_decisions=(),
                )
            seen_emitters.add(eid)
    if caps.device_lost:
        return EffectRoutingDecision(
            accepted=False,
            asset_guid=spec.asset_guid,
            active_asset_guid=spec.asset_guid,
            requested_mode=spec.requested_mode,
            diagnostic=DiagnosticCode.UNSUPPORTED_PLATFORM,
            error_code="DeviceLost",
            reason="device is lost; candidate assembly rejected until device rebuild completes",
            used_fallback_asset=False,
            preserve_previous_instance=True,
            group_decisions=(),
            missing_capabilities=("DeviceReady",),
        )

    spine_ok, spine_diag, spine_err, spine_reason, spine_missing = _check_spine_requirements(spec, caps)
    if not spine_ok:
        return EffectRoutingDecision(
            accepted=False,
            asset_guid=spec.asset_guid,
            active_asset_guid=spec.asset_guid,
            requested_mode=spec.requested_mode,
            diagnostic=spine_diag,
            error_code=spine_err,
            reason=spine_reason,
            used_fallback_asset=False,
            preserve_previous_instance=True,
            group_decisions=(),
            missing_capabilities=spine_missing,
        )

    decisions: list[GroupRoutingDecision] = []
    missing_all: list[str] = []
    any_failed_required = False
    any_cpu_fallback = False

    for group in spec.groups:
        rejected: list[tuple[str, str]] = []

        if spec.requested_mode == SimMode.CPU_ONLY:
            if group.has_cpu_equivalent:
                decisions.append(
                    GroupRoutingDecision(
                        group_id=group.group_id,
                        emitter_ids=group.emitter_ids,
                        selected_path=ExecutionPath.CPU_SOA,
                        rejected_candidates=(),
                        diagnostic=DiagnosticCode.OK,
                        reason="CpuOnly explicitly selected CPU SoA reference path",
                    )
                )
            else:
                rejected.append(("CpuSoa", "group lacks equivalent CPU module"))
                missing_all.append(f"{group.group_id}:CpuEquivalent")
                any_failed_required = any_failed_required or group.required_for_effect
                decisions.append(
                    GroupRoutingDecision(
                        group_id=group.group_id,
                        emitter_ids=group.emitter_ids,
                        selected_path=ExecutionPath.REJECTED,
                        rejected_candidates=tuple(rejected),
                        diagnostic=DiagnosticCode.NO_EQUIVALENT_PATH,
                        reason="CpuOnly requested but group lacks CPU equivalent",
                    )
                )
            continue

        # Analytic GPU check first (both Auto and ForceGpu prefer Analytic over Compute when eligible)
        analytic_ok, analytic_reason, analytic_missing = _check_analytic_candidate(group, caps)
        if analytic_ok:
            decisions.append(
                GroupRoutingDecision(
                    group_id=group.group_id,
                    emitter_ids=group.emitter_ids,
                    selected_path=ExecutionPath.ANALYTIC_GPU,
                    rejected_candidates=(),
                    diagnostic=DiagnosticCode.OK,
                    reason="selected AnalyticGpu vertex evaluation path",
                )
            )
            continue
        if analytic_reason:
            rejected.append(("AnalyticGpu", analytic_reason))

        # Compute GPU check next
        compute_path, compute_reason, compute_missing = _check_compute_candidate(group, caps)
        if compute_path is not None:
            decisions.append(
                GroupRoutingDecision(
                    group_id=group.group_id,
                    emitter_ids=group.emitter_ids,
                    selected_path=compute_path,
                    rejected_candidates=tuple(rejected),
                    diagnostic=DiagnosticCode.OK,
                    reason=f"selected verified {compute_path.value} path",
                )
            )
            continue
        if compute_reason:
            rejected.append(("Compute", compute_reason))

        if spec.requested_mode == SimMode.FORCE_GPU:
            missing_all.extend(compute_missing or analytic_missing)
            any_failed_required = any_failed_required or group.required_for_effect
            decisions.append(
                GroupRoutingDecision(
                    group_id=group.group_id,
                    emitter_ids=group.emitter_ids,
                    selected_path=ExecutionPath.REJECTED,
                    rejected_candidates=tuple(rejected),
                    diagnostic=DiagnosticCode.UNSUPPORTED_CAPABILITY,
                    reason=f"ForceGpu rejected group {group.group_id}: no verified GPU path available",
                )
            )
            continue

        # Auto mode: fallback to CPU SoA if equivalent CPU module exists
        if group.has_cpu_equivalent:
            any_cpu_fallback = True
            missing_all.extend(compute_missing or analytic_missing)
            decisions.append(
                GroupRoutingDecision(
                    group_id=group.group_id,
                    emitter_ids=group.emitter_ids,
                    selected_path=ExecutionPath.CPU_SOA,
                    rejected_candidates=tuple(rejected),
                    diagnostic=DiagnosticCode.FALLBACK_TO_CPU,
                    reason=f"Auto fell back group {group.group_id} to equivalent CPU SoA",
                )
            )
        else:
            rejected.append(("CpuSoa", "group lacks equivalent CPU module"))
            missing_all.append(f"{group.group_id}:NoEquivalentPath")
            any_failed_required = any_failed_required or group.required_for_effect
            decisions.append(
                GroupRoutingDecision(
                    group_id=group.group_id,
                    emitter_ids=group.emitter_ids,
                    selected_path=ExecutionPath.REJECTED,
                    rejected_candidates=tuple(rejected),
                    diagnostic=DiagnosticCode.NO_EQUIVALENT_PATH,
                    reason=f"Auto failed group {group.group_id}: no equivalent GPU or CPU path",
                )
            )

    dedup_missing = tuple(sorted(set(missing_all)))

    if not any_failed_required:
        diag = DiagnosticCode.FALLBACK_TO_CPU if any_cpu_fallback else DiagnosticCode.OK
        return EffectRoutingDecision(
            accepted=True,
            asset_guid=spec.asset_guid,
            active_asset_guid=spec.asset_guid,
            requested_mode=spec.requested_mode,
            diagnostic=diag,
            error_code=None,
            reason="all dependency groups routed cleanly",
            used_fallback_asset=False,
            preserve_previous_instance=False,
            group_decisions=tuple(decisions),
            missing_capabilities=dedup_missing,
        )

    # Whole-instance failure handling: check explicit fallback asset ONLY if declared and compatible!
    fb = spec.fallback_asset
    if (
        isinstance(fb, FallbackAssetDecl)
        and fb.allow_switch
        and isinstance(fb.asset_guid, str)
        and HEX16_RE.fullmatch(fb.asset_guid)
        and fb.asset_guid != "0000000000000000"
    ):
        fb_compatible = False
        fb_path = ExecutionPath.REJECTED
        analytic_ready = (
            caps.backend not in ("None", "Null")
            and caps.has_vertex_texture_fetch
            and caps.has_integer_vertex_attrib
            and caps.analytic_pipeline_verified
        )
        compute_ready = (
            caps.backend in COMPUTE_ELIGIBLE_BACKENDS
            and caps.has_compute_shader
            and caps.has_storage_buffer
            and caps.has_compute_vertex_storage_read
            and caps.has_async_completion_receipt
            and caps.compute_pipeline_verified
        )
        if spec.requested_mode == SimMode.CPU_ONLY and fb.supports_cpu:
            fb_compatible = True
            fb_path = ExecutionPath.CPU_SOA
        elif spec.requested_mode == SimMode.AUTO:
            if fb.supports_analytic_gpu and analytic_ready:
                fb_compatible = True
                fb_path = ExecutionPath.ANALYTIC_GPU
            elif fb.supports_compute and compute_ready:
                fb_compatible = True
                fb_path = ExecutionPath.COMPUTE_INDIRECT if caps.has_draw_indexed_indirect else ExecutionPath.COMPUTE_DIRECT
            elif fb.supports_cpu:
                fb_compatible = True
                fb_path = ExecutionPath.CPU_SOA
        elif spec.requested_mode == SimMode.FORCE_GPU:
            # ForceGpu only accepts an explicit fallback asset if the fallback ALSO runs on GPU!
            if fb.supports_analytic_gpu and analytic_ready:
                fb_compatible = True
                fb_path = ExecutionPath.ANALYTIC_GPU
            elif fb.supports_compute and compute_ready:
                fb_compatible = True
                fb_path = ExecutionPath.COMPUTE_INDIRECT if caps.has_draw_indexed_indirect else ExecutionPath.COMPUTE_DIRECT

        if fb_compatible:
            fb_group = GroupRoutingDecision(
                group_id="fallback_asset",
                emitter_ids=(),
                selected_path=fb_path,
                rejected_candidates=(("primary_asset", f"primary {spec.asset_guid} unsupported; switched to explicit fallback {fb.asset_guid}"),),
                diagnostic=DiagnosticCode.FALLBACK_ASSET_SELECTED,
                reason=f"switched to author-declared fallback asset {fb.asset_guid} on {fb_path.value}",
            )
            return EffectRoutingDecision(
                accepted=True,
                asset_guid=spec.asset_guid,
                active_asset_guid=fb.asset_guid,
                requested_mode=spec.requested_mode,
                diagnostic=DiagnosticCode.FALLBACK_ASSET_SELECTED,
                error_code=None,
                reason=f"explicit fallback asset {fb.asset_guid} selected",
                used_fallback_asset=True,
                preserve_previous_instance=False,
                group_decisions=(fb_group,),
                missing_capabilities=dedup_missing,
            )

    if spec.requested_mode == SimMode.FORCE_GPU:
        return EffectRoutingDecision(
            accepted=False,
            asset_guid=spec.asset_guid,
            active_asset_guid=spec.asset_guid,
            requested_mode=spec.requested_mode,
            diagnostic=DiagnosticCode.UNSUPPORTED_CAPABILITY,
            error_code="UnsupportedPlatform",
            reason="ForceGpu rejected whole effect instance: one or more required groups lack verified GPU path",
            used_fallback_asset=False,
            preserve_previous_instance=True,
            group_decisions=tuple(decisions),
            missing_capabilities=dedup_missing,
        )

    return EffectRoutingDecision(
        accepted=False,
        asset_guid=spec.asset_guid,
        active_asset_guid=spec.asset_guid,
        requested_mode=spec.requested_mode,
        diagnostic=DiagnosticCode.NO_EQUIVALENT_PATH,
        error_code="UnsupportedCapability",
        reason="No equivalent execution path and no compatible explicit fallback asset declared",
        used_fallback_asset=False,
        preserve_previous_instance=True,
        group_decisions=tuple(decisions),
        missing_capabilities=dedup_missing,
    )


# ---------------------------------------------------------------------------
# V01 Compute Anti-Spoofing & Evidence Validator (VFX_ACCEPTANCE §3)
# ---------------------------------------------------------------------------

V01_REFERENCE_CHECKPOINTS: dict[int, dict[str, Any]] = {
    31: {"smokeX": 1.5, "smokeY": -2.9},
    32: {"parentX": 1.5, "parentY": -2.9, "childBirths": [0, 1], "dropped20": 1, "newSmokeX": 31.5},
    33: {"spark0X": 1.55, "spark0Y": -2.95},
    44: {"haloAlpha": 44.0 / 45.0},
    45: {"haloAlpha": 1.0, "haloAngleDeltaRad": 0.75},
    46: {"haloAlpha": 44.0 / 45.0},
    60: {"trailSourceDead": True, "trailTailAlive": True},
    62: {"sparkReusedBirths": [2, 3], "dropped20": 1},
    90: {"haloDead": True, "sparksAlive": True},
    92: {"latchedDrainStep": 92, "acceptedCounts": {"10": 1, "20": 2, "30": 4, "40": 1}},
}


def validate_v01_compute_evidence(record: dict[str, Any]) -> dict[str, Any]:
    """Validate a V01 execution evidence record and strictly prevent CPU-fallback spoofing.

    Checks:
    - Claimed Compute path MUST actually execute Compute (never CpuSoa or AnalyticGpu).
    - Backend MUST be Compute-capable and match declared API (Android Vulkan must not switch to GLES3).
    - Requires real command capture + barrier verification + draw consuming written state page + no CPU sync readback.
    - Distinguishes ComputeDirect vs ComputeIndirect (indirect requires independent DrawIndexedIndirect evidence).
    - Checks V01 reference numeric/discrete/image tolerances and negative-control invariants.
    """
    errors: list[str] = []
    warnings: list[str] = []

    if not isinstance(record, dict):
        return {
            "ok": False,
            "status": "FAIL",
            "errors": ["EVIDENCE_SCHEMA: record must be an object"],
            "warnings": [],
        }

    claimed = record.get("claimedPath")
    selected = record.get("selectedPath")
    declared_backend = record.get("declaredBackend")
    actual_backend = record.get("actualBackend")
    group = record.get("group")

    if not isinstance(group, list) or not group or not all(_is_strict_int(eid) and eid > 0 for eid in group):
        errors.append("EVIDENCE_SCHEMA: group must be a non-empty list of positive integer emitter IDs")
    if not isinstance(claimed, str) or not isinstance(selected, str):
        errors.append("EVIDENCE_SCHEMA: claimedPath and selectedPath must be strings")
        return {"ok": False, "status": "FAIL", "errors": _sorted_unique(errors), "warnings": _sorted_unique(warnings)}

    # Anti-silent-backend-switch (ADR-0028: Android Vulkan must never silently fall back to GLES3)
    if declared_backend == "Vulkan" and actual_backend == "GLES3":
        errors.append("BACKEND_SILENT_SWITCH: Android Vulkan silently switched to GLES3")
    if declared_backend and actual_backend and declared_backend != actual_backend:
        errors.append(f"BACKEND_MISMATCH: declared {declared_backend} != actual {actual_backend}")

    # Hard anti-spoofing: NEVER claim Compute passed based on CPU fallback or Analytic-only halo!
    if claimed in ("Compute", "ComputeDirect", "ComputeIndirect"):
        if selected == "CpuSoa":
            errors.append(
                "COMPUTE_SPOOF_CPU_FALLBACK: claimed Compute passed but selectedPath fell back to CpuSoa"
            )
        elif selected == "AnalyticGpu":
            errors.append(
                "COMPUTE_SPOOF_ANALYTIC: claimed Compute passed but selectedPath executed AnalyticGpu"
            )
        elif selected not in ("ComputeDirect", "ComputeIndirect"):
            errors.append(
                f"COMPUTE_PATH_MISMATCH: claimed {claimed} but selectedPath is '{selected}'"
            )

        if actual_backend in NON_COMPUTE_BACKENDS:
            errors.append(
                f"COMPUTE_UNSUPPORTED_BACKEND: backend '{actual_backend}' cannot claim Compute execution"
            )

        capture = record.get("capture")
        if not isinstance(capture, dict):
            errors.append(
                "MISSING_COMPUTE_CAPTURE: Compute claim requires actual command capture (feature bits alone are insufficient)"
            )
        else:
            if not _is_strict_int(capture.get("computeDispatchCount")) or capture["computeDispatchCount"] <= 0:
                errors.append("COMPUTE_NO_DISPATCH: computeDispatchCount must be > 0")
            if capture.get("storageBarrierVerified") is not True:
                errors.append("COMPUTE_MISSING_BARRIER: storage write->read barrier not verified")
            if capture.get("drawConsumesWrittenStatePage") is not True:
                errors.append("COMPUTE_DISCONNECTED_DRAW: draw call does not consume Compute-written state page")
            if capture.get("cpuSyncReadbackDriven") is not False:
                errors.append("COMPUTE_CPU_SYNC_READBACK: CPU synchronous readback drove next step (forbidden)")
            if claimed == "ComputeIndirect" or selected == "ComputeIndirect":
                if capture.get("indirectArgsVerified") is not True:
                    errors.append("COMPUTE_INDIRECT_UNVERIFIED: ComputeIndirect requires verified DrawIndexedIndirect args")
                if not _is_strict_int(capture.get("indirectDrawCount")) or capture["indirectDrawCount"] <= 0:
                    errors.append("COMPUTE_INDIRECT_NO_DRAW: indirectDrawCount must be > 0")

        # Require non-null run/generation correlation and readback/state proof in Development correctness mode
        if record.get("build") == "Development":
            if not record.get("worldPlayDeviceGeneration"):
                errors.append("MISSING_GENERATION_CORRELATION: worldPlayDeviceGeneration required")
            state_pixels = record.get("stateAndPixels")
            if not isinstance(state_pixels, dict) or state_pixels.get("missingFile"):
                errors.append("MISSING_EVIDENCE_FILE: stateAndPixels evidence missing (must not treat missing file as zero diff)")
            else:
                if state_pixels.get("pixelDiffExceeded") is True:
                    errors.append("IMAGE_TOLERANCE_EXCEEDED: pixel diff exceeded allowed tolerance/count")

    # Verify V01 checkpoint observations when present
    observed = record.get("observed")
    if isinstance(observed, dict):
        step = observed.get("step")
        if _is_strict_int(step) and step in V01_REFERENCE_CHECKPOINTS:
            ref = V01_REFERENCE_CHECKPOINTS[step]
            raw_tol = record.get("floatTolerance", 1e-4)
            if not _is_finite_number(raw_tol) or float(raw_tol) < 0.0:
                errors.append(f"EVIDENCE_SCHEMA: floatTolerance must be a finite non-negative number, got {raw_tol!r}")
            else:
                tol = float(raw_tol)
                for key in sorted(ref.keys()):
                    expected_val = ref[key]
                    if key not in observed:
                        continue
                    actual_val = observed[key]
                    if isinstance(expected_val, float):
                        if not _is_finite_number(actual_val) or abs(float(actual_val) - expected_val) > tol:
                            errors.append(
                                f"V01_NUMERIC_MISMATCH: step {step} {key} expected {expected_val} (+/-{tol}), got {actual_val}"
                            )
                    elif actual_val != expected_val:
                        errors.append(
                            f"V01_DISCRETE_MISMATCH: step {step} {key} expected {expected_val!r}, got {actual_val!r}"
                        )

    if record.get("status") == "PASS" and errors:
        errors.append("INVALID_PASS_CLAIM: status='PASS' contradicts validation failures")

    sorted_errors = _sorted_unique(errors)
    sorted_warnings = _sorted_unique(warnings)
    return {
        "ok": len(sorted_errors) == 0,
        "status": "PASS" if not sorted_errors else "FAIL",
        "errors": sorted_errors,
        "warnings": sorted_warnings,
    }


# ---------------------------------------------------------------------------
# V12 Adaptive Quality 9-Window Hysteresis & GPU Missing-Timing Validator
# ---------------------------------------------------------------------------

def evaluate_v12_quality_windows(
    ratios: list[float | None],
    *,
    initial_tier: int = 3,  # 3=High, 2=Medium, 1=Low, 0=Minimal
    min_tier: int = 0,
    max_tier: int = 3,
    down_threshold: float = 1.0,
    up_threshold: float = 0.8,
    down_consecutive: int = 2,
    up_consecutive: int = 5,
    cooldown_windows: int = 2,
) -> dict[str, Any]:
    """Simulate V12 adaptive quality state machine (docs/architecture/presentation/quality.md §3.1).

    Exact boundary rules:
    - Ratio strictly > 1.0 counts toward downgrade; exactly == 1.0 holds.
    - Ratio strictly < 0.8 counts toward upgrade; exactly == 0.8 holds.
    - 2 consecutive valid windows > 1.0 -> downgrade 1 tier, enter 2-window cooldown.
    - 5 consecutive valid windows < 0.8 -> upgrade 1 tier, enter 2-window cooldown.
    - Invalid window (None / missing GPU sample) resets consecutive streaks and does NOT consume cooldown.
    - Canonical V12 9-window input [1.1, 1.1, 0.7, 0.7, 0.7, 0.7, 0.7, 0.7, 0.7] switches ONLY at windows 2 and 9!
    """
    if not isinstance(ratios, (list, tuple)):
        raise TypeError("ratios must be a sequence of finite floats or None")
    if not (
        _is_strict_int(initial_tier)
        and _is_strict_int(min_tier)
        and _is_strict_int(max_tier)
        and min_tier <= initial_tier <= max_tier
    ):
        raise ValueError("tier bounds must satisfy min_tier <= initial_tier <= max_tier")
    if not (
        _is_strict_int(down_consecutive)
        and _is_strict_int(up_consecutive)
        and _is_strict_int(cooldown_windows)
        and down_consecutive >= 1
        and up_consecutive >= 1
        and cooldown_windows >= 0
    ):
        raise ValueError("consecutive/cooldown window counts must be positive/non-negative ints")
    if not (
        _is_finite_number(down_threshold)
        and _is_finite_number(up_threshold)
        and 0.0 < float(up_threshold) < float(down_threshold)
    ):
        raise ValueError("thresholds must be finite with 0 < up_threshold < down_threshold")

    tier = initial_tier
    high_streak = 0
    low_streak = 0
    cooldown = 0
    switches: list[dict[str, Any]] = []
    window_log: list[dict[str, Any]] = []

    for idx, ratio in enumerate(ratios, start=1):
        if ratio is None or not _is_finite_number(ratio) or float(ratio) < 0.0:
            high_streak = 0
            low_streak = 0
            window_log.append({"window": idx, "ratio": None, "valid": False, "tier": tier, "switched": False})
            continue
        ratio_val = float(ratio)

        if cooldown > 0:
            cooldown -= 1
            high_streak = 0
            low_streak = 0
            window_log.append({"window": idx, "ratio": ratio_val, "valid": True, "tier": tier, "switched": False, "cooldownRemaining": cooldown})
            continue

        switched = False
        if ratio_val > down_threshold:
            high_streak += 1
            low_streak = 0
            if high_streak >= down_consecutive and tier > min_tier:
                prev = tier
                tier -= 1
                high_streak = 0
                cooldown = cooldown_windows
                switched = True
                switches.append({"window": idx, "fromTier": prev, "toTier": tier, "direction": "downgrade"})
        elif ratio_val < up_threshold:
            low_streak += 1
            high_streak = 0
            if low_streak >= up_consecutive and tier < max_tier:
                prev = tier
                tier += 1
                low_streak = 0
                cooldown = cooldown_windows
                switched = True
                switches.append({"window": idx, "fromTier": prev, "toTier": tier, "direction": "upgrade"})
        else:
            high_streak = 0
            low_streak = 0

        window_log.append({"window": idx, "ratio": ratio_val, "valid": True, "tier": tier, "switched": switched})

    return {"finalTier": tier, "switches": switches, "windows": window_log}


def validate_v12_telemetry_sample(sample: dict[str, Any]) -> list[str]:
    """Validate V12 telemetry sample: missing GPU timing must NEVER be reported as 0."""
    if not isinstance(sample, dict):
        return ["V12_SAMPLE_SCHEMA: sample must be an object"]
    errors: list[str] = []
    gpu_state = sample.get("gpuTimingState")
    gpu_ms = sample.get("gpuDurationMs")
    if gpu_state == "Unavailable":
        if gpu_ms is not None:
            errors.append(
                f"V12_MISSING_GPU_ZERO_FILL: gpuTimingState is 'Unavailable' but gpuDurationMs={gpu_ms!r} (must be null, never 0)"
            )
    elif gpu_state == "Available":
        if not _is_finite_number(gpu_ms) or float(gpu_ms) < 0.0:
            errors.append(f"V12_INVALID_GPU_TIMING: Available gpuDurationMs must be finite >= 0, got {gpu_ms!r}")
    else:
        errors.append(f"V12_UNKNOWN_GPU_STATE: gpuTimingState must be 'Available' or 'Unavailable', got {gpu_state!r}")

    if sample.get("overlappedQueuesSummed") is True:
        errors.append("V12_OVERLAP_SUMMED: concurrent queue intervals must not be summed as GPU frame time")
    if sample.get("cpuSubmitMasqueradedAsGpu") is True:
        errors.append("V12_CPU_AS_GPU: CPU submit time must never masquerade as GPU duration")
    return _sorted_unique(errors)


# ---------------------------------------------------------------------------
# Shipping-Profile Symbol / Probe / DebugDraw Stripping Auditor
# ---------------------------------------------------------------------------

SHIPPING_FORBIDDEN_SYMBOL_PATTERNS: tuple[tuple[str, str, str], ...] = (
    # Probe & fault injection
    (r"(?i)\bai_probe\b|libnova_ai_probe|\bAiProbe\w*|\bProbeServer\b", "PROBE_LEAK", "Probe symbol/library"),
    (r"\bnova_r2d_probe_wasm_ready\b", "PROBE_LEAK", "retired nova_r2d_probe_wasm_ready symbol"),
    (r"\bSetFaultInjection\b|\bFaultInjection\w*", "FAULT_INJECT_LEAK", "test-only fault injection hook"),
    # DebugDraw & heavy trace
    (r"(?i)\bdebug_draw\b|libnova_debug_draw|\bDebugDraw\w*", "DEBUG_DRAW_LEAK", "DebugDraw symbol/library"),
    (r"\bScopedCpuZone\b|\bscoped_cpu_zone\b|\bCpuProfiler\b", "HEAVY_TRACE_LEAK", "heavy CPU trace symbol"),
    # Test-only / dev-only harnesses
    (r"\bNullDevice\b|libnova_rhi_null", "TEST_DEVICE_LEAK", "test-only NullDevice"),
    (r"\bDesktopGlyphRasterizer\b", "TEST_SYMBOL_LEAK", "test-only DesktopGlyphRasterizer"),
    (r"\b\w+ForTest\b", "TEST_SYMBOL_LEAK", "test-only *ForTest symbol"),
    (r"\bTestReadback\w*|\bVfxTestReadback\w*", "TEST_READBACK_LEAK", "test-only readback entry"),
    (r"(?i)\bmock_platform_sdk\b|libnova_mock_platform_sdk|\bMockPlatformSdk\b", "DEV_SDK_LEAK", "dev-only mock_platform_sdk"),
    (r"(?i)\bvalidation_layer\b|libnova_validation_layer|\bValidationLayer\b", "DEV_VALIDATION_LEAK", "dev-only validation_layer"),
    # Retired ADR-0020 & forbidden web/release deps
    (r"(?i)libnova_animation\.a|engine[/\\]animation", "RETIRED_MODULE_LEAK", "retired nova_animation module (ADR-0020)"),
)

SPINE_SYMBOL_PATTERNS: tuple[tuple[str, str], ...] = (
    (r"\bspine::|\bspSkeleton\w*|\bspAnimationState\w*", "Spine C++/C runtime symbol"),
    (r"(?i)libnova_(?:extension_)?spine|spine_2d", "Spine extension/bridge library"),
)

COMPUTE_SYMBOL_PATTERNS: tuple[tuple[str, str], ...] = (
    (r"(?i)libnova_vfx_compute|\bVfxComputeDispatcher\b|\bVfxComputeStatePage\b", "VFX Compute runtime symbol/library"),
)

NANO_AOT_FORBIDDEN_SYMBOLS: tuple[str, ...] = (
    "das_yyparse",
    "das2_yyparse",
    "das_yylex",
    "compileDaScript",
    "Module_BuiltIn",
    "simulateProgram",
)


def audit_shipping_artifacts(
    *,
    profile: str,
    symbol_text: str,
    compile_defines: dict[str, Any] | None = None,
    manifest: dict[str, Any] | None = None,
    spine_enabled: bool = False,
    compute_enabled: bool = False,
    script_profile: str = "standalone-aot-static",
) -> dict[str, Any]:
    """Audit a Shipping build's linker map / nm symbol table, compile defines, and manifest."""
    errors: list[str] = []

    if not isinstance(profile, str) or not profile or "\x00" in profile:
        return {"ok": False, "errors": ["SHIPPING_SCHEMA: profile must be a non-empty string"]}
    if not isinstance(symbol_text, str):
        return {"ok": False, "errors": ["SHIPPING_SCHEMA: symbol_text must be a string"]}

    is_shipping = profile.startswith("release-") or profile == "headless"
    if not is_shipping:
        return {"ok": True, "errors": [], "checkedRules": ["non-shipping-skipped"]}

    # 1. Compile-time macro stripping checks (docs/diagnostics.md §1)
    if compile_defines is not None:
        if not isinstance(compile_defines, dict):
            errors.append("SHIPPING_SCHEMA: compile_defines must be an object")
        else:
            if compile_defines.get("NOVA_DIAG_PROFILE_MODE") != "SHIPPING":
                errors.append(
                    f"SHIPPING_MACRO_MISMATCH: NOVA_DIAG_PROFILE_MODE must be 'SHIPPING', got {compile_defines.get('NOVA_DIAG_PROFILE_MODE')!r}"
                )
            if compile_defines.get("NOVA_SHIPPING") not in (1, True, "1", "ON"):
                errors.append(f"SHIPPING_MACRO_MISMATCH: NOVA_SHIPPING must be enabled, got {compile_defines.get('NOVA_SHIPPING')!r}")
            if compile_defines.get("NOVA_DIAG_ENABLE_DEBUG_DRAW") not in (0, False, "0", "OFF"):
                errors.append("SHIPPING_MACRO_MISMATCH: NOVA_DIAG_ENABLE_DEBUG_DRAW must be 0 in Shipping")
            if compile_defines.get("NOVA_DIAG_ENABLE_HEAVY_TRACE") not in (0, False, "0", "OFF"):
                errors.append("SHIPPING_MACRO_MISMATCH: NOVA_DIAG_ENABLE_HEAVY_TRACE must be 0 in Shipping")

    # 2. Symbol / linker map stripping checks
    for pattern, code, desc in SHIPPING_FORBIDDEN_SYMBOL_PATTERNS:
        m = re.search(pattern, symbol_text)
        if m:
            errors.append(f"{code}: Shipping artifact contains forbidden {desc} ('{m.group(0)}')")

    if script_profile in ("standalone-aot-static", "nano-aot", "aot-hybrid-mobile", "aot-headless"):
        for sym in NANO_AOT_FORBIDDEN_SYMBOLS:
            if re.search(rf"\b{re.escape(sym)}\b", symbol_text):
                errors.append(f"NANO_AOT_COMPILER_LEAK: Shipping AOT binary contains daScript compiler symbol '{sym}'")

    # 3. Optional feature zero-dependency isolation checks
    if not spine_enabled:
        for pattern, desc in SPINE_SYMBOL_PATTERNS:
            m = re.search(pattern, symbol_text)
            if m:
                errors.append(f"UNREQUESTED_SPINE_LEAK: Spine disabled build contains {desc} ('{m.group(0)}')")

    if not compute_enabled:
        for pattern, desc in COMPUTE_SYMBOL_PATTERNS:
            m = re.search(pattern, symbol_text)
            if m:
                errors.append(f"UNREQUESTED_COMPUTE_LEAK: Compute disabled build contains {desc} ('{m.group(0)}')")

    # 4. Manifest-level Shipping checks
    if manifest is not None:
        if not isinstance(manifest, dict):
            errors.append("SHIPPING_SCHEMA: manifest must be an object")
        else:
            dev_mods = {"debug_draw", "ai_probe", "validation_layer", "mock_platform_sdk"}
            mods = manifest.get("enabledModules", [])
            if isinstance(mods, list):
                for mod in sorted(str(m) for m in mods):
                    if mod in dev_mods:
                        errors.append(f"SHIPPING_MANIFEST_DEV_MOD: dev-only module '{mod}' enabled in '{profile}'")
            caps = manifest.get("capabilityTable", {})
            if isinstance(caps, dict):
                for flag in ("hasDebugDraw", "hasAiProbe", "hasValidationLayer", "hasMockPlatformSdk"):
                    if caps.get(flag) is True:
                        errors.append(f"SHIPPING_MANIFEST_DEV_CAP: capabilityTable.{flag}=true in '{profile}'")
            if not spine_enabled and isinstance(mods, list) and any(m in ("spine_extension", "spine_2d") for m in mods):
                errors.append("UNREQUESTED_SPINE_MODULE: Spine module listed in common-subset manifest with spineEnabled=false")
            if not compute_enabled and isinstance(mods, list) and any(m in ("vfx_2d_compute", "rhi_compute") for m in mods):
                errors.append("UNREQUESTED_COMPUTE_MODULE: Compute module listed in common-subset manifest with computeEnabled=false")

    sorted_errors = _sorted_unique(errors)
    return {"ok": len(sorted_errors) == 0, "errors": sorted_errors}


# ---------------------------------------------------------------------------
# Combined Spine + RmlUi + Compute Enhanced Manifest Validator (P24 / V17)
# ---------------------------------------------------------------------------

def _canonical_sha256(obj: Any) -> str:
    raw = strict_json_dumps(obj, indent=None, ensure_ascii=True).encode("utf-8")
    return hashlib.sha256(raw).hexdigest()


def validate_enhanced_manifest(manifest: dict[str, Any]) -> dict[str, Any]:
    """Validate a combined P24 presentation manifest (common-subset OR enhanced profile).

    Covers:
    - Profile tier ('common-subset' vs 'enhanced') & target/backend matrix.
    - Spine + RmlUi + Compute co-existence & mutual exclusion rules.
    - Compute shader container (kernels, layouts, uses, workgroup XYZ, digests) and explicit empty table when disabled.
    - Spine SPN1 asset & license/version lock validation when Spine enabled.
    - V17 digest integrity (artifact digests, AOT binding digest, shader package digest).
    - Shipping stripping consistency.
    """
    errors: list[str] = []
    warnings: list[str] = []

    if not isinstance(manifest, dict):
        return {"ok": False, "errors": ["MANIFEST_SCHEMA: root must be object"], "warnings": []}

    profile_tier = manifest.get("profileTier")
    if profile_tier not in ("common-subset", "enhanced"):
        errors.append(f"PROFILE_TIER_INVALID: profileTier must be 'common-subset' or 'enhanced', got {profile_tier!r}")

    target = manifest.get("target")
    profile = manifest.get("profile", "")
    caps = manifest.get("capabilityTable")
    if not isinstance(caps, dict):
        errors.append("MANIFEST_SCHEMA: capabilityTable must be an object")
        return {"ok": False, "errors": errors, "warnings": warnings}

    backend = caps.get("gpuBackend")
    raw_modules = manifest.get("enabledModules", [])
    if not isinstance(raw_modules, list) or not all(isinstance(m, str) and bool(m) for m in raw_modules):
        errors.append("MANIFEST_SCHEMA: enabledModules must be a list of non-empty strings")
        enabled_modules: set[str] = set()
    else:
        enabled_modules = set(raw_modules)

    # 1. RmlUi mutual exclusion & presence
    has_rmlui_full = "ui_rmlui" in enabled_modules
    has_rmlui_nofreetype = "ui_rmlui_nofreetype" in enabled_modules
    if has_rmlui_full and has_rmlui_nofreetype:
        errors.append("RMLUI_CONFLICT: ui_rmlui and ui_rmlui_nofreetype are mutually exclusive")
    rmlui_enabled = has_rmlui_full or has_rmlui_nofreetype

    if target == "headless":
        if rmlui_enabled or "spine_2d" in enabled_modules or "vfx_2d_compute" in enabled_modules:
            errors.append("HEADLESS_GRAPHICS_LEAK: headless manifest cannot enable RmlUi, Spine, or VFX Compute")

    # 2. Compute routing & shader container rules
    compute_cfg = manifest.get("computeProfile")
    compute_enabled = bool(isinstance(compute_cfg, dict) and compute_cfg.get("enabled") is True)
    shader_pkg = manifest.get("shaderPackage")
    if not isinstance(shader_pkg, dict):
        errors.append("SHADER_PKG_MISSING: manifest must include shaderPackage summary")
    else:
        compute_uses = shader_pkg.get("computeUses")
        if compute_uses is None or not isinstance(compute_uses, list):
            errors.append("SHADER_PKG_COMPUTE_TABLE: shaderPackage.computeUses must be an explicit list (empty when disabled)")
            compute_uses = []
        if not compute_enabled:
            if compute_uses:
                errors.append("COMMON_SUBSET_COMPUTE_LEAK: computeUses must be empty when Compute is disabled")
            if "vfx_2d_compute" in enabled_modules:
                errors.append("COMMON_SUBSET_COMPUTE_MODULE: vfx_2d_compute enabled while computeProfile.enabled is false")
        else:
            if profile_tier != "enhanced":
                errors.append("COMPUTE_REQUIRES_ENHANCED: Compute cannot be enabled in common-subset profileTier")
            if backend in NON_COMPUTE_BACKENDS or backend not in COMPUTE_ELIGIBLE_BACKENDS:
                errors.append(
                    f"COMPUTE_UNSUPPORTED_BACKEND: Compute cannot be enabled for {target}/{backend}"
                )
            if backend == "Vulkan":
                vk_tier = caps.get("vulkanTier")
                if vk_tier not in ("1.1-base", "1.2", "1.3-partial", "1.3-full"):
                    errors.append(f"VULKAN_TIER_INVALID: missing or invalid capabilityTable.vulkanTier ({vk_tier!r})")
                if caps.get("actualBackend") == "GLES3":
                    errors.append("VULKAN_SILENT_GLES_FALLBACK: Android Vulkan must never silently fall back to GLES3")
            if "vfx_2d_compute" not in enabled_modules:
                errors.append("COMPUTE_MISSING_MODULE: vfx_2d_compute must be in enabledModules when Compute is enabled")
            if not compute_uses:
                errors.append("COMPUTE_EMPTY_USES: enhanced Compute manifest must declare at least one verified computeUse")
            kernels = shader_pkg.get("computeKernels")
            pipelines_v3 = shader_pkg.get("computePipelines")
            if kernels is None and isinstance(pipelines_v3, list):
                # Support P02/P08/P18 unified schemaVersion=3 computePipelines + computeUses tuple format
                if not pipelines_v3:
                    errors.append("COMPUTE_EMPTY_PIPELINES: enhanced schemaVersion=3 manifest must declare computePipelines")
                else:
                    pipe_keys: set[str] = set()
                    pipe_caps: dict[str, set[str]] = {}
                    for pidx, pipe in enumerate(pipelines_v3):
                        if not isinstance(pipe, dict):
                            errors.append(f"COMPUTE_PIPELINE_SCHEMA: computePipelines[{pidx}] must be object")
                            continue
                        pkey = pipe.get("computePipelineKey")
                        if not isinstance(pkey, str) or not pkey or pkey in pipe_keys:
                            errors.append(f"COMPUTE_PIPELINE_KEY: duplicate or empty computePipelineKey at index {pidx}")
                        else:
                            pipe_keys.add(pkey)
                        wg = pipe.get("workgroupSize")
                        if (not isinstance(wg, list) or len(wg) != 3
                                or not all(_is_strict_int(v) and v >= 1 for v in wg)
                                or (wg[0] * wg[1] * wg[2]) > 1024):
                            errors.append(f"COMPUTE_WORKGROUP_INVALID: pipeline '{pkey}' requires [x,y,z]>=1 with x*y*z<=1024")
                        shm = pipe.get("sharedMemoryBytes", 0)
                        if not _is_strict_int(shm) or shm < 0 or shm > 65536:
                            errors.append(f"COMPUTE_SHARED_MEM_INVALID: pipeline '{pkey}' sharedMemoryBytes must be 0..65536")
                        req_caps = pipe.get("requiredCapabilities", [])
                        if not isinstance(req_caps, list) or "Compute" not in req_caps:
                            errors.append(f"COMPUTE_CAPS_MISSING: pipeline '{pkey}' requiredCapabilities must include 'Compute'")
                            pipe_caps[str(pkey)] = set()
                        else:
                            pipe_caps[str(pkey)] = set(req_caps)
                        if not isinstance(pipe.get("outputLayoutSha256"), str) or not HEX64_RE.fullmatch(pipe["outputLayoutSha256"]):
                            errors.append(f"COMPUTE_OUTPUT_LAYOUT_SHA: pipeline '{pkey}' missing valid 64-hex outputLayoutSha256")
                    for uidx, use in enumerate(compute_uses):
                        if not isinstance(use, (list, tuple)) or len(use) != 8:
                            errors.append(f"COMPUTE_USE_V3_SCHEMA: computeUses[{uidx}] must be 8-element tuple")
                            continue
                        _, _, _, _, _, draw_mode, _, c_pkey = use
                        if c_pkey not in pipe_keys:
                            errors.append(f"COMPUTE_USE_UNKNOWN_PIPELINE: computeUses[{uidx}] references unknown pipeline {c_pkey!r}")
                        if draw_mode not in ("DirectInstanced", "IndirectIndexed"):
                            errors.append(f"COMPUTE_USE_DRAW_MODE: computeUses[{uidx}] drawMode must be DirectInstanced or IndirectIndexed")
                        if draw_mode == "IndirectIndexed":
                            if not compute_cfg.get("indirectDrawVerified"):
                                errors.append(f"COMPUTE_INDIRECT_UNVERIFIED: computeUses[{uidx}] uses IndirectIndexed without indirectDrawVerified=true")
                            if "IndirectIndexed" not in pipe_caps.get(str(c_pkey), set()):
                                errors.append(f"COMPUTE_INDIRECT_CAP_MISSING: pipeline '{c_pkey}' lacks 'IndirectIndexed' capability")
            elif not isinstance(kernels, list) or not kernels:
                errors.append("COMPUTE_EMPTY_KERNELS: enhanced Compute manifest must declare computeKernels")
            else:
                kernel_ids: set[str] = set()
                for idx, kern in enumerate(kernels):
                    if not isinstance(kern, dict):
                        errors.append(f"COMPUTE_KERNEL_SCHEMA: kernel[{idx}] must be object")
                        continue
                    kid = kern.get("id")
                    if not isinstance(kid, str) or not kid or kid in kernel_ids:
                        errors.append(f"COMPUTE_KERNEL_ID: duplicate or empty kernel id at index {idx}")
                    else:
                        kernel_ids.add(kid)
                    wg = kern.get("workgroupSize")
                    if (not isinstance(wg, list) or len(wg) != 3
                            or not all(_is_strict_int(v) and v > 0 for v in wg)):
                        errors.append(f"COMPUTE_WORKGROUP_INVALID: kernel '{kid}' requires positive [x,y,z] workgroupSize")
                    if not isinstance(kern.get("reflectionSha256"), str) or not HEX64_RE.fullmatch(kern["reflectionSha256"]):
                        errors.append(f"COMPUTE_REFLECTION_SHA: kernel '{kid}' missing valid 64-hex reflectionSha256")
                    if kern.get("backend") != backend:
                        errors.append(f"COMPUTE_KERNEL_BACKEND: kernel '{kid}' backend {kern.get('backend')!r} != {backend!r}")
                for uidx, use in enumerate(compute_uses):
                    if not isinstance(use, dict):
                        errors.append(f"COMPUTE_USE_SCHEMA: computeUses[{uidx}] must be object")
                        continue
                    if use.get("kernelId") not in kernel_ids:
                        errors.append(f"COMPUTE_USE_UNKNOWN_KERNEL: computeUses[{uidx}] references unknown kernel {use.get('kernelId')!r}")
                    if not isinstance(use.get("stateLayoutSha256"), str) or not HEX64_RE.fullmatch(use["stateLayoutSha256"]):
                        errors.append(f"COMPUTE_USE_LAYOUT_SHA: computeUses[{uidx}] missing valid stateLayoutSha256")
                    if use.get("drawMode") not in ("direct", "indirect", "DirectInstanced", "IndirectIndexed"):
                        errors.append(f"COMPUTE_USE_DRAW_MODE: computeUses[{uidx}] drawMode must be direct/indirect/DirectInstanced/IndirectIndexed")
                    if use.get("drawMode") in ("indirect", "IndirectIndexed") and not compute_cfg.get("indirectDrawVerified"):
                        errors.append(f"COMPUTE_INDIRECT_UNVERIFIED: computeUses[{uidx}] uses indirect draw without indirectDrawVerified=true")
            if compute_cfg.get("asyncReceiptVerified") is not True:
                errors.append("COMPUTE_NO_ASYNC_RECEIPT: Compute profile requires asyncReceiptVerified=true")
            if compute_cfg.get("cpuFallbackMasquerade") is True:
                errors.append("COMPUTE_SPOOF_CPU_FALLBACK: computeProfile must not mark CPU fallback as Compute")

    # 3. Spine + RmlUi combined validation
    spine_cfg = manifest.get("spineProfile")
    spine_enabled = bool(isinstance(spine_cfg, dict) and spine_cfg.get("enabled") is True)
    if not spine_enabled:
        if "spine_2d" in enabled_modules or "spine_extension" in enabled_modules:
            errors.append("SPINE_DISABLED_MODULE_LEAK: Spine modules enabled while spineProfile.enabled is false")
        if spine_cfg and spine_cfg.get("assets"):
            errors.append("SPINE_DISABLED_ASSETS: Spine assets declared while spineProfile.enabled is false")
    else:
        if "spine_2d" not in enabled_modules or "spine_extension" not in enabled_modules:
            errors.append("SPINE_MISSING_MODULES: spineProfile.enabled requires both spine_extension and spine_2d")
        ver = spine_cfg.get("runtimeVersion")
        if not isinstance(ver, str) or not re.fullmatch(r"4\.2\.\d+", ver):
            errors.append(f"SPINE_VERSION_LOCK: Spine runtimeVersion must match locked 4.2.x, got {ver!r}")
        licenses = manifest.get("thirdPartyLicenses", [])
        has_spine_license = any(
            isinstance(lic, dict) and str(lic.get("name", "")).lower().startswith("spine")
            and bool(lic.get("license")) and lic.get("license") not in ("UNKNOWN", "MISSING")
            for lic in licenses
        )
        if not has_spine_license:
            errors.append("SPINE_LICENSE_MISSING: Spine enabled without valid thirdPartyLicenses entry")
        assets = spine_cfg.get("assets", [])
        if not isinstance(assets, list) or not assets:
            errors.append("SPINE_EMPTY_ASSETS: spineProfile.enabled requires at least one validated SPN1 asset")
        for aidx, asset in enumerate(assets):
            if not isinstance(asset, dict):
                errors.append(f"SPINE_ASSET_SCHEMA: spineProfile.assets[{aidx}] must be object")
                continue
            guid = asset.get("assetGuid", "")
            if not isinstance(guid, str) or not HEX16_RE.fullmatch(guid) or guid == "0000000000000000":
                errors.append(f"SPINE_ASSET_GUID: invalid assetGuid at index {aidx}")
            if asset.get("magic") != "SPN1" or asset.get("version") != 1:
                errors.append(f"SPINE_ASSET_HEADER: asset '{guid}' must use SPN1 v1 header")
            pages = asset.get("pages", [])
            if not isinstance(pages, list) or not pages:
                errors.append(f"SPINE_ASSET_PAGES: asset '{guid}' must declare non-empty atlas page table")
            else:
                seen_page_guids: set[str] = set()
                for pg in pages:
                    pguid = pg.get("textureGuid") if isinstance(pg, dict) else None
                    if not isinstance(pguid, str) or not HEX16_RE.fullmatch(pguid) or pguid == "0000000000000000":
                        errors.append(f"SPINE_PAGE_GUID: asset '{guid}' has invalid page textureGuid {pguid!r}")
                    elif pguid in seen_page_guids:
                        errors.append(f"SPINE_DUPLICATE_PAGE_GUID: asset '{guid}' duplicates textureGuid {pguid}")
                    else:
                        seen_page_guids.add(pguid)
            cap_table = asset.get("capacityTable")
            if not isinstance(cap_table, list) or len(cap_table) != 8 or not all(_is_strict_int(v) and v >= 0 for v in cap_table):
                errors.append(f"SPINE_CAPACITY_TABLE: asset '{guid}' requires 8 non-negative u32 entries")

        # Combined Spine + RmlUi branch check (specs/presentation-work.md附加前置)
        if rmlui_enabled:
            if spine_cfg.get("claimFullCharacterPass") is True and spine_cfg.get("rmluiSpineBranchVerified") is not True:
                errors.append(
                    "SPINE_RMLUI_UNVERIFIED: cannot claim full character V15/V16 pass without rmluiSpineBranchVerified=true"
                )
        # Anti-spoofing: MockPrivateBridge (officialVendorAdmitted=false) must never claim official V15 vendor pass
        if spine_cfg.get("claimOfficialVendorV15Pass") is True and spine_cfg.get("officialVendorAdmitted") is not True:
            errors.append(
                "SPINE_VENDOR_SPOOF: cannot claim official Spine 4.2 V15 parity when officialVendorAdmitted is not true (MockPrivateBridge only)"
            )

    # 4. V17 Digest & Binding Integrity checks
    digests = manifest.get("digests")
    if not isinstance(digests, dict):
        errors.append("DIGESTS_MISSING: manifest requires digests block")
    else:
        for key in ("shellDigest", "logicContentDigest", "derivedDigest", "manifestContentSha256"):
            val = digests.get(key)
            if not isinstance(val, str) or not HEX64_RE.fullmatch(val):
                errors.append(f"DIGEST_INVALID: digests.{key} must be 64-hex SHA-256")

        # Verify manifestContentSha256 matches declared artifacts table if artifacts are present
        artifacts = manifest.get("artifacts")
        if isinstance(artifacts, list) and artifacts:
            computed_art_sha = _canonical_sha256(artifacts)
            if digests.get("manifestContentSha256") != computed_art_sha:
                errors.append(
                    f"V17_MANIFEST_CONTENT_MISMATCH: digests.manifestContentSha256 ({digests.get('manifestContentSha256')}) "
                    f"!= computed artifacts digest ({computed_art_sha})"
                )

    script_binding = manifest.get("scriptBinding")
    if isinstance(script_binding, dict):
        expected_op_sha = script_binding.get("expectedOpTableSha256")
        actual_op_sha = script_binding.get("actualOpTableSha256")
        if expected_op_sha and actual_op_sha and expected_op_sha != actual_op_sha:
            errors.append(
                f"V17_OPTABLE_MISMATCH: script opTable mismatch ({expected_op_sha} != {actual_op_sha})"
            )
        expected_aot_sha = script_binding.get("expectedAotModuleSha256")
        actual_aot_sha = script_binding.get("actualAotModuleSha256")
        if expected_aot_sha and actual_aot_sha and expected_aot_sha != actual_aot_sha:
            errors.append(
                f"V17_AOT_MODULE_MISMATCH: Nano AOT module identity mismatch ({expected_aot_sha} != {actual_aot_sha})"
            )

    # 5. Shipping profile checks
    if isinstance(profile, str) and (profile.startswith("release-") or profile == "headless"):
        link_syms = manifest.get("linkMapSymbols", [])
        if not isinstance(link_syms, list) or not all(isinstance(s, str) for s in link_syms):
            errors.append("MANIFEST_SCHEMA: linkMapSymbols must be a list of strings")
            symbol_text = ""
        else:
            symbol_text = "\n".join(link_syms)
        ship_res = audit_shipping_artifacts(
            profile=profile,
            symbol_text=symbol_text,
            compile_defines=manifest.get("compileDefines"),
            manifest=manifest,
            spine_enabled=spine_enabled,
            compute_enabled=compute_enabled,
            script_profile=str(caps.get("scriptProfile", "standalone-aot-static")),
        )
        errors.extend(ship_res["errors"])

    sorted_errors = _sorted_unique(errors)
    sorted_warnings = _sorted_unique(warnings)
    return {"ok": len(sorted_errors) == 0, "errors": sorted_errors, "warnings": sorted_warnings}


# ---------------------------------------------------------------------------
# Common-Subset vs Enhanced Re-Export Verification Comparator (P24 Phase 1 & 2)
# ---------------------------------------------------------------------------

def compare_reexport_profiles(
    common_manifest: dict[str, Any],
    enhanced_manifest: dict[str, Any],
    *,
    common_repro_manifest: dict[str, Any] | None = None,
    enhanced_repro_manifest: dict[str, Any] | None = None,
) -> dict[str, Any]:
    """Verify co-exported common-subset vs enhanced profile manifests from the same source revision.

    Asserts:
    - Both manifests independently pass `validate_enhanced_manifest`.
    - `common_manifest.profileTier == 'common-subset'` and `enhanced_manifest.profileTier == 'enhanced'`.
    - Identical `sourceRevision`, `projectName`, and `gameplayFingerprint` (visual/enhanced tier MUST NOT alter gameplay).
    - Common-subset has zero Compute artifacts and zero unrequested Spine artifacts.
    - When second clean builds (`*_repro_manifest`) are supplied, verifies byte-for-byte deterministic reproducibility (V00).
    """
    errors: list[str] = []

    if not isinstance(common_manifest, dict) or not isinstance(enhanced_manifest, dict):
        return {
            "ok": False,
            "errors": ["REEXPORT_SCHEMA: common_manifest and enhanced_manifest must both be objects"],
            "summary": {},
        }

    c_res = validate_enhanced_manifest(common_manifest)
    e_res = validate_enhanced_manifest(enhanced_manifest)
    for err in c_res["errors"]:
        errors.append(f"COMMON_MANIFEST: {err}")
    for err in e_res["errors"]:
        errors.append(f"ENHANCED_MANIFEST: {err}")

    if common_manifest.get("profileTier") != "common-subset":
        errors.append("REEXPORT_TIER: common_manifest must have profileTier='common-subset'")
    if enhanced_manifest.get("profileTier") != "enhanced":
        errors.append("REEXPORT_TIER: enhanced_manifest must have profileTier='enhanced'")

    for field_name in ("sourceRevision", "projectName", "gameplayFingerprint"):
        c_val = common_manifest.get(field_name)
        e_val = enhanced_manifest.get(field_name)
        if not isinstance(c_val, str) or not c_val or not isinstance(e_val, str) or not e_val:
            errors.append(f"REEXPORT_MISSING_FIELD: {field_name} must be non-empty in both manifests")
        elif c_val != e_val:
            errors.append(
                f"REEXPORT_DRIFT_{field_name.upper()}: common ({c_val}) != enhanced ({e_val})"
            )

    # Common-subset MUST NOT have compute enabled
    if isinstance(common_manifest.get("computeProfile"), dict) and common_manifest["computeProfile"].get("enabled") is True:
        errors.append("REEXPORT_COMMON_HAS_COMPUTE: common-subset export must keep Compute disabled")

    # Deterministic double-build checks (V00)
    def _strip_volatile(m: dict[str, Any]) -> dict[str, Any]:
        volatile = {"timestampUtc", "buildDir", "durationMs", "stageTimingsMs", "signature"}
        return {k: v for k, v in sorted(m.items()) if k not in volatile}

    if common_repro_manifest is not None:
        if not isinstance(common_repro_manifest, dict):
            errors.append("REEXPORT_SCHEMA: common_repro_manifest must be an object")
        elif _canonical_sha256(_strip_volatile(common_manifest)) != _canonical_sha256(_strip_volatile(common_repro_manifest)):
            errors.append("REEXPORT_COMMON_NONDETERMINISTIC: clean double-build of common-subset diverged")

    if enhanced_repro_manifest is not None:
        if not isinstance(enhanced_repro_manifest, dict):
            errors.append("REEXPORT_SCHEMA: enhanced_repro_manifest must be an object")
        elif _canonical_sha256(_strip_volatile(enhanced_manifest)) != _canonical_sha256(_strip_volatile(enhanced_repro_manifest)):
            errors.append("REEXPORT_ENHANCED_NONDETERMINISTIC: clean double-build of enhanced profile diverged")

    sorted_errors = _sorted_unique(errors)
    return {
        "ok": len(sorted_errors) == 0,
        "errors": sorted_errors,
        "summary": {
            "sourceRevision": common_manifest.get("sourceRevision"),
            "gameplayFingerprint": common_manifest.get("gameplayFingerprint"),
            "commonDerivedDigest": (common_manifest.get("digests") or {}).get("derivedDigest"),
            "enhancedDerivedDigest": (enhanced_manifest.get("digests") or {}).get("derivedDigest"),
        },
    }
