"""P24 Enhanced Profile Routing & Common-Subset vs Enhanced Re-Export Policy for Project Builder."""
from __future__ import annotations

import json
from pathlib import Path
import re
from typing import Any

from .crypto import sha256_hex
from .path_safety import PathTraversalError, safe_join

HEX16_RE = re.compile(r"^[0-9a-f]{16}$")
HEX64_RE = re.compile(r"^[0-9a-f]{64}$")
SPINE_LOCKED_RE = re.compile(r"^4\.2\.\d+$")

COMPUTE_ELIGIBLE_BACKENDS = frozenset({"D3D12", "Metal", "Vulkan"})
NON_COMPUTE_BACKENDS = frozenset({"WebGL2", "GLES3", "None", "Null"})
VALID_SIM_MODES = frozenset({"Auto", "CpuOnly", "ForceGpu"})
VALID_COMPUTE_DRAW_MODES = frozenset({"DirectInstanced", "IndirectIndexed"})


class EnhancedProfileError(Exception):
    def __init__(self, code: str, message: str, details: dict[str, Any] | None = None):
        super().__init__(message)
        self.code = code
        self.message = message
        self.details = details or {}


def _canonical_json_bytes(obj: Any) -> bytes:
    return json.dumps(obj, sort_keys=True, separators=(",", ":"), ensure_ascii=True).encode("utf-8")


def _load_and_validate_compute_fragment(
    engine_root: Path,
    target: str,
    gpu_backend: str,
    requested_draw_mode: str,
    fragment_rel: str,
) -> dict[str, Any]:
    try:
        frag_path = safe_join(engine_root, fragment_rel, label="compute shader fragment")
    except PathTraversalError as exc:
        raise EnhancedProfileError("compute_fragment_path", str(exc)) from exc
    if not frag_path.is_file():
        raise EnhancedProfileError(
            "compute_fragment_missing",
            f"Missing compute shader fragment: {fragment_rel}",
            {"path": fragment_rel},
        )
    raw = frag_path.read_bytes()
    try:
        frag = json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise EnhancedProfileError("compute_fragment_malformed", f"Invalid compute fragment JSON: {exc}") from exc
    if not isinstance(frag, dict) or frag.get("schemaVersion") != 3:
        raise EnhancedProfileError(
            "compute_fragment_version",
            f"Compute shader fragment must use schemaVersion=3, got {frag.get('schemaVersion') if isinstance(frag, dict) else None!r}",
        )

    pair = f"{target}/{gpu_backend}"
    excluded = set(frag.get("excludedProfiles", []))
    if pair in excluded:
        raise EnhancedProfileError(
            "compute_unsupported_backend",
            f"Compute shader fragment explicitly excludes {pair}",
            {"target": target, "backend": gpu_backend},
        )

    stages = frag.get("computeStages", [])
    uses = frag.get("computeUses", [])
    if not isinstance(stages, list) or not stages or not isinstance(uses, list) or not uses:
        raise EnhancedProfileError("compute_fragment_empty", "Compute fragment must declare non-empty computeStages and computeUses")

    stage_ids: set[str] = set()
    for st in stages:
        if not isinstance(st, dict) or not isinstance(st.get("kernelId"), str) or not st["kernelId"]:
            raise EnhancedProfileError("compute_stage_invalid", "Compute stage missing valid kernelId")
        wg = st.get("workgroupSize")
        if (not isinstance(wg, list) or len(wg) != 3
                or not all(isinstance(v, int) and v >= 1 for v in wg)
                or wg[0] * wg[1] * wg[2] > 1024):
            raise EnhancedProfileError("compute_workgroup_invalid", f"Invalid workgroupSize for {st['kernelId']}")
        stage_ids.add(st["kernelId"])

    selected_uses: list[dict[str, Any]] = []
    for use in uses:
        if not isinstance(use, dict):
            raise EnhancedProfileError("compute_use_invalid", "Compute use must be JSON object")
        dm = use.get("drawMode")
        if dm not in VALID_COMPUTE_DRAW_MODES:
            raise EnhancedProfileError("compute_draw_mode_invalid", f"Invalid compute drawMode: {dm!r}")
        seq = use.get("stageSequence", [])
        if not isinstance(seq, list) or not seq or any(k not in stage_ids for k in seq):
            raise EnhancedProfileError("compute_stage_sequence_invalid", f"Unknown stage in computeUse {use.get('purposeId')!r}")
        if dm == requested_draw_mode or requested_draw_mode == "IndirectIndexed":
            selected_uses.append({
                "purposeId": str(use.get("purposeId", "")),
                "drawMode": dm,
                "stageCount": len(seq),
                "requiredCapabilities": sorted(str(c) for c in use.get("requiredCapabilities", [])),
            })

    if not any(u["drawMode"] == requested_draw_mode for u in selected_uses):
        raise EnhancedProfileError(
            "compute_draw_mode_unavailable",
            f"Compute fragment has no use matching requested drawMode '{requested_draw_mode}'",
        )

    return {
        "schemaVersion": 3,
        "fragmentPath": fragment_rel,
        "fragmentSha256": sha256_hex(raw),
        "stageCount": len(stages),
        "computeUses": selected_uses,
    }


def resolve_presentation_profile(
    project_cfg: dict[str, Any],
    *,
    target: str,
    profile_name: str,
    gpu_backend: str,
    enabled_modules: list[str],
    third_party_licenses: list[dict[str, Any]],
    engine_root: Path,
) -> dict[str, Any] | None:
    """Resolve and validate optional P24 `presentationProfile` block in nova.project.json.

    Returns None when omitted so non-presentation projects stay 100% byte-identical.
    """
    raw = project_cfg.get("presentationProfile")
    if raw is None:
        return None
    if not isinstance(raw, dict):
        raise EnhancedProfileError("presentation_profile_invalid", "presentationProfile must be a JSON object")

    tier = raw.get("profileTier", "common-subset")
    if tier not in ("common-subset", "enhanced"):
        raise EnhancedProfileError(
            "presentation_tier_invalid",
            f"presentationProfile.profileTier must be 'common-subset' or 'enhanced', got {tier!r}",
        )

    compute_raw = raw.get("compute", {})
    if not isinstance(compute_raw, dict):
        raise EnhancedProfileError("compute_config_invalid", "presentationProfile.compute must be an object")
    for flag in ("enabled", "requiresStatefulGroups"):
        if type(compute_raw.get(flag, False)) is not bool:
            raise EnhancedProfileError("compute_config_invalid", f"compute.{flag} must be a boolean")
    compute_enabled = bool(compute_raw.get("enabled", False))
    requested_mode = str(compute_raw.get("requestedMode", "Auto"))
    if requested_mode not in VALID_SIM_MODES:
        raise EnhancedProfileError("compute_sim_mode_invalid", f"Invalid compute requestedMode: {requested_mode!r}")
    draw_mode = str(compute_raw.get("drawMode", "DirectInstanced"))
    if draw_mode not in VALID_COMPUTE_DRAW_MODES:
        raise EnhancedProfileError("compute_draw_mode_invalid", f"Invalid compute drawMode: {draw_mode!r}")
    requires_stateful_groups = bool(compute_raw.get("requiresStatefulGroups", False))

    # Validate optional author-declared explicit fallback assets
    fallback_assets_raw = raw.get("fallbackAssets", [])
    if not isinstance(fallback_assets_raw, list):
        raise EnhancedProfileError("fallback_assets_invalid", "presentationProfile.fallbackAssets must be a list")
    fallback_assets: list[dict[str, Any]] = []
    for idx, fb in enumerate(fallback_assets_raw):
        if not isinstance(fb, dict):
            raise EnhancedProfileError("fallback_asset_invalid", f"fallbackAssets[{idx}] must be an object")
        guid = fb.get("assetGuid", "")
        if not isinstance(guid, str) or not HEX16_RE.fullmatch(guid) or guid == "0000000000000000":
            raise EnhancedProfileError("fallback_asset_guid", f"fallbackAssets[{idx}] requires non-zero 16-hex assetGuid")
        fallback_assets.append({
            "assetGuid": guid,
            "allowSwitch": bool(fb.get("allowSwitch", True)),
            "supportsCpu": bool(fb.get("supportsCpu", True)),
            "supportsAnalyticGpu": bool(fb.get("supportsAnalyticGpu", False)),
            "supportsCompute": bool(fb.get("supportsCompute", False)),
        })

    # Compute gating rules
    if compute_enabled:
        if tier != "enhanced":
            raise EnhancedProfileError(
                "compute_requires_enhanced",
                "Compute cannot be enabled when presentationProfile.profileTier is 'common-subset'",
            )
        if gpu_backend in NON_COMPUTE_BACKENDS or gpu_backend not in COMPUTE_ELIGIBLE_BACKENDS:
            raise EnhancedProfileError(
                "compute_unsupported_backend",
                f"Compute cannot be enabled for target '{target}' with backend '{gpu_backend}'",
                {"target": target, "backend": gpu_backend},
            )
        fragment_rel = str(
            compute_raw.get("shaderFragmentPath", "engine/vfx/compute/shaders/compute_shader_fragment.json")
        )
        compute_pkg = _load_and_validate_compute_fragment(
            engine_root, target, gpu_backend, draw_mode, fragment_rel
        )
    else:
        if requested_mode == "ForceGpu" and requires_stateful_groups:
            has_gpu_fallback = any(
                fb["allowSwitch"] and fb["supportsAnalyticGpu"] for fb in fallback_assets
            )
            if not has_gpu_fallback:
                raise EnhancedProfileError(
                    "force_gpu_compute_unavailable",
                    f"ForceGpu rejected on {target}/{gpu_backend}: stateful VFX groups require Compute (disabled/unavailable) and no analytic GPU fallback asset is declared",
                    {"target": target, "backend": gpu_backend, "profileTier": tier},
                )
        compute_pkg = {
            "schemaVersion": 3,
            "fragmentPath": None,
            "fragmentSha256": None,
            "stageCount": 0,
            "computeUses": [],
        }

    # Hardware evidence belongs to a later review of the final signed artifact.
    claimed_live_compute = compute_raw.get("liveComputeHardwareVerified", False)
    if type(claimed_live_compute) is not bool:
        raise EnhancedProfileError("compute_claim_type", "liveComputeHardwareVerified must be boolean")
    if claimed_live_compute:
        if not compute_enabled or requested_mode == "CpuOnly":
            raise EnhancedProfileError(
                "compute_spoof_cpu_fallback",
                "Cannot set liveComputeHardwareVerified=true when Compute is disabled or CpuOnly",
            )
    if claimed_live_compute or "hardwareCaptureSha256" in compute_raw:
        raise EnhancedProfileError("compute_external_evidence_required",
                                   "Supply hardware evidence to P24 after export, outside the project")

    # Spine gating rules (P03/P16)
    spine_raw = raw.get("spine", {})
    if not isinstance(spine_raw, dict):
        raise EnhancedProfileError("spine_config_invalid", "presentationProfile.spine must be an object")
    for flag in ("enabled", "required", "officialVendorAdmitted", "claimOfficialVendorV15Pass"):
        if type(spine_raw.get(flag, False)) is not bool:
            raise EnhancedProfileError("spine_config_invalid", f"spine.{flag} must be a boolean")
    spine_enabled = bool(spine_raw.get("enabled", False))
    spine_required = bool(spine_raw.get("required", False))
    official_vendor_admitted = bool(spine_raw.get("officialVendorAdmitted", False))
    claim_official_v15 = bool(spine_raw.get("claimOfficialVendorV15Pass", False))

    if (spine_required or official_vendor_admitted) and not spine_enabled:
        raise EnhancedProfileError(
            "spine_unavailable",
            "Required or official Spine needs presentationProfile.spine.enabled=true",
        )
    if claim_official_v15 and not official_vendor_admitted:
        raise EnhancedProfileError(
            "spine_vendor_spoof",
            "Cannot claim official Spine 4.2 V15 vendor parity when officialVendorAdmitted=false (MockPrivateBridge only)",
        )

    spine_version: str | None = None
    if spine_enabled:
        if target == "headless":
            raise EnhancedProfileError("spine_headless_forbidden", "Spine cannot be enabled on headless target")
        spine_version = str(spine_raw.get("runtimeVersion", ""))
        if not SPINE_LOCKED_RE.fullmatch(spine_version):
            raise EnhancedProfileError(
                "spine_version_mismatch",
                f"Spine runtimeVersion must match locked 4.2.x, got {spine_version!r}",
            )
        if official_vendor_admitted:
            has_lic = any(
                isinstance(lic, dict) and str(lic.get("name", "")).lower().startswith("spine")
                and str(lic.get("license", "")) not in ("", "UNKNOWN", "MISSING")
                for lic in third_party_licenses
            )
            if not has_lic:
                raise EnhancedProfileError(
                    "spine_license_missing",
                    "officialVendorAdmitted=true requires an explicit Spine license entry in thirdPartyLicenses",
                )

    if spine_raw.get("claimOfficialVendorV15Pass", False) is not False:
        raise EnhancedProfileError("spine_external_evidence_required",
                                   "V15 parity requires independent post-build evidence")

    enabled_set = set(enabled_modules)
    rmlui_enabled = ("ui_rmlui" in enabled_set) or ("ui_rmlui_nofreetype" in enabled_set)
    if target == "headless" and (compute_enabled or spine_enabled):
        raise EnhancedProfileError("headless_enhanced_forbidden", "Headless target forbids Compute/Spine")

    summary_core: dict[str, Any] = {
        "schemaVersion": 1,
        "profileTier": tier,
        "target": target,
        "profile": profile_name,
        "gpuBackend": gpu_backend,
        "rmluiEnabled": rmlui_enabled,
        "compute": {
            "enabled": compute_enabled,
            "requestedMode": requested_mode,
            "drawMode": draw_mode if compute_enabled else "None",
            "requiresStatefulGroups": requires_stateful_groups,
            "liveComputeHardwareVerified": claimed_live_compute,
            "shaderFragment": compute_pkg,
        },
        "spine": {
            "enabled": spine_enabled,
            "required": spine_required,
            "runtimeVersion": spine_version,
            "runtimeMode": (
                "Disabled"
                if not spine_enabled
                else ("OfficialSpineCpp42" if official_vendor_admitted else "MockPrivateBridge")
            ),
            "officialVendorAdmitted": official_vendor_admitted,
            "claimOfficialVendorV15Pass": claim_official_v15,
        },
        "fallbackAssets": fallback_assets,
        "shippingStrippingRequired": profile_name.startswith("release-") or profile_name == "headless",
    }
    summary_core["summarySha256"] = sha256_hex(_canonical_json_bytes(summary_core))
    return summary_core


def validate_presentation_profile_manifest(
    manifest: dict[str, Any],
    bootstrap: dict[str, Any] | None,
    errors: list[str],
) -> None:
    """Validate optional `presentationProfile` summary in build-manifest.json and bootstrap.pak."""
    m_prof = manifest.get("presentationProfile")
    b_prof = bootstrap.get("presentationProfile") if isinstance(bootstrap, dict) else None
    if m_prof is None and b_prof is None:
        return
    if not isinstance(m_prof, dict):
        errors.append("PRESENTATION_PROFILE_ERROR: manifest presentationProfile must be an object")
        return
    if bootstrap is not None and _canonical_json_bytes(m_prof) != _canonical_json_bytes(b_prof):
        errors.append("PRESENTATION_PROFILE_ERROR: build-manifest presentationProfile disagrees with bootstrap.pak")

    declared_sha = m_prof.get("summarySha256")
    core_copy = {k: v for k, v in m_prof.items() if k != "summarySha256"}
    expected_sha = sha256_hex(_canonical_json_bytes(core_copy))
    if declared_sha != expected_sha:
        errors.append(
            f"PRESENTATION_PROFILE_ERROR: summarySha256 mismatch ({declared_sha} != {expected_sha})"
        )

    tier = m_prof.get("profileTier")
    if tier not in ("common-subset", "enhanced"):
        errors.append(f"PRESENTATION_PROFILE_ERROR: invalid profileTier {tier!r}")

    backend = (manifest.get("capabilityTable") or {}).get("gpuBackend")
    if (m_prof.get("target"), m_prof.get("profile"), m_prof.get("gpuBackend")) != (
            manifest.get("target"), manifest.get("profile"), backend):
        errors.append("PRESENTATION_PROFILE_ERROR: presentation target/profile/backend mismatch")
    comp = m_prof.get("compute", {})
    if isinstance(comp, dict):
        if comp.get("liveComputeHardwareVerified") is not False or "hardwareCaptureSha256" in comp:
            errors.append("PRESENTATION_PROFILE_ERROR: hardware evidence must be independently reviewed after export")
        comp_enabled = comp.get("enabled") is True
        fragment = comp.get("shaderFragment")
        uses = fragment.get("computeUses") if isinstance(fragment, dict) else None
        if comp_enabled:
            if tier != "enhanced":
                errors.append("PRESENTATION_PROFILE_ERROR: Compute enabled in common-subset profileTier")
            if backend in NON_COMPUTE_BACKENDS or backend not in COMPUTE_ELIGIBLE_BACKENDS:
                errors.append(f"PRESENTATION_PROFILE_ERROR: Compute enabled on unsupported backend {backend!r}")
            if not isinstance(uses, list) or not uses:
                errors.append("PRESENTATION_PROFILE_ERROR: Compute enabled with empty computeUses")
        else:
            if isinstance(uses, list) and len(uses) > 0:
                errors.append("PRESENTATION_PROFILE_ERROR: Compute disabled but computeUses is non-empty")
    else:
        errors.append("PRESENTATION_PROFILE_ERROR: compute must be an object")

    spine = m_prof.get("spine", {})
    if isinstance(spine, dict):
        if any(type(spine.get(key)) is not bool for key in ("enabled", "required", "officialVendorAdmitted")):
            errors.append("PRESENTATION_PROFILE_ERROR: Spine switches must be booleans")
        features = manifest.get("presentationFeatures")
        if (isinstance(features, dict)
                and spine.get("officialVendorAdmitted") is not features.get("officialSpineVendorAdmitted")):
            errors.append("PRESENTATION_PROFILE_ERROR: Spine vendor admission differs from feature summary")
        if spine.get("claimOfficialVendorV15Pass") is not False:
            errors.append("PRESENTATION_PROFILE_ERROR: V15 requires independent post-build evidence")
        required = spine.get("required") is True or spine.get("officialVendorAdmitted") is True
        if required and spine.get("enabled") is not True:
            errors.append("PRESENTATION_PROFILE_ERROR: required or official Spine while spine.enabled=false")
        if required and (manifest.get("delivery") or {}).get("nativeBuildInputs"):
            cat = manifest.get("presentationCatalog") or {}
            if not isinstance(cat, dict) or cat.get("explicitEmpty") is not False or cat.get("spineEnabled") is not True:
                errors.append("PRESENTATION_PROFILE_ERROR: official Spine requires an enabled nonempty catalog")
    else:
        errors.append("PRESENTATION_PROFILE_ERROR: spine must be an object")
