"""Offline checks for the C41 trace exported by swap_driver.js."""
from pathlib import Path
import runpy
import tempfile
import unittest


validate_chrome_trace = runpy.run_path(str(Path(__file__).with_name("verify.py")))["validate_chrome_trace"]


class ChromeTraceTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        run = self.root / "chrome_run"
        run.mkdir()
        loads = [
            ("load_A_initial", "A", 0),
            ("reject_B_bad_envelope", "B_bad_envelope", -66),
            ("reject_B_bad_magic", "B_bad_magic", -60),
            ("reject_B_bad_binding", "B_bad_binding", -65),
            ("reject_B_altered_modhash", "B_altered_modhash", -67),
            ("swap_to_B", "B", 0),
            ("swap_back_to_A", "A", 0),
        ]
        requests = ["index.html\tsite", "swap_driver.js\tsite", "host_bridge.js\tsealed",
                    "C41.js\tsealed", "C41.wasm\tsealed", "A.json\tsealed", "B.json\tbundle"]
        requests.extend(f"{name}.nvprog\t{'sealed' if name == 'A' else 'bundle'}" for _, name, _ in loads)
        (run / "requests.txt").write_text("\n".join(requests), encoding="utf8")
        images = ["a_initial.png", "a_after_touch.png", "b_initial.png", "b_active.png", "a_restored.png"]
        for name in images:
            (run / name).write_bytes(bytes(1001))
        frames = [
            ("A_initial", 0, 0), ("A_tick1_touch", 1, 10), ("A_tick2_after_bad_envelope", 2, 20),
            ("A_tick3_after_bad_binding", 3, 30), ("B_initial", 0, 0), ("B_tick1_base", 1, 25),
            ("B_tick2_combo", 2, 75), ("B_tick3_burst", 3, 140), ("B_tick6_expiry_recover", 6, 140),
            ("B_tick7_post_expiry", 7, 165), ("A_restored_initial", 0, 0),
            ("A_restored_tick1_idle", 1, 0), ("A_restored_tick2_touch", 2, 10),
        ]
        stages = [label for label, _, _ in loads] + ["pre_shutdown"]
        self.trace = {
            "pageLoadCount": 1, "instances": 1, "errors": [], "uiLiveGeometries": 0, "leaks": 0,
            "loads": [dict(label=label, url=name + ".nvprog", rc=rc, blobBytes=123, loadMs=1)
                      for label, name, rc in loads],
            "provenance": [dict(stage=stage, compilerEntryCount=0, sourceReadCount=0) for stage in stages],
            "frames": [dict(label=label, program=label[0], generation=3 if "restored" in label else
                            (2 if label[0] == "B" else 1), tick=tick, score=score)
                       for label, tick, score in frames],
            "touches": [dict(label=label, trusted=True, kind="touch", hit=1, duplicate=0)
                        for label in ("A_touch_1", "B_touch_1", "A_restored_touch")],
            "screenshotFiles": images,
        }

    def validate(self):
        return validate_chrome_trace(self.root, {"result": self.trace})

    def test_complete_trace(self):
        summary = self.validate()
        self.assertEqual(summary["frameCount"], 13)
        self.assertEqual(summary["compilerEntryCount"], 0)
        self.assertEqual(summary["sourceReadCount"], 0)

    def test_provenance_requires_all_loads_and_shutdown(self):
        entries = self.trace["provenance"]
        for records in ([], entries[:-1], entries[:1] + entries[2:], [entries[0]] * len(entries)):
            with self.subTest(records=records), self.assertRaisesRegex(RuntimeError, "provenance"):
                self.trace["provenance"] = records
                self.validate()

    def test_provenance_counters_must_be_numeric_zero(self):
        entry = self.trace["provenance"][2]
        for field in ("compilerEntryCount", "sourceReadCount"):
            for value in (1, False):
                with self.subTest(field=field, value=value), self.assertRaisesRegex(RuntimeError, field):
                    entry[field] = value
                    self.validate()
            entry[field] = 0

    def test_missing_frames(self):
        self.trace["frames"].clear()
        with self.assertRaisesRegex(RuntimeError, "frame"):
            self.validate()

    def test_restored_idle_rejects_stale_score_and_generation(self):
        frame = self.trace["frames"][-2]
        for field, value in (("score", 10), ("generation", 1)):
            old = frame[field]
            with self.subTest(field=field), self.assertRaisesRegex(RuntimeError, "A_restored_tick1_idle"):
                frame[field] = value
                self.validate()
            frame[field] = old

    def test_replayed_touch_cannot_replace_b_touch(self):
        self.trace["touches"][1] = self.trace["touches"][0]
        with self.assertRaisesRegex(RuntimeError, "touch"):
            self.validate()


if __name__ == "__main__":
    unittest.main()
