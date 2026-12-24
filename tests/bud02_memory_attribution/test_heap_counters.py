"""BUD-02 WebGL2 counter, NaN/overflow, and balance checks without a GPU or image dependencies."""

import copy
from pathlib import Path
import runpy
import unittest


VERIFY = runpy.run_path(str(Path(__file__).with_name("verify.py")))
HEAP_KEYS = ("js_heap_used_bytes", "js_heap_total_bytes", "js_heap_limit_bytes")


def metrics(**values):
    return values | {
        f"{key}_unavailable_reason": "unavailable in browser" if value is None else None
        for key, value in values.items()
    }


def domain_entry(active, peak=None, reserved=None):
    peak_val = active if peak is None else peak
    reserved_val = active if reserved is None else reserved
    return {
        "active_bytes": active,
        "peak_active_bytes": peak_val,
        "reserved_bytes": reserved_val,
        "alloc_count": 1 if peak_val > 0 else 0,
        "release_count": 1 if peak_val > 0 and active == 0 else 0,
    }


def sample(phase, seq=0):
    return {
        "sample_seq": seq,
        "phase": phase,
        "timestamp_us": float(seq * 1000),
        "hierarchy_valid": True,
        "process": metrics(
            working_set_bytes=None, private_usage_bytes=None, peak_working_set_bytes=None,
            wasm_linear_memory_bytes=67108864,
            js_heap_used_bytes=2256315, js_heap_total_bytes=4194304, js_heap_limit_bytes=4294967296,
        ),
        "gpu": metrics(
            vma_allocation_count=None, vma_memory_block_count=None, vma_internal_aligned_bytes=None,
            device_local_vram_usage_bytes=None, device_local_vram_budget_bytes=None,
            device_local_vram_capacity_bytes=None, host_visible_heap_usage_bytes=None,
        ),
        "attribution": metrics(
            third_party_live_bytes=None, third_party_unmanaged_os_private_bytes=None,
            third_party_unmanaged_os_private_delta_from_t0_bytes=None,
            wasm_linear_memory_unmanaged_bytes=50562968,
        ),
    }


def full_backend_report():
    wasm_mem = 67108864
    specs = [
        ("T0_Boot", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        ("T1_EmptyScene", 4096, 8192, 16384, 32768, 0, 0, 0, 0, 0, 0, 0, 524288, 6, 524288),
        ("T2_BundleALoaded", 4096, 8192, 16384, 32768, 1310720, 0, 0, 1310720, 0, 262144, 1572864, 3670016, 12, 3670016),
        ("T3_DualBundlePeak_AplusB", 4096, 8192, 16384, 32768, 1310720, 2400000, 98304, 1310720, 2400000, 262144, 3809024, 9961472, 20, 9961472),
        ("T4_BundleARetired", 4096, 8192, 16384, 32768, 0, 2400000, 0, 1310720, 2400000, 262144, 3809024, 6815744, 14, 6815744),
        ("T5_Shutdown", 0, 0, 0, 0, 0, 0, 0, 1310720, 2400000, 262144, 3809024, 0, 0, 0),
    ]
    timeline = []
    peak_total = 0
    for seq, (phase, core, scene, render, ui, ba, bb, stg, pa, pb, pstg, passet, gpu_bytes, gpu_res, gpu_est) in enumerate(specs):
        asset_active = ba + bb + stg
        total_active = core + scene + render + ui + asset_active
        peak_total = max(peak_total, total_active)
        s = sample(phase, seq)
        s["managed_cpu"] = {
            "total_active_bytes": total_active,
            "total_reserved_bytes": total_active,
            "total_peak_active_bytes": peak_total,
            "total_pending_free_bytes": 0,
            "total_failure_count": 0,
            "domains": {
                "Core": domain_entry(core, 4096 if seq > 0 else 0),
                "Scene": domain_entry(scene, 8192 if seq > 0 else 0),
                "Render": domain_entry(render, 16384 if seq > 0 else 0),
                "UI": domain_entry(ui, 32768 if seq > 0 else 0),
                "Asset": domain_entry(asset_active, passet),
                "BundleA": domain_entry(ba, pa),
                "BundleB": domain_entry(bb, pb),
                "Staging": domain_entry(stg, pstg),
            },
            "asset_simultaneous_oracle": {
                "live_a_bytes": ba,
                "live_b_bytes": bb,
                "live_staging_bytes": stg,
                "peak_simultaneous_bytes": passet,
                "independent_peak_sum_bytes": pa + pb + pstg,
                "a_at_peak_bytes": ba if seq >= 3 else 0,
                "b_at_peak_bytes": bb if seq >= 3 else 0,
                "staging_at_peak_bytes": stg if seq >= 3 else 0,
            },
            "diagnostics_tag_registry": {
                "cpu_live_bytes": total_active,
                "cpu_high_water_bytes": peak_total,
                "gpu_est_live_bytes": gpu_est,
                "gpu_est_pending_fence_bytes": 0,
                "gpu_est_high_water_bytes": max(gpu_est, 9961472 if seq >= 3 else gpu_est),
                "all_balanced": True,
            },
        }
        s["gpu"].update({
            "rhi_tracked_total_bytes": gpu_bytes,
            "rhi_tracked_peak_bytes": max(gpu_bytes, 9961472 if seq >= 3 else gpu_bytes),
            "rhi_tracked_buffer_bytes": 0,
            "rhi_tracked_texture_bytes": gpu_bytes,
            "rhi_pending_fence_bytes": 0,
            "rhi_live_buffers": 0,
            "rhi_live_textures": gpu_res,
            "rhi_live_total_resources": gpu_res,
            "rhi_pending_deferred": 0,
            "upload_ring_capacity_bytes": 4194304,
            "upload_ring_used_bytes": 0,
        })
        s["attribution"].update(metrics(
            third_party_live_bytes=None,
            third_party_unmanaged_os_private_bytes=None,
            third_party_unmanaged_os_private_delta_from_t0_bytes=None,
            wasm_linear_memory_unmanaged_bytes=wasm_mem - total_active,
        ))
        timeline.append(s)

    return {
        "ok": True,
        "backend": "webgl2",
        "platform": "web_wasm32",
        "checks": 120,
        "failures": 0,
        "timeline": timeline,
        "negative_budget_exhaustion": {
            "executed": True,
            "fixed_budget_cap_bytes": 3800000,
            "bundle_a_before_oom_bytes": 1835008,
            "bundle_a_gpu_before_oom_bytes": 3670016,
            "oom_error_code": 19,
            "budget_failures_after_oom": 1,
            "accounting_failure_records": 1,
            "bundle_b_after_oom_rollback_bytes": 0,
            "staging_after_oom_rollback_bytes": 0,
            "gpu_live_after_oom_rollback_bytes": 3670016,
            "old_bundle_a_still_active": True,
            "old_bundle_a_playable_step_ok": True,
            "old_bundle_a_ui_click_ok": True,
            "old_bundle_a_render_parity_ok": True,
            "pressure_level_before_reclaim": 2,
            "pressure_level_after_reclaim": 0,
            "reclaimed_now_bytes": 524288,
            "bundle_a_after_reclaim_bytes": 1310720,
            "retry_bundle_b_succeeded": True,
            "retry_bundle_b_render_ok": True,
            "retry_peak_asset_bytes": 3700000,
            "exit_managed_live_bytes": 0,
            "exit_gpu_live_bytes": 0,
            "exit_leaks": 0,
            "exit_tags_balanced": True,
            "exit_device_clean": True,
        },
    }


class HeapCounterTests(unittest.TestCase):
    def setUp(self):
        self.report = {"timeline": [sample(phase, idx) for idx, phase in enumerate(VERIFY["EXPECTED_PHASES"])]}
        self.proc = self.report["timeline"][3]["process"]

    def validate(self):
        VERIFY["validate_missing_counter_never_zero_rules"](self.report)

    def test_available_and_individually_unavailable(self):
        self.validate()
        for key in HEAP_KEYS:
            self.proc.update(metrics(**{key: None}))
            self.validate()

    def test_valid_uint64_boundaries_accepted(self):
        for key in HEAP_KEYS:
            original = self.proc[key]
            for value in (1, (1 << 64) - 1):
                with self.subTest(key=key, value=value):
                    self.proc[key] = value
                    self.validate()
            self.proc[key] = original

    def test_invalid_available_counter_rejected(self):
        invalid_values = (
            0, -1, -(1 << 64), True, False, 0.5,
            float("nan"), float("inf"), float("-inf"),
            1 << 64, 1 << 1024, "4096",
        )
        for key in HEAP_KEYS:
            original = self.proc[key]
            for value in invalid_values:
                with self.subTest(key=key, value=value):
                    self.proc[key] = value
                    with self.assertRaisesRegex(RuntimeError, f"T3_DualBundlePeak_AplusB: .*{key}"):
                        self.validate()
            self.proc[key] = original

    def test_required_wasm_counters_reject_nan_inf_and_bool(self):
        attr = self.report["timeline"][3]["attribution"]
        for container, key in ((self.proc, "wasm_linear_memory_bytes"),
                               (attr, "wasm_linear_memory_unmanaged_bytes")):
            original = container[key]
            for value in (None, True, False, float("nan"), float("inf"), float("-inf"), "64"):
                with self.subTest(key=key, value=value):
                    container[key] = value
                    with self.assertRaisesRegex(RuntimeError, f"T3_DualBundlePeak_AplusB: .*{key}"):
                        self.validate()
            container[key] = original

    def test_null_without_or_short_reason_and_stale_reason_rejected(self):
        self.proc["js_heap_total_bytes"] = None
        for bad_reason in (None, "", "   ", "short"):
            with self.subTest(bad_reason=bad_reason):
                self.proc["js_heap_total_bytes_unavailable_reason"] = bad_reason
                with self.assertRaisesRegex(RuntimeError, "js_heap_total_bytes_unavailable_reason"):
                    self.validate()
        self.proc["js_heap_total_bytes"] = 4194304
        self.proc["js_heap_total_bytes_unavailable_reason"] = "stale unavailable reason"
        with self.assertRaisesRegex(RuntimeError, "js_heap_total_bytes_unavailable_reason"):
            self.validate()

    def test_missing_counter_never_zero_self_test(self):
        results = VERIFY["run_missing_counter_never_zero_self_test"](self.report)
        self.assertGreaterEqual(len(results), 8)
        for name, entry in results.items():
            with self.subTest(case=name):
                self.assertTrue(entry["rejected"])

    def test_backend_report_counter_balance_and_invariants(self):
        base = full_backend_report()
        summary = VERIFY["validate_backend_report"](base, "webgl2")
        self.assertEqual(summary["t5_managed_live_bytes"], 0)
        self.assertEqual(summary["t5_gpu_live_bytes"], 0)

        # Asset rollup imbalance
        bad_asset = copy.deepcopy(base)
        bad_asset["timeline"][3]["managed_cpu"]["domains"]["Asset"]["active_bytes"] += 16
        with self.assertRaisesRegex(RuntimeError, "Asset rollup mismatch"):
            VERIFY["validate_backend_report"](bad_asset, "webgl2")

        # Root rollup imbalance
        bad_root = copy.deepcopy(base)
        bad_root["timeline"][3]["managed_cpu"]["total_active_bytes"] += 16
        with self.assertRaisesRegex(RuntimeError, "total_active_bytes mismatch"):
            VERIFY["validate_backend_report"](bad_root, "webgl2")

        # Tag registry imbalance
        bad_tags = copy.deepcopy(base)
        bad_tags["timeline"][3]["managed_cpu"]["diagnostics_tag_registry"]["all_balanced"] = False
        with self.assertRaisesRegex(RuntimeError, "tags unbalanced"):
            VERIFY["validate_backend_report"](bad_tags, "webgl2")

        bad_tag_live = copy.deepcopy(base)
        bad_tag_live["timeline"][3]["managed_cpu"]["diagnostics_tag_registry"]["cpu_live_bytes"] -= 1
        with self.assertRaisesRegex(RuntimeError, "tag registry cpu_live"):
            VERIFY["validate_backend_report"](bad_tag_live, "webgl2")

        # Non-sum-of-peaks violation
        bad_peak = copy.deepcopy(base)
        indep = bad_peak["timeline"][3]["managed_cpu"]["asset_simultaneous_oracle"]["independent_peak_sum_bytes"]
        bad_peak["timeline"][3]["managed_cpu"]["domains"]["Asset"]["peak_active_bytes"] = indep
        bad_peak["timeline"][3]["managed_cpu"]["asset_simultaneous_oracle"]["peak_simultaneous_bytes"] = indep
        with self.assertRaisesRegex(RuntimeError, "non-sum-of-peaks"):
            VERIFY["validate_backend_report"](bad_peak, "webgl2")

        # WASM unmanaged residual mismatch
        bad_wasm_delta = copy.deepcopy(base)
        bad_wasm_delta["timeline"][3]["attribution"]["wasm_linear_memory_unmanaged_bytes"] += 1
        with self.assertRaisesRegex(RuntimeError, "wasm unmanaged delta mismatch"):
            VERIFY["validate_backend_report"](bad_wasm_delta, "webgl2")

        # Non-monotonic and NaN/Inf timestamps
        for bad_ts in (float("nan"), float("inf"), 1500.0):
            with self.subTest(bad_ts=bad_ts):
                mut = copy.deepcopy(base)
                mut["timeline"][3]["timestamp_us"] = bad_ts
                with self.assertRaisesRegex(RuntimeError, "non-monotonic timestamp"):
                    VERIFY["validate_backend_report"](mut, "webgl2")

        # T5 shutdown residual leak
        bad_t5 = copy.deepcopy(base)
        bad_t5["timeline"][5]["gpu"]["rhi_tracked_total_bytes"] = 64
        with self.assertRaisesRegex(RuntimeError, "T5 GPU tracked"):
            VERIFY["validate_backend_report"](bad_t5, "webgl2")

        # Negative OOM rollback residual
        bad_neg = copy.deepcopy(base)
        bad_neg["negative_budget_exhaustion"]["staging_after_oom_rollback_bytes"] = 128
        with self.assertRaisesRegex(RuntimeError, "residual BundleB/Staging"):
            VERIFY["validate_backend_report"](bad_neg, "webgl2")

    def test_bud02_stl_purity_scan(self):
        sources = VERIFY["check_stl_purity"]()
        self.assertEqual(len(sources), 3)


if __name__ == "__main__":
    unittest.main()
