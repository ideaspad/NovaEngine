"""CPU regressions for the same-session developer/player acceptance."""
from copy import deepcopy
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import run


class BoundaryTests(unittest.TestCase):
    def setUp(self):
        self.work = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.frame = self.work / "00001.rgba"
        self.frame.write_bytes(bytes(960 * 540 * 4))
        self.proc = dict(pid=256, exit=0, output=run.inventory(self.work), local="D:/test")
        self.inputs = dict(hostPin="1" * 64, baselinePin="2" * 64)
        self.expected = ("B", "3" * 64, "4" * 64)
        host = dict(sha256=self.inputs["hostPin"], baselineSha256=self.inputs["baselinePin"],
                    moduleSha256=self.expected[1], manifestSha256=self.expected[2])
        self.rows = [dict(ok=True, pid=256, profile="preview", application="starfall", hwnd=12,
                          passive=True, logicalWidth=960, logicalHeight=540, identity=dict(runtimeId=256),
                          session="same", host=host, version="B", saveRoot="D:/test/Nova/starfall/preview"),
                     dict(ok=True, session="same", supportsCapture=True, number=1, frame=1,
                          receipt=dict(presented=1, readback=1), sample=True,
                          filename=self.frame.name, sha256=run.pin(self.frame)),
                     dict(ok=True, closed=True, frames=1)]

    def preview(self, rows):
        run.check_control(self.proc, rows, self.expected, self.inputs, "Starfall", self.work)

    def test_must_have_a_displayed_frame_with_control(self):
        self.preview(self.rows)
        for row, change in ((0, dict(profile="pack")), (0, dict(pid=257)), (0, dict(version="A")),
                            (0, dict(saveRoot="D:/test/Nova/starfall/pack")),
                            (1, dict(session="stale")), (1, dict(supportsCapture=False)),
                            (1, dict(receipt=dict(presented=0, readback=1))), (2, dict(closed=False))):
            attempt = deepcopy(self.rows)
            attempt[row].update(change)
            with self.subTest(change=change), self.assertRaises(ValueError):
                self.preview(attempt)
        self.preview(self.rows)

    def test_replaced_frame_rejected(self):
        self.frame.write_bytes(b"bad frame")
        with self.assertRaisesRegex(ValueError, "controlled frame"):
            self.preview(self.rows)

    def test_crash_or_failed_initialization_is_not_refusal(self):
        proc = dict(exit=2, before={}, after={}, output={})
        run.check_refusal(proc, [run.DENIED])
        for attempt in ([], [dict(run.DENIED, stage="installation")], [dict(run.DENIED, ok=True)],
                        [run.DENIED, run.DENIED], self.rows):
            with self.assertRaises(ValueError):
                run.check_refusal(proc, attempt)
        for change in (dict(exit=1), dict(output={"00001.rgba": "x"}), dict(after={"save": "x"})):
            with self.assertRaises(ValueError):
                run.check_refusal(dict(proc, **change), [run.DENIED])
        run.check_refusal(proc, [run.DENIED])


    def test_duplicate_fields_cannot_mask_a_different_reply(self):
        with self.assertRaisesRegex(ValueError, "duplicate JSON field"):
            run.parse('{"ok":true,"ok":false}')

    def test_control_requires_explicit_enabled_session(self):
        for game in run.GAMES:
            opts = run.options(game, self.work)
            self.assertIs(opts["control"], True)
            self.assertEqual((opts["width"], opts["height"]), run.GAMES[game][0])


if __name__ == "__main__":
    unittest.main()
