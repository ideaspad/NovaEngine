"""BUD-02 WebGL2 counter checks without a GPU or image dependencies."""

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


def sample(phase):
    return {
        "phase": phase,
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


class HeapCounterTests(unittest.TestCase):
    def setUp(self):
        self.report = {"timeline": [sample(phase) for phase in VERIFY["EXPECTED_PHASES"]]}
        self.proc = self.report["timeline"][3]["process"]

    def validate(self):
        VERIFY["validate_missing_counter_never_zero_rules"](self.report)

    def test_available_and_individually_unavailable(self):
        self.validate()
        for key in HEAP_KEYS:
            self.proc.update(metrics(**{key: None}))
            self.validate()

    def test_invalid_available_counter_rejected(self):
        for key in HEAP_KEYS:
            original = self.proc[key]
            for value in (0, -1, True, 0.5, 1 << 64, 1 << 1024):
                with self.subTest(key=key, value=value):
                    self.proc[key] = value
                    with self.assertRaisesRegex(RuntimeError, f"T3_DualBundlePeak_AplusB: .*{key}"):
                        self.validate()
            self.proc[key] = original

    def test_null_without_reason_rejected(self):
        self.proc["js_heap_total_bytes"] = None
        with self.assertRaisesRegex(RuntimeError, "js_heap_total_bytes_unavailable_reason"):
            self.validate()


if __name__ == "__main__":
    unittest.main()
