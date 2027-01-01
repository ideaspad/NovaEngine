"""CPU-only counter and identity checks. No game or driver launch."""
from hashlib import sha256
import json
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory
import unittest

import summarize as perf
import build_probe


def specimen(version="A", game="starfall"):
    health = dict(application=game, profile="pack", pid=8, startUtc="2027-01-01T00:00:00.0000001Z",
                  version=version, submission=17)
    start, end = ("launch-down", "retry") if game == "starfall" else ("zh-down", "settled")
    trace = dict(ok=True, exitCode=0, health=health, pid=8, start=1.9, ready=2.01, end=3,
                 canvas=[960, 540], size=[960, 540],
                 steps=[dict(name=start, op="down", logical=[80, 40], start=2.009),
                        dict(name=end, op="capture", observedNs=2_034_000_000)])
    rows = []
    for i in range(5):
        t = 2000 + i * 10
        rows.append(dict(Start=t, Submit=t+1, Draw=t+2, Surface=t+3, End=t+4,
                         Completion=17+i, Allocated=500+i*32, UiAllocated=400+i*16,
                         Gen0=int(i >= 2), Gen1=0, Gen2=0, PauseTicks=6*int(i >= 2)))
    meter = dict(schema="nova.diagnostic.frames.v1", pid=8, startUtc=health["startUtc"],
                 capacity=8192, frequency=1000, peakWorkingSetBytes=43, peakPagedBytes=51, rows=rows)
    return meter, trace


def detailed():
    meter, trace = specimen()
    meter.update(schema=perf.V2, capacity=32768, startupStages=list(perf.BOOT),
                 sampleStages=list(perf.POINTS), sampleFields=list(perf.FIELDS), startup=[], samples=[],
                 edges=[dict(FrameIndex=1, Down=True, X=80, Y=40), dict(FrameIndex=2, Down=False, X=80, Y=40)])
    trace["steps"].insert(1, dict(name="launch-up", op="up", logical=[80, 40], start=2.018))
    trace["closeTime"] = 2.045
    for i in range(len(perf.BOOT)):
        meter["startup"].extend([0]*9 + [1980+i])
    for i, row in enumerate(meter["rows"]):
        row.update(Update=row["Start"], Presented=row["Surface"], ClockNs=10_000_000*i,
                   ElapsedNs=0 if not i else 10_000_000, Frame=1+i, Device=42, Epoch=9,
                   Attempts=1, Records=8, DrawCalls=2)
        for j, key in enumerate(perf.POINTS):
            t = 7*i+j
            meter["samples"].extend([t, t*2, t*20] + [row[k] for k in perf.TOTALS] + [row[key]])
    return meter, trace


class DetailedTests(unittest.TestCase):
    def test_detailed_copy(self):
        original = build_probe.ROOT / "hosts/windows/application"
        with TemporaryDirectory() as folder:
            copy = Path(folder)
            (copy / "window").mkdir()
            for name in ("FrameLoop.cs", "window/Surface.cs", "Launcher.cs"):
                shutil.copyfile(original / name, copy / name)
            build_probe.instrument(copy, detailed=True)
            self.assertIn(perf.V2, (copy / "FrameMeter.cs").read_text("utf-8"))
            self.assertIn("FrameMeter.Open()", (copy / "Launcher.cs").read_text("utf-8"))
            loop = (copy / "FrameLoop.cs").read_text("utf-8")
            points = ["FrameMeter.Input(", "FrameMeter.Update(", "game.Update(ref", "FrameMeter.Submit();",
                      "FrameMeter.SurfaceDone();", "game.Presented(", "FrameMeter.Presented();", "boot.Confirm("]
            self.assertEqual(sorted(points, key=loop.index), points)
            self.assertIn("FrameMeter.Draw(receipt);", (copy / "window/Surface.cs").read_text("utf-8"))

    def test_phases_and_plateau(self):
        meter, trace = detailed()
        report = perf.evaluate_detailed(meter, trace, warmup=0, duration=.025)
        self.assertEqual(report["inputFrames"]["launch-up"]["receipt"]["Completion"], 19)
        self.assertFalse(report["inputFrames"]["launch-up"]["next300ms"]["complete"])
        self.assertEqual(report["whole"]["period"]["frames"], 5)
        self.assertEqual(report["plateau"]["period"]["frames"], 3)
        self.assertEqual(report["plateau"]["counters"]["threadCpuNs"], 2100)
        self.assertEqual(report["mainToFirstSurface"]["wallNs"], 23_000_000)
        self.assertEqual(report["whole"]["phases"]["SubmitToDraw"]["wallNs"]["p99"], 1_000_000)
        self.assertEqual(perf.evaluate(meter, trace, "a8", "starfall")["detail"]["matched"]["period"]["frames"], 3)

    def test_rejected_clocks_and_actions(self):
        for fault in (dict(ElapsedNs=123), dict(ClockNs=0), dict(Attempts=0), dict(Update=8),
                      dict(Frame=1), dict(Completion=17), dict(Allocated=12)):
            meter, trace = detailed()
            meter["rows"][1].update(fault)
            with self.assertRaises(ValueError):
                perf.evaluate_detailed(meter, trace)
        for fault in (dict(X=45), dict(Down=False), dict(FrameIndex=0)):
            meter, trace = detailed()
            meter["edges"][0].update(fault)
            with self.assertRaises(ValueError):
                perf.evaluate_detailed(meter, trace)
        meter, trace = detailed()
        with self.assertRaisesRegex(ValueError, "incomplete plateau"):
            perf.evaluate_detailed(meter, trace, warmup=30, duration=120)
        meter["samples"][-10] = 0
        with self.assertRaisesRegex(ValueError, "regression"):
            perf.evaluate_detailed(meter, trace)
        meter["samples"].pop()
        with self.assertRaisesRegex(ValueError, "truncated"):
            perf.evaluate_detailed(meter, trace)

    def test_partial(self):
        meter, trace = detailed()
        trace["ok"] = False
        meter["edges"].pop()
        with self.assertRaises(ValueError):
            perf.evaluate_detailed(meter, trace)
        report = perf.evaluate_detailed(meter, trace, partial=True)
        self.assertTrue(report["partial"])
        self.assertEqual(report["incompleteInputs"], 1)
        with self.assertRaises(ValueError):
            perf.evaluate_detailed(meter, trace, partial=True, warmup=0, duration=.02)

    def test_startup_failure(self):
        with TemporaryDirectory() as temp:
            root = Path(temp)
            (root / "tmp").mkdir()
            meter, trace = detailed()
            trace.pop("health")
            trace.update(exePin="exe", manifestPin="manifest", modulePin="module", ok=False, steps=[],
                         error="window startup failed", exitCode=2)
            meter.update(rows=[], edges=[], samples=[], startupStages=list(perf.BOOT[:5]), startup=meter["startup"][:50])
            probe = dict(inputs=dict(application="starfall", exePin="exe", A=dict(manifestPin="manifest", modulePin="module")))

            def save(path, data):
                raw = json.dumps(data).encode()
                (root/path).write_bytes(raw)
                return sha256(raw).hexdigest()

            pins = root, save("diagnostic.json", probe), root, save("capture.json", trace), save("tmp/frame-meter.json", meter)
            result = perf.failed_capture(*pins)
            self.assertFalse(result["accepted"])
            self.assertFalse(result["healthObserved"])
            self.assertNotIn("whole", result["detail"])
            meter["pid"] += 1
            save("tmp/frame-meter.json", meter)
            with self.assertRaisesRegex(ValueError, "different frame-meter"):
                perf.failed_capture(*pins)


class PerformanceTests(unittest.TestCase):
    def test_host_copy(self):
        original = build_probe.ROOT / "hosts/windows/application"
        with TemporaryDirectory() as folder:
            copy = Path(folder)
            (copy / "window").mkdir()
            for name in ("FrameLoop.cs", "window/Surface.cs"):
                shutil.copyfile(original / name, copy / name)
            build_probe.instrument(copy)
            self.assertEqual(sha256((copy / "FrameMeter.cs").read_bytes()).hexdigest(),
                             "adf5230befe0b511b59d2bedfd044a689e8c03d452e767e4948ddbd5bb35004a")
            loop = (copy / "FrameLoop.cs").read_text("utf-8")
            self.assertLess(loop.index("FrameMeter.Start();"), loop.index("ulong elapsed = window.FrameElapsed("))
            surface = (copy / "window/Surface.cs").read_text("utf-8")
            self.assertLess(surface.index("uint status = ViewDraw"), surface.index("FrameMeter.Draw();"))
            with self.assertRaisesRegex(Exception, "SDK and current source disagree"):
                build_probe.instrument(copy)

    def test_nearest_rank(self):
        self.assertEqual(perf.distribution(range(100, 0, -1)),
                         dict(count=100, maximum=100, p50=50, p95=95, p99=99))
        self.assertEqual(perf.distribution([5, 0])["p50"], 0)
        self.assertEqual(perf.distribution([7])["p99"], 7)
        for bad in ([], [-1, 0]):
            with self.assertRaises(ValueError):
                perf.distribution(bad)

    def test_windows_and_units(self):
        for game, case in (("starfall", "a8"), ("starport", "baseline")):
            report = perf.evaluate(*specimen(game=game), case, game)
            whole, selected = report["whole"], report["matched"]
            self.assertEqual((whole["frames"], whole["managedBytes"]), (5, 628))
            self.assertEqual(whole["managedBytesPerFrame"]["maximum"], 500)
            self.assertEqual((selected["frames"], selected["managedBytes"], selected["frameThreadBytes"]),
                             (3, 96, 48))
            self.assertEqual(selected["gcCollections"], [1, 0, 0])
            self.assertEqual(selected["gcPauseNs"], 600)
            self.assertEqual(selected["frameStartIntervalNs"]["count"], 2)
            self.assertEqual(selected["nativeReturnIntervalNs"]["p95"], 10_000_000)
            self.assertEqual(selected["frameWorkNs"]["p99"], 4_000_000)
        self.assertIsNone(perf.evaluate(*specimen(game="starport"), "staged", "starport")["matched"])

    def test_release_inside_a_stall(self):
        meter, _ = specimen()
        obs = perf.action_window(meter, 2.042)
        self.assertEqual(obs["completion"], 21)
        self.assertEqual(obs["startOffsetNs"], -2_000_000)
        self.assertEqual(obs["frameWorkNs"], 4_000_000)
        with self.assertRaisesRegex(ValueError, "no frames intersect"):
            perf.action_window(meter, 2.1)

    def test_bad_frame(self):
        for fault in (dict(Completion=17), dict(Draw=1), dict(Allocated=0), dict(UiAllocated=True),
                      dict(Start=2004), dict(PauseTicks=-1), dict(Gen2=1), dict(Other=0)):
            with self.subTest(fault=fault):
                meter, trace = specimen()
                meter["rows"][1].update(fault)
                with self.assertRaises(ValueError):
                    perf.evaluate(meter, trace, "a8", "starfall")

    def test_wrong_launch_or_clock(self):
        for fault in (dict(startUtc="2027-01-01T00:00:00.0000002Z"), dict(pid=7), dict(frequency=0),
                      dict(frequency=1100), dict(peakPagedBytes=0), dict(capacity=0)):
            meter, trace = specimen()
            with self.assertRaises(ValueError):
                perf.evaluate(meter | fault, trace, "a8", "starfall")
        for key, value in (("exitCode", 1), ("ok", False), ("end", 2.01)):
            with self.assertRaises(ValueError):
                perf.evaluate(meter, trace | {key: value}, "a8", "starfall")

    def test_report_chain(self):
        def save(path, data):
            raw = json.dumps(data).encode()
            path.write_bytes(raw)
            return sha256(raw).hexdigest()

        with TemporaryDirectory() as folder:
            root = Path(folder)
            cases = {}
            pair = dict(inputs=dict(application="starfall"), probePin="build", cases=cases)
            for key, version in (("a8", "A"), ("b8", "B")):
                work = root / "captures" / key
                (work / "tmp").mkdir(parents=True)
                meter, trace = specimen(version)
                raw = work / "tmp/frame-meter.json"
                capture = work / "capture.json"
                cases[key] = dict(meterPin=save(raw, meter), capturePin=save(capture, trace))
            pin = save(root / "pair.json", pair)
            self.assertEqual(len(perf.generate(root, pin, "build")["cases"]), 2)
            with self.assertRaisesRegex(ValueError, "wrong diagnostic"):
                perf.generate(root, pin, "other")
            raw.write_bytes(raw.read_bytes() + b" ")
            with self.assertRaisesRegex(ValueError, "counter mismatch"):
                perf.generate(root, pin, "build")
            cases["b8"]["meterPin"] = save(raw, meter)
            trace["steps"][0]["logical"][0] += 1
            cases["b8"]["capturePin"] = save(capture, trace)
            with self.assertRaisesRegex(ValueError, "mismatched load"):
                perf.generate(root, save(root / "pair.json", pair), "build")


if __name__ == "__main__":
    unittest.main()
