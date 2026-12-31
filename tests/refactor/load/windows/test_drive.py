"""Fault tests for the RFLOAD-02 driver, independent of the window and GPU."""
from contextlib import ExitStack
import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest

import drive


class Driver(unittest.TestCase):
    def setUp(self):
        self.stack = ExitStack()
        self.addCleanup(self.stack.close)
        self.folder = Path(self.stack.enter_context(TemporaryDirectory())).resolve()

    @unittest.skipUnless(os.name == "nt", "Windows Job and console test")
    def test_detached_host_keeps_pipes_without_console_or_helper(self):
        body = ("import ctypes, sys\n"
                "request = input()\n"
                "print(request, ctypes.windll.kernel32.GetConsoleWindow())\n"
                "print('stderr', file=sys.stderr)\n")
        errors = self.folder / "errors.log"
        with errors.open("xb") as stream:
            with drive.launch([sys.executable, "-B", "-c", body], self.folder, os.environ, stream) as proc:
                try:
                    with drive.observed(proc, self.folder) as processes:
                        output, _ = proc.communicate("1 OPEN\n", timeout=15)
                        self.assertEqual(proc.returncode, 0)
                        self.assertEqual(output.strip(), "1 OPEN 0")
                        self.assertEqual(processes(), 1)
                finally:
                    if proc.poll() is None:
                        proc.kill()
        self.assertEqual(errors.read_text(encoding="utf-8").strip(), "stderr")
        log = json.loads((self.folder / "processes.jsonl").read_bytes())
        self.assertEqual(log["pid"], proc.pid)

    def test_build_pin_and_relocated_file_inventory(self):
        app = self.folder / "app"
        app.mkdir()
        for name in ("NovaPreview.exe", "Game.dll", "Game.runtimeconfig.json", "Game.deps.json"):
            (app / name).write_bytes(name.encode())
        manifest = self.folder / "report.json"
        data = dict(task="RFLOAD-02-BUILD", entry="NovaPreview.exe", files=drive.inventory(app),
                    types=drive.fixture.TYPES_SHA256)
        manifest.write_text(json.dumps(data), encoding="utf-8")
        pin = drive.digest(manifest)
        self.assertEqual(drive.package(self.folder, pin), data)
        with self.assertRaisesRegex(ValueError, "build report"):
            drive.package(self.folder, "0" * 64)
        for name in ("unrelated", "Game.dll"):
            (app / name).write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "application changed"):
                drive.package(self.folder, pin)
            (app / name).unlink()

    def test_save_uses_visible_version_and_rejects_stale_base(self):
        target = self.folder / "卡片.json"
        target.write_bytes(b"old")
        before = drive.digest(target)

        def qpc():
            self.assertEqual(target.read_bytes(), b"new")
            return 320

        self.assertEqual(drive.save_source(self.folder, target.name, b"new", before, qpc), 320)
        with self.assertRaisesRegex(ValueError, "before save"):
            drive.save_source(self.folder, target.name, b"stale", before, qpc)
        self.assertEqual(target.read_bytes(), b"new")
        self.assertEqual(list(self.folder.iterdir()), [target])

    def test_ambiguous_edit_is_not_applied(self):
        for raw in (b"", b"80 80"):
            with self.assertRaisesRegex(ValueError, "occurrence"):
                drive.edit(raw, b"80", b"120")

    def test_faults_try_both_targets_and_pending_press_cannot_click(self):
        for path, data in ((drive.fixture.UI_PATH, b'{"width": 80}'),
                           (drive.fixture.SWORD_PATH, b'{"localId": "7"}'),
                           (drive.fixture.FX_PATH, b'{"count": 12}')):
            file = self.folder / path
            file.parent.mkdir(exist_ok=True)
            file.write_bytes(data)
        calls, saves = [], []
        drive.exercise(self.folder, b"scene", lambda *args: saves.append(args),
                       lambda action, **kwargs: calls.append((action, kwargs)))
        self.assertEqual([opt["fault"] for _, opt in calls if "fault" in opt],
                         ["invalid_json", "missing_slice", "empty_preview_control",
                          "stale_request", "upload_failed", "present_failed"])
        for index, (_, opt) in enumerate(calls):
            if "fault" in opt:
                self.assertEqual(calls[index + 1:index + 5], [
                    ("DOWN 760 270", {}), ("UP 760 270", dict(clicked=0)),
                    ("DOWN 720 270", {}), ("UP 720 270", dict(clicked=17))])
        for label in ("resize", "scene"):
            index = calls.index(("RELOAD", dict(publish=label)))
            self.assertEqual(calls[index - 1], ("DOWN 720 270", {}))
            self.assertEqual(calls[index + 1], ("UP 720 270", {}))
        resize = calls.index(("RELOAD", dict(publish="resize")))
        self.assertEqual(calls[resize + 3], ("UP 760 270", dict(clicked=17)))
        self.assertEqual(calls[resize + 5], ("UP 780 270", dict(clicked=0)))
        self.assertEqual([v[0] for v in saves[-3:]], ["resize", "scene", "stars"])
        self.assertEqual(saves[-1][-1], b'{"count": 8}')
        self.assertEqual(calls[-1], ("CLOSE", {}))

    def test_protocol_rejects_replayed_or_mistagged_record(self):
        raw = 'RF_FRAME {"session":"abc","seq":5}'
        self.assertEqual(drive.packet(raw, "RF_FRAME", "abc", 5)["seq"], 5)
        for args in (("RF_GAME", "abc", 5), ("RF_FRAME", "other", 5), ("RF_FRAME", "abc", 4)):
            with self.assertRaises(ValueError):
                drive.packet(raw, *args)

    def test_describes_actual_fault(self):
        error = dict(code="empty_preview_control", file=drive.fixture.UI_PATH, path="/children/1/layout/width")
        drive.check_error(error, "empty_preview_control")
        for fault in (None, "invalid_json", "upload_failed"):
            with self.assertRaises(ValueError):
                drive.check_error(error, fault)
        with self.assertRaisesRegex(ValueError, "empty control"):
            drive.check_error(error | dict(path="/children/0/layout/width"), "empty_preview_control")

    def test_timing_measures_first_present_only(self):
        save = dict(label="resize", seq=4, qpc=310, nextCommand=9, precedingFrame=8)
        command = dict(seq=9, sendQpc=320, receivedQpc=490)
        frame = dict(seq=9, frame=9, presentQpc=470, qpcFrequency=10000000, presented=True)
        result = drive.timing(save, command, frame, 10000000)
        self.assertEqual(result["elapsedNs"], 16000)
        for change in (dict(seq=10), dict(frame=10), dict(presentQpc=319), dict(presentQpc=491),
                       dict(qpcFrequency=999), dict(presented=False)):
            with self.assertRaisesRegex(ValueError, "timeline"):
                drive.timing(save, command, frame | change, 10000000)
        with self.assertRaisesRegex(ValueError, "timeline"):
            drive.timing(save | dict(qpc=321), command, frame, 10000000)

    def test_readback_distinguishes_layer_and_half_open_width(self):
        image = self.folder / "render.rgba"
        pixels = bytearray(b"\0\0\0\xff" * (960 * 540))
        for x in (180, 660, 739, 740, 760):
            pixels[(270 * 960 + x) * 4] = 96
        pixels[(250 * 960 + 190) * 4] = 255
        pixels[(250 * 960 + 670) * 4] = 176
        image.write_bytes(pixels)
        self.assertEqual(drive.check_pixels(image, 120, True), drive.digest(image))
        with self.assertRaisesRegex(ValueError, "740"):
            drive.check_pixels(image, 80, True)
        with self.assertRaisesRegex(ValueError, "670"):
            drive.check_pixels(image, 120, False)
        pixels[(270 * 960 + 780) * 4] = 96
        image.write_bytes(pixels)
        with self.assertRaisesRegex(ValueError, "780"):
            drive.check_pixels(image, 120, True)
        image.write_bytes(pixels[:-4])
        with self.assertRaisesRegex(ValueError, "length"):
            drive.check_pixels(image, 120, True)

    def test_right_update_preserves_left_and_rejects_lost_emissions(self):
        def event(count):
            return dict(requested=count, accepted=count, dropped=0)

        drive.check_bursts([event(0), event(12)], 17, 3)
        drive.check_bursts([event(0), event(8)], 17, 4)
        drive.check_bursts([event(12), event(0)], 16, 4)
        for key, counts in ((17, [event(0), event(12)]), (16, [event(8), event(0)]),
                            (0, [event(0), event(8)]), (17, [event(0), event(8) | dict(accepted=7, dropped=1)])):
            with self.assertRaisesRegex(ValueError, "wrong effect"):
                drive.check_bursts(counts, key, 4)


if __name__ == "__main__":
    unittest.main()
