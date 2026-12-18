"""Regression tests for the wasm32 hot-reload stress verifier."""
from pathlib import Path
import runpy
import tempfile
import unittest
from unittest.mock import patch


verifier = runpy.run_path(str(Path(__file__).with_name("verify.py")))
METRIC = (
    "METRIC target=wasm32 w1_bytes=8068 w50_bytes=8068 wmax_bytes=8068 steady_bytes=3796 "
    "global_peak_bytes=8625 wasm_linear_w1=33554432 wasm_linear_w50=33554432 "
    "wasm_linear_max=33554432 elapsed_ms=1844.910"
)


class HotReloadVerifierTests(unittest.TestCase):
    def test_output_follows_checkout_boundary(self):
        guard = verifier["ensure_outside_repo"]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "repo"
            root.mkdir()
            (root / ".git").touch()  # Git worktrees also use files.
            for project in (root, root / "GameEngine"):
                with self.subTest(project=project), patch.dict(guard.__globals__, ROOT=project):
                    guard(root.parent / "output")
                    with self.assertRaises(RuntimeError):
                        guard(root / "cache")
                    with self.assertRaises(RuntimeError):
                        guard(project / "build")

    def test_second_run_must_have_one_bounded_sample(self):
        with tempfile.TemporaryDirectory() as tmp:
            build = verifier["Build"](Path(tmp))
            for repeat, error in (
                ("", "expected 1 METRIC"),
                (METRIC + "\n" + METRIC, "expected 1 METRIC"),
                (METRIC.replace("w50_bytes=8068", "w50_bytes=9000"), "W50 > W1"),
                (METRIC.replace("wmax_bytes=8068", "wmax_bytes=9000"), "invalid peak"),
            ):
                with self.subTest(repeat=repeat), self.assertRaisesRegex(RuntimeError, error):
                    build.audit(METRIC, repeat)

    def test_timing_is_not_part_of_deterministic_trace(self):
        split = verifier["split_run"]
        first, sample1 = split("trace\n" + METRIC)
        second, sample2 = split("trace\n" + METRIC.replace("1844.910", "2000.050"))
        self.assertEqual(first, ["trace"])
        self.assertEqual(first, second)
        self.assertNotEqual(sample1["elapsed_ms"], sample2["elapsed_ms"])

    def test_reject_contradictory_or_incomplete_metrics(self):
        for metric in (
            METRIC.replace("wasm32", "native"),
            METRIC + " w1_bytes=9000",
            METRIC.replace("w50_bytes=8068", "w50_bytes=-1"),
            METRIC.replace("global_peak_bytes=8625", "global_peak_bytes=1"),
            METRIC.replace("wasm_linear_max=33554432", "wasm_linear_max=0"),
            METRIC.replace("1844.910", "nan"),
            METRIC.replace("steady_bytes=3796 ", ""),
        ):
            with self.subTest(metric=metric), self.assertRaises(RuntimeError):
                verifier["parse_metric_line"](metric)


if __name__ == "__main__":
    unittest.main()
