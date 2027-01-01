"""Tiny synthetic evidence sets. These tests never acquire a screen or a process."""
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import budget
from budget import collect, display_timing, output_timing, resources

MS = 1_000_000


def lines(path, rows):
    path.write_text("".join(json.dumps(r) + "\n" for r in rows), encoding="utf8")


def meter(t):
    values = {"heap.total_allocated": t, "pause.time": t / 10000, "last_collection.memory.committed_size": 400}
    for gen in ("gen0", "gen1", "gen2", "loh", "poh"):
        values["last_collection.heap.size/gc.heap.generation=" + gen] = 40
        if gen.startswith("gen"):
            values["collections/gc.heap.generation=" + gen] = t // 1000
    return dict(begin=t, end=t+1, values={"dotnet.gc." + k: v for k, v in values.items()})


class Soak(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.active = [dict(start=1, end=2.6), dict(start=3.4, end=5)]

    def recording(self, divisor=1, profile="pack", unknown=False, output=False, suspend=False):
        play, display, runtime, resource = (self.root / k for k in ("play", "display", "runtime", "resources"))
        for path in (play, display, runtime, resource):
            path.mkdir()
        birth = resources.utc(10)
        health = dict(pid=17, application="starport", version="B", profile=profile, startUtc=birth)
        save = collect.write
        save(play / "health.json", health)
        exe = "Starport.exe"
        trace = dict(schema=display_timing.PLAYER_SCHEMA[profile], profile=profile, ok=True, exitCode=0,
                     start=.1, ready=.2, closeTime=5, end=5.1, closeRequested=True, argv=[exe], exePin="ab",
                     health=health, healthFile="health.json", healthPin=collect.pin(play / "health.json"),
                     pid=17, hwnd=123, size=[540, 900], canvas=[540*divisor, 900*divisor], divisor=divisor,
                     origin=[0, 0], steps=[dict(name="test", op="input", start=1.5, time=1.6)])
        if suspend:
            trace["steps"].extend([dict(name="hide", op="minimize", start=2.6, time=2.7,
                                        minimized=True, foreground=False),
                                   dict(name="show", op="restore", start=3.3, time=3.4,
                                        minimized=False, foreground=True)])
        capture = play / "capture.json"
        save(capture, trace)
        observer = {k: trace[k] for k in output_timing.KEYS}
        observer.update(profile=profile, frequency=1000)
        save(display / "observer.json", dict(observer, presentMon=display_timing.PRESENTMON,
                                            startNs=350*MS, exitCode=0))
        for name in ("stdout.log", "stderr.log"):
            (display / name).touch()
        times = (1995, 2010, 2030, 2500, 3000, 3500, 4000, 4200)
        with (display / "present.csv").open("w", encoding="utf8") as f:
            f.write("Application,ProcessID,SwapChainAddress,Runtime,Dropped,PresentMode,QPCTime,msUntilDisplayed\n")
            for t in times:
                delay = 0 if unknown and t == 2500 else 10
                f.write(f"{exe},17,0x12,DXGI,{int(t == 2030)},Flip,{t},{delay}\n")
        save(display / "client.json", dict(frames=[]))
        save(display / "report.json", display_timing.report(display, capture, profile=profile))
        interval = dict(beginNs=700*MS, endNs=4500*MS, pid=17, exe=exe, exePin="ab")
        save(runtime / "interval.json", interval)
        ticks = (600, 1999, 2010, 2480, 3000, 3500, 3990, 4200, 4600)
        lines(runtime / "counters.jsonl", [dict(pid=17, exe=exe, startUtc=birth, frequency=1000, opened=500),
                                          *map(meter, ticks), dict(boundary=4510, closed=4700, lost=0)])
        save(runtime / "report.json", collect.summary(runtime))
        save(resource / "interval.json", dict(interval, startUtc=birth, schema="nova.soak.resources.v1",
                                               clock="perf_counter_ns", gpuFields=list(resources.FIELDS)))
        rows = []
        for t in ticks:
            proc = dict(created=10, exited=0, workingSetBytes=t, peakWorkingSetBytes=5000, handles=t,
                        privateBytes=t, peakCommitBytes=5000, kernel100ns=t, user100ns=t, threads=None, gdi=1, user=2)
            board = dict(status=int(t == 3000),
                         csv="0, test, 1, bus, 51, 15.3, 900, 8500, 0x0, Not Active, Not Active, Active, "
                             f"{t}, 10, 200, 1, [N/A], P0, Not Active")
            rows.append(dict(startNs=t*MS, endNs=t*MS+10, process=proc))
            rows.append(dict(startNs=t*MS+11, endNs=t*MS+20, gpu=board))
        lines(resource / "samples.jsonl", rows)
        save(resource / "report.json", resources.summarize(resource))
        if output:
            folder = self.root / "output"
            folder.mkdir()
            groups = [[int(not suspend and t >= 3500), t*MS-1, t, t*MS+1] for t in (2010, 2030, 3500, 3550)]
            save(folder / "output.json", dict(observer, initNs=500*MS, startNs=550*MS, endNs=4700*MS,
                                              client=[0, 0, 540, 900], frames=groups,
                                              excluded=dict.fromkeys(output_timing.REASONS, 0)))

    def measured(self):
        return budget.analyze(self.root, 1, 1, 2, self.active)

    def test_window_and_pause(self):
        self.recording()
        report = self.measured()
        self.assertEqual(json.loads(json.dumps(report, allow_nan=False)), self.measured())
        self.assertEqual(report["nonForegroundMs"], 800)
        wall, active = report["wall"], report["foreground"]
        self.assertEqual(wall["presentCall"]["fps"], 3)
        self.assertEqual(wall["presentCall"]["dropped"], 1)
        self.assertEqual(wall["osDisplay"]["samples"], 5)
        self.assertEqual(wall["osDisplay"]["edgeMs"], 495)
        self.assertIsNone(wall["output"])
        self.assertEqual(active["presentCall"]["intervals"], 3)
        self.assertEqual(active["presentCall"]["p50Ms"], 470)
        self.assertEqual(active["presentCall"]["over100ms"], 2)
        self.assertEqual(active["presentCall"]["excludedPairs"], 1)
        self.assertEqual(active["presentCall"]["uncoveredMs"], 210)
        self.assertEqual(wall["runtime"]["allocatedBytes"], 1980)
        self.assertEqual(active["runtime"]["allocatedBytes"], 960)
        self.assertAlmostEqual(active["runtime"]["pauseMs"], 96)
        self.assertEqual(active["process"]["cpuNs"], 192000)
        self.assertEqual(active["process"]["privateBytes"]["delta"], 960)
        self.assertEqual(wall["gpu"]["failedQueries"], 1)
        self.assertEqual(wall["gpu"]["hwThermalUs"]["delta"], 960)
        self.assertEqual(active["gpu"]["failedQueries"], 0)

    def test_scaled_preview_output_never_becomes_direct_display(self):
        self.recording(divisor=2, profile="preview", output=True)
        report = self.measured()
        for which in ("wall", "foreground"):
            self.assertIsNone(report[which]["osDisplay"])
            self.assertEqual(report[which]["output"]["intervals"], 2)
            self.assertEqual(report[which]["output"]["observedMs"], 70)
            self.assertEqual(report[which]["output"]["over50ms"], 0)
        self.assertEqual(report["wall"]["output"]["breakMs"], 1470)
        self.assertEqual(report["foreground"]["output"]["breakMs"], 0)
        self.assertNotIn("visible", report)

    def measure_visible(self, binding=None):
        folder = self.root / "display"
        capture = self.root / "play/capture.json"
        # Stub the build/pixel proof only. Run the actual CSV checks at both stages.
        binding = binding or {"test": "verified display report"}
        proof = dict(build=self.root / "build", pin="x", out=self.root / "pixels", pixels_pin="y")
        profile = collect.parse(capture)["profile"]
        with patch.object(display_timing, "_verify_visible", return_value=binding) as verify:
            screen = display_timing.report(folder, capture, profile=profile, visible=proof)
            (folder / "report.json").write_text(json.dumps(screen), encoding="utf8")
            verify.reset_mock()
            result = budget.analyze(self.root, 1, 1, 2, self.active, visible=proof)
            verify.assert_called_once_with(collect.parse(capture), capture,
                                           collect.parse(folder / "observer.json"), proof)
        self.assertEqual(result["visible"], binding)
        return result

    def test_visible_preview_requires_its_own_adapter_and_pixels(self):
        self.recording(divisor=2, profile="preview", suspend=True)
        pixels = dict(pin="y", preview="x", directPreview="direct", surface="surface")
        binding = dict(buildPin="x", pixelsPin="y", surfacePin="surface", directPreviewPin="direct", pixels=pixels)
        report = self.measure_visible(binding)
        self.assertEqual(report["profile"], "preview")
        self.assertEqual(report["foreground"]["osDisplay"]["intervals"], 2)
        self.assertEqual(report["visible"]["directPreviewPin"], "direct")
        self.assertIsNone(report["physicalDisplay"])
        with self.assertRaises(ValueError):
            self.measured()
        for wrong in (dict(pack="x"), dict(preview="pack-build"), dict(pin="pack-pixels"),
                      dict(surface="other"), dict(directPreview="other")):
            with self.subTest(wrong=wrong), self.assertRaisesRegex(ValueError, "inconsistent preview"):
                self.measure_visible(dict(binding, pixels=pixels | wrong))
        del binding["directPreviewPin"]
        with self.assertRaisesRegex(ValueError, "inconsistent preview"):
            self.measure_visible(binding)

    def test_missing_last_display_time_outside_window_still_blocks_display(self):
        self.recording(divisor=2)
        csv = self.root / "display/present.csv"
        csv.write_bytes(csv.read_bytes().replace(b"Flip,4200,10", b"Flip,4200,0"))
        report = self.measure_visible()
        self.assertTrue(report["presentMonError"])
        for key in ("wall", "foreground"):
            self.assertIsNone(report[key]["osDisplay"])
            self.assertEqual(report[key]["presentCall"]["unknown"], 0)
        self.assertEqual(collect.parse(csv.parent / "report.json")["presentMon"]["unknown"], 1)

    def test_explicit_visible_report_crops_by_display_time(self):
        self.recording(divisor=2, suspend=True)
        self.assertIsNone(self.measured()["wall"]["osDisplay"])
        result = self.measure_visible()
        self.assertIsNone(result["physicalDisplay"])
        # The 1995 ms submission is displayed at 2005 ms. The 4000 ms one lands outside.
        wall = result["wall"]
        self.assertEqual(wall["presentCall"]["dropped"], 1)
        self.assertEqual(wall["osDisplay"]["samples"], 5)
        self.assertEqual(wall["osDisplay"]["edgeMs"], 495)
        foreground = result["foreground"]["osDisplay"]
        self.assertEqual(foreground["samples"], 4)
        self.assertEqual(foreground["intervals"], 2)
        self.assertEqual(foreground["excludedPairs"], 1)
        self.assertEqual(foreground["maxMs"], 490)
        with self.assertRaises(ValueError):
            self.measured()

    def test_no_display_when_report_withholds_timing(self):
        self.recording(divisor=2)
        folder = self.root / "display"
        csv = folder / "present.csv"
        screen = collect.parse(folder / "report.json")
        trace = collect.parse(self.root / "play/capture.json")
        # Out-of-order display times stay diagnostic. Never sort or retime them.
        csv.write_bytes(csv.read_bytes().replace(b",1995,10", b",1995,50"))
        with self.assertRaisesRegex(ValueError, "changed present CSV"):
            budget.present(csv, trace, 1000, screen)
        measured = self.measure_visible()
        self.assertTrue(measured["presentMonError"])
        self.assertEqual(measured["wall"]["presentCall"]["samples"], 6)
        self.assertIsNone(measured["wall"]["osDisplay"])
        screen = collect.parse(folder / "report.json")
        screen["presentMon"]["osDisplay"] = {"intervals": 6}
        with self.assertRaisesRegex(ValueError, "inconsistent display sequence"):
            budget.present(csv, trace, 1000, screen)

    def test_unknown_display_and_no_foreground(self):
        self.recording(unknown=True)
        self.active = []
        report = self.measured()
        self.assertIsNone(report["wall"]["osDisplay"])
        self.assertEqual(report["wall"]["presentCall"]["unknown"], 1)
        active = report["foreground"]
        self.assertIsNone(active["presentCall"]["fps"])
        self.assertIsNone(active["runtime"]["pauseMs"])
        self.assertIsNone(active["process"]["cpuNs"])

    def test_unknown_in_warmup_and_dropped_without_delay(self):
        self.recording()
        folder = self.root / "display"
        csv = folder / "present.csv"
        raw = csv.read_bytes().replace(b"Flip,1995,10", b"Unknown,1995,0")
        csv.write_bytes(raw.replace(b"Flip,2030,10", b"Unknown,2030,NA"))
        screen = display_timing.report(folder, self.root / "play/capture.json")
        (folder / "report.json").write_text(json.dumps(screen), encoding="utf8")
        self.assertEqual(screen["presentMon"]["unknown"], 1)
        measured = self.measured()
        for key in ("wall", "foreground"):
            self.assertEqual(measured[key]["presentCall"]["unknown"], 0)
            self.assertEqual(measured[key]["presentCall"]["dropped"], 1)
            self.assertIsNone(measured[key]["osDisplay"])

    def test_presentmon_error_keeps_independent_observations(self):
        self.recording(divisor=2, output=True)
        folder = self.root / "display"
        (folder / "stderr.log").write_text("collector error", encoding="utf8")
        screen = display_timing.report(folder, self.root / "play/capture.json")
        (folder / "report.json").write_text(json.dumps(screen), encoding="utf8")
        measured = self.measured()
        self.assertTrue(measured["presentMonError"])
        self.assertIsNone(measured["wall"]["presentCall"])
        self.assertIsNone(measured["foreground"]["osDisplay"])
        self.assertEqual(measured["wall"]["output"]["samples"], 4)
        self.assertEqual(measured["foreground"]["runtime"]["allocatedBytes"], 960)

    def test_output_interrupted_even_if_group_was_unchanged(self):
        self.recording(output=True, suspend=True)
        report = self.measured()
        self.assertEqual(report["suspensionMs"], 800)
        self.assertEqual(report["wall"]["output"]["intervals"], 2)
        self.assertEqual(report["wall"]["presentCall"]["intervals"], 5)
        self.active = [dict(start=1, end=5)]
        with self.assertRaisesRegex(ValueError, "foreground overlaps"):
            self.measured()

    def test_empty_and_sparse_coverage(self):
        stats, data, pairs = budget.select([(9, 11, 0, 2), (15, 21, 0, 3)], [[10, 20], [25, 30]])
        self.assertEqual((data, pairs), ([], []))
        self.assertEqual(stats["uncoveredMs"], 15 / MS)
        self.assertIsNone(stats["p99Ms"])
        stats, data, pairs = budget.select([(10, 10, 0, 3)], [[10, 20]], frames=True)
        self.assertEqual(stats["observedMs"], 0)
        self.assertIsNone(stats["observedFps"])

    def test_reject_changed_originals(self):
        self.recording()
        for name in ("runtime/counters.jsonl", "resources/samples.jsonl", "play/health.json", "display/present.csv"):
            file = self.root / name
            data = file.read_bytes()
            file.write_bytes(b" " + data)
            with self.subTest(name=name), self.assertRaises(ValueError):
                self.measured()
            file.write_bytes(data)

    def test_reject_invalid_ranges(self):
        for duration in (True, 0, -1, float("nan")):
            with self.assertRaises(ValueError):
                budget.windows(1, 1, duration, [])
        with self.assertRaises(ValueError):
            budget.windows(1, 1, 2, self.active + self.active)
        self.recording()
        with self.assertRaisesRegex(ValueError, "window outside"):
            budget.analyze(self.root, 1, 1, 3, self.active)
