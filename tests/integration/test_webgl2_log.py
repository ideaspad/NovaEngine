"""G04 / WP-03 parser regressions for missing GL-15 and GL-18 evidence."""

import importlib.util
from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[2]
VERIFIER = ROOT / "engine/rendering/rhi/backends/webgl2/verify.py"
PIXELS = (
    "GL15_DUAL_SAMPLER=(0,64,0,255)",
    "GL15_MIP1_SAMPLE=(0,255,128,255)",
)
FENCE = "GL18_ASYNC_FENCE pollTicks=2 inFlight=0 signaled=42"
LOGS = (*PIXELS, "GL17_CACHE_PARITY drawUniforms=0", FENCE,
        "NOVA_WEBGL2_TESTS summary cases=18 checks=200 failures=0 failed_cases=0")


class WebGL2LogTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        spec = importlib.util.spec_from_file_location("nova_webgl2_verifier", VERIFIER)
        cls.verifier = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.verifier)

    def test_complete_log_preserves_pixels_and_zero_in_flight(self):
        self.assertEqual(self.verifier.parse_pixel_line(LOGS, "GL15_DUAL_SAMPLER"), (0, 64, 0, 255))
        self.assertEqual(self.verifier.parse_pixel_line(LOGS, "GL15_MIP1_SAMPLE"), (0, 255, 128, 255))
        for key, value in (("pollTicks", 2), ("inFlight", 0), ("signaled", 42)):
            with self.subTest(key=key):
                self.assertEqual(self.verifier.parse_int_line(LOGS, "GL18_ASYNC_FENCE", key), value)

    def test_missing_pixel_is_not_supplied_by_other_sampler_or_passing_summary(self):
        for pixel in PIXELS:
            tag = pixel.split("=")[0]
            with self.subTest(tag=tag):
                logs = [line for line in LOGS if line != pixel]
                self.assertEqual(self.verifier.parse_summary(logs)["failures"], 0)
                self.assertIsNone(self.verifier.parse_pixel_line(logs, tag))

    def test_missing_fence_line_or_counter_is_distinct_from_zero(self):
        other = [line for line in LOGS if line != FENCE]
        other.append("GL12_PBO pollTicks=1 inFlight=0 signaled=1")
        for field in FENCE.split()[1:]:
            key = field.split("=")[0]
            with self.subTest(key=key):
                self.assertIsNone(self.verifier.parse_int_line(other, "GL18_ASYNC_FENCE", key))
                partial = [*other, FENCE.replace(" " + field, "")]
                self.assertIsNone(self.verifier.parse_int_line(partial, "GL18_ASYNC_FENCE", key))

    def test_truncated_pixel_and_non_numeric_counter_do_not_supply_evidence(self):
        logs = ["GL15_MIP1_SAMPLE=(0,255,128)", "GL18_ASYNC_FENCE pollTicks=? inFlight=0 signaled=2"]
        self.assertIsNone(self.verifier.parse_pixel_line(logs, "GL15_MIP1_SAMPLE"))
        self.assertIsNone(self.verifier.parse_int_line(logs, "GL18_ASYNC_FENCE", "pollTicks"))


if __name__ == "__main__":
    unittest.main()
