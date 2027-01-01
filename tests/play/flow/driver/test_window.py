"""CPU tests for the preview driver. These do not establish GPU or business results."""
from hashlib import sha256
from pathlib import Path
import importlib.util
import json
import os
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch


spec = importlib.util.spec_from_file_location("_preview_driver", Path(__file__).with_name("window.py"))
driver = importlib.util.module_from_spec(spec)
spec.loader.exec_module(driver)


def edge(x, y, down):
    return dict(kind=2 if down else 3, code=1, x=x, y=y, hasPosition=True, injected=False)


def reply(number, elapsed=0, *, actual=None, clock=None, edges=(), dropped=False, cancel=0):
    actual = elapsed if actual is None else actual
    gpu = dict(frame=number, device=2, epoch=5, completion=number + 40, drawCalls=1, records=1,
               submitted=1, presented=1, readback=1)
    return dict(ok=True, number=number, frame=number, requestedElapsed=elapsed, elapsed=actual,
                session="fixture", sample=False, dropReadback=dropped, disconnect=False,
                clock=actual if clock is None else clock, edges=list(edges),
                held=bool(edges and edges[-1]["kind"] == 2), cancelCount=cancel,
                receipt=dict(gpu, readback=int(not dropped)), gpu=gpu, rows=[0] * 10,
                filename=None, sha256=None, latestSeq=1)


class CaptureTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name)
        self.app = self.base / "独立 副本"
        self.app.mkdir()
        (self.app / "Demo.exe").write_bytes(b"never started")
        (self.app / "application.json").write_text('{"profile":"preview"}', encoding="utf-8")
        self.work = self.base / "run"
        self.w = driver.Window(self.app, self.work, (8, 4), 2, (1, 0))
        self.w._visible = self.w._ready = self.w._probe = Mock()
        self.w._send = Mock()
        self.w._write = Mock()
        self.w._reply = Mock()

    def test_pixel_projection_all_phases(self):
        canvas = 12, 12
        raw = bytes((i * 23 + i // 4) % 256 for i in range(4 * 144))
        for d in (1, 2, 3, 4, 6):
            for px in range(d):
                for py in range(d):
                    rgb = b"".join(raw[i:i + 3] for y in range(py, 12, d) for x in range(px, 12, d)
                                   for i in (4 * (12*y + x),))
                    expected = f"P6\n{12//d} {12//d}\n255\n".encode() + rgb
                    self.assertEqual(driver.projected(raw, canvas, d, (px, py)), expected)

    def test_invalid_dimensions(self):
        for arguments in (((5, 8), 2, (1, 0)), ((4, 4), 0, (0, 0)), ((2, 2), 2, (2, 0)),
                          ((True, 4), 1, (0, 0)), ((4, 4), 1, (0, -1))):
            with self.assertRaises(ValueError):
                driver._size(*arguments)
        with self.assertRaises(ValueError):
            driver.projected(b"too short", (4, 4), 2, (0, 1))

    def test_preview_only_and_output_boundaries(self):
        for path in (self.app, self.app / "evidence", driver.ROOT / "generated"):
            with self.assertRaisesRegex(ValueError, "external"):
                driver.Window(self.app, path)
        self.assertEqual(self.w.local, self.work / "local")
        self.assertEqual(self.w.out, self.work / "output")
        self.assertFalse(self.w.control)
        (self.app / "application.json").write_text('{"profile":"pack"}', encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "only a preview"):
            driver.Window(self.app, self.work)

    def test_directed_click_and_two_step_release(self):
        down, up = edge(5, 2, True), edge(5, 2, False)
        self.w._reply.side_effect = [reply(1), reply(2, edges=[down, up]), reply(3, edges=[down]),
                                     reply(4, 8, edges=[up])]
        self.w.frame("opening")
        f = self.w.frame("click", mouse=("click", 5, 2))
        self.assertEqual(f["clientMouse"], ("click", 2, 1))
        a, b = self.w.tap("release", (5, 2), sample=False, f5=True, elapsed=8)
        self.assertEqual((a["name"], b["name"]), ("release-down", "release"))
        self.assertEqual([c.args[0] for c in self.w._send.call_args_list],
                         [0x201, 0x202, 0x201, 0x100, 0x101, 0x202])
        self.assertFalse(any("mouse" in call.args[0] for call in self.w._write.call_args_list))
        self.assertEqual(self.w._send.call_args.args, (0x202, 0, 0x10002))
        self.assertEqual(self.w.last, 44)
        b["edges"].clear()
        self.assertEqual(self.w.trace["frames"][-1]["edges"], [up])

    def test_cancel_zeroes_clock_and_discards_old_release(self):
        self.w._reply.side_effect = [
            reply(1, 3, actual=0), reply(2, 10, edges=[edge(1, 0, True)]),
            reply(3, 25, actual=0, clock=10, cancel=1), reply(4, 30, clock=40, cancel=1)]
        self.w.frame("opening", 3)
        self.w.frame("armed", 10, mouse=("down", 1, 0))
        self.w.cancel("focus")
        self.w.frame("restored", 25)
        self.w.frame("released", 30, mouse=("late", 1, 0))
        self.assertEqual([c.args[0] for c in self.w._send.call_args_list], [0x201, 8, 0x202])
        self.assertEqual((self.w.clock, self.w.seq), (40, 4))

    def test_no_phantom_edges_or_input_clamping(self):
        self.w._reply.return_value = reply(1)
        self.w.frame("opening")
        self.assertEqual(self.w.snap(4, 2), (5, 2))
        for mouse in (("down", 4, 2), ("up", 5, 2), ("click", -1, 0)):
            with self.assertRaises(ValueError):
                self.w.frame(str(mouse), mouse=mouse)
        self.w._send.assert_not_called()
        for change in (dict(injected=True), dict(x=4), dict(code=0), dict(kind=3)):
            with self.assertRaisesRegex(ValueError, "input"):
                driver._validate_edges([{**edge(5, 2, True), **change}], [("down", 5, 2)])

    def test_readback_loss_is_not_a_successful_gpu_capture(self):
        lost = reply(1, dropped=True)
        self.assertEqual(driver._receipt(lost, 0, True), 41)
        for row, last, dropped in ((lost, 0, False), (reply(1), 41, False), (reply(1), 0, True)):
            with self.assertRaises(ValueError):
                driver._receipt(row, last, dropped)
        lost["receipt"]["epoch"] = 7
        with self.assertRaisesRegex(ValueError, "unrelated"):
            driver._receipt(lost, 0, True)

    def test_query_and_denied_capture_do_not_tick(self):
        def answer(op, result, latest=1):
            r = dict(op=op, seq=1, result=result, session="fixture")
            return dict(ok=True, latestSeq=latest, session="fixture", reply=r)

        self.w._reply.side_effect = [reply(1), answer("query", "ok"), answer("capture", "denied"),
                                     answer("query", "ok", 2)]
        self.w.frame("one")
        self.assertEqual(self.w.query(1)["after"], 1)
        self.w._write.assert_called_with(dict(op="query", seq=1, session="fixture"))
        self.assertEqual(self.w.supplement(1)["reply"]["result"], "denied")
        self.assertEqual((self.w.seq, self.w.clock), (1, 0))
        self.w._send.assert_not_called()
        with self.assertRaisesRegex(ValueError, "advanced"):
            self.w.query(1)

    def test_query_binds_most_recent_session_after_reload(self):
        current = dict(reply(2), session="new")
        answer = dict(ok=True, latestSeq=1, session="fixture",
                      reply=dict(session="fixture", op="query", seq=1))
        self.w._reply.side_effect = [reply(1), current, answer]
        self.w.frame("first")
        self.w.frame("replacement", f5=True)
        with self.assertRaisesRegex(ValueError, "wrong history"):
            self.w.query(1)
        self.w._write.assert_called_with(dict(op="query", seq=1, session="new"))

    def test_previous_session_can_be_read_but_cannot_redraw(self):
        current = dict(reply(2), session="new", latestSeq=0)
        old = dict(ok=True, latestSeq=1, session="fixture",
                   reply=dict(session="fixture", op="query", seq=1))
        expired = dict(ok=False, reason="session_mismatch", latestSeq=0, session="new", reply=None)
        self.w._reply.side_effect = [reply(1), current, old, expired]
        first = self.w.frame("first")
        self.w.frame("replacement", f5=True)
        self.assertEqual(self.w.query(1, session=first["session"])["reply"], old["reply"])
        self.assertFalse(self.w.supplement(1, session=first["session"])["ok"])
        self.w._write.assert_called_with(dict(op="capture", seq=1, session="fixture"))
        with self.assertRaisesRegex(ValueError, "unknown session"):
            self.w.query(1, session="other")

    def test_floating_moves_only_the_passive_child_and_avoids_top_band(self):
        with patch.dict(os.environ, NOVA_CAPTURE_FLOATING="1"):
            view = driver.Window(self.app, self.work)
            self.assertTrue(view.floating)
            self.assertFalse(driver.Window(self.app, self.work, passive=False).floating)
        with self.assertRaisesRegex(ValueError, "passive"):
            driver.Window(self.app, self.work, passive=False, floating=True)
        view.hwnd, view._api = 11, Mock()
        view._focused = view._visible = Mock()
        def area(_, __, p, ___):
            p._obj.right, p._obj.bottom = 1920, 1080
            return True

        view._api.area.side_effect = area
        view._api.geometry.return_value = (0, 0), (960, 540)
        view._api.flush.return_value = 0
        view._api.dpi.return_value = 96
        view._api.relative.side_effect = (12, 13)
        view._api.placement.return_value = 236, 40
        style = Mock(side_effect=[0, 8])
        with (patch.object(driver.c, "WinDLL", create=True),
              patch.object(driver.desktop, "_bind", return_value=style)):
            view._place((1, 100))
        self.assertEqual(view._api.placement.call_args.args[0], 12)
        view._api.move.assert_called_once_with(11, -1, 236, 40, 0, 0, 0x0211)
        view._api.activate.assert_not_called()
        self.assertTrue(view.start["floating"])

    def test_recovered_capture_is_a_separate_single_presentation(self):
        folder = self.w.out / "fixture"
        folder.mkdir(parents=True)
        pixels = bytes(range(128))
        shot = self.work / "recovered-1.ppm"
        shot.write_bytes(driver.projected(pixels, self.w.canvas, self.w.divisor, self.w.phase))
        (folder / "1.rgba").write_bytes(pixels)
        self.w.capture = Mock(return_value=shot)
        rc = dict(frame=1, submission=41, readback="failed", present=41)
        new = dict(rc, present=42, redrawn=True, readback="available", file="1.rgba",
                   sha256=sha256(pixels).hexdigest())
        entry = dict(op="capture", seq=1, session="fixture", receipt=rc, capture=new)
        answer = dict(session="fixture", ok=True, latestSeq=1, reply=entry)
        self.w._reply.side_effect = [reply(1, dropped=True), answer, answer]
        self.w.frame("first", drop_readback=True)
        self.w.control = True
        self.assertEqual(self.w.supplement(1)["file"], shot.name)
        self.assertNotIn("file", self.w.supplement(1))
        self.w.capture.assert_called_once()
        self.assertEqual((self.w.seq, self.w.last), (1, 42))
        self.assertEqual(self.w.trace["frames"][0]["receipt"]["readback"], 0)

    def test_compare_and_reject_old_or_partial_image(self):
        self.w.out.mkdir(parents=True)
        rgba = b"\x12\x34\x56\xff" * 32
        shot = self.work / "first.ppm"
        shot.write_bytes(driver.projected(rgba, self.w.canvas, self.w.divisor, self.w.phase))
        raw = self.w.out / "sample.rgba"
        raw.write_bytes(rgba)
        f = dict(name="first", file=shot.name, filename=raw.name, sha256=sha256(rgba).hexdigest())
        args = self.work, self.w.out, self.w.canvas, self.w.divisor, self.w.phase
        driver._measure(f, *args, True)
        with self.assertRaisesRegex(ValueError, "unexpected readback"):
            driver._measure(f, *args, False)
        with self.assertRaisesRegex(ValueError, "invalid readback"):
            driver._measure(dict(f, filename="../sample.rgba"), *args, True)
        shot.write_bytes(shot.read_bytes()[:-1])
        with self.assertRaisesRegex(ValueError, "visible pixels"):
            driver._measure(f, *args, True)
        raw.write_bytes(rgba[:-1])
        with self.assertRaisesRegex(ValueError, "digest"):
            driver._measure(f, *args, True)

    def test_raw_archive_keeps_device_evidence_and_first_error(self):
        self.w._api = Mock()
        self.w._old_dpi = 4
        self.work.mkdir()
        (self.work / "replies.jsonl").write_bytes(b"failed\n")
        with patch.object(self.w, "_shutdown", side_effect=ValueError("late failure")):
            error = ValueError("first failure")
            self.w.__exit__(type(error), error, None)
        saved = json.loads((self.work / "capture.json").read_bytes())
        self.assertEqual((saved["error"], saved["closeError"]), ("first failure", "late failure"))
        self.assertFalse(saved["closed"])
        self.assertEqual(saved["logs"]["replies.jsonl"], sha256(b"failed\n").hexdigest())

    def hello(self, pid):
        zero = sha256(b"").hexdigest()
        files = ("Nova.Desktop.dll", "business/Game.Business.dll")
        for name in files:
            path = self.app / name
            path.parent.mkdir(exist_ok=True)
            path.write_bytes(b"")
        manifest = dict(version="A", entry="Project.Game", baselineSha256="f"*64, moduleSha256=zero,
                        baseline=dict(profile="preview", application="demo"))
        source = self.app / "business/manifest.json"
        source.write_bytes(json.dumps(manifest).encode())
        pin = sha256(source.read_bytes()).hexdigest()
        return dict(ok=True, hwnd=1, passive=True, width=4, height=2,
                    logicalWidth=8, logicalHeight=4, phaseX=1, phaseY=0, divisor=2,
                    version="A", profile="preview", application="demo", session="first", pid=pid, recovery=None,
                    identity=dict(session="first", buildId=pin, runtimeId=pid),
                    host=dict(sha256=zero, moduleSha256=zero, manifestSha256=pin, baselineSha256="f"*64))

    def test_updated_start_keeps_host_and_must_match_the_session(self):
        self.w.pid = 43
        self.w.start = self.hello(43)
        self.w._check_business()
        old = self.w.start["host"]["manifestSha256"]
        update = ("B", "a"*64, "b"*64)
        self.w.expected_business = update
        with self.assertRaisesRegex(ValueError, "loaded host"):
            self.w._check_business()
        self.w.start.update(version="B")
        self.w.start["host"].update(moduleSha256=update[1], manifestSha256=update[2])
        with self.assertRaisesRegex(ValueError, "session"):
            self.w._check_business()
        self.w.start["identity"]["buildId"] = update[2]
        self.w._check_business()
        for obj, key, value in ((self.w.start["host"], "sha256", "e"*64),
                                (self.w.start["host"], "baselineSha256", "d"*64),
                                (self.w.start, "version", "A"),
                                (self.w.start, "profile", "pack"),
                                (self.w.start["identity"], "buildId", old),
                                (self.w.start["identity"], "runtimeId", 42),
                                (self.w.start["identity"], "session", "retired")):
            with patch.dict(obj, {key: value}), self.assertRaises(ValueError):
                self.w._check_business()
        self.w.expected_business = None
        with self.assertRaises(ValueError):
            self.w._check_business()

    def test_receipt_must_match_first_display_and_active_session(self):
        hello = self.w.start = dict(self.hello(61), saveRoot=str(self.work))
        self.w.last = 123
        record = {k: hello[k] for k in ("version", "recovery", "application", "profile", "pid")}
        record.update(submission=123, **hello["host"])
        with patch.object(driver.probe, "observe", return_value={}), \
                patch.object(driver.probe, "health", return_value={"health": record}):
            driver.Window._probe(self.w)
            for change in (dict(submission=122), dict(pid=17), dict(recovery="unconfirmed"),
                           dict(moduleSha256="f"*64), dict(profile="pack"), dict(version="B")):
                with patch.dict(record, change), self.assertRaisesRegex(ValueError, "health receipt"):
                    driver.Window._probe(self.w)

    def test_redirected_child_raw_transcript_and_exit(self):
        # Test actual stdio with a CPU-only echo process. No window, GPU,
        # game or test signing key is required.
        hello = self.hello(0)
        code = f"""
import json, os, sys
config = json.load(open(sys.argv[1], encoding="utf-8"))
assert config["passive"] and not config["control"] and not os.listdir(config["out"])
hello = dict({hello!r}, pid=os.getpid(), saveRoot=os.path.join(os.environ["LOCALAPPDATA"], "Nova", "demo", "preview"))
hello["identity"]["runtimeId"] = hello["pid"]
print(json.dumps(hello), flush=True)
assert json.loads(input())["number"] == 1
print(json.dumps({reply(1)!r}), flush=True)
assert input() == "stop"
print(json.dumps(dict(ok=True, closed=True, frames=1)), flush=True)
"""
        spawn = subprocess.Popen

        def pipe(cmd, **kwargs):
            self.assertEqual(cmd[1], "--session")
            kwargs.pop("creationflags")
            return spawn([sys.executable, "-I", "-B", "-S", "-c", code, cmd[2]], **kwargs)

        viewer = driver.Window(self.app, self.work, (8, 4), 2, (1, 0))
        viewer._visible = viewer._place = viewer._probe = Mock()
        with (patch.object(driver.desktop, "_Desktop"),
              patch.object(driver.desktop, "_environment", return_value=dict(os.environ)),
              patch.object(driver.subprocess, "CREATE_NO_WINDOW", 0, create=True),
              patch.object(driver.subprocess, "Popen", side_effect=pipe)):
            with viewer as session:
                session.frame("boot")
        log = json.loads((self.work / "capture.json").read_bytes())
        raw = [json.loads(line) for line in (self.work / "replies.jsonl").read_bytes().splitlines()]
        self.assertEqual(raw, [log["start"], reply(1), log["exit"]])
        self.assertEqual(log["pid"], raw[0]["pid"])
        self.assertEqual(Path(log["local"]) / "Nova/demo/preview", Path(raw[0]["saveRoot"]))
        self.assertTrue(log["closed"])
        self.assertEqual(log["returncode"], 0)


if __name__ == "__main__":
    unittest.main()
