from copy import deepcopy
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import compare
import run


class PairTests(unittest.TestCase):
    def test_bind_seal(self):
        a = dict(version="A", signaturePin="sa", modulePin="ma", manifestPin="a")
        inputs = dict(A=a, B=dict(manifestPin="b"), sdkPin="sdk", baselinePin="base",
                      hostPin="host", exePin="exe", trustPin="t")
        cfg = dict(trustPin="t", sdkPin="sdk")
        package = dict(name="Starfall", profile="pack", sdkPin="sdk", executablePin="exe",
                       baselinePin="base", hostPin="host", **a)
        receipt = dict(entries=[dict(package=package)])
        matrix = dict(Starfall=dict(pack=dict(aManifestPin="a", manifestPin="b")))
        run.verify_release(inputs, cfg, receipt, matrix, "Starfall")
        for k in inputs:
            other = deepcopy(inputs)
            if k in ("A", "B"):
                other[k]["manifestPin"] = "other"
            else:
                other[k] = "other"
            with self.subTest(k=k), self.assertRaises(ValueError):
                run.verify_release(other, cfg, receipt, matrix, "Starfall")

    def test_missing_public(self):
        with TemporaryDirectory() as folder:
            out = Path(folder)
            report = out / "report.json"
            run.save(report, dict(inputs={}))
            args = run.argparse.Namespace(mode="replay", exclusive_desktop=False, reader=None,
                                          presentmon=None, report_pin=run.pin(report), out=out,
                                          public=out / "missing.json", pin="0" * 64)
            with self.assertRaises(FileNotFoundError):
                run.run(args)

    def test_exact_bounds(self):
        steps = [dict(name="zh-down", start=2.5, op="tap"),
                 dict(name="settled", observedNs=3_000_000_000, op="sample")]
        trace = dict(steps=steps)
        lo, hi, actions = compare.bounds(trace, False)
        self.assertEqual((lo, hi, len(actions)), (2_500_000_000, 3_000_000_000, 2))
        for bad in (steps[::-1], steps + steps[:1], steps[:-1]):
            with self.assertRaises(ValueError):
                compare.bounds(dict(steps=bad), False)

    def test_intervals(self):
        stamps = [1, 10, 11, 14, 16, 32]
        result = compare.sample(stamps, 10, 16)
        self.assertEqual((result["headMs"], result["tailMs"]), (0, 0))
        self.assertEqual(result["intervals"], 3)
        self.assertEqual(result["p50Ms"], 2 / 1e6)
        self.assertEqual(result["p99Ms"], 3 / 1e6)
        for bad in ([11], [10, 10], [14, 13], [2, 30]):
            with self.assertRaises(ValueError):
                compare.sample(bad, 10, 16)


if __name__ == "__main__":
    unittest.main()
