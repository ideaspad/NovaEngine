"""Exercise only recorded and synthetic data. Never start a session."""
from copy import deepcopy
import ctypes as c
import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import display_timing as dt
import compositor_clock as clock


HEADER = b"Application,ProcessID,SwapChainAddress,Runtime,Dropped,PresentMode,QPCTime,msUntilDisplayed\n"


def row(qpc, delay, dropped=0, chain="0x23"):
    return f"Starfall.exe,51,{chain},DXGI,{dropped},Composed: Flip,{qpc},{delay}\n".encode()


class Checks(unittest.TestCase):
    def setUp(self):
        self.folder = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.trace = dict(ok=True, exitCode=0, closeRequested=True, profile="pack", pid=51, hwnd=48,
                          ready=5, closeTime=6, end=6.1, argv=["Starfall.exe"], exePin="x", healthPin="y",
                          schema="nova.play.player.v1", health=dict(pid=51, application="starfall", version="B",
                                                                    profile="pack"),
                          canvas=[960, 540], size=[960, 540], divisor=1)
        self.raw = HEADER + row(5010, 15) + row(5020, 0, 1) + row(5030, 10) + row(5050, 8) + row(6020, 3)
        self.meta = {k: self.trace[k] for k in ("pid", "hwnd", "exePin", "healthPin", "canvas", "size", "divisor")}
        self.meta.update(frequency=1000, presentMon=dt.PRESENTMON, startNs=5001000000, exitCode=0)
        self.capture = self.folder / "capture.json"
        self.out = self.folder / "timing"
        self.out.mkdir()
        (self.out / "stderr.log").touch()
        (self.out / "stdout.log").touch()
        (self.out / "present.csv").write_bytes(self.raw)

    def summary(self, **options):
        (self.out / "observer.json").write_text(json.dumps(self.meta))
        self.capture.write_text(json.dumps(self.trace))
        return dt.report(self.out, self.capture, **options)

    def parse(self, raw):
        return dt.read_csv(raw, self.trace, 1000, 5001000000)

    def test_nearest_rank(self):
        self.assertEqual(dt.distribution([i * 1_000_000 for i in range(100, 0, -1)]),
                         dict(intervals=100, p50Ms=50, p95Ms=95, p99Ms=99, maxMs=100,
                              over16_67ms=84, over33_33ms=67))
        self.assertIsNone(dt.distribution([]))
        with self.assertRaises(ValueError):
            dt.distribution([10, 0, 11])

    def test_direct(self):
        report = self.summary()
        pm = report["presentMon"]
        self.assertIsNone(report["physicalDisplay"])
        self.assertEqual((pm["rows"], pm["dropped"], pm["tailRows"]), (4, 1, 1))
        self.assertEqual(pm["presentCall"]["p50Ms"], 10)
        # 5025, 5040, 5058 milliseconds. Retain the gap across a dropped frame.
        self.assertEqual((pm["osDisplay"]["p50Ms"], pm["osDisplay"]["maxMs"]), (15, 18))

    def test_explicit_zero_argument_preview_only(self):
        self.assertNotIn("profile", self.summary())
        with self.assertRaises(ValueError):
            self.summary(profile="preview")
        self.trace.update(profile="preview", schema="nova.play.realtime-preview.v1")
        self.trace["health"]["profile"] = "preview"
        with self.assertRaises(ValueError):
            self.summary(profile="preview")  # pack observer
        self.meta["profile"] = "preview"
        preview = self.summary(profile="preview")
        self.assertEqual(preview["playerSchema"], self.trace["schema"])
        self.assertEqual(preview["profile"], "preview")
        with self.assertRaises(ValueError):
            self.summary()
        for bad in (dict(schema="nova.play.player.v1"), dict(argv=["Starfall.exe", "--inspect"]),
                    dict(health=dict(self.trace["health"], profile="pack"))):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                dt.verify_profile(dict(self.trace, **bad), "preview")

    def test_missing_display_timing_does_not_count(self):
        self.assertIsNone(self.parse(HEADER + row(5010, 0) + row(5040, 3))["osDisplay"])
        self.trace.update(divisor=2)
        self.assertIsNone(self.parse(HEADER + row(5010, 2) + row(5040, 3))["osDisplay"])

    def test_invalid_csv(self):
        for sample in (b"", self.raw.replace(b",51,", b",52,"), self.raw.replace(b"Starfall", b"Starport"),
                       self.raw.replace(b"DXGI", b"D3D9"), self.raw.replace(b"5010", b"5000"),
                       self.raw.replace(b"5010", b"50100"), self.raw.replace(b",15\n", b",NaN\n"),
                       self.raw.replace(b",15\n", b",-4\n"), self.raw.replace(b",15\n", b",70\n"),
                       self.raw.replace(b"0x23", b"0x33", 1), self.raw.replace(b"5010", b"5020")):
            with self.subTest(sample=sample), self.assertRaises(ValueError):
                self.parse(sample)

    def test_reject_unrelated_window(self):
        original = deepcopy(self.meta)
        for key in ("hwnd", "pid", "healthPin", "size", "presentMon", "startNs"):
            self.meta = {**original, key: 2}
            with self.subTest(key=key), self.assertRaises(ValueError):
                self.summary()

    def test_scaled(self):
        for record in self.meta, self.trace:
            record.update(size=[480, 270], divisor=2)
        frames = [[i, i + 1, pin * 64] for i, pin in
                  ((5010000000, "a"), (5020000000, "a"), (5040000000, "b"), (6000000000, "c"))]
        dt.save(self.out / "client.json", dict(frames=frames))
        report = self.summary()
        obs = report["clientObservations"]
        self.assertEqual((obs["samples"], obs["changed"]), (3, 2))
        self.assertEqual(obs["sampling"]["maxMs"], 20)
        self.assertEqual(obs["changeObservation"]["maxMs"], 30)
        self.assertIsNone(report["presentMon"]["osDisplay"])
        with self.assertRaises(ValueError):
            dt.summarize_observations(dict(frames=frames[1:2]+frames[:1]), 5001000000, 6000000000)

    def test_bad_exit_cannot_pass(self):
        self.meta["exitCode"] = 1
        report = self.summary()
        self.assertIsNone(report["presentMon"])
        self.assertTrue(report["presentMonError"])

    def test_presentmon_wide_console(self):
        log = self.out / "stderr.log"
        log.write_bytes(b"\xff\xfe")
        self.assertEqual(self.summary()["presentMon"]["rows"], 4)
        log.write_bytes("warning: 1 ETW event lost".encode("utf-16"))
        self.assertTrue(self.summary()["presentMonError"])

    def test_pm_stopped_on_observer_stall(self):
        client = dt.DisplayTiming.__new__(dt.DisplayTiming)
        client.out = self.out
        client.stop = dt.Event()
        client.thread = Mock(ident=-1)
        client.thread.is_alive.return_value = True
        client.samples = dict(frames=[[5002000000, 5003000000]])
        client.name, client.exe = "Nova-PM-test", "PresentMon.exe"
        client.helper = None
        client.meta = dict(self.meta, divisor=2)
        client.pm = Mock(returncode=0)
        client.pm.wait.side_effect = [dt.subprocess.TimeoutExpired("PresentMon", 5), 0]
        client.stop_sampling()
        self.assertTrue(client.stop.is_set())
        with patch.object(dt.subprocess, "run") as terminate, patch.object(dt.subprocess, "CREATE_NO_WINDOW",
                                                                         0, create=True):
            with self.assertRaisesRegex(ValueError, "client observer stalled"):
                client.finish()
            self.assertEqual(terminate.call_args.args[0], [client.exe, "--session_name", client.name,
                                                          "--terminate_existing_session"])
        self.assertEqual(client.pm.wait.call_count, 2)
        raw = json.loads((self.out / "client.json").read_bytes())
        self.assertEqual(raw["frames"], client.samples["frames"])
        self.assertEqual(raw["error"], "client observer stalled")

    def test_compositor_fallback_is_explicit(self):
        self.meta.update(compositor=True, clientFallback=True)
        for record in self.meta, self.trace:
            record.update(size=[480, 270], divisor=2)
        dt.save(self.out / "compositor.json", dict(frames=[], error="capture startup timeout"))
        dt.save(self.out / "client.json", dict(frames=[[5010000000, 5010000001, "a" * 64]]))
        report = self.summary()
        self.assertIsNone(report["compositor"]["composition"])
        self.assertTrue(report["compositor"]["error"])
        self.assertIsNone(report["presentMon"]["osDisplay"])
        self.assertEqual(report["clientObservations"]["samples"], 1)

    @unittest.skipUnless(sys.platform == "win32", "Windows process validation")
    def test_helper_rejects_non_player_without_device_creation(self):
        window = Mock(pid=os.getpid(), exe=sys.executable, hwnd=0, size=(540, 900))
        helper = dt.Compositor(window, self.out)
        self.assertIn("wrong player", helper.samples["error"])
        self.assertNotIn("phase", helper.samples)
        self.assertEqual(helper.samples["exitCode"], 1)
        self.assertFalse(helper.reader.is_alive())

    def test_pack_hwnd_class_and_owner(self):
        request = dict(exe="Starport.exe", hwnd=0x100000123)
        kernel, user = Mock(), Mock()
        def path(handle, flags, buffer, length):
            buffer.value = request["exe"]
            return 1

        def window_class(handle, buffer, length):
            self.assertEqual(handle.value, request["hwnd"])
            buffer.value = name
            return len(name)

        kernel.QueryFullProcessImageNameW.side_effect = path
        user.GetClassNameW.side_effect = window_class
        name = "Nova.Application.Surface"
        clock.verify_player(request, 1, kernel, user, lambda: True)
        with self.assertRaisesRegex(ValueError, "foreground owner"):
            clock.verify_player(request, 1, kernel, user, lambda: False)
        name = "NovaLibraryD3D12"
        with self.assertRaisesRegex(ValueError, "window class"):
            clock.verify_player(request, 1, kernel, user, lambda: True)

    def test_compositor_not_backing(self):
        self.meta["compositor"] = True
        for record in self.meta, self.trace:
            record.update(size=[480, 270], divisor=2)
        frames = [[stamp * 1000000, receipt * 1000000] for stamp, receipt in
                  ((5005, 5015), (5015, 5020), (5030, 5042), (5070, 5073), (5998, 6001))]
        dt.save(self.out / "compositor.json", dict(startNs=5010000000, frames=frames, interruptNs=6000001000))
        report = self.summary()
        obs = report["compositor"]
        self.assertEqual((obs["samples"], obs["stale"], obs["tail"]), (3, 1, 1))
        self.assertEqual(obs["composition"]["maxMs"], 40)
        self.assertEqual(obs["arrival"]["maxMs"], 31)
        self.assertFalse(obs["interrupted"])
        self.assertIsNone(report["clientObservations"])
        self.assertIsNone(report["presentMon"]["osDisplay"])
        self.assertIsNone(report["physicalDisplay"])
        self.assertIn("compositor.json", report["files"])

    def test_unavailable_or_interrupted_compositor(self):
        failed = dt.summarize_compositor(dict(error="HRESULT", frames=[]), 100, 500)
        self.assertEqual(failed["error"], "HRESULT")
        self.assertIsNone(failed["composition"])
        interrupted = dt.summarize_compositor(dict(startNs=200, interruptNs=400, frames=[[300, 310]]), 100, 500)
        self.assertTrue(interrupted["interrupted"])
        self.assertIsNone(interrupted["composition"])

    def test_invalid_compositor_stamps(self):
        for frames in ([[0, 200]], [[300, 220]], [[211, 250]], [[300, 420], [400, 410]],
                       [[300, 310], [300, 315]], [[300, 310], [100, 320]], [[300, 550], [400, 460]]):
            with self.subTest(frames=frames), self.assertRaises(ValueError):
                dt.summarize_compositor(dict(startNs=200, frames=frames), 100, 500)

    def test_planned_suspend_does_not_join_segments(self):
        self.trace["steps"] = [dict(op="minimize", minimized=True, foreground=False, start=5.023),
                               dict(op="restore", minimized=False, foreground=True, time=5.040)]
        report = self.summary()
        self.assertEqual(report["suspensionsNs"], [[5023000000, 5040000000]])
        self.assertEqual(report["presentMon"]["presentCall"]["intervals"], 3)
        self.assertEqual(report["presentMon"]["foregroundPresentCall"]["intervals"], 1)
        samples = dict(startNs=100, frames=[[100, 125], [200, 220], [800, 830], [900, 940]],
                       focusLostNs=[300])
        paused = [[250, 750]]
        obs = dt.summarize_compositor(samples, 100, 1000, paused)
        self.assertFalse(obs["interrupted"])
        self.assertEqual(obs["composition"]["maxMs"], .0006)
        self.assertEqual(obs["foregroundComposition"]["intervals"], 2)
        self.assertEqual(obs["foregroundComposition"]["maxMs"], .0001)
        self.assertTrue(dt.summarize_compositor(samples, 100, 1000)["interrupted"])
        self.trace["steps"].pop()
        with self.assertRaises(ValueError):
            self.summary()

    def test_no_unrelated_recording_flags(self):
        args = dt.command("PresentMon", 51, "NovaTest", self.out)
        self.assertEqual(args[args.index("--process_id") + 1], "51")
        self.assertIn("--no_track_input", args)
        self.assertNotIn("--stop_existing_session", args)


@unittest.skipUnless(hasattr(c, "WINFUNCTYPE"), "Windows calling convention")
class ComAbi(unittest.TestCase):
    def test_capture_frame_and_cleanup(self):
        calls = []
        table = (clock.Ptr * 9)()
        mock = c.pointer(c.cast(table, clock.Ptr))

        @c.WINFUNCTYPE(clock.Int, clock.Ptr, clock.Ptr, c.POINTER(clock.Ptr))
        def query(obj, iid, result):
            calls.append(c.string_at(iid, 16))
            result[0] = obj
            return 0

        @c.WINFUNCTYPE(clock.Int, clock.Ptr)
        def release(obj):
            calls.append("release")
            return 0

        @c.WINFUNCTYPE(clock.Int, clock.Ptr)
        def close(obj):
            calls.append("close")
            return 0

        @c.WINFUNCTYPE(clock.Int, clock.Ptr, c.POINTER(clock.Size))
        def size(obj, result):
            result[0] = clock.Size(540, 900)
            return 0

        for slot, method in ((0, query), (2, release), (6, close), (8, size)):
            table[slot] = c.cast(method, clock.Ptr)
        with clock.ExitStack() as stack:
            frame = clock.manage(stack, c.cast(mock, clock.Ptr), closable=True)
            self.assertEqual(clock.size_of(frame, 8), (540, 900))
        self.assertEqual(calls, [clock.UUID(clock.CLOSABLE).bytes_le, "close", "release", "release"])


if __name__ == "__main__":
    unittest.main()
