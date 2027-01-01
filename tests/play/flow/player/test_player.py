"""CPU-only tests. Synthetic paths and byte fixtures never stand in for a live player."""
from __future__ import annotations

import copy
from datetime import datetime, timezone
from hashlib import sha256
import importlib.util
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch


def _load(name):
    path = Path(__file__).with_name(name + ".py")
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


player = _load("player_window")
probe = player.probe
replay = _load("verify_player")


class PixelAndProcess(unittest.TestCase):
    def test_zero_argument_preview_and_pack_remain_distinct(self):
        self.assertFalse(hasattr(player.Window, "refresh"))
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder).resolve()
            app = root / "Starfall"
            (app / "business").mkdir(parents=True)
            for path in ("Starfall.exe", "business/manifest.json", "business/Game.Business.dll"):
                (app / path).write_bytes(b"test")
            for kind, profile, wrong in ((player.Window, "pack", player.PreviewWindow),
                                         (player.PreviewWindow, "preview", player.Window)):
                config = dict(profile=profile, project="starfall", width=960, height=540)
                (app / "application.json").write_text(json.dumps(config), encoding="utf-8")
                work = root / "evidence"
                with patch.dict(os.environ, {"LOCALAPPDATA": str(root / "elsewhere")}):
                    with self.assertRaisesRegex(ValueError, "profile"):
                        wrong(app, work)
                    window = kind(app, work)
                self.assertEqual(window.trace["argv"], [str(app / "Starfall.exe")])
                self.assertEqual(window.trace["profile"], profile)
                self.assertEqual(window.save_root, work / "local" / "Nova" / "starfall" / profile)
                self.assertEqual(window.trace["schema"] == "nova.play.player.v1", profile == "pack")

    def test_refresh_targets_only_foreground_preview_without_a_held_press(self):
        win = player.PreviewWindow.__new__(player.PreviewWindow)
        win.hwnd, win.trace, win._names = 11, dict(steps=[]), set()
        sent = []
        win._api = SimpleNamespace(send=lambda *args: sent.append(args[:4]) or 1)
        win._visible = lambda: True
        with self.assertRaisesRegex(ValueError, "release"):
            win.refresh("held")
        self.assertEqual(sent, [])
        win._visible = lambda: False
        win.refresh("ordinary")
        self.assertEqual(sent, [(11, 0x100, 0x74, 1), (11, 0x101, 0x74, 0xc0000001)])
        self.assertEqual(win.trace["steps"][-1]["key"], "F5")

    def test_scale_and_sampling(self):
        for canvas, available, size, scale in (
            ((960, 540), (1600, 900), (960, 540), 1),
            ((1080, 1800), (1600, 1000), (540, 900), 2),
            ((1080, 2400), (1600, 780), (270, 600), 4),
            ((393, 853), (1600, 1000), (393, 853), 1)
        ):
            self.assertEqual(player._scale(canvas, available, size), scale)
        with self.assertRaises(ValueError):
            player._scale((1080, 1800), (1600, 1900), (540, 900))
        with self.assertRaises(ValueError):
            player._scale((393, 853), (1280, 720), (393, 853))
        self.assertEqual(player._client((810, 1530), (540, 900), 2), (405, 765))
        self.assertEqual(player._client((1079, 1799), (540, 900), 2), (539, 899))
        for bad in ((-1, 0), (1080, 0), (10.0, 400), (False, 42)):
            with self.assertRaises(ValueError):
                player._client(bad, (540, 900), 2)

    def test_client_pixels_and_roi(self):
        p6 = player.desktop._ppm((2, 1), b"\x04\x03\x02\xff\x06\x05\x04\x00")
        self.assertEqual(p6, b"P6\n2 1\n255\n\x02\x03\x04\x04\x05\x06")
        frame = player.Frame(Path("a.ppm"), (2, 1), 2, p6[-6:], 1.25)
        self.assertEqual(frame.pixel(0, 0), (2, 3, 4))
        self.assertEqual(frame.pixel(2, 1), (4, 5, 6))
        self.assertEqual(frame.crop(0, 0, 2, 1), p6[-6:])

    def test_environment_isolation(self):
        with patch.dict(os.environ, {"SystemRoot": "C:/Windows", "DOTNET_ROOT": "private",
                                    "LOCALAPPDATA": "C:/Private", "UNRELATED_TEST": "x"}):
            env = player._environment(Path("E:/work"), Path("E:/new"))
        self.assertNotIn("DOTNET_ROOT", env)
        self.assertNotIn("UNRELATED_TEST", env)
        self.assertEqual(Path(env["LOCALAPPDATA"]), Path("E:/new"))
        self.assertEqual(env["DOTNET_MULTILEVEL_LOOKUP"], "0")
        self.assertNotIn("private", env["PATH"])

    def test_owner_only_tables(self):
        for _, _, stride in probe._TABLES.values():
            buf = struct.pack("<I", 3)
            for pid in (19, 13, 19):
                buf += b"\x00" * (stride - 4) + struct.pack("<I", pid)
            self.assertEqual(probe._owned_count(buf, stride, 19), 2)
            self.assertEqual(probe._owned_count(buf, stride, 17), 0)
            for bad in (b"", buf[:3], buf[:-1]):
                with self.assertRaises(ValueError):
                    probe._owned_count(bad, stride, 19)

    @unittest.skipUnless(os.name == "nt" and sys.maxsize > 2**32, "Win32 x64 process counters")
    def test_spawned_interpreter_only(self):
        before = datetime.now(timezone.utc)
        with subprocess.Popen([sys.executable, "-I", "-B", "-S", "-c",
                               "import sys;print('ready',flush=True);sys.stdin.readline()"],
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              creationflags=subprocess.CREATE_NO_WINDOW) as child:
            try:
                self.assertEqual(child.stdout.readline().strip(), b"ready")
                start = probe._birth(child)
                self.assertTrue(before <= start <= datetime.now(timezone.utc))
                exe = Path(sys.executable).resolve()
                self.assertEqual(probe._loaded(child, exe)[exe.name.lower()], exe)
                self.assertEqual(probe._ports(child), dict(tcp4=0, tcp6=0, udp4=0, udp6=0))
                with self.assertRaisesRegex(ValueError, "unexpected launch mode"):
                    probe.observe(child, exe, profile="pack")
            finally:
                child.communicate(b"\n", timeout=5)
        self.assertEqual(child.returncode, 0)
        with self.assertRaisesRegex(ValueError, "live apphost"):
            probe.observe(child, exe, profile="preview")

    def test_guard_does_not_send_to_changed_desktop(self):
        window = player.Window.__new__(player.Window)
        window._names = set()
        window.trace = dict(steps=[])
        window.size, window.divisor = (8, 8), 1
        window._visible = lambda: player.require(False, "changed desktop")
        with self.assertRaisesRegex(ValueError, "changed desktop"):
            window.down("a", (0, 0))
        self.assertIn("error", window.trace["steps"][0])
        with self.assertRaisesRegex(ValueError, "reused"):
            window.up("A", (0, 0))
        for bad in ("..", "dir/file", "drive:1", "", "sub\\file"):
            with self.assertRaisesRegex(ValueError, "invalid event"):
                player._name(bad)

    def test_activation_wait_and_interruption(self):
        win = player.Window.__new__(player.Window)
        win.hwnd, win.pid, win.trace, win._stamp = 41, 101, {}, 0
        win._focus_mode = "default"
        win._alive = lambda: None
        clock, requests = [0.0], []
        def wait(seconds):
            clock[0] += seconds
        def ask(hwnd):
            requests.append((hwnd, clock[0]))
            return True
        win._show = lambda hwnd, op: ask(hwnd) if op == 5 else self.fail("unexpected request")
        win._gui_state = lambda: SimpleNamespace(active=41, focus=41)
        win._api = SimpleNamespace(owned=lambda h, p: (h, p) == (41, 101),
                                   visible=lambda h: True, iconic=lambda h: False, activate=ask,
                                   foreground=lambda: 99 if len(requests) < 2 else 41)
        with patch.object(player, "_idle", side_effect=lambda stamp: {"remainingMs":900}), \
             patch.object(player, "monotonic", side_effect=lambda: clock[0]), \
             patch.object(player, "sleep", side_effect=wait):
            self.assertAlmostEqual(win._activate(99, 5, startup=True), 5.9)
            self.assertEqual([r[0] for r in requests], [41, 41])
            self.assertGreaterEqual(requests[0][1], 1.1)
            win._api.foreground = lambda: 25
            with self.assertRaisesRegex(ValueError, "changed"):
                win._activate(99, 5)
            self.assertEqual(len(requests), 2)

    def test_wait_for_owned_focus_only_during_activation(self):
        win = player.Window.__new__(player.Window)
        win.hwnd, win.pid, win.trace, win._stamp = 41, 101, {}, 0
        win._focus_mode = "restore"
        win._alive = lambda: None
        clock = [0.0]
        def wait(seconds):
            clock[0] += seconds
        def state(active, focus):
            return SimpleNamespace(active=active, focus=focus, capture=None)
        win._api = SimpleNamespace(owned=lambda h, p: (h, p) == (41, 101), visible=lambda h: True,
                                   iconic=lambda h: False, foreground=lambda: 41)
        with patch.object(player, "_idle", side_effect=lambda stamp: {"remainingMs":0}), \
             patch.object(player, "monotonic", side_effect=lambda: clock[0]), \
             patch.object(player, "sleep", side_effect=wait):
            states = iter((state(None, None), state(41, None), state(41, 41)))
            win._gui_state = lambda: next(states)
            self.assertEqual(win._activate(99, 5), 5)
            status = win.trace["idle"][-1]
            self.assertEqual(status["pendingFocus"], 2)
            self.assertGreater(status["focusedAt"], status["foregroundAt"])
            win._gui_state = lambda: state(41, None)
            with self.assertRaisesRegex(ValueError, "not focused"):
                win._focused()
            with self.assertRaisesRegex(ValueError, "focus unavailable"):
                win._activate(99, clock[0] + .25)
            win._gui_state = lambda: state(41, 89)
            with self.assertRaisesRegex(ValueError, "another window"):
                win._activate(99, 5)
            win._gui_state = lambda: state(41, None)
            switch = clock[0]
            win._api.foreground = lambda: 41 if clock[0] == switch else 99
            with self.assertRaisesRegex(ValueError, "lost foreground"):
                win._activate(99, 5)

    def test_explicit_option_is_startup_only(self):
        win = player.Window.__new__(player.Window)
        win.hwnd, win.pid, win.trace, win._stamp = 41, 101, {}, 0
        win._focus_mode = "restore"
        win._alive = lambda: None
        clock, requests = [0.0], []
        def wait(seconds):
            clock[0] += seconds
        win._show = lambda hwnd, op: requests.append(op)
        win._api = SimpleNamespace(owned=lambda h, p: (h, p) == (41, 101),
                                   visible=lambda h: True, iconic=lambda h: False, activate=lambda h: False,
                                   foreground=lambda: 99)
        with patch.object(player, "_idle", return_value={"remainingMs":0}), \
             patch.object(player, "monotonic", side_effect=lambda: clock[0]), \
             patch.object(player, "sleep", side_effect=wait):
            with self.assertRaisesRegex(ValueError, "unavailable"):
                win._activate(99, 7, startup=True)
            self.assertEqual(requests, [5, 7, 9])
            requests.clear()
            with self.assertRaisesRegex(ValueError, "unavailable"):
                win._activate(99, 15, startup=False)
            self.assertEqual(requests, [5])


class BufferedPictures(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        win = self.win = player.Window.__new__(player.Window)
        win.work = Path(directory.name)
        win._names, win._pictures, win._picture_bytes = set(), [], 0
        win.size, win.divisor, win._origin = (2, 1), 1, (0, 0)
        win._old_dpi = 1
        win._api = SimpleNamespace(awareness=lambda mode: mode, flush=lambda: 0,
                                   pixels=lambda *args: (45, b"\x04\x03\x02\xff\x06\x05\x04\x00"))
        win.trace = dict(steps=[])
        win.scope = win._visible = lambda: False
        win._close = lambda: win.trace.update(closed=player.monotonic())

    def test_return_frame_immediately_and_archive_even_on_failure(self):
        w = self.win
        frame = w.read("one")
        self.assertEqual(frame.pixel(1, 0), (4, 5, 6))
        self.assertFalse(frame.path.exists())
        with patch.object(player, "_P6_LIMIT", w._picture_bytes):
            with self.assertRaisesRegex(ValueError, "buffer limit"):
                w.read("excess")
        w.__exit__(ValueError, ValueError("missed command"), None)
        trace = json.loads((w.work / "capture.json").read_bytes())
        sample = trace["steps"][0]
        self.assertFalse(trace["ok"])
        self.assertEqual(frame.time, sample["time"])
        self.assertEqual(sample["observedNs"], 45)
        self.assertLessEqual(sample["buffered"], trace["closed"])
        self.assertLessEqual(trace["closed"], sample["writeStart"])
        self.assertLessEqual(sample["writeEnd"], trace["end"])
        self.assertEqual(probe.digest(frame.path), sample["sha256"])
        self.assertFalse(w._pictures)

    def test_collision_preserves_others_and_invalidates_run(self):
        w = self.win
        a, b = w.read("one"), w.read("two")
        a.path.write_bytes(b"other")
        with self.assertRaisesRegex(ExceptionGroup, "archive"):
            w.__exit__(None, None, None)
        trace = json.loads((w.work / "capture.json").read_bytes())
        self.assertFalse(trace["ok"])
        self.assertIn("writeError", trace["steps"][0])
        self.assertEqual(a.path.read_bytes(), b"other")
        self.assertEqual(probe.digest(b.path), trace["steps"][1]["sha256"])


class BindingAndReplay(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.work = Path(directory.name).resolve()
        self.app = self.work / "新的 安装"
        self.receipts = self.work / "store"
        self.receipts.mkdir()
        self.local = ("Demo.exe", "NovaSurface.dll", "runtime/hostfxr.dll", "runtime/hostpolicy.dll",
                      "runtime/coreclr.dll", "runtime/clrjit.dll")
        files = {}
        for rel in self.local:
            file = self.app / rel
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_bytes(rel.encode())
            files[rel] = probe.digest(file)
        self.exe = self.app / self.local[0]
        self.loaded = {Path(key).name.lower(): self.app / key for key in self.local}
        self.loaded.update({k: self.work / "windows" / k for k in ("dxgi.dll", "d3d12.dll")})
        business = self.app / "business"
        business.mkdir()
        (business / "Game.Business.dll").write_bytes(b"fixture")
        self.manifest = dict(baseline=dict(files=files, profile="pack", application="demo"),
                             version="A", entry="Project.Game", baselineSha256="b"*64,
                             moduleSha256=probe.digest(business / "Game.Business.dll"))
        (business / "manifest.json").write_text(json.dumps(self.manifest), encoding="utf-8")
        self.start = "2026-04-04T11:11:11.3333379Z"
        self.birth = datetime.fromisoformat(self.start)
        self.receipt = dict(schema="nova.business.health.v1", profile="pack", pid=59, application="demo",
                            entry="Project.Game", version="A", submission=1, startUtc=self.start,
                            confirmUtc="2026-04-04T11:11:12.3333379Z", baselineSha256="b"*64,
                            manifestSha256=probe.digest(business / "manifest.json"),
                            moduleSha256=self.manifest["moduleSha256"])
        self.raw = json.dumps(self.receipt).encode()
        self.slot = self.receipts / "health-27.json"
        self.slot.write_bytes(self.raw)

    def test_identity_across_slot_reuse(self):
        stale = dict(self.receipt, startUtc="2026-04-04T11:10:11.3333379Z")
        another = self.receipts / "health-03.json"
        another.write_text(json.dumps(stale), encoding="utf-8")
        with self.assertRaises(FileNotFoundError):
            probe._receipt(self.receipts, self.app, 60, self.birth)
        self.assertEqual(probe._receipt(self.receipts, self.app, 59, self.birth), (self.receipt, self.raw))
        another.write_bytes(self.raw)
        with self.assertRaisesRegex(ValueError, "ambiguous"):
            probe._receipt(self.receipts, self.app, 59, self.birth)
        another.write_text(json.dumps(stale), encoding="utf-8")
        for key, value in (("submission", 0), ("profile", "preview"), ("application", "other"),
                           ("moduleSha256", "0"*64), ("manifestSha256", "1"*64)):
            self.slot.write_text(json.dumps(dict(self.receipt, **{key: value})), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "receipt"):
                probe._receipt(self.receipts, self.app, 59, self.birth)

    def test_no_external_runtime_or_preview(self):
        def pins(files):
            return probe._pins(self.exe, "pack", files, self.manifest)
        self.assertEqual(pins(self.loaded)["demo.exe"], probe.digest(self.exe))
        for filename in ("hostfxr.dll", "coreclr.dll", "novadirectpreview.dll", "d3d12.dll", "novaextra.dll"):
            replacement = self.app if filename == "d3d12.dll" else self.work
            with self.assertRaises(ValueError):
                pins(dict(self.loaded, **{filename: replacement / filename}))
        (self.app / "runtime/hostfxr.dll").write_bytes(b"other")
        with self.assertRaisesRegex(ValueError, "unexpected module"):
            pins(self.loaded)

    def test_update_requires_explicit_independent_business_identity(self):
        expected = ("B", "1"*64, "2"*64)
        original = ("A", self.receipt["moduleSha256"], self.receipt["manifestSha256"])
        def receipt(wanted):
            return probe._receipt(self.receipts, self.app, 59, self.birth, expected_business=wanted)[0]
        self.assertEqual(receipt(original), self.receipt)
        with self.assertRaisesRegex(ValueError, "receipt"):
            receipt(expected)
        update = dict(self.receipt, version="B", moduleSha256=expected[1], manifestSha256=expected[2])
        self.slot.write_bytes(json.dumps(update).encode())
        self.assertEqual(receipt(expected), update)
        for wrong in (None, original, list(expected), ("B",), ("B", "1"*64, None),
                      ("B", original[1], expected[2]), ("B", expected[1], original[2]),
                      ("B", "1"*64, "E"*64), ("C", *expected[1:]), ("A", *expected[1:])):
            with self.assertRaises(ValueError):
                receipt(wrong)
        self.slot.write_bytes(json.dumps(dict(update, baselineSha256="f"*64)).encode())
        with self.assertRaisesRegex(ValueError, "receipt"):
            receipt(expected)
        self.slot.write_bytes(json.dumps(update).encode())
        (self.app / "business/Game.Business.dll").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "bundled"):
            receipt(expected)

    def test_update_replay_and_explicit_interrupt_are_separate_cases(self):
        run = self.trace()
        expected = ("B", "a"*64, "f"*64)
        run["health"].update(version="B", moduleSha256=expected[1], manifestSha256=expected[2])
        health = self.work / "health.json"
        health.write_bytes(json.dumps(run["health"]).encode())
        run["healthPin"] = probe.digest(health)
        def verify(wanted=expected, forced=False):
            (self.work / "capture.json").write_bytes(json.dumps(run).encode())
            return replay.verify(self.work, self.app, expected_business=wanted, expected_forced_stop=forced)
        self.assertEqual(verify()["modulePin"], run["modulePin"])
        for wrong in (None, ("B", "3"*64, expected[2]), ("B", expected[1], "4"*64), ("A", *expected[1:])):
            with self.assertRaises(ValueError):
                verify(wrong)
        with self.assertRaises(ValueError):
            verify(forced=True)
        run.update(forcedStop=True, closeRequested=False, exitCode=1)
        self.assertEqual(verify(forced=True)["frames"], 1)
        with self.assertRaises(ValueError):
            verify()
        for change in (dict(exitCode=0), dict(exitCode=True), dict(closeRequested=True),
                       dict(error="not intentional"), dict(forcedStop=False), dict(ok=False)):
            with patch.dict(run, change), self.assertRaises(ValueError):
                verify(forced=True)
        (self.app / "business/Game.Business.dll").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "digest"):
            verify(forced=True)

    def trace(self):
        def emit(name, data):
            (self.work / name).write_bytes(data)
            return sha256(data).hexdigest()
        root = "E:/Player"
        local = "E:/Data"
        modules = {Path(k).name.lower(): f"{root}/{k}" for k in self.local}
        modules.update({k: "C:/Windows/System32/" + k for k in ("d3d12.dll", "dxgi.dll")})
        sample = dict(pid=59, profile="pack", ports=dict(tcp4=0, tcp6=0, udp4=0, udp6=0), modules=modules,
                      modulePins=probe._pins(self.exe, "pack", self.loaded, self.manifest))
        picture = b"P6\n2 1\n255\n\x02\x03\x04\x04\x05\x06"
        return dict(schema="nova.play.player.v1", profile="pack", ok=True, closeRequested=True, exitCode=0,
                    pid=59, hwnd=2, argv=[f"{root}/Demo.exe"], app=root, exePin=probe.digest(self.exe),
                    manifestPin=self.receipt["manifestSha256"], modulePin=self.receipt["moduleSha256"],
                    childEnv=dict(LOCALAPPDATA=local, DOTNET_MULTILEVEL_LOOKUP="0"), local=local,
                    cwd="E:/Empty", saveRoot=f"{local}/Nova/demo/pack", healthFile="health.json",
                    healthPin=emit("health.json", self.raw), health=self.receipt, ready=.5,
                    startedUtc="2026-04-04T11:11:11.1000000Z", endedUtc="2026-04-04T11:11:17Z",
                    start=0, closeTime=6, end=7, size=[2, 1], divisor=2, available=[3, 2], canvas=[4, 2],
                    observations=[dict(sample, start=1, time=2), dict(sample, start=5, time=5.1)],
                    steps=[dict(name="tap-down", op="down", start=2.1, time=2.2, message=513, flags=1,
                                heldBefore=False, heldAfter=True, point=[3, 0], client=[1, 0], logical=[2, 0]),
                           dict(name="minimize-1", op="minimize", start=2.3, time=2.4, heldBefore=True,
                                minimized=True, foreground=False),
                           dict(name="restore-1", op="restore", start=2.7, time=2.8,
                                heldAfter=False, minimized=False, foreground=True),
                           dict(name="tap-up", op="up", start=3.1, time=3.2, message=514, flags=0,
                                heldBefore=False, heldAfter=False, point=[3, 0], client=[1, 0], logical=[2, 0]),
                           dict(name="view", op="capture", start=4, time=4.2, file="view.ppm",
                                bytes=len(picture), sha256=emit("view.ppm", picture))],
                    **{"stdout.log":emit("stdout.log", b""), "stderr.log":emit("stderr.log", b"")})

    def test_replay_relocation_and_mixed_records(self):
        trace = self.trace()
        def verify(run):
            (self.work / "capture.json").write_text(json.dumps(run), encoding="utf-8")
            return replay.verify(self.work, self.app)
        self.assertEqual(verify(trace)["edges"], 2)
        for mutation in (
            lambda r: r["steps"].__delitem__(slice(0, 3)),
            lambda r: r["argv"].append("--session"),
            lambda r: r["steps"][0].update(logical=[3, 0]),
            lambda r: r["steps"][2].update(heldAfter=True),
            lambda r: r["observations"][1]["ports"].update(udp6=1),
            lambda r: r["observations"][1]["ports"].update(udp6=False),
            lambda r: r.update(closeTime=4.9),
            lambda r: r.update(healthPin="a"*64),
            lambda r: r["steps"][-1].update(file="../view.ppm"),
            lambda r: r["steps"][-1].update(sha256="0"*64),
            lambda r: r["observations"][0]["modulePins"].update({"coreclr.dll": "a"*64}),
        ):
            case = copy.deepcopy(trace)
            mutation(case)
            with self.assertRaises(ValueError):
                verify(case)
        self.assertEqual(verify(trace)["frames"], 1)
        trace["idle"] = [dict(foregroundAt=.2, focusedAt=.3), dict(foregroundAt=2.71, focusedAt=2.72, pendingFocus=1)]
        self.assertEqual(verify(trace)["frames"], 1)
        for change in (lambda rows: rows.pop(), lambda rows: rows[1].update(focusedAt=2.91),
                       lambda rows: rows[0].update(foregroundAt=.4)):
            case = copy.deepcopy(trace)
            change(case["idle"])
            with self.assertRaisesRegex(ValueError, "focus transition"):
                verify(case)
        trace["captureStorage"] = "after-close"
        trace["steps"][-1].update(flushed=4.05, pixelStart=4.1, checked=4.21, buffered=4.22,
                                  writeStart=6.1, writeEnd=6.2)
        self.assertEqual(verify(trace)["frames"], 1)
        for field, stamp in (("pixelStart", 4.3), ("buffered", 5.1), ("writeStart", 4.5), ("writeEnd", 7.1)):
            case = copy.deepcopy(trace)
            case["steps"][-1][field] = stamp
            with self.assertRaisesRegex(ValueError, "phases|interval"):
                verify(case)
        with self.assertRaisesRegex(ValueError, "duplicate evidence"):
            replay._read(b'{"ok": true, "ok": true}')
        (self.work / "view.ppm").write_bytes(b"replaced")
        with self.assertRaisesRegex(ValueError, "digest mismatch"):
            verify(trace)


if __name__ == "__main__":
    unittest.main()
