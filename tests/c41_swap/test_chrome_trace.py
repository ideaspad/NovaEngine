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

    def test_top_level_invariants_reject_reloads_instances_errors_and_leaks(self):
        cases = [
            ("pageLoadCount", 0, "pageLoadCount"),
            ("pageLoadCount", 2, "pageLoadCount"),
            ("instances", 0, "instances"),
            ("instances", 2, "instances"),
            ("errors", ["GL_INVALID_OPERATION"], "GL errors"),
            ("uiLiveGeometries", 1, "geometry leak"),
            ("uiLiveGeometries", -1, "geometry leak"),
            ("leaks", 1, "Foundation/GL leak"),
        ]
        for field, bad_val, pattern in cases:
            with self.subTest(field=field, bad_val=bad_val):
                orig = self.trace[field]
                self.trace[field] = bad_val
                try:
                    with self.assertRaisesRegex(RuntimeError, pattern):
                        self.validate()
                finally:
                    self.trace[field] = orig

    def test_requests_reject_denied_and_das_source_fetches(self):
        req_file = self.root / "chrome_run/requests.txt"
        orig = req_file.read_text(encoding="utf8")
        for extra_line, pattern in (
            ("secret.bin\tdenied", "Denied HTTP request"),
            ("game_b.das\tbundle", r"\.das source fetch"),
            ("A.das\tsealed", r"\.das source fetch"),
        ):
            with self.subTest(extra=extra_line):
                req_file.write_text(orig + "\n" + extra_line + "\n", encoding="utf8")
                with self.assertRaisesRegex(RuntimeError, pattern):
                    self.validate()
        req_file.write_text(orig, encoding="utf8")

    def test_requests_reject_missing_or_duplicate_required_assets(self):
        req_file = self.root / "chrome_run/requests.txt"
        orig_lines = req_file.read_text(encoding="utf8").splitlines()

        # Removing any required file (once-only, A.nvprog, B.nvprog, or negative fixture) must fail.
        for name in (
            "index.html",
            "swap_driver.js",
            "host_bridge.js",
            "C41.js",
            "C41.wasm",
            "A.nvprog",
            "B.nvprog",
            "B_bad_envelope.nvprog",
            "B_bad_magic.nvprog",
            "B_bad_binding.nvprog",
            "B_altered_modhash.nvprog",
        ):
            with self.subTest(removed=name):
                removed_once = list(orig_lines)
                idx = next(i for i, line in enumerate(removed_once) if line.startswith(name + "\t"))
                removed_once.pop(idx)
                req_file.write_text("\n".join(removed_once), encoding="utf8")
                with self.assertRaisesRegex(RuntimeError, name.replace(".", r"\.")):
                    self.validate()

        # Duplicating C41.wasm, A.nvprog (3rd fetch), or B.nvprog must fail.
        for extra_line, name in (
            ("C41.wasm\tsealed", "C41.wasm"),
            ("A.nvprog\tsealed", "A.nvprog"),
            ("B.nvprog\tbundle", "B.nvprog"),
            ("B_bad_magic.nvprog\tbundle", "B_bad_magic.nvprog"),
        ):
            with self.subTest(duplicated=name):
                req_file.write_text("\n".join(orig_lines + [extra_line]), encoding="utf8")
                with self.assertRaisesRegex(RuntimeError, name.replace(".", r"\.")):
                    self.validate()

        req_file.write_text("\n".join(orig_lines), encoding="utf8")

    def test_requests_malformed_lines_and_blank_line_tolerance(self):
        req_file = self.root / "chrome_run/requests.txt"
        orig = req_file.read_text(encoding="utf8")

        # Blank lines in requests.txt should be skipped cleanly.
        req_file.write_text("\n" + orig + "\n\n", encoding="utf8")
        self.assertEqual(self.validate()["frameCount"], 13)

        # Malformed tab columns fail cleanly instead of silently passing.
        for bad_line in ("malformed_no_tab", "a.wasm\tsealed\textra_col"):
            with self.subTest(bad_line=bad_line):
                req_file.write_text(orig + "\n" + bad_line + "\n", encoding="utf8")
                with self.assertRaises(ValueError):
                    self.validate()

        req_file.unlink()
        with self.assertRaises(FileNotFoundError):
            self.validate()
        req_file.write_text(orig, encoding="utf8")

    def test_loads_reject_wrong_rc_order_or_length(self):
        orig_loads = [dict(item) for item in self.trace["loads"]]

        # Negative fixtures returning 0 or wrong error code must fail.
        for idx, bad_rc in ((1, 0), (1, -60), (2, -66), (3, 0), (4, -65), (5, -67)):
            with self.subTest(idx=idx, bad_rc=bad_rc):
                self.trace["loads"] = [dict(item) for item in orig_loads]
                self.trace["loads"][idx]["rc"] = bad_rc
                with self.assertRaisesRegex(RuntimeError, "Unexpected load sequence"):
                    self.validate()

        # Swapped load order or truncated/extra load entries must fail.
        swapped = [dict(item) for item in orig_loads]
        swapped[5], swapped[6] = swapped[6], swapped[5]
        for bad_loads in (swapped, orig_loads[:-1], orig_loads + [orig_loads[-1]]):
            with self.subTest(count=len(bad_loads)):
                self.trace["loads"] = bad_loads
                with self.assertRaisesRegex(RuntimeError, "Unexpected load sequence"):
                    self.validate()
        self.trace["loads"] = orig_loads

    def test_frames_reject_booleans_reordering_wrong_program_and_bad_scores(self):
        orig_frames = [dict(f) for f in self.trace["frames"]]

        # Non-list or wrong-length frames.
        for bad in (None, {}, orig_frames[:-1], orig_frames + [dict(orig_frames[-1])]):
            with self.subTest(bad_type=type(bad).__name__, bad_len=len(bad) if isinstance(bad, list) else -1):
                self.trace["frames"] = bad
                with self.assertRaisesRegex(RuntimeError, "Expected 13 swap frames"):
                    self.validate()

        # Booleans masquerading as ints in generation, tick, or score must be rejected.
        self.trace["frames"] = [dict(f) for f in orig_frames]
        for idx, field, bad_val in ((0, "generation", True), (0, "tick", False), (0, "score", False)):
            with self.subTest(field=field, bad_val=bad_val):
                old = self.trace["frames"][idx][field]
                self.trace["frames"][idx][field] = bad_val
                with self.assertRaisesRegex(RuntimeError, "Expected frame"):
                    self.validate()
                self.trace["frames"][idx][field] = old

        # Wrong program tag, score drift on B burst, or swapped frame order.
        self.trace["frames"][4]["program"] = "A"
        with self.assertRaisesRegex(RuntimeError, "B_initial"):
            self.validate()
        self.trace["frames"][4]["program"] = "B"

        self.trace["frames"][7]["score"] = 141
        with self.assertRaisesRegex(RuntimeError, "B_tick3_burst"):
            self.validate()
        self.trace["frames"][7]["score"] = 140

        self.trace["frames"][5], self.trace["frames"][6] = self.trace["frames"][6], self.trace["frames"][5]
        with self.assertRaisesRegex(RuntimeError, "Expected frame"):
            self.validate()
        self.trace["frames"] = orig_frames

    def test_touches_reject_untrusted_wrong_kind_missed_or_duplicate(self):
        orig_touches = [dict(t) for t in self.trace["touches"]]
        for field, bad_val in (("trusted", False), ("trusted", 1), ("kind", "mouse"), ("hit", 0), ("duplicate", 1)):
            with self.subTest(field=field, bad_val=bad_val):
                self.trace["touches"] = [dict(t) for t in orig_touches]
                self.trace["touches"][1][field] = bad_val
                with self.assertRaisesRegex(RuntimeError, "Invalid touch record"):
                    self.validate()

        for bad_list in (orig_touches[:-1], orig_touches + [dict(orig_touches[-1])]):
            with self.subTest(count=len(bad_list)):
                self.trace["touches"] = bad_list
                with self.assertRaisesRegex(RuntimeError, "Unexpected touch sequence"):
                    self.validate()
        self.trace["touches"] = orig_touches

    def test_screenshots_reject_missing_empty_and_undersized_boundary(self):
        run = self.root / "chrome_run"
        for png in ("a_initial.png", "a_after_touch.png", "b_initial.png", "b_active.png", "a_restored.png"):
            path = run / png
            orig = path.read_bytes()
            with self.subTest(png=png):
                path.unlink()
                with self.assertRaisesRegex(RuntimeError, f"Missing/empty screenshot {png}"):
                    self.validate()
                path.write_bytes(b"")
                with self.assertRaisesRegex(RuntimeError, f"Missing/empty screenshot {png}"):
                    self.validate()
                # Exact <= 1000 byte boundary must fail, 1001 bytes must pass.
                path.write_bytes(bytes(1000))
                with self.assertRaisesRegex(RuntimeError, f"Missing/empty screenshot {png}"):
                    self.validate()
                path.write_bytes(orig)

    def test_missing_top_level_trace_keys_fail_cleanly(self):
        with self.assertRaises(KeyError):
            validate_chrome_trace(self.root, {})
        for key in ("pageLoadCount", "instances", "errors", "loads", "touches"):
            with self.subTest(missing=key):
                saved = self.trace.pop(key)
                try:
                    with self.assertRaises(KeyError):
                        self.validate()
                finally:
                    self.trace[key] = saved


if __name__ == "__main__":
    unittest.main()
