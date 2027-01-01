"""CPU-only tests for a stationary preview request with a delayed desktop image."""
from concurrent.futures import ThreadPoolExecutor
from hashlib import sha256
import importlib.util
import json
from pathlib import Path
import tempfile
from threading import Event, get_ident
import unittest
from unittest.mock import Mock, patch


spec = importlib.util.spec_from_file_location("_sync_fixture", Path(__file__).with_name("test_window.py"))
fixture = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fixture)
driver = fixture.driver


class DesktopSync(unittest.TestCase):
    def setUp(self):
        base = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        app = base / "app"
        app.mkdir()
        (app / "demo.exe").write_bytes(b"unused")
        (app / "application.json").write_bytes(b'{"profile":"preview"}')
        self.w = w = driver.Window(app, base / "images", (4, 2), divisor=2, phase=(1, 0))
        w._reader = self.enterContext(ThreadPoolExecutor(max_workers=1))
        w.out.mkdir(parents=True)
        w._child = Mock(pid=7)
        w._child.poll.return_value = None
        w.hwnd, w.pid, w._idle, w._origin = 9, 7, 11, (1, 2)
        w._api = Mock()
        w._api.input_stamp.return_value = 11
        w._api.iconic.return_value = False
        w._api.foreground.return_value = 99
        w._api.geometry.return_value = w._origin, w.size
        w._api.flush.return_value = 0
        w._write, w._send, w._probe = Mock(), Mock(), Mock()
        self.rgba = bytes((1, 2, 3, 255)) * 8
        self.current = bytes((3, 2, 1, 255)) * 2
        self.old = bytes((3, 2, 0, 255)) * 2
        (w.out / "2.rgba").write_bytes(self.rgba)
        edges = [fixture.edge(1, 0, down) for down in (True, False)]
        self.reply = dict(fixture.reply(2, 100, edges=edges), sample=True,
                          filename="2.rgba", sha256=sha256(self.rgba).hexdigest())
        w._reply = Mock(side_effect=[fixture.reply(1), self.reply])
        w.frame("start")
        w._write.reset_mock()
        self.now = 1_000_000_000
        self.enterContext(patch.object(driver, "perf_counter_ns", side_effect=self.tick))
        self.enterContext(patch.object(driver.desktop, "perf_counter_ns", side_effect=self.tick))

    def tick(self):
        self.now += 1
        return self.now

    def capture(self, *frames):
        iterator = iter(frames)

        def pixels(*args):
            data = next(iterator)
            self.now += 16_000_000
            return self.tick(), data

        self.w._api.pixels.side_effect = pixels
        return self.w.frame("hit", 100, mouse=("click", 1, 0), sample=True, f5=True)

    def test_late_composition_keeps_first_image_and_one_input_sequence(self):
        w = self.w
        f = self.capture(self.old, self.current)
        self.assertEqual((w.seq, w.clock, w.last), (2, 100, 42))
        w._write.assert_called_once()
        self.assertEqual([call.args[0] for call in w._send.call_args_list], [0x100, 0x101, 0x201, 0x202])
        self.assertEqual([s["action"] for s in w.trace["steps"]], ["F5", "down", "up", "capture"])
        step = w.trace["steps"][-1]
        prior, = step["priorSamples"]
        self.assertLess(step["beginNs"], prior["observedNs"])
        self.assertGreaterEqual(step["observedNs"] - prior["observedNs"], 16_000_000)
        self.assertLess(step["observedNs"], step["endNs"])
        self.assertEqual((step["file"], step["sha256"]), ("hit.ppm", f["screen"]))
        self.assertEqual(w._api.flush.call_count, 2)
        w._old_dpi = 4
        with patch.object(w, "_shutdown"):
            w.__exit__(None, None, None)
        saved = json.loads((w.work / "capture.json").read_bytes())
        for row, expected in ((step, self.current), (prior, self.old)):
            data = (w.work / row["file"]).read_bytes()
            self.assertEqual(data, driver.desktop._ppm(w.size, expected))
            self.assertEqual(row["sha256"], sha256(data).hexdigest())
            self.assertEqual(saved["logs"][row["file"]], row["sha256"])

    def test_matching_client_is_read_once(self):
        self.capture(self.current)
        self.w._api.flush.assert_called_once()
        self.assertNotIn("priorSamples", self.w.trace["steps"][-1])

    def test_two_delayed_samples_preserve_both_observations(self):
        self.capture(self.old, self.old, self.current)
        step = self.w.trace["steps"][-1]
        a, b = step["priorSamples"]
        self.assertNotEqual(a["file"], b["file"])
        self.assertLess(a["observedNs"], b["observedNs"])
        self.assertLess(b["observedNs"], step["observedNs"])
        self.assertEqual(a["sha256"], b["sha256"])
        self.assertFalse(self.w.trace["queries"])

    def test_disconnect_does_not_resample(self):
        self.reply.update(filename=None, sha256=None, disconnect=True)
        self.w._api.pixels.return_value = self.tick(), self.old
        frame = self.w.frame("lost", 100, mouse=("click", 1, 0), sample=True, disconnect=True)
        self.assertIsNone(frame["filename"])
        self.w._api.pixels.assert_called_once()
        self.w._write.assert_called_once()

    def test_clock_regression_is_not_a_match(self):
        def pixels(*args):
            return 1_000_000_020, next(images)

        images = iter((self.old, self.current))
        self.w._api.pixels.side_effect = pixels
        with self.assertRaisesRegex(ValueError, "non-monotonic"):
            self.w.frame("hit", 100, mouse=("click", 1, 0), sample=True)
        self.assertEqual(self.w._api.pixels.call_count, 2)

    def test_persistent_wrong_pixel_is_a_failure(self):
        with self.assertRaisesRegex(ValueError, "visible pixels differ"):
            self.capture(self.old, self.old, self.old, self.current)
        step = self.w.trace["steps"][-1]
        self.assertEqual(len(step["priorSamples"]), 2)
        self.assertIn("error", step)
        self.assertEqual(self.w._api.pixels.call_count, 3)
        self.w._write.assert_called_once()

    def test_correct_but_late_sample_is_rejected(self):
        with patch.object(driver, "RESAMPLE_NS", 15_000_000):
            with self.assertRaisesRegex(ValueError, "late desktop sample"):
                self.capture(self.old, self.current)
        self.assertEqual(self.w._api.pixels.call_count, 2)

    def test_obstruction_during_resample_is_fatal(self):
        def guard(*args):
            if self.w._api.flush.call_count == 2:
                raise ValueError("obstruction")
        self.w._api.unobscured.side_effect = guard
        with self.assertRaisesRegex(ValueError, "obstruction"):
            self.capture(self.old, self.current)
        self.w._api.pixels.assert_called_once()
        prior, = self.w.trace["steps"][-1]["priorSamples"]
        self.assertTrue((self.w.work / prior["file"]).is_file())

    def test_changed_digest_not_retried(self):
        self.reply["sha256"] = "0" * 64
        with self.assertRaisesRegex(ValueError, "wrong readback digest"):
            self.capture(self.old, self.current)
        self.w._api.pixels.assert_called_once()

    def test_capture_overlaps_only_the_readback(self):
        started, released = Event(), Event()
        original, caller = driver._readback, get_ident()
        threads = []

        def readback(*args):
            threads.append(get_ident())
            if len(threads) == 1:
                started.set()
                self.assertTrue(released.wait(5), "worker blocked the desktop thread")
            return original(*args)

        def flush():
            self.assertEqual(get_ident(), caller)
            self.assertTrue(started.wait(5), "readback not submitted")
            released.set()
            return 0

        self.w._api.flush.side_effect = flush
        with patch.object(driver, "_readback", readback):
            self.capture(self.old, self.current)
        worker, recheck = threads
        self.assertNotEqual(worker, caller)
        self.assertEqual(recheck, caller)
        step = self.w.trace["steps"][-1]
        read = step["readbackTiming"]
        first, last = step["sampleTiming"]
        self.assertLessEqual(step["beginNs"], read["startNs"])
        self.assertLessEqual(read["endNs"], first["compareStartNs"])
        self.assertEqual(first["observedNs"], step["priorSamples"][0]["observedNs"])
        self.assertEqual(last["observedNs"], step["observedNs"])
        for phase in (first, last):
            stamps = [phase[key] for key in (
                "startNs", "flushStartNs", "flushEndNs", "pixelsStartNs", "observedNs",
                "pixelsEndNs", "ppmStartNs", "ppmEndNs", "compareStartNs", "compareEndNs",
                "writeStartNs", "writeEndNs")]
            self.assertEqual(stamps, sorted(stamps))
            self.assertGreaterEqual(phase["writeStartNs"], last["compareEndNs"])
            self.assertLessEqual(phase["writeEndNs"], step["endNs"])

    def test_pending_read_does_not_reset_the_first_stamp(self):
        copied = Event()
        original = driver._readback

        def readback(*args):
            self.assertTrue(copied.wait(5))
            self.now += driver.RESAMPLE_NS + 1
            return original(*args)

        def pixels(*args):
            stamp = self.tick()
            copied.set()
            return stamp, self.old

        self.w._api.pixels.side_effect = pixels
        with patch.object(driver, "_readback", readback), self.assertRaisesRegex(ValueError, "pixels differ"):
            self.w.frame("hit", 100, mouse=("click", 1, 0), sample=True)
        self.w._api.pixels.assert_called_once()
        self.assertIn("error", self.w.trace["steps"][-1])

    def test_black_then_correct_but_467ms_late_is_rejected(self):
        images = iter([bytes(len(self.current)), self.current])

        def pixels(*args):
            return self.tick(), next(images)

        def flush():
            if self.w._api.flush.call_count == 2:
                self.now += 466_999_200
            return 0

        self.w._api.pixels.side_effect = pixels
        self.w._api.flush.side_effect = flush
        with self.assertRaisesRegex(ValueError, "late desktop sample"):
            self.w.frame("hit", 100, mouse=("click", 1, 0), sample=True)
        step = self.w.trace["steps"][-1]
        first, last = step["sampleTiming"]
        self.assertGreater(last["observedNs"] - first["observedNs"], driver.RESAMPLE_NS)
        self.assertGreaterEqual(last["flushEndNs"] - last["flushStartNs"], 466_999_200)
        self.assertEqual((self.w.work / step["file"]).read_bytes(), driver.desktop._ppm(self.w.size, self.current))
        self.assertEqual(len(step["priorSamples"]), 1)

    def test_independent_file_recheck_after_worker_projection(self):
        original, caller = driver._readback, get_ident()

        def readback(*args):
            target = original(*args)
            if get_ident() != caller:
                (self.w.out / "2.rgba").write_bytes(bytes(len(self.rgba)))
            return target

        with patch.object(driver, "_readback", readback), self.assertRaisesRegex(ValueError, "wrong readback"):
            self.capture(self.current)
        self.w._api.pixels.assert_called_once()


if __name__ == "__main__":
    unittest.main()
