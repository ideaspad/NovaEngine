from copy import deepcopy
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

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


class VisiblePair(unittest.TestCase):
    """Synthetic bindings and PresentMon rows only. No player or device access."""
    def setUp(self):
        self.out = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.inputs = dict(application="starport", profile="pack", baselinePin="a"*64, sdkPin="b"*64,
                           hostPin="c"*64, trustPin="d"*64, exePin="e"*64)
        for ver, prefix in (("A", "1"), ("B", "2")):
            self.inputs[ver] = dict(version=ver, modulePin=prefix*64, manifestPin="3"+prefix*63,
                                    signaturePin="4"+prefix*63)
        files = {"Starport.exe": "e"*64, "Nova.Desktop.dll": "c"*64, "NovaSurface.dll": "f"*64}
        files.update({"business/" + name: self.inputs["A"][k] for k, name in run.routes.update.FILES.items()})
        run.save(self.out / "build.json", dict(name="Starport", project="starport", profile="pack", business="A",
                                               backend="D3D12", target="windows-x64", files=files, baselinePin="a"*64,
                                               sdkPin="b"*64, hostPin="c"*64))
        build = run.pin(self.out / "build.json")
        run.save(self.out / "pixels.json", dict(pack=build, surface="f"*64))
        self.args = run.argparse.Namespace(visible_build=self.out, build_pin=build, pixels=self.out,
                                           pixels_pin=run.pin(self.out / "pixels.json"))
        self.proof = run.visible_proof(self.args)
        self.receipt = dict(entries=[dict(package=dict(name="Starport", profile="pack"), build=dict(pin=build))])
        self.binding = dict(**run.proof_pins(self.proof), hostPin="c"*64, surfacePin="f"*64, baselinePin="a"*64,
                            business={k: v for k, v in self.inputs["A"].items() if k != "signaturePin"})

    def test_all_or_none_and_no_retrofit(self):
        self.assertIsNone(run.visible_proof(run.argparse.Namespace()))
        for key in vars(self.args):
            with patch.object(self.args, key, None), self.assertRaises(ValueError):
                run.visible_proof(self.args)
        report = dict(visible=run.proof_pins(self.proof))
        run.check_recording(report, self.proof)
        for previous, supplied in (({}, self.proof), (report, None),
                                   (report, dict(self.proof, pin="9"*64)),
                                   (report, dict(self.proof, pixels_pin="0"*64))):
            with self.assertRaises(ValueError):
                run.check_recording(previous, supplied)

    def test_install_and_seal(self):
        run.check_build("Starport", self.inputs, self.proof, self.receipt)
        for name in ("profile", "application", "hostPin", "baselinePin", "sdkPin", "exePin"):
            with patch.dict(self.inputs, {name:"0"*64}), self.assertRaises(ValueError):
                run.check_build("Starport", self.inputs, self.proof)
        with patch.dict(self.inputs["A"], modulePin="0"*64), self.assertRaises(ValueError):
            run.check_build("Starport", self.inputs, self.proof)
        with self.assertRaises(ValueError):
            run.check_build("Starfall", self.inputs, self.proof)
        with patch.dict(self.receipt["entries"][0]["build"], pin="9"*64), self.assertRaises(ValueError):
            run.check_build("Starport", self.inputs, self.proof, self.receipt)
        for name in ("build.json", "pixels.json"):
            file = self.out / name
            original = file.read_bytes()
            file.write_bytes(original + b" ")
            with self.assertRaises(ValueError):
                run.check_build("Starport", self.inputs, self.proof)
            file.write_bytes(original)

    def test_active_business_and_observer(self):
        for version in "AB":
            self.binding["business"] = {k: v for k, v in self.inputs[version].items() if k != "signaturePin"}
            screen = dict(game="starport", version=version, divisor=2, size=[540, 900],
                          visible=dict(self.binding, pixels={}))
            observer = dict(visible=self.binding)
            run.check_screen(screen, observer, self.inputs, self.proof, version)
            with self.assertRaises(ValueError):
                run.check_screen(screen, {}, self.inputs, self.proof, version)
            with patch.dict(screen["visible"]["business"], manifestPin="0"*64), self.assertRaises(ValueError):
                run.check_screen(screen, observer, self.inputs, self.proof, version)
            with patch.dict(screen["visible"], surfacePin="9"*64), self.assertRaises(ValueError):
                run.check_screen(screen, observer, self.inputs, self.proof, version)

    def test_comparison_rechecks_staged_without_using_it_as_a_baseline(self):
        rows, meters = {}, {}
        steps = [dict(name="zh-down", op="down", start=1), dict(name="settled", op="capture", observedNs=2*10**9)]
        for pid, (case, version) in enumerate((("baseline", "A"), ("staged", "A"), ("cold", "B")), 1):
            folder = self.out / case
            folder.mkdir()
            capture = folder / "capture.json"
            run.save(capture, dict(healthPin=str(pid), steps=steps, canvas=[1080, 1800], size=[540, 900]))
            rows[case] = dict(healthPin=str(pid), capturePin=run.pin(capture), pid=pid, version=version)
            meters[case] = dict(rows[case], displayPin=str(pid), peakWorkingSetBytes=100)
        path = self.out / "report.json"
        run.save(path, dict(schema="nova.play.player-cost.v1", game="Starport", inputs=self.inputs,
                            visible=run.proof_pins(self.proof), meters=meters, route=dict(inputs=self.inputs, cases=rows)))
        with patch.object(run, "counters", side_effect=lambda folder, *a, **kw: meters[folder.name]) as checked, \
                patch.object(compare, "runtime_window", return_value={}), \
                patch.object(compare, "observations", return_value={"osDisplay": {}}) as sampled:
            result = compare.compare(self.out, run.pin(path), visible=self.proof)
            self.assertEqual([call.args[0].name for call in checked.call_args_list], ["baseline", "staged", "cold"])
            self.assertTrue(all(call.kwargs["visible"] == self.proof for call in checked.call_args_list))
            self.assertEqual(sampled.call_count, 2)
            self.assertEqual([row["case"] for row in result["cases"].values()], ["baseline", "cold"])
            self.assertIsNone(result["physicalDisplay"])
            with patch.dict(meters["staged"], version="B"), self.assertRaises(ValueError):
                compare.compare(self.out, run.pin(path), visible=self.proof)

    def test_actual_display_boundaries_and_drops(self):
        # Calls at 8, 14, 20, 26 and 32 ms. Displayed at 11, 23, 31, 37 ms.
        # The close-tail row must never be included in the replayed counts.
        csv = self.out / "present.csv"
        csv.write_bytes(b"QPCTime,Dropped,PresentMode,msUntilDisplayed\n"
                        b"8,0,Flip,3\n14,1,Flip,0\n20,0,Flip,3\n26,0,Flip,5\n32,0,Flip,5\n40,0,Flip,1\n")
        run.save(self.out / "observer.json", dict(frequency=1000))
        report = dict(visible=self.binding, presentMonError=None,
                      files={name: run.pin(self.out / name) for name in ("observer.json", "present.csv")},
                      presentMon=dict(rows=5, dropped=1, unknown=0, osDisplay=dict(intervals=3)))
        trace = dict(divisor=2, closeTime=.040)
        def check(end=30, proof=self.proof):
            path = self.out / "report.json"
            path.unlink(missing_ok=True)
            run.save(path, report)
            return compare.observations(self.out, trace, 10_000_000, end * 1_000_000, run.pin(path), proof)

        result = check()
        self.assertEqual(result["dropped"], 1)
        self.assertEqual(result["presentCall"]["intervals"], 2)
        self.assertEqual(result["osDisplay"]["intervals"], 1)
        self.assertEqual(result["osDisplay"]["p50Ms"], 12)
        self.assertEqual(result["osDisplay"]["headMs"], 1)
        self.assertEqual(result["osDisplay"]["tailMs"], 7)
        with self.assertRaisesRegex(ValueError, "insufficient observations for osDisplay"):
            check(21)
        with self.assertRaises(ValueError):
            check(proof=None)
        with patch.dict(report, suspensionsNs=[[15_000_000, 19_000_000]]), self.assertRaises(ValueError):
            check()
        with patch.dict(report["presentMon"], osDisplay=None), self.assertRaises(ValueError):
            check()
        with patch.dict(report["presentMon"], unknown=1), self.assertRaises(ValueError):
            check()
        csv.write_bytes(csv.read_bytes() + b"\n")
        with self.assertRaisesRegex(ValueError, "changed present CSV"):
            check()


if __name__ == "__main__":
    unittest.main()
