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


class VisibleChecks(unittest.TestCase):
    """Synthetic capture. Only the independent pixel replay is stubbed."""
    summary = Checks.summary

    def setUp(self):
        Checks.setUp(self)
        self.raw = self.raw.replace(b"Starfall", b"Starport")
        (self.out / "present.csv").write_bytes(self.raw)
        app = r"C:\test\app"
        local = r"C:\test\local"
        files = {name: index * 64 for index, name in zip("abcde", (
            "Starport.exe", "Nova.Desktop.dll", "NovaSurface.dll", "business/Game.Business.dll",
            "business/manifest.json"), strict=True)}
        build = dict(schema="nova.application.build.v1", project="starport", name="Starport", profile="pack",
                     target="windows-x64", business="A", backend="D3D12", files=files, hostPin="b"*64,
                     modulePin="d"*64, manifestPin="e"*64, baselinePin="f"*64)
        dt.save(self.folder / "build.json", build)
        pin = dt.digest((self.folder / "build.json").read_bytes())
        dt.save(self.folder / "pixels.json", dict(pack=pin))
        self.proof = dict(build=self.folder, pin=pin, out=self.folder,
                          pixels_pin=dt.digest((self.folder / "pixels.json").read_bytes()))
        self.replay = Mock(return_value=dict(pin=self.proof["pixels_pin"], pack=pin))
        def run(path):
            if Path(path).name == "preview_pixels.py":
                return dict(replay=self.preview_replay)
            if Path(path).name == "pixels.py":
                return dict(replay=self.replay)
            return real(path)
        real = dt.run_path
        self.enterContext(patch.object(dt, "run_path", run))
        paths = {k.lower(): app + "\\" + k for k in files if "/" not in k}
        paths.update({k: app + "\\runtime\\" + k for k in ("coreclr.dll", "clrjit.dll", "hostfxr.dll", "hostpolicy.dll")})
        pins = {k: files.get(v.split("\\")[-1], "1"*64) for k, v in paths.items()}
        paths.update({k: "C:\\Windows\\" + k for k in ("dxgi.dll", "d3d12.dll")})
        obs = dict(pid=51, profile="pack", ports=dict(tcp4=0, tcp6=0, udp4=0, udp6=0),
                   modules=paths, modulePins=pins)
        self.trace.update(app=app, argv=[paths["starport.exe"]], local=local, exePin="a"*64, healthFile="health.json",
                          modulePin="d"*64, manifestPin="e"*64, size=[540, 900], canvas=[1080, 1800], divisor=2,
                          saveRoot=local + r"\Nova\starport\pack", cwd=local, startedUtc="2026-01-01T00:00:00Z",
                          endedUtc="2026-01-01T00:00:09Z", childEnv=dict(LOCALAPPDATA=local, DOTNET_MULTILEVEL_LOOKUP="0"),
                          observations=[dict(deepcopy(obs), start=t, time=t) for t in (5, 5.99)])
        for name in ("stdout.log", "stderr.log"):
            (self.folder / name).touch()
            self.trace[name] = dt.digest(b"")
        self.trace["health"].update(application="starport", schema="nova.business.health.v1",
                                    entry="Project.Game", submission=17, baselineSha256="f"*64,
                                    startUtc="2026-01-01T00:00:01Z", confirmUtc="2026-01-01T00:00:02Z")
        self.meta["command"] = dt.command("pm.exe", 51, "Nova-PM-1", dt.PureWindowsPath(r"C:\test\out"))
        self.choose("A", "d"*64, "e"*64)

    def choose(self, version, module, manifest):
        self.trace["health"].update(version=version, moduleSha256=module, manifestSha256=manifest,
                                    generation=2 if version == "B" else 0)
        raw = json.dumps(self.trace["health"]).encode()
        (self.folder / "health.json").write_bytes(raw)
        self.trace["healthPin"] = dt.digest(raw)
        self.meta.update({k:self.trace[k] for k in ("healthPin", "size", "canvas", "exePin", "divisor")})
        self.meta["visible"] = dt._visible_binding(self.trace, self.proof, (version, module, manifest))

    def test_installed_a_and_updated_b(self):
        for version, module, manifest in (("A", "d"*64, "e"*64), ("B", "1"*64, "2"*64)):
            self.choose(version, module, manifest)
            report = self.summary(visible=self.proof)
            self.assertEqual(report["visible"]["business"], dict(version=version, modulePin=module, manifestPin=manifest))
            self.assertEqual(report["visible"]["surfacePin"], "c"*64)
            self.assertEqual(report["presentMon"]["osDisplay"]["intervals"], 2)
            self.assertEqual(report["presentMon"]["dropped"], 1)
            self.assertIsNone(report["clientObservations"])
            self.assertIsNone(report["physicalDisplay"])
            self.assertIsNone(report["presentMonError"])
        self.assertEqual(self.replay.call_count, 2)
        args, pin = self.replay.call_args.args
        self.assertEqual((args.pin, pin), (self.proof["pin"], self.proof["pixels_pin"]))
        with self.assertRaises(ValueError):
            self.summary()
        self.meta.pop("visible")
        with self.assertRaisesRegex(ValueError, "active business"):
            self.summary(visible=self.proof)

    def test_explicit_observer_does_not_start_client_sampler(self):
        self.check_observer("pack", self.replay)

    def test_preview_observer_uses_single_pid_without_client_sampler(self):
        self.make_preview()
        self.check_observer("preview", self.preview_replay)

    def check_observer(self, profile, replay):
        exe = self.folder / "stub.exe"
        exe.write_bytes(b"test only")
        window = Mock(work=self.folder / "play", app=self.folder / "app", trace=self.trace,
                      pid=51, divisor=2, expected_business=("A", "d"*64, "e"*64))
        kernel = Mock()
        def frequency(ptr):
            c.cast(ptr, c.POINTER(c.c_longlong))[0] = 1000
            return 1
        kernel.QueryPerformanceFrequency.side_effect = frequency
        out = self.folder / "live"
        with patch.object(dt, "PRESENTMON", dt.digest(exe.read_bytes())), \
                patch.object(c, "WinDLL", return_value=kernel, create=True), \
                patch.object(dt.subprocess, "CREATE_NO_WINDOW", 0, create=True), \
                patch.object(dt.subprocess, "Popen", return_value=Mock(returncode=0)) as launch, \
                patch.object(dt, "Thread") as thread:
            with self.assertRaisesRegex(ValueError, "mixed"):
                dt.DisplayTiming(window, out, exe, visible=self.proof, profile=profile, compositor=True)
            observer = dt.DisplayTiming(window, out, exe, visible=self.proof, profile=profile)
            self.assertEqual(observer.meta["visible"], self.meta["visible"])
            self.assertEqual(observer.meta.get("profile", "pack"), profile)
            self.assertEqual(observer.meta["command"][1:3], ["--process_id", "51"])
            observer.stop_sampling()
            thread.assert_not_called()
            launch.assert_called_once()
            replay.assert_not_called()
            self.assertEqual(observer.meta["frequency"], 1000)

    def test_legacy_capture_requires_matching_independent_player_evidence(self):
        self.meta.pop("visible")
        dt.save(self.out / "client.json", dict(frames=[]))
        report = self.summary()
        self.assertNotIn("visible", report)
        self.assertIsNone(report["presentMon"]["osDisplay"])
        self.assertIsNotNone(self.summary(visible=self.proof)["presentMon"]["osDisplay"])
        with patch.dict(self.trace["observations"][0]["modulePins"], {"novasurface.dll": "9"*64}), \
                self.assertRaisesRegex(ValueError, "loaded player"):
            self.summary(visible=self.proof)
        self.trace.update(profile="preview", schema="nova.play.realtime-preview.v1")
        self.trace["health"]["profile"] = self.meta["profile"] = "preview"
        with self.assertRaisesRegex(ValueError, "visible preview observer"):
            self.summary(profile="preview", visible=self.proof)

    def make_preview(self):
        self.trace.update(profile="preview", schema="nova.play.realtime-preview.v1", start=4.5,
                          saveRoot=self.trace["local"] + r"\Nova\starport\preview")
        self.trace["health"]["profile"] = self.meta["profile"] = "preview"
        build = json.loads((self.folder / "build.json").read_bytes())
        build["profile"] = "preview"
        direct = "9"*64
        build["files"]["NovaDirectPreview.dll"] = direct
        for row in self.trace["observations"]:
            row["profile"] = "preview"
            row["modules"]["novadirectpreview.dll"] = self.trace["app"] + r"\NovaDirectPreview.dll"
            row["modulePins"]["novadirectpreview.dll"] = direct
            for k, pin in row["modulePins"].items():
                if r"\runtime" in row["modules"][k]:
                    build["files"]["runtime/" + k] = pin
        folder = self.folder / "preview"
        folder.mkdir()
        dt.save(folder / "build.json", build)
        pin = dt.digest((folder / "build.json").read_bytes())
        pixels = dict(preview=pin, directPreview=direct, surface="c"*64)
        dt.save(folder / "pixels.json", pixels)
        self.proof = dict(build=folder, pin=pin, out=folder, pixels_pin=dt.digest((folder / "pixels.json").read_bytes()))
        self.preview_replay = Mock(return_value=dict(pixels, pin=self.proof["pixels_pin"]))
        self.choose("A", "d"*64, "e"*64)

    def test_visible_preview_a_and_b(self):
        pack = self.proof
        self.make_preview()
        with self.assertRaisesRegex(ValueError, "different Starport"):
            self.summary(profile="preview", visible=pack)
        for version, module, manifest in (("A", "d"*64, "e"*64), ("B", "1"*64, "2"*64)):
            self.choose(version, module, manifest)
            report = self.summary(profile="preview", visible=self.proof)
            self.assertEqual(report["profile"], "preview")
            self.assertEqual(report["visible"]["directPreviewPin"], "9"*64)
            self.assertEqual(report["visible"]["business"]["version"], version)
            self.assertEqual(report["presentMon"]["osDisplay"]["intervals"], 2)
            self.assertIsNone(report["clientObservations"])
            self.assertIsNone(report["physicalDisplay"])
        self.replay.assert_not_called()
        self.assertEqual(self.preview_replay.call_count, 2)
        args, pin = self.preview_replay.call_args.args
        self.assertEqual((args.pin, pin), (self.proof["pin"], self.proof["pixels_pin"]))
        self.preview_replay.side_effect = ValueError("preview pixel mismatch")
        with self.assertRaisesRegex(ValueError, "preview pixel mismatch"):
            self.summary(profile="preview", visible=self.proof)

    def test_preview_reject_session_wrong_dll_or_health(self):
        self.make_preview()
        def check():
            return self.summary(profile="preview", visible=self.proof)
        with self.assertRaises(ValueError):
            self.summary(visible=self.proof)
        with self.assertRaises(ValueError):
            self.summary(profile="preview")
        for updates in (dict(argv=self.trace["argv"] + ["--session"]), dict(session=True),
                        dict(schema="nova.play.player.v1"), dict(saveRoot=self.trace["local"] + r"\Nova\starport\pack"),
                        dict(observations=self.trace["observations"][:1])):
            with patch.dict(self.trace, updates), self.assertRaises(ValueError):
                check()
        with patch.dict(self.meta["visible"], directPreviewPin="0"*64), self.assertRaises(ValueError):
            check()
        row = self.trace["observations"][-1]
        for key in ("nova.desktop.dll", "novasurface.dll", "novadirectpreview.dll"):
            with patch.dict(row["modulePins"], {key:"0"*64}), self.assertRaises(ValueError):
                check()
            with patch.dict(row["modules"], {key:r"C:\other" + "\\" + key}), self.assertRaises(ValueError):
                check()
        with patch.dict(row["ports"], tcp4=1), self.assertRaises(ValueError):
            check()
        with patch.dict(self.trace["health"], version="B"), self.assertRaises(ValueError):
            check()
        (self.folder / "health.json").write_bytes(b"{}")
        with self.assertRaisesRegex(ValueError, "health.json"):
            check()
        self.preview_replay.assert_not_called()

    def test_visible_preview_unknown_or_multi_chain(self):
        self.make_preview()
        (self.out / "present.csv").write_bytes(self.raw.replace(b"Composed: Flip", b"Unknown", 1))
        pm = self.summary(profile="preview", visible=self.proof)["presentMon"]
        self.assertEqual(pm["unknown"], 1)
        self.assertIsNone(pm["osDisplay"])
        (self.out / "present.csv").write_bytes(self.raw.replace(b"0x23", b"0x33", 1))
        self.assertIsNone(self.summary(profile="preview", visible=self.proof)["presentMon"])

    def test_reject_unrelated_identity(self):
        for bad in ({}, dict(self.proof, pin="0"*64), dict(self.proof, pixels_pin="1"*64)):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.summary(visible=bad)
        for field in ("hostPin", "surfacePin", "buildPin", "pixelsPin"):
            with patch.dict(self.meta["visible"], {field: "0"*64}), self.assertRaises(ValueError):
                self.summary(visible=self.proof)
        for field in ("starport.exe", "nova.desktop.dll", "novasurface.dll"):
            with patch.dict(self.trace["observations"][-1]["modulePins"], {field: "0"*64}), self.assertRaises(ValueError):
                self.summary(visible=self.proof)
        for updates in (dict(size=[360, 600], divisor=3), dict(modulePin="1"*64), dict(manifestPin="1"*64),
                        dict(observations=self.trace["observations"][:1])):
            with patch.dict(self.trace, updates), self.assertRaises(ValueError):
                self.summary(visible=self.proof)
        with patch.dict(self.meta, compositor=True), self.assertRaisesRegex(ValueError, "mixed"):
            self.summary(visible=self.proof)
        with patch.dict(self.trace["health"], baselineSha256="1"*64), self.assertRaises(ValueError):
            self.summary(visible=self.proof)
        self.choose("B", "1"*64, "2"*64)
        with patch.dict(self.meta["visible"]["business"], modulePin="3"*64), self.assertRaises(ValueError):
            self.summary(visible=self.proof)
        self.replay.side_effect = ValueError("different pixels")
        with self.assertRaisesRegex(ValueError, "different pixels"):
            self.summary(visible=self.proof)
        (self.folder / "health.json").write_bytes(b"{}")
        with self.assertRaisesRegex(ValueError, "health.json"):
            self.summary(visible=self.proof)

    def test_no_unproven_display_intervals(self):
        for delay in (b"0", b"80", b"9900"):
            (self.out / "present.csv").write_bytes(self.raw.replace(b",15\n", b"," + delay + b"\n"))
            report = self.summary(visible=self.proof)
            self.assertTrue(report["presentMonError"])
            self.assertEqual(report["presentMon"]["presentCall"]["intervals"], 3)
            self.assertIsNone(report["presentMon"]["osDisplay"])
        for bad in (self.raw.replace(b"6020", b"5030"), self.raw.replace(b"5010", b""),
                    self.raw.replace(b",51,", b",53,"), self.raw + row(6030, 1, chain="0x13").replace(b"Starfall", b"Starport")):
            (self.out / "present.csv").write_bytes(bad)
            report = self.summary(visible=self.proof)
            self.assertTrue(report["presentMonError"])
            self.assertIsNone(report["presentMon"])

    def test_display_stamp(self):
        record = dict(Dropped="0", PresentMode="Composed: Flip", msUntilDisplayed="3.01")
        self.assertEqual(dt.display_stamp(record, 99), 3010099)
        for bad in (dict(Dropped="1"), dict(PresentMode="Unknown"), dict(msUntilDisplayed="0")):
            self.assertIsNone(dt.display_stamp(dict(record, **bad), 99))
        for wait in ("inf", "-1", "NaN", ""):
            with self.assertRaises(ValueError):
                dt.display_stamp(dict(record, msUntilDisplayed=wait), 99)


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
