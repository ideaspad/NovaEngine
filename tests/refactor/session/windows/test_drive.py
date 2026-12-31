"""Offline rejection checks for the native recording driver. No window or device is opened."""
import json
import unittest

import drive


def records():
    window = dict(session="s", pid=34, right=-12, desktopLeft=0, visible=False, focused=False, injected=True)
    result = [("RF_WINDOW", window)]
    for number in (1, 2):
        shared = dict(id=1, runtimeGeneration=2, frame=number, width=960, height=540, version=0)
        event = dict(serial=number, x=856, y=262, code=1, result="game")
        game = dict(shared, edges=[dict(x=856, y=262, code=1, injected=True)])
        native = dict(shared, session="s", mount=1, submission=number, targetGeneration=1, device=8)
        draw = dict(native, rows=[{"tag": 3002}])
        present = dict(native, presented=True, readback=True, records=1, edges=1, input=event)
        result.extend([("RF_GAME", game), ("RF_DRAW", draw), ("RF_PRESENT", present)])
    result.append(("RF_STOP", dict(session="s", ok=True, closed=True, open=0, frames=2)))
    return result


def validate(items):
    return drive.check_records([f"{key} {json.dumps(data)}" for key, data in items], "s", 34)


class CaptureChecks(unittest.TestCase):
    def test_whole_frame_sizes(self):
        self.assertEqual(validate(records()), {"1.rgba": 2073600, "2.rgba": 2073600})

    def test_private_window_and_shutdown(self):
        for index, key, value in ((0, "visible", True), (0, "focused", True), (0, "injected", False),
                                  (0, "right", 0), (0, "pid", 35), (0, "session", "wrong"),
                                  (-1, "closed", False), (-1, "ok", False), (-1, "frames", 1)):
            with self.subTest(key=key), self.assertRaises(ValueError):
                data = records()
                data[index][1][key] = value
                validate(data)

    def test_partial_or_reordered(self):
        data = records()
        with self.assertRaises(ValueError):
            validate(data[:-1])
        data[4], data[5] = data[5], data[4]
        with self.assertRaises(ValueError):
            validate(data)

    def test_stale_submission_or_surface(self):
        for key in ("id", "runtimeGeneration", "frame", "mount", "submission", "device", "targetGeneration", "version"):
            with self.subTest(key=key), self.assertRaises(ValueError):
                data = records()
                data[5][1][key] += 1
                validate(data)

    def test_receipt_is_not_a_pixel(self):
        for key in ("presented", "readback", "records", "edges"):
            with self.subTest(key=key), self.assertRaises(ValueError):
                data = records()
                data[6][1][key] = False
                validate(data)

    def test_duplicate_or_diverted_input(self):
        for key, value in (("serial", 1), ("result", "ignored"), ("x", 855), ("code", 2)):
            with self.subTest(key=key), self.assertRaises(ValueError):
                data = records()
                data[6][1]["input"][key] = value
                validate(data)

    def test_game_disagrees_with_host(self):
        for key in ("id", "frame", "version", "height"):
            with self.subTest(key=key), self.assertRaises(ValueError):
                data = records()
                data[4][1][key] += 1
                validate(data)

    def test_no_log_without_input_provenance(self):
        data = records()
        data[4][1]["edges"][0]["injected"] = False
        with self.assertRaises(ValueError):
            validate(data)


if __name__ == "__main__":
    unittest.main()
