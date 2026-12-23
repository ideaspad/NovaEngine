"""Comprehensive P24 unit & contract verification test suite.

Covers:
1. Enhanced-profile routing rules: Auto vs CpuOnly vs ForceGpu across WebGL2/GLES3/Vulkan/D3D12/Metal/Headless.
2. Explicit fallback assets vs hard failure when no equivalent path exists (never silently drop trails/cascades).
3. ForceGpu rejection when Compute or Spine is unavailable, version-mismatched, or missing atlas pages.
4. Anti-spoofing: NEVER claim Compute passed based on CPU fallback results, Analytic halo, or unverified feature bits.
5. V01 four-node reference checkpoints & negative controls (VFX_ACCEPTANCE §3 D).
6. V12 9-window adaptive quality hysteresis & missing GPU timing never reporting 0.
7. Spine + RmlUi + Compute combined enhanced manifest validation & V17 digest mismatch rejection.
8. Shipping-profile symbol / Probe / DebugDraw / heavy trace / unrequested-extension stripping checks (including live repo header/template checks).
9. Common-subset vs Enhanced re-export comparison & deterministic double-build checks.
"""
from __future__ import annotations

import copy
from dataclasses import replace
from pathlib import Path
import unittest

from .enhanced_routing import (
    DiagnosticCode,
    ExecutionPath,
    FallbackAssetDecl,
    SimMode,
    audit_shipping_artifacts,
    compare_reexport_profiles,
    evaluate_enhanced_routing,
    evaluate_v12_quality_windows,
    validate_enhanced_manifest,
    validate_v01_compute_evidence,
    validate_v12_telemetry_sample,
)
from .fixtures import (
    DEVICE_PRESETS,
    FALLBACK_ASSET_GUID,
    FOUR_NODE_ASSET_GUID,
    canonical_sha256,
    make_clean_shipping_linker_map,
    make_common_subset_manifest,
    make_enhanced_manifest,
    make_four_node_effect,
    make_valid_v01_compute_evidence,
)

REPO_ROOT = Path(__file__).resolve().parents[3]


class TestEnhancedRoutingRules(unittest.TestCase):
    """V01 / P24 routing matrix: Auto vs CpuOnly vs ForceGpu."""

    def test_auto_on_webgl2_splits_halo_analytic_and_stateful_cpu(self) -> None:
        spec = make_four_node_effect(SimMode.AUTO)
        for preset in ("WebGL2Desktop", "WebGL2Mobile", "AndroidGLES3"):
            decision = evaluate_enhanced_routing(spec, DEVICE_PRESETS[preset])
            self.assertTrue(decision.accepted, preset)
            self.assertEqual(decision.diagnostic, DiagnosticCode.FALLBACK_TO_CPU, preset)
            self.assertFalse(decision.used_fallback_asset, preset)
            by_group = {g.group_id: g for g in decision.group_decisions}
            self.assertEqual(by_group["G10_halo"].selected_path, ExecutionPath.ANALYTIC_GPU, preset)
            self.assertEqual(by_group["G20_30_smoke_sparks"].selected_path, ExecutionPath.CPU_SOA, preset)
            self.assertEqual(by_group["G40_trail"].selected_path, ExecutionPath.CPU_SOA, preset)
            # Stateful groups must explain why AnalyticGpu and Compute were rejected
            rej_names = {name for name, _ in by_group["G20_30_smoke_sparks"].rejected_candidates}
            self.assertIn("AnalyticGpu", rej_names)
            self.assertIn("Compute", rej_names)

    def test_auto_on_verified_enhanced_backends_selects_analytic_and_compute(self) -> None:
        spec = make_four_node_effect(SimMode.AUTO)
        for preset, expected_compute in (
            ("WindowsD3D12", ExecutionPath.COMPUTE_INDIRECT),
            ("WindowsD3D12DirectOnly", ExecutionPath.COMPUTE_DIRECT),
            ("IosMetal", ExecutionPath.COMPUTE_INDIRECT),
            ("AndroidVulkan13Full", ExecutionPath.COMPUTE_INDIRECT),
            ("AndroidVulkan11Base", ExecutionPath.COMPUTE_DIRECT),
        ):
            decision = evaluate_enhanced_routing(spec, DEVICE_PRESETS[preset])
            self.assertTrue(decision.accepted, preset)
            self.assertEqual(decision.diagnostic, DiagnosticCode.OK, preset)
            by_group = {g.group_id: g for g in decision.group_decisions}
            self.assertEqual(by_group["G10_halo"].selected_path, ExecutionPath.ANALYTIC_GPU, preset)
            self.assertEqual(by_group["G20_30_smoke_sparks"].selected_path, expected_compute, preset)
            self.assertEqual(by_group["G40_trail"].selected_path, expected_compute, preset)

    def test_auto_on_partial_vulkan13_falls_back_stateful_groups_to_cpu(self) -> None:
        spec = make_four_node_effect(SimMode.AUTO)
        decision = evaluate_enhanced_routing(spec, DEVICE_PRESETS["AndroidVulkan13Partial"])
        self.assertTrue(decision.accepted)
        self.assertEqual(decision.diagnostic, DiagnosticCode.FALLBACK_TO_CPU)
        by_group = {g.group_id: g for g in decision.group_decisions}
        self.assertEqual(by_group["G10_halo"].selected_path, ExecutionPath.ANALYTIC_GPU)
        self.assertEqual(by_group["G20_30_smoke_sparks"].selected_path, ExecutionPath.CPU_SOA)
        self.assertEqual(by_group["G40_trail"].selected_path, ExecutionPath.CPU_SOA)

    def test_cpu_only_forces_all_groups_to_cpu_even_on_d3d12_metal_vulkan(self) -> None:
        spec = make_four_node_effect(SimMode.CPU_ONLY)
        for preset in ("WindowsD3D12", "IosMetal", "AndroidVulkan13Full", "WebGL2Desktop", "HeadlessNull"):
            decision = evaluate_enhanced_routing(spec, DEVICE_PRESETS[preset])
            self.assertTrue(decision.accepted, preset)
            self.assertEqual(decision.diagnostic, DiagnosticCode.OK, preset)
            for grp in decision.group_decisions:
                self.assertEqual(grp.selected_path, ExecutionPath.CPU_SOA, f"{preset}/{grp.group_id}")

    def test_force_gpu_rejected_when_compute_unavailable_whole_instance(self) -> None:
        spec = make_four_node_effect(SimMode.FORCE_GPU)
        for preset in ("WebGL2Desktop", "WebGL2Mobile", "AndroidGLES3", "AndroidVulkan13Partial", "HeadlessNull"):
            decision = evaluate_enhanced_routing(spec, DEVICE_PRESETS[preset])
            self.assertFalse(decision.accepted, preset)
            self.assertEqual(decision.error_code, "UnsupportedPlatform", preset)
            self.assertEqual(decision.diagnostic, DiagnosticCode.UNSUPPORTED_CAPABILITY, preset)
            self.assertTrue(decision.preserve_previous_instance, preset)

    def test_force_gpu_rejected_when_compute_unverified_despite_hardware_flags(self) -> None:
        unverified_d3d12 = replace(DEVICE_PRESETS["WindowsD3D12"], compute_pipeline_verified=False)
        spec = make_four_node_effect(SimMode.FORCE_GPU)
        decision = evaluate_enhanced_routing(spec, unverified_d3d12)
        self.assertFalse(decision.accepted)
        self.assertEqual(decision.error_code, "UnsupportedPlatform")
        self.assertIn("ComputePipelineVerified", decision.missing_capabilities)

    def test_force_gpu_rejected_when_async_receipt_missing_or_recovery_unbounded(self) -> None:
        no_receipt = replace(DEVICE_PRESETS["WindowsD3D12"], has_async_completion_receipt=False)
        decision1 = evaluate_enhanced_routing(make_four_node_effect(SimMode.FORCE_GPU), no_receipt)
        self.assertFalse(decision1.accepted)
        self.assertIn("AsyncCompletionReceipt", decision1.missing_capabilities)

        unbounded_spec = make_four_node_effect(SimMode.FORCE_GPU, recovery_history_bounded=False)
        decision2 = evaluate_enhanced_routing(unbounded_spec, DEVICE_PRESETS["WindowsD3D12"])
        self.assertFalse(decision2.accepted)
        self.assertIn("BoundedRecoveryHistory", decision2.missing_capabilities)

    def test_force_gpu_succeeds_on_verified_d3d12_metal_vulkan(self) -> None:
        spec = make_four_node_effect(SimMode.FORCE_GPU)
        for preset in ("WindowsD3D12", "WindowsD3D12DirectOnly", "IosMetal", "AndroidVulkan13Full", "AndroidVulkan11Base"):
            decision = evaluate_enhanced_routing(spec, DEVICE_PRESETS[preset])
            self.assertTrue(decision.accepted, preset)
            for grp in decision.group_decisions:
                self.assertIn(
                    grp.selected_path,
                    (ExecutionPath.ANALYTIC_GPU, ExecutionPath.COMPUTE_DIRECT, ExecutionPath.COMPUTE_INDIRECT),
                    f"{preset}/{grp.group_id}",
                )

    def test_auto_fails_when_last_equivalent_path_removed_and_no_fallback_declared(self) -> None:
        # Remove CPU equivalent on WebGL2 where Compute is unavailable -> Auto MUST fail (VFX_ACCEPTANCE §3 D)
        spec = make_four_node_effect(SimMode.AUTO, has_cpu_equivalent=False, fallback_asset=None)
        decision = evaluate_enhanced_routing(spec, DEVICE_PRESETS["WebGL2Desktop"])
        self.assertFalse(decision.accepted)
        self.assertEqual(decision.diagnostic, DiagnosticCode.NO_EQUIVALENT_PATH)
        self.assertTrue(decision.preserve_previous_instance)

    def test_explicit_fallback_asset_selected_when_declared_and_allowed(self) -> None:
        fb = FallbackAssetDecl(asset_guid=FALLBACK_ASSET_GUID, allow_switch=True, supports_cpu=True)
        spec = make_four_node_effect(SimMode.AUTO, has_cpu_equivalent=False, fallback_asset=fb)
        decision = evaluate_enhanced_routing(spec, DEVICE_PRESETS["WebGL2Desktop"])
        self.assertTrue(decision.accepted)
        self.assertTrue(decision.used_fallback_asset)
        self.assertEqual(decision.active_asset_guid, FALLBACK_ASSET_GUID)
        self.assertEqual(decision.diagnostic, DiagnosticCode.FALLBACK_ASSET_SELECTED)

    def test_explicit_fallback_asset_rejected_when_switch_disallowed_or_force_gpu_cpu_only_fallback(self) -> None:
        fb_blocked = FallbackAssetDecl(asset_guid=FALLBACK_ASSET_GUID, allow_switch=False, supports_cpu=True)
        d1 = evaluate_enhanced_routing(
            make_four_node_effect(SimMode.AUTO, has_cpu_equivalent=False, fallback_asset=fb_blocked),
            DEVICE_PRESETS["WebGL2Desktop"],
        )
        self.assertFalse(d1.accepted)

        # ForceGpu MUST NOT accept a CPU-only fallback asset!
        fb_cpu_only = FallbackAssetDecl(asset_guid=FALLBACK_ASSET_GUID, allow_switch=True, supports_cpu=True, supports_analytic_gpu=False, supports_compute=False)
        d2 = evaluate_enhanced_routing(
            make_four_node_effect(SimMode.FORCE_GPU, fallback_asset=fb_cpu_only),
            DEVICE_PRESETS["WebGL2Desktop"],
        )
        self.assertFalse(d2.accepted)
        self.assertEqual(d2.error_code, "UnsupportedPlatform")

        # ForceGpu MAY accept an explicitly declared GPU-analytic fallback asset when Analytic GPU is verified
        fb_analytic = FallbackAssetDecl(asset_guid=FALLBACK_ASSET_GUID, allow_switch=True, supports_cpu=False, supports_analytic_gpu=True)
        d3 = evaluate_enhanced_routing(
            make_four_node_effect(SimMode.FORCE_GPU, fallback_asset=fb_analytic),
            DEVICE_PRESETS["WebGL2Desktop"],
        )
        self.assertTrue(d3.accepted)
        self.assertTrue(d3.used_fallback_asset)
        self.assertEqual(d3.group_decisions[0].selected_path, ExecutionPath.ANALYTIC_GPU)

    def test_spine_unavailable_version_mismatch_and_missing_page_rejections(self) -> None:
        # 1. Spine bridge missing (e.g. WebGL2 common-subset without Spine)
        spec_spine = make_four_node_effect(SimMode.AUTO, requires_spine=True)
        d_missing_bridge = evaluate_enhanced_routing(spec_spine, DEVICE_PRESETS["WebGL2Desktop"])
        self.assertFalse(d_missing_bridge.accepted)
        self.assertEqual(d_missing_bridge.error_code, "UnsupportedCapability")
        self.assertIn("SpineBridge", d_missing_bridge.missing_capabilities)
        self.assertTrue(d_missing_bridge.preserve_previous_instance)

        # 2. Spine major.minor mismatch (4.3 vs locked 4.2)
        wrong_ver = replace(DEVICE_PRESETS["WindowsD3D12"], spine_runtime_version=(4, 3, 0))
        d_bad_ver = evaluate_enhanced_routing(spec_spine, wrong_ver)
        self.assertFalse(d_bad_ver.accepted)
        self.assertIn("SpineVersionMatch", d_bad_ver.missing_capabilities)

        # 3. Missing atlas page 2 -> MissingDependency and preserves old instance
        spec_missing_page = make_four_node_effect(SimMode.AUTO, requires_spine=True, spine_pages_available=False)
        d_missing_page = evaluate_enhanced_routing(spec_missing_page, DEVICE_PRESETS["WindowsD3D12"])
        self.assertFalse(d_missing_page.accepted)
        self.assertEqual(d_missing_page.error_code, "MissingDependency")
        self.assertTrue(d_missing_page.preserve_previous_instance)

        # 4. Valid Spine + verified D3D12 -> accepted
        d_ok = evaluate_enhanced_routing(spec_spine, DEVICE_PRESETS["WindowsD3D12"])
        self.assertTrue(d_ok.accepted)

    def test_missing_compute_variant_force_gpu_fails_and_auto_falls_back_only_with_equivalent(self) -> None:
        # Remove compute shader variant on capable D3D12 device:
        # ForceGpu MUST fail closed; Auto falls back to CPU ONLY when cpu equivalent is declared!
        spec_force = make_four_node_effect(SimMode.FORCE_GPU, has_compute_variants=False)
        d_force = evaluate_enhanced_routing(spec_force, DEVICE_PRESETS["WindowsD3D12"])
        self.assertFalse(d_force.accepted)
        self.assertEqual(d_force.error_code, "UnsupportedPlatform")
        self.assertIn("ComputeShaderVariant", d_force.missing_capabilities)

        spec_auto_cpu = make_four_node_effect(SimMode.AUTO, has_compute_variants=False, has_cpu_equivalent=True)
        d_auto_cpu = evaluate_enhanced_routing(spec_auto_cpu, DEVICE_PRESETS["WindowsD3D12"])
        self.assertTrue(d_auto_cpu.accepted)
        self.assertEqual(d_auto_cpu.diagnostic, DiagnosticCode.FALLBACK_TO_CPU)
        by_g = {g.group_id: g for g in d_auto_cpu.group_decisions}
        self.assertEqual(by_g["G10_halo"].selected_path, ExecutionPath.ANALYTIC_GPU)
        self.assertEqual(by_g["G20_30_smoke_sparks"].selected_path, ExecutionPath.CPU_SOA)
        self.assertEqual(by_g["G40_trail"].selected_path, ExecutionPath.CPU_SOA)

        spec_auto_no_cpu = make_four_node_effect(
            SimMode.AUTO, has_compute_variants=False, has_cpu_equivalent=False, fallback_asset=None
        )
        d_auto_fail = evaluate_enhanced_routing(spec_auto_no_cpu, DEVICE_PRESETS["WindowsD3D12"])
        self.assertFalse(d_auto_fail.accepted)
        self.assertEqual(d_auto_fail.diagnostic, DiagnosticCode.NO_EQUIVALENT_PATH)

    def test_tampered_webgl2_claiming_compute_is_rejected(self) -> None:
        tampered = replace(
            DEVICE_PRESETS["WebGL2Desktop"],
            has_compute_shader=True,
            has_storage_buffer=True,
            has_compute_vertex_storage_read=True,
            compute_pipeline_verified=True,
        )
        d_force = evaluate_enhanced_routing(make_four_node_effect(SimMode.FORCE_GPU), tampered)
        self.assertFalse(d_force.accepted)
        self.assertEqual(d_force.error_code, "UnsupportedPlatform")
        self.assertIn("ComputeBackend", d_force.missing_capabilities)

    def test_device_lost_blocks_assembly_until_rebuild(self) -> None:
        lost_caps = replace(DEVICE_PRESETS["WindowsD3D12"], device_lost=True)
        decision = evaluate_enhanced_routing(make_four_node_effect(SimMode.AUTO), lost_caps)
        self.assertFalse(decision.accepted)
        self.assertEqual(decision.error_code, "DeviceLost")
        self.assertTrue(decision.preserve_previous_instance)


class TestComputeAntiSpoofingAndV01Evidence(unittest.TestCase):
    """Strict enforcement: NEVER claim Compute passed based on CPU fallback results!"""

    def test_valid_compute_direct_and_indirect_evidence_pass(self) -> None:
        rec_ind = make_valid_v01_compute_evidence(backend="D3D12", selected_path="ComputeIndirect")
        self.assertTrue(validate_v01_compute_evidence(rec_ind)["ok"])

        rec_dir = make_valid_v01_compute_evidence(backend="Vulkan", selected_path="ComputeDirect")
        self.assertTrue(validate_v01_compute_evidence(rec_dir)["ok"])

    def test_cpu_fallback_claiming_compute_passed_is_hard_rejected(self) -> None:
        rec = make_valid_v01_compute_evidence()
        rec["claimedPath"] = "ComputeIndirect"
        rec["selectedPath"] = "CpuSoa"
        res = validate_v01_compute_evidence(rec)
        self.assertFalse(res["ok"])
        self.assertTrue(any("COMPUTE_SPOOF_CPU_FALLBACK" in e for e in res["errors"]))

    def test_analytic_halo_claiming_compute_passed_is_hard_rejected(self) -> None:
        rec = make_valid_v01_compute_evidence()
        rec["claimedPath"] = "ComputeDirect"
        rec["selectedPath"] = "AnalyticGpu"
        res = validate_v01_compute_evidence(rec)
        self.assertFalse(res["ok"])
        self.assertTrue(any("COMPUTE_SPOOF_ANALYTIC" in e for e in res["errors"]))

    def test_missing_capture_or_broken_compute_links_rejected(self) -> None:
        # Missing capture (feature bits only)
        rec_no_cap = make_valid_v01_compute_evidence()
        rec_no_cap["capture"] = None
        self.assertFalse(validate_v01_compute_evidence(rec_no_cap)["ok"])

        # Missing barrier
        rec_no_barrier = make_valid_v01_compute_evidence()
        rec_no_barrier["capture"]["storageBarrierVerified"] = False
        self.assertFalse(validate_v01_compute_evidence(rec_no_barrier)["ok"])

        # Disconnected draw (VFX_ACCEPTANCE §3 D negative control #4)
        rec_disconn = make_valid_v01_compute_evidence()
        rec_disconn["capture"]["drawConsumesWrittenStatePage"] = False
        res_d = validate_v01_compute_evidence(rec_disconn)
        self.assertFalse(res_d["ok"])
        self.assertTrue(any("COMPUTE_DISCONNECTED_DRAW" in e for e in res_d["errors"]))

        # CPU synchronous readback driving next step
        rec_sync = make_valid_v01_compute_evidence()
        rec_sync["capture"]["cpuSyncReadbackDriven"] = True
        self.assertFalse(validate_v01_compute_evidence(rec_sync)["ok"])

        # Indirect claimed without verified DrawIndexedIndirect
        rec_ind_unver = make_valid_v01_compute_evidence(selected_path="ComputeIndirect")
        rec_ind_unver["capture"]["indirectArgsVerified"] = False
        self.assertFalse(validate_v01_compute_evidence(rec_ind_unver)["ok"])

    def test_android_vulkan_silent_switch_to_gles3_is_rejected(self) -> None:
        rec = make_valid_v01_compute_evidence(backend="Vulkan", selected_path="ComputeDirect")
        rec["actualBackend"] = "GLES3"
        res = validate_v01_compute_evidence(rec)
        self.assertFalse(res["ok"])
        self.assertTrue(any("BACKEND_SILENT_SWITCH" in e for e in res["errors"]))

    def test_v01_negative_controls_numeric_discrete_image_missing_file(self) -> None:
        # 1. Corrupted parentX (e.g. 31.5 because parent sample wasn't frozen before reuse)
        rec_num = make_valid_v01_compute_evidence()
        rec_num["observed"]["parentX"] = 31.5
        res_num = validate_v01_compute_evidence(rec_num)
        self.assertFalse(res_num["ok"])
        self.assertTrue(any("V01_NUMERIC_MISMATCH" in e for e in res_num["errors"]))

        # 2. Swapped birth ordinals [1, 0] instead of [0, 1]
        rec_ord = make_valid_v01_compute_evidence()
        rec_ord["observed"]["childBirths"] = [1, 0]
        res_ord = validate_v01_compute_evidence(rec_ord)
        self.assertFalse(res_ord["ok"])
        self.assertTrue(any("V01_DISCRETE_MISMATCH" in e for e in res_ord["errors"]))

        # 3. Pixel diff exceeded
        rec_pix = make_valid_v01_compute_evidence()
        rec_pix["stateAndPixels"]["pixelDiffExceeded"] = True
        res_pix = validate_v01_compute_evidence(rec_pix)
        self.assertFalse(res_pix["ok"])
        self.assertTrue(any("IMAGE_TOLERANCE_EXCEEDED" in e for e in res_pix["errors"]))

        # 4. Missing evidence file must never count as zero diff
        rec_miss = make_valid_v01_compute_evidence()
        rec_miss["stateAndPixels"]["missingFile"] = True
        res_miss = validate_v01_compute_evidence(rec_miss)
        self.assertFalse(res_miss["ok"])
        self.assertTrue(any("MISSING_EVIDENCE_FILE" in e for e in res_miss["errors"]))


class TestV12QualityAndTelemetry(unittest.TestCase):
    """V12 9-window hysteresis and missing-GPU-timing rules."""

    def test_nine_window_hysteresis_switches_only_at_2_and_9(self) -> None:
        ratios = [1.1, 1.1, 0.7, 0.7, 0.7, 0.7, 0.7, 0.7, 0.7]
        result = evaluate_v12_quality_windows(ratios, initial_tier=3)
        switch_windows = [s["window"] for s in result["switches"]]
        self.assertEqual(switch_windows, [2, 9])
        self.assertEqual(result["switches"][0]["direction"], "downgrade")
        self.assertEqual(result["switches"][1]["direction"], "upgrade")
        self.assertEqual(result["finalTier"], 3)

    def test_exact_thresholds_1_0_and_0_8_and_invalid_window_hold(self) -> None:
        res_eq = evaluate_v12_quality_windows([1.0, 1.0, 0.8, 0.8, 0.8, 0.8, 0.8], initial_tier=2)
        self.assertEqual(res_eq["switches"], [])
        self.assertEqual(res_eq["finalTier"], 2)

        # Invalid window (missing GPU sample -> None) breaks consecutive streak
        res_gap = evaluate_v12_quality_windows([1.1, None, 1.1], initial_tier=3)
        self.assertEqual(res_gap["switches"], [])

    def test_missing_gpu_timing_never_reports_zero(self) -> None:
        ok_unavail = validate_v12_telemetry_sample({"gpuTimingState": "Unavailable", "gpuDurationMs": None})
        self.assertEqual(ok_unavail, [])

        bad_zero = validate_v12_telemetry_sample({"gpuTimingState": "Unavailable", "gpuDurationMs": 0.0})
        self.assertTrue(any("V12_MISSING_GPU_ZERO_FILL" in e for e in bad_zero))

        bad_overlap = validate_v12_telemetry_sample(
            {"gpuTimingState": "Available", "gpuDurationMs": 5.2, "overlappedQueuesSummed": True}
        )
        self.assertTrue(any("V12_OVERLAP_SUMMED" in e for e in bad_overlap))


class TestCombinedEnhancedManifest(unittest.TestCase):
    """Spine + RmlUi + Compute combined manifest validation & V17 mismatch checks."""

    def test_valid_common_subset_and_enhanced_manifests_pass(self) -> None:
        self.assertTrue(validate_enhanced_manifest(make_common_subset_manifest())["ok"])
        self.assertTrue(validate_enhanced_manifest(make_enhanced_manifest(target="windows", backend="D3D12"))["ok"])
        self.assertTrue(
            validate_enhanced_manifest(
                make_enhanced_manifest(target="android", backend="Vulkan", profile="release-2d-mobile", vulkan_tier="1.3-full")
            )["ok"]
        )
        self.assertTrue(
            validate_enhanced_manifest(
                make_enhanced_manifest(target="ios", backend="Metal", profile="release-2d-mobile")
            )["ok"]
        )

    def test_compute_rejected_on_webgl2_and_gles3(self) -> None:
        bad_web = make_enhanced_manifest(target="web", backend="WebGL2", profile="release-2d-web-static", spine_enabled=False)
        res_web = validate_enhanced_manifest(bad_web)
        self.assertFalse(res_web["ok"])
        self.assertTrue(any("COMPUTE_UNSUPPORTED_BACKEND" in e for e in res_web["errors"]))

        bad_gles = make_enhanced_manifest(target="android", backend="GLES3", profile="release-2d-mobile")
        res_gles = validate_enhanced_manifest(bad_gles)
        self.assertFalse(res_gles["ok"])
        self.assertTrue(any("COMPUTE_UNSUPPORTED_BACKEND" in e for e in res_gles["errors"]))

    def test_common_subset_rejects_compute_uses_or_spine_leaks(self) -> None:
        m = make_common_subset_manifest()
        m["shaderPackage"]["computeUses"] = [{"groupId": "G20", "kernelId": "k1", "stateLayoutSha256": "a" * 64, "drawMode": "direct"}]
        res = validate_enhanced_manifest(m)
        self.assertFalse(res["ok"])
        self.assertTrue(any("COMMON_SUBSET_COMPUTE_LEAK" in e for e in res["errors"]))

        m2 = make_common_subset_manifest()
        m2["enabledModules"].append("spine_2d")
        res2 = validate_enhanced_manifest(m2)
        self.assertFalse(res2["ok"])
        self.assertTrue(any("SPINE_DISABLED_MODULE_LEAK" in e for e in res2["errors"]))

    def test_spine_rmlui_compute_cross_checks(self) -> None:
        # 1. Missing Spine license rejected
        m_lic = make_enhanced_manifest()
        m_lic["thirdPartyLicenses"] = [x for x in m_lic["thirdPartyLicenses"] if "spine" not in x["name"].lower()]
        res_lic = validate_enhanced_manifest(m_lic)
        self.assertFalse(res_lic["ok"])
        self.assertTrue(any("SPINE_LICENSE_MISSING" in e for e in res_lic["errors"]))

        # 2. Spine version mismatch rejected
        m_ver = make_enhanced_manifest()
        m_ver["spineProfile"]["runtimeVersion"] = "4.3.1"
        res_ver = validate_enhanced_manifest(m_ver)
        self.assertFalse(res_ver["ok"])
        self.assertTrue(any("SPINE_VERSION_LOCK" in e for e in res_ver["errors"]))

        # 3. Duplicate Spine atlas page GUID rejected
        m_dup = make_enhanced_manifest()
        m_dup["spineProfile"]["assets"][0]["pages"][1]["textureGuid"] = m_dup["spineProfile"]["assets"][0]["pages"][0]["textureGuid"]
        res_dup = validate_enhanced_manifest(m_dup)
        self.assertFalse(res_dup["ok"])
        self.assertTrue(any("SPINE_DUPLICATE_PAGE_GUID" in e for e in res_dup["errors"]))

        # 4. Claiming full character pass without RmlUi+Spine branch verification rejected
        m_ui = make_enhanced_manifest()
        m_ui["spineProfile"]["rmluiSpineBranchVerified"] = False
        m_ui["spineProfile"]["claimFullCharacterPass"] = True
        res_ui = validate_enhanced_manifest(m_ui)
        self.assertFalse(res_ui["ok"])
        self.assertTrue(any("SPINE_RMLUI_UNVERIFIED" in e for e in res_ui["errors"]))

        # 4b. Claiming official Spine 4.2 V15 vendor parity against MockPrivateBridge rejected
        m_mock_v15 = make_enhanced_manifest()
        m_mock_v15["spineProfile"]["officialVendorAdmitted"] = False
        m_mock_v15["spineProfile"]["claimOfficialVendorV15Pass"] = True
        res_mv15 = validate_enhanced_manifest(m_mock_v15)
        self.assertFalse(res_mv15["ok"])
        self.assertTrue(any("SPINE_VENDOR_SPOOF" in e for e in res_mv15["errors"]))

        # 5. RmlUi mutual exclusion rejected
        m_rml = make_enhanced_manifest()
        m_rml["enabledModules"].append("ui_rmlui_nofreetype")
        res_rml = validate_enhanced_manifest(m_rml)
        self.assertFalse(res_rml["ok"])
        self.assertTrue(any("RMLUI_CONFLICT" in e for e in res_rml["errors"]))

        # 6. Zero workgroup size rejected
        m_wg = make_enhanced_manifest()
        m_wg["shaderPackage"]["computeKernels"][0]["workgroupSize"] = [0, 1, 1]
        res_wg = validate_enhanced_manifest(m_wg)
        self.assertFalse(res_wg["ok"])
        self.assertTrue(any("COMPUTE_WORKGROUP_INVALID" in e for e in res_wg["errors"]))

        # 7. Indirect draw mode without indirectDrawVerified=True rejected
        m_ind = make_enhanced_manifest(indirect_verified=False)
        m_ind["shaderPackage"]["computeUses"][0]["drawMode"] = "indirect"
        res_ind = validate_enhanced_manifest(m_ind)
        self.assertFalse(res_ind["ok"])
        self.assertTrue(any("COMPUTE_INDIRECT_UNVERIFIED" in e for e in res_ind["errors"]))

    def test_v17_manifest_content_and_script_binding_mismatch_rejected(self) -> None:
        m_tamper = make_enhanced_manifest()
        m_tamper["artifacts"][0]["sha256"] = "9" * 64  # Tamper without updating manifestContentSha256
        res_t = validate_enhanced_manifest(m_tamper)
        self.assertFalse(res_t["ok"])
        self.assertTrue(any("V17_MANIFEST_CONTENT_MISMATCH" in e for e in res_t["errors"]))

        m_aot = make_enhanced_manifest()
        m_aot["scriptBinding"]["actualAotModuleSha256"] = "0" * 64
        res_aot = validate_enhanced_manifest(m_aot)
        self.assertFalse(res_aot["ok"])
        self.assertTrue(any("V17_AOT_MODULE_MISMATCH" in e for e in res_aot["errors"]))

    def test_schema_v3_compute_pipelines_and_uses_tuple_validation(self) -> None:
        m = make_enhanced_manifest(target="windows", backend="D3D12", indirect_verified=True)
        m["shaderPackage"] = {
            "schemaVersion": 3,
            "target": "windows",
            "backend": "D3D12",
            "computePipelines": [
                {
                    "computePipelineKey": "cpk_" + "a" * 60,
                    "cs": "stage_cs_1",
                    "workgroupSize": [64, 1, 1],
                    "sharedMemoryBytes": 4096,
                    "requiredCapabilities": ["Compute", "IndirectIndexed", "StorageBuffer"],
                    "outputLayoutSha256": "b" * 64,
                }
            ],
            "computeUses": [
                ["builtin", "vfx_state", "age_compact", "vfx_g20_30", "enhanced", "IndirectIndexed", "gpk_1", "cpk_" + "a" * 60]
            ],
        }
        self.assertTrue(validate_enhanced_manifest(m)["ok"])

        # Workgroup product > 1024 rejected
        m_bad_wg = copy.deepcopy(m)
        m_bad_wg["shaderPackage"]["computePipelines"][0]["workgroupSize"] = [64, 32, 1]
        res_wg = validate_enhanced_manifest(m_bad_wg)
        self.assertFalse(res_wg["ok"])
        self.assertTrue(any("COMPUTE_WORKGROUP_INVALID" in e for e in res_wg["errors"]))

        # IndirectIndexed without IndirectIndexed capability in pipeline rejected
        m_bad_cap = copy.deepcopy(m)
        m_bad_cap["shaderPackage"]["computePipelines"][0]["requiredCapabilities"] = ["Compute", "StorageBuffer"]
        res_cap = validate_enhanced_manifest(m_bad_cap)
        self.assertFalse(res_cap["ok"])
        self.assertTrue(any("COMPUTE_INDIRECT_CAP_MISSING" in e for e in res_cap["errors"]))


class TestShippingProfileStripping(unittest.TestCase):
    """Shipping-profile symbol / Probe / DebugDraw / heavy-trace / optional-ext stripping."""

    def test_clean_shipping_symbols_pass(self) -> None:
        clean_map = make_clean_shipping_linker_map(spine_enabled=False, compute_enabled=False)
        res = audit_shipping_artifacts(
            profile="release-2d-web-static",
            symbol_text=clean_map,
            compile_defines={
                "NOVA_DIAG_PROFILE_MODE": "SHIPPING",
                "NOVA_SHIPPING": 1,
                "NOVA_DIAG_ENABLE_DEBUG_DRAW": 0,
                "NOVA_DIAG_ENABLE_HEAVY_TRACE": 0,
            },
            spine_enabled=False,
            compute_enabled=False,
        )
        self.assertTrue(res["ok"], res["errors"])

    def test_every_forbidden_shipping_symbol_is_caught(self) -> None:
        clean_map = make_clean_shipping_linker_map(spine_enabled=False, compute_enabled=False)
        leaks = [
            ("libnova_ai_probe.a(probe.o): nova::probe::AiProbeServer::Tick", "PROBE_LEAK"),
            ("nova_r2d_probe_wasm_ready", "PROBE_LEAK"),
            ("SetFaultInjection", "FAULT_INJECT_LEAK"),
            ("libnova_debug_draw.a(dd.o): nova::diag::DebugDrawCollector::AddLine", "DEBUG_DRAW_LEAK"),
            ("nova::diag::ScopedCpuZone::ScopedCpuZone", "HEAVY_TRACE_LEAK"),
            ("libnova_rhi_null.a(null_device.o): nova::rhi::NullDevice::CreateBuffer", "TEST_DEVICE_LEAK"),
            ("nova::ui::DesktopGlyphRasterizer::Rasterize", "TEST_SYMBOL_LEAK"),
            ("nova::vfx::InjectBadPageForTest", "TEST_SYMBOL_LEAK"),
            ("nova::vfx::VfxTestReadbackSync", "TEST_READBACK_LEAK"),
            ("libnova_mock_platform_sdk.a", "DEV_SDK_LEAK"),
            ("libnova_validation_layer.a", "DEV_VALIDATION_LEAK"),
            ("libnova_animation.a(anim.o)", "RETIRED_MODULE_LEAK"),
            ("das_yyparse", "NANO_AOT_COMPILER_LEAK"),
        ]
        for leaked_line, expected_code in leaks:
            res = audit_shipping_artifacts(
                profile="release-2d-web-static",
                symbol_text=clean_map + leaked_line + "\n",
                spine_enabled=False,
                compute_enabled=False,
            )
            self.assertFalse(res["ok"], f"Expected failure for {leaked_line}")
            self.assertTrue(
                any(expected_code in err for err in res["errors"]),
                f"Expected {expected_code} in {res['errors']} for {leaked_line}",
            )

    def test_unrequested_spine_and_compute_symbols_caught_in_common_subset(self) -> None:
        map_with_spine = make_clean_shipping_linker_map(spine_enabled=True, compute_enabled=False)
        res_s = audit_shipping_artifacts(
            profile="release-2d-web-static",
            symbol_text=map_with_spine,
            spine_enabled=False,
            compute_enabled=False,
        )
        self.assertFalse(res_s["ok"])
        self.assertTrue(any("UNREQUESTED_SPINE_LEAK" in e for e in res_s["errors"]))

        map_with_compute = make_clean_shipping_linker_map(spine_enabled=False, compute_enabled=True)
        res_c = audit_shipping_artifacts(
            profile="release-2d-web-static",
            symbol_text=map_with_compute,
            spine_enabled=False,
            compute_enabled=False,
        )
        self.assertFalse(res_c["ok"])
        self.assertTrue(any("UNREQUESTED_COMPUTE_LEAK" in e for e in res_c["errors"]))

    def test_shipping_compile_defines_mismatch_rejected(self) -> None:
        res = audit_shipping_artifacts(
            profile="release-2d-windows-static",
            symbol_text=make_clean_shipping_linker_map(),
            compile_defines={
                "NOVA_DIAG_PROFILE_MODE": "DEVELOPMENT",
                "NOVA_SHIPPING": 0,
                "NOVA_DIAG_ENABLE_DEBUG_DRAW": 1,
                "NOVA_DIAG_ENABLE_HEAVY_TRACE": 1,
            },
        )
        self.assertFalse(res["ok"])
        self.assertEqual(len(res["errors"]), 4)

    def test_live_repo_shipping_headers_and_web_template_enforce_stripping(self) -> None:
        """Read-only verification against real repository sources (diag_profile.hpp, web CMake template, web_runtime.py)."""
        diag_hdr = (REPO_ROOT / "engine/diagnostics/diag_profile.hpp").read_text(encoding="utf-8")
        self.assertIn("#    define NOVA_DIAG_ENABLE_DEBUG_DRAW 0", diag_hdr)
        self.assertIn("#    define NOVA_DIAG_ENABLE_HEAVY_TRACE 0", diag_hdr)

        web_cmake = (REPO_ROOT / "templates/web/runtime2d_CMakeLists.txt.tmpl").read_text(encoding="utf-8")
        self.assertIn('set(NOVA_DIAG_PROFILE_MODE "SHIPPING"', web_cmake)
        self.assertIn("set(NOVA_SHIPPING ON", web_cmake)

        web_audit = (REPO_ROOT / "tools/project_builder/nova_builder/web_runtime.py").read_text(encoding="utf-8")
        for token in ("ai_probe", "DebugDraw", "ScopedCpuZone", "SetFaultInjection", "NullDevice", "nova_r2d_probe_wasm_ready"):
            self.assertIn(token, web_audit)

    def test_live_p19_compute_shader_fragment_contract(self) -> None:
        """Read-only verification of P19/P24 compute_shader_fragment.json schemaVersion=3 & draw shader binding."""
        import json

        frag_path = REPO_ROOT / "engine/vfx/compute/shaders/compute_shader_fragment.json"
        if not frag_path.is_file():
            self.skipTest("P19 compute_shader_fragment.json not present yet")
        frag = json.loads(frag_path.read_text(encoding="utf-8"))
        self.assertEqual(frag["schemaVersion"], 3)
        self.assertIn("web/WebGL2", frag["excludedProfiles"])
        self.assertIn("android/GLES3", frag["excludedProfiles"])
        self.assertEqual(len(frag["computeStages"]), 8)
        self.assertEqual(len(frag["computeUses"]), 2)
        draw_src = REPO_ROOT / frag["drawShaderSource"]
        self.assertTrue(draw_src.is_file(), f"Missing compute draw shader: {draw_src}")
        self.assertEqual(len(frag.get("drawStages", [])), 2)
        stage_ids = {s["kernelId"] for s in frag["computeStages"]}
        self.assertIn("vfx.compute.prefix_scan_blocks", stage_ids)
        draw_stage_ids = {s["stageId"] for s in frag["drawStages"]}
        for use in frag["computeUses"]:
            self.assertIn(use["drawMode"], ("DirectInstanced", "IndirectIndexed"))
            self.assertIn(use.get("drawVertexStage"), draw_stage_ids)
            self.assertIn(use.get("drawFragmentStage"), draw_stage_ids)
            for kid in use["stageSequence"]:
                self.assertIn(kid, stage_ids)
            if use["drawMode"] == "IndirectIndexed":
                self.assertIn("IndirectIndexed", use["requiredCapabilities"])


class TestReexportCommonVsEnhanced(unittest.TestCase):
    """Common-subset vs Enhanced profile re-export comparison & deterministic double-build."""

    def test_reexport_common_vs_enhanced_passes_with_identical_gameplay_fingerprint(self) -> None:
        common1 = make_common_subset_manifest()
        common2 = copy.deepcopy(common1)
        common2["timestampUtc"] = "2026-12-18T21:00:00Z"  # volatile field stripped during repro check

        enhanced1 = make_enhanced_manifest()
        enhanced2 = copy.deepcopy(enhanced1)
        enhanced2["durationMs"] = 9999

        res = compare_reexport_profiles(
            common1,
            enhanced1,
            common_repro_manifest=common2,
            enhanced_repro_manifest=enhanced2,
        )
        self.assertTrue(res["ok"], res["errors"])

    def test_reexport_rejects_gameplay_fingerprint_drift_and_nondeterminism(self) -> None:
        common = make_common_subset_manifest(gameplay_fingerprint="a" * 64)
        enhanced = make_enhanced_manifest(gameplay_fingerprint="b" * 64)
        res = compare_reexport_profiles(common, enhanced)
        self.assertFalse(res["ok"])
        self.assertTrue(any("REEXPORT_DRIFT_GAMEPLAYFINGERPRINT" in e for e in res["errors"]))

        # Nondeterministic second build of enhanced profile
        enhanced_a = make_enhanced_manifest()
        enhanced_b = copy.deepcopy(enhanced_a)
        enhanced_b["digests"]["derivedDigest"] = "1" * 64
        res_nd = compare_reexport_profiles(common, enhanced_a, enhanced_repro_manifest=enhanced_b)
        self.assertFalse(res_nd["ok"])
        self.assertTrue(any("REEXPORT_ENHANCED_NONDETERMINISTIC" in e for e in res_nd["errors"]))


class TestVerifyCliHelpers(unittest.TestCase):
    """Test verify.py out-of-tree guard and live artifact check paths."""

    def test_verify_out_of_tree_guard_and_live_artifact_cli(self) -> None:
        import argparse
        import json
        import tempfile
        from . import verify as verify_mod

        # In-tree output must be rejected
        self.assertFalse(verify_mod._is_out_of_tree(REPO_ROOT / "tests/presentation/P24", REPO_ROOT))

        with tempfile.TemporaryDirectory(prefix="nova-swarm-p24-cli-") as tmp_str:
            tmp = Path(tmp_str)
            self.assertTrue(verify_mod._is_out_of_tree(tmp, REPO_ROOT))

            common_p = tmp / "common.json"
            enhanced_p = tmp / "enhanced.json"
            map_p = tmp / "shipping.map"
            ev_pass_p = tmp / "v01_pass.json"
            ev_spoof_p = tmp / "v01_spoof.json"

            common_p.write_text(json.dumps(make_common_subset_manifest()), encoding="utf-8")
            enhanced_p.write_text(json.dumps(make_enhanced_manifest()), encoding="utf-8")
            map_p.write_text(make_clean_shipping_linker_map(spine_enabled=True, compute_enabled=True), encoding="utf-8")
            ev_pass_p.write_text(json.dumps(make_valid_v01_compute_evidence()), encoding="utf-8")

            spoof = make_valid_v01_compute_evidence()
            spoof["selectedPath"] = "CpuSoa"
            ev_spoof_p.write_text(json.dumps(spoof), encoding="utf-8")

            # Verify live artifact checks pass on valid artifacts
            c_m = verify_mod._load_json(common_p)
            e_m = verify_mod._load_json(enhanced_p)
            self.assertTrue(compare_reexport_profiles(c_m, e_m)["ok"])
            self.assertTrue(
                audit_shipping_artifacts(
                    profile="release-2d-windows-static",
                    symbol_text=map_p.read_text(encoding="utf-8"),
                    spine_enabled=True,
                    compute_enabled=True,
                )["ok"]
            )
            self.assertTrue(validate_v01_compute_evidence(verify_mod._load_json(ev_pass_p))["ok"])
            self.assertFalse(validate_v01_compute_evidence(verify_mod._load_json(ev_spoof_p))["ok"])


class TestLiveProjectBuilderReexportCommonVsEnhanced(unittest.TestCase):
    """Phase 2 live end-to-end re-export via tools/project_builder/nova_builder/pipeline.py."""

    def _create_sample_project(self, proj_dir: Path, presentation_profile: dict) -> None:
        import json

        (proj_dir / "scripts").mkdir(parents=True, exist_ok=True)
        (proj_dir / "assets").mkdir(parents=True, exist_ok=True)
        (proj_dir / "ui").mkdir(parents=True, exist_ok=True)
        (proj_dir / "scripts/main.das").write_text(
            "options gen2\nrequire nova_runtime2d\n[export]\ndef on_step(var ctx: Runtime2DStepCtx) { add_score(ctx, 1) }\n",
            encoding="utf-8",
        )
        (proj_dir / "assets/level1.json").write_text('{"level":1,"scoreStep":10}\n', encoding="utf-8")
        (proj_dir / "ui/layout.rml").write_text("<rml><body>P24 fixture</body></rml>", encoding="utf-8")
        (proj_dir / "ui/style.rcss").write_text("body { opacity: 1; }", encoding="utf-8")
        cfg = {
            "projectName": "P24ReexportDemo",
            "gameId": "com.novaengine.p24reexportdemo",
            "simulationMode": "script-driven",
            "entryScript": "scripts/main.das",
            "channel": "local-test",
            "requiredProjectFiles": ["scripts/main.das", "assets/level1.json", "ui/layout.rml", "ui/style.rcss"],
            "scenes": [{"path": "scenes/main.scene", "components": ["Sprite2D", "Camera2D"]}],
            "subpackages": [{"name": "level_01", "assets": ["assets/level1.json"], "dependencies": ["bootstrap"]}],
            "thirdPartyLicenses": [{"name": "nova_foundation", "license": "MIT (Godot Engine)"}],
            "fontLicenses": [{"name": "DejaVuSans", "license": "Bitstream-Vera"}],
            "presentationCatalog": {
                "explicitEmpty": True,
                "assets": [],
            },
            "presentationProfile": presentation_profile,
        }
        (proj_dir / "nova.project.json").write_text(json.dumps(cfg, indent=2), encoding="utf-8")

    def test_live_reexport_common_subset_and_enhanced_deterministic_and_validated(self) -> None:
        import json
        import sys
        import tempfile

        pb_dir = str(REPO_ROOT / "tools/project_builder")
        if pb_dir not in sys.path:
            sys.path.insert(0, pb_dir)
        from nova_builder.manifest import normalize_manifest_for_repro, validate_manifest
        from nova_builder.pipeline import PipelineError, run_export_pipeline

        templates_root = REPO_ROOT / "templates"

        with tempfile.TemporaryDirectory(prefix="nova-swarm-p24-reexport-") as tmp_str:
            tmp = Path(tmp_str)

            # 1. Common-subset (web/WebGL2, Compute OFF, Spine OFF) double clean build
            common_proj = tmp / "proj_common"
            self._create_sample_project(
                common_proj,
                {
                    "profileTier": "common-subset",
                    "compute": {"enabled": False, "requestedMode": "Auto", "requiresStatefulGroups": True},
                    "spine": {"enabled": False, "required": False},
                },
            )
            c_out1 = tmp / "out_common_1"
            c_out2 = tmp / "out_common_2"
            run_export_pipeline(
                project_dir=common_proj,
                target="web",
                profile="release-2d-web-static",
                web_script_profile="nano-aot",
                out_dir=c_out1,
                templates_root=templates_root,
            )
            run_export_pipeline(
                project_dir=common_proj,
                target="web",
                profile="release-2d-web-static",
                web_script_profile="nano-aot",
                out_dir=c_out2,
                templates_root=templates_root,
            )
            c_val1 = validate_manifest(c_out1 / "build-manifest.json")
            c_val2 = validate_manifest(c_out2 / "build-manifest.json")
            self.assertTrue(c_val1["ok"], c_val1["errors"])
            self.assertTrue(c_val2["ok"], c_val2["errors"])

            cm1 = json.loads((c_out1 / "build-manifest.json").read_text(encoding="utf-8"))
            cm2 = json.loads((c_out2 / "build-manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(
                canonical_sha256(normalize_manifest_for_repro(cm1)),
                canonical_sha256(normalize_manifest_for_repro(cm2)),
            )
            self.assertEqual(cm1["presentationProfile"]["profileTier"], "common-subset")
            self.assertFalse(cm1["presentationProfile"]["compute"]["enabled"])
            self.assertEqual(cm1["presentationProfile"]["compute"]["shaderFragment"]["computeUses"], [])
            self.assertFalse(cm1["presentationProfile"]["spine"]["enabled"])
            self.assertEqual(cm1["presentationProfile"]["spine"]["runtimeMode"], "Disabled")

            # 2. Enhanced (windows/D3D12, Compute ON with live P19 fragment, Spine ON MockPrivateBridge) double clean build
            enh_proj = tmp / "proj_enhanced"
            self._create_sample_project(
                enh_proj,
                {
                    "profileTier": "enhanced",
                    "compute": {
                        "enabled": True,
                        "requestedMode": "Auto",
                        "drawMode": "IndirectIndexed",
                        "requiresStatefulGroups": True,
                        "liveComputeHardwareVerified": False,
                    },
                    "spine": {
                        "enabled": True,
                        "required": True,
                        "runtimeVersion": "4.2.43",
                        "officialVendorAdmitted": False,
                        "claimOfficialVendorV15Pass": False,
                    },
                    "fallbackAssets": [
                        {
                            "assetGuid": FALLBACK_ASSET_GUID,
                            "allowSwitch": True,
                            "supportsCpu": True,
                            "supportsAnalyticGpu": True,
                        }
                    ],
                },
            )
            e_out1 = tmp / "out_enhanced_1"
            e_out2 = tmp / "out_enhanced_2"
            run_export_pipeline(
                project_dir=enh_proj,
                target="windows",
                profile="release-2d-windows-static",
                out_dir=e_out1,
                templates_root=templates_root,
            )
            run_export_pipeline(
                project_dir=enh_proj,
                target="windows",
                profile="release-2d-windows-static",
                out_dir=e_out2,
                templates_root=templates_root,
            )
            e_val1 = validate_manifest(e_out1 / "build-manifest.json")
            e_val2 = validate_manifest(e_out2 / "build-manifest.json")
            self.assertTrue(e_val1["ok"], e_val1["errors"])
            self.assertTrue(e_val2["ok"], e_val2["errors"])

            em1 = json.loads((e_out1 / "build-manifest.json").read_text(encoding="utf-8"))
            em2 = json.loads((e_out2 / "build-manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(
                canonical_sha256(normalize_manifest_for_repro(em1)),
                canonical_sha256(normalize_manifest_for_repro(em2)),
            )
            self.assertEqual(em1["presentationProfile"]["profileTier"], "enhanced")
            self.assertTrue(em1["presentationProfile"]["compute"]["enabled"])
            self.assertFalse(em1["presentationProfile"]["compute"]["liveComputeHardwareVerified"])
            self.assertEqual(em1["presentationProfile"]["compute"]["shaderFragment"]["stageCount"], 8)
            self.assertEqual(em1["presentationProfile"]["spine"]["runtimeMode"], "MockPrivateBridge")
            self.assertFalse(em1["presentationProfile"]["spine"]["officialVendorAdmitted"])

            # 2b. Enhanced with official Esoteric Spine 4.2 vendor runtime admitted + license present -> PASS!
            enh_vendor_proj = tmp / "proj_enhanced_vendor"
            self._create_sample_project(
                enh_vendor_proj,
                {
                    "profileTier": "enhanced",
                    "compute": {
                        "enabled": True,
                        "requestedMode": "Auto",
                        "drawMode": "IndirectIndexed",
                        "requiresStatefulGroups": True,
                        "liveComputeHardwareVerified": False,
                    },
                    "spine": {
                        "enabled": True,
                        "required": True,
                        "runtimeVersion": "4.2.121",
                        "officialVendorAdmitted": True,
                        "claimOfficialVendorV15Pass": True,
                    },
                },
            )
            # Add explicit Esoteric Spine 4.2 license entry required when officialVendorAdmitted=True
            v_cfg_path = enh_vendor_proj / "nova.project.json"
            v_cfg = json.loads(v_cfg_path.read_text(encoding="utf-8"))
            v_cfg["thirdPartyLicenses"].append(
                {"name": "Spine Runtime 4.2", "license": "Esoteric Software Spine Runtimes License"}
            )
            v_cfg_path.write_text(json.dumps(v_cfg, indent=2), encoding="utf-8")
            ev_out = tmp / "out_enhanced_vendor"
            # Vendor admission alone cannot assert that parity tests already passed.
            with self.assertRaises(PipelineError) as denied:
                run_export_pipeline(project_dir=enh_vendor_proj, target="windows",
                                    profile="release-2d-windows-static", out_dir=ev_out,
                                    templates_root=templates_root)
            self.assertEqual(denied.exception.code, "spine_external_evidence_required")
            v_cfg["presentationProfile"]["spine"]["claimOfficialVendorV15Pass"] = False
            v_cfg_path.write_text(json.dumps(v_cfg, indent=2), encoding="utf-8")
            run_export_pipeline(
                project_dir=enh_vendor_proj,
                target="windows",
                profile="release-2d-windows-static",
                out_dir=ev_out,
                templates_root=templates_root,
            )
            ev_val = validate_manifest(ev_out / "build-manifest.json")
            self.assertTrue(ev_val["ok"], ev_val["errors"])
            evm = json.loads((ev_out / "build-manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(evm["presentationProfile"]["spine"]["runtimeMode"], "OfficialSpineCpp42")
            self.assertTrue(evm["presentationProfile"]["spine"]["officialVendorAdmitted"])
            self.assertFalse(evm["presentationProfile"]["spine"]["claimOfficialVendorV15Pass"])

            # 3. Tamper detection: mutating build-manifest presentationProfile must fail validate_manifest!
            tampered = copy.deepcopy(em1)
            tampered["presentationProfile"]["compute"]["liveComputeHardwareVerified"] = True
            (e_out1 / "build-manifest.json").write_text(json.dumps(tampered, indent=2), encoding="utf-8")
            tamper_res = validate_manifest(e_out1 / "build-manifest.json")
            self.assertFalse(tamper_res["ok"])
            self.assertTrue(any("PRESENTATION_PROFILE_ERROR" in e for e in tamper_res["errors"]))

            # 4. Negative live pipeline rejections:
            # 4a. Enhanced Compute on web/WebGL2 -> rejected
            bad_web = tmp / "proj_bad_web"
            self._create_sample_project(
                bad_web,
                {
                    "profileTier": "enhanced",
                    "compute": {"enabled": True, "requestedMode": "Auto", "drawMode": "DirectInstanced"},
                },
            )
            with self.assertRaises(PipelineError) as ctx_web:
                run_export_pipeline(
                    project_dir=bad_web,
                    target="web",
                    profile="release-2d-web-static",
                    web_script_profile="nano-aot",
                    out_dir=tmp / "out_bad_web",
                    templates_root=templates_root,
                )
            self.assertEqual(ctx_web.exception.code, "compute_unsupported_backend")

            # 4b. ForceGpu in common-subset with stateful groups -> rejected
            bad_fgpu = tmp / "proj_bad_fgpu"
            self._create_sample_project(
                bad_fgpu,
                {
                    "profileTier": "common-subset",
                    "compute": {"enabled": False, "requestedMode": "ForceGpu", "requiresStatefulGroups": True},
                },
            )
            with self.assertRaises(PipelineError) as ctx_fg:
                run_export_pipeline(
                    project_dir=bad_fgpu,
                    target="web",
                    profile="release-2d-web-static",
                    web_script_profile="nano-aot",
                    out_dir=tmp / "out_bad_fgpu",
                    templates_root=templates_root,
                )
            self.assertEqual(ctx_fg.exception.code, "force_gpu_compute_unavailable")

            # 4c. Spine required with spine.enabled=False -> rejected
            bad_spine = tmp / "proj_bad_spine"
            self._create_sample_project(
                bad_spine,
                {
                    "profileTier": "common-subset",
                    "spine": {"enabled": False, "required": True},
                },
            )
            with self.assertRaises(PipelineError) as ctx_sp:
                run_export_pipeline(
                    project_dir=bad_spine,
                    target="web",
                    profile="release-2d-web-static",
                    web_script_profile="nano-aot",
                    out_dir=tmp / "out_bad_spine",
                    templates_root=templates_root,
                )
            self.assertEqual(ctx_sp.exception.code, "spine_unavailable")

            # 4d. Spoofing liveComputeHardwareVerified=True on disabled Compute -> rejected
            bad_spoof_c = tmp / "proj_bad_spoof_c"
            self._create_sample_project(
                bad_spoof_c,
                {
                    "profileTier": "common-subset",
                    "compute": {"enabled": False, "requestedMode": "Auto", "liveComputeHardwareVerified": True},
                },
            )
            with self.assertRaises(PipelineError) as ctx_sc:
                run_export_pipeline(
                    project_dir=bad_spoof_c,
                    target="web",
                    profile="release-2d-web-static",
                    web_script_profile="nano-aot",
                    out_dir=tmp / "out_bad_spoof_c",
                    templates_root=templates_root,
                )
            self.assertEqual(ctx_sc.exception.code, "compute_spoof_cpu_fallback")

            # 4e. Spoofing official Spine 4.2 V15 parity on MockPrivateBridge -> rejected
            bad_spoof_s = tmp / "proj_bad_spoof_s"
            self._create_sample_project(
                bad_spoof_s,
                {
                    "profileTier": "enhanced",
                    "spine": {
                        "enabled": True,
                        "runtimeVersion": "4.2.43",
                        "officialVendorAdmitted": False,
                        "claimOfficialVendorV15Pass": True,
                    },
                },
            )
            with self.assertRaises(PipelineError) as ctx_ss:
                run_export_pipeline(
                    project_dir=bad_spoof_s,
                    target="windows",
                    profile="release-2d-windows-static",
                    out_dir=tmp / "out_bad_spoof_s",
                    templates_root=templates_root,
                )
            self.assertEqual(ctx_ss.exception.code, "spine_vendor_spoof")

            # 4f. Live Shipping Probe / DebugDraw symbol leak rejected at 08_validate_artifacts!
            with self.assertRaises(PipelineError) as ctx_leak:
                run_export_pipeline(
                    project_dir=enh_proj,
                    target="windows",
                    profile="release-2d-windows-static",
                    out_dir=tmp / "out_bad_leak",
                    templates_root=templates_root,
                    injected_link_symbols=["nova::diag::DebugDrawCollector::AddLine"],
                )
            self.assertEqual(ctx_leak.exception.stage, "08_validate_artifacts")
            self.assertIn("DEV_TOOL_LEAK", ctx_leak.exception.message)


if __name__ == "__main__":
    unittest.main()
