"""Regression tests for the local REF runner."""

from contextlib import redirect_stderr, redirect_stdout
from io import StringIO
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import check
import prepare_cards


class CheckTests(unittest.TestCase):
    def test_trial_groups_are_public_offline_tests_only(self):
        names = [name for name in check.GROUPS if name.startswith("trial-")]
        self.assertEqual(set(names), {"trial-actions", "trial-tools", "trial-loop", "trial-proof"})
        declared = []
        for name in names:
            path, *modules = check.GROUPS[name]
            self.assertEqual(path, "acceptance/trials")
            declared.extend(modules)
        self.assertCountEqual(declared, [
            "test_files", "test_tools", "test_model", "test_preflight", "test_assets", "test_runtime",
            "test_visuals", "test_loop", "test_samples", "test_schedule", "test_study", "test_audit",
            "test_results", "test_meter", "test_public_demo",
        ])
        self.assertTrue(all((check.HERE / "acceptance/trials" / (m + ".py")).is_file() for m in declared))
        self.assertFalse(set(names) & check.REPLAYS.keys())

    def test_lab_uses_public_code_recording_only_when_requested(self):
        self.assertIn("lab-guards", check.GROUPS)
        self.assertNotIn("lab-exercise", check.GROUPS)
        self.assertEqual(check.REQUIRES["lab-exercise"], ("code",))
        self.assertEqual(set(check.test_paths("lab-guards")), {"test_package", "test_review.Controls"})
        self.assertEqual(check.test_paths("lab-exercise"),
                         {"test_review.Recorded": check.HERE / "consumer/lab/test_review.py"})
        selected = [name for name, kinds in check.REQUIRES.items() if set(kinds) <= {"code"}]
        self.assertCountEqual(selected, ["lab-exercise", "code"])

    def test_prepare_only_in_new_external_folder(self):
        with tempfile.TemporaryDirectory() as tmp:
            new = Path(tmp) / "missing"
            with self.assertRaises(ValueError):
                prepare_cards.prepare(Path(tmp))
            with self.assertRaises(ValueError):
                prepare_cards.prepare(check.ROOT / "in-tree")
            with self.assertRaises(FileNotFoundError):
                prepare_cards.prepare(new, str(new / "dotnet"))
            with redirect_stderr(StringIO()), self.assertRaises(SystemExit):
                check.main(["--group", "data", "--types", tmp, "--prepare-cards", "--out", str(new)])
            self.assertFalse(new.exists())

    def test_failed_preparation_stops_before_tests(self):
        with tempfile.TemporaryDirectory() as tmp, redirect_stderr(StringIO()):
            new = Path(tmp) / "output"
            with patch.object(prepare_cards, "prepare", side_effect=ValueError("different catalog")), \
                 patch.object(check, "execute") as run, self.assertRaises(SystemExit):
                check.main(["--all", "--prepare-cards", "--out", str(new)])
            run.assert_not_called()
            self.assertFalse((new / "summary.json").exists())

    def test_empty_or_skipped_work_does_not_pass(self):
        report = dict(name="alpha", ran=1, failures=0, errors=0,
                      unexpectedSuccesses=0, skipped=0, expectedFailures=0)
        for status, changes in (
            ("passed", {}), ("incomplete", {"ran": 0}), ("incomplete", {"skipped": 1}),
            ("failed", {"failures": 1}), ("failed", {"errors": 1}), ("failed", {"name": "beta"}),
            ("failed", {"unexpectedSuccesses": 1}), ("incomplete", {"expectedFailures": 1}),
            ("incomplete", {"changedTests": ["test_check.py"]}),
        ):
            with self.subTest(changes=changes):
                self.assertEqual(check.evaluate("alpha", 0, report | changes), status)
        self.assertEqual(check.evaluate("alpha", 5, report), "failed")
        self.assertEqual(check.evaluate("alpha", 0, {}), "failed")

    def test_intervals_measure_between_frames_and_match_delayed_gpu_polls(self):
        from frame_intervals import FIELDS, FRAME, STAMP_FIELDS, STAMP, scan

        def frame(begin, end):
            values = {"beginQpc": begin, "endQpc": end}
            return FRAME.pack(*(values.get(k, 0) for k in FIELDS))

        stamp = STAMP.pack(*(26 if k == "pollQpc" else 0 for k in STAMP_FIELDS))
        data = frame(10, 13) + frame(23, 28) + frame(140, 159)
        result = scan(data, 2 * stamp, 10000, block=STAMP.size)
        self.assertEqual(result["maxStartIntervalTicks"], 117)
        self.assertEqual(result["outsideTicks"], 122)
        self.assertEqual(result["maxGapAfter"], 2)
        # Exactly 1ms is excluded. Both results arrived in the next poll.
        self.assertEqual(result["gapsOverOneMs"], [
            dict(afterTick=2, gapTicks=112, frameBlock=True, stampBlock=True)])
        plain = scan(data, b"", 10000, block=2 * FRAME.size)
        self.assertEqual(plain["gapsOverOneMs"], [
            dict(afterTick=2, gapTicks=112, frameBlock=False, stampBlock=False)])
        for raw, timing, hz in ((data[:-1], stamp, 10000), (data, stamp[:-1], 10000),
                                (data, b"", False), (data + frame(152, 160), b"", 10000)):
            with self.assertRaises(ValueError):
                scan(raw, timing, hz)

    def test_reject_invalid_output_and_duplicate_groups(self):
        with tempfile.TemporaryDirectory() as tmp:
            for args in (["--all"], ["--all", "--out", tmp],
                         ["--group", "mixed", "--out", str(check.HERE / "in-tree")],
                         ["--group", "direct", "--group", "direct", "--out", str(Path(tmp) / "x")]):
                with self.subTest(args=args), redirect_stderr(StringIO()), self.assertRaises(SystemExit):
                    check.main(args)
            self.assertEqual(list(Path(tmp).iterdir()), [])

    def test_select_replay_from_explicit_pins(self):
        self.assertFalse(set(check.GROUPS) & check.REPLAYS.keys())
        self.assertEqual(check.REQUIRES.keys(), check.REPLAYS.keys())
        with tempfile.TemporaryDirectory() as tmp, redirect_stdout(StringIO()):
            root = Path(tmp) / "session"
            root.mkdir()
            report = root / "summary.json"
            report.write_bytes(b"{}")
            pin = check.fingerprint(report)
            out = Path(tmp) / "other"
            args = ["--replay", "pair", str(root), pin.upper(), "--out", str(out)]
            with patch.object(check, "execute", return_value={
                "status": "passed", "seconds": 0.01, "result": {"ran": 1}
            }) as run:
                self.assertEqual(check.main(args), 0)
            data = json.loads((out / "summary.json").read_bytes())
            self.assertEqual(data["recordings"], {"pair": {
                "path": str(root.resolve()), "file": "summary.json", "sha256": pin, "stable": True}})
            self.assertEqual([item.args[0] for item in run.call_args_list], ["pair", "intent-source"])
            self.assertEqual(data["scope"], "offline recording replay")

    def test_wrong_missing_duplicate_or_overlapping_recording(self):
        with tempfile.TemporaryDirectory() as tmp, redirect_stderr(StringIO()):
            root = Path(tmp) / "session"
            root.mkdir()
            report = root / "summary.json"
            report.write_bytes(b"{}")
            pin = check.fingerprint(report)
            out = Path(tmp) / "replay"
            for kind, path, checksum, target, extra in (
                ("unknown", root, pin, out, []), ("pair", root, "0" * 64, out, []),
                ("pair", root, pin, root / "new", []), ("live", root, pin, out, []),
                ("pair", out, pin, out, []),
                ("pair", root, pin, out, ["--replay", "pair", str(root), pin]),
            ):
                with self.subTest(kind=kind), self.assertRaises(SystemExit):
                    check.main(["--replay", kind, str(path), checksum, *extra, "--out", str(target)])
                self.assertFalse(target.exists())

    def test_platform_arguments_pin_the_actual_entry_record(self):
        with tempfile.TemporaryDirectory() as tmp, redirect_stderr(StringIO()):
            root = Path(tmp) / "recording"
            root.mkdir()
            out = Path(tmp) / "new"
            (root / "summary.json").write_bytes(b"{}")
            pin = check.fingerprint(root / "summary.json")
            first = Path(tmp) / "initial"
            first.mkdir()
            (first / "events.jsonl").write_bytes(b"original browser run")
            initial = ("activation", first, check.fingerprint(first / "events.jsonl"))
            for kind, filename in (("win", "result.json"), ("ioshost", "result.json"),
                                   ("apk", "build.json"), ("web", "events.jsonl"),
                                   ("activation", "events.jsonl"), ("repeat", "events.jsonl"),
                                   ("cache", "events.jsonl"), ("shell", "build.json")):
                with self.subTest(kind=kind):
                    # Both repeat and cache are independently pinned and require the first signed site.
                    originals = [initial] if kind in ("repeat", "cache") else []
                    with self.assertRaisesRegex(ValueError, f"wrong {kind} {filename} digest"):
                        check.archives_for([*originals, (kind, root, pin)], out)
                    (root / filename).write_bytes(kind.encode())
                    good = check.fingerprint(root / filename)
                    records = [*originals, (kind, root, good)]
                    record = check.archives_for(records, out)[kind]
                    self.assertEqual((record["file"], record["sha256"]), (filename, good))
                    with self.assertRaisesRegex(ValueError, "incomplete recording set for live"):
                        check.archives_for([*records, ("live", root, pin)], out)
            self.assertFalse(out.exists())

    def test_updated_capture_invalidates_replay(self):
        with tempfile.TemporaryDirectory() as tmp, redirect_stdout(StringIO()), redirect_stderr(StringIO()):
            root = Path(tmp) / "session"
            root.mkdir()
            report = root / "summary.json"
            report.write_bytes(b"{}")
            out = Path(tmp) / "other"
            pin = check.fingerprint(report)

            def change_report(name, target, types, *, archives):
                self.assertEqual(archives["pair"]["sha256"], pin)
                report.write_bytes(b"[]")
                return {"status": "passed", "seconds": 0.01, "result": {"ran": 1}}

            with patch.object(check, "execute", side_effect=change_report):
                self.assertEqual(check.main(["--replay", "pair", str(root), pin, "--out", str(out)]), 2)
            data = json.loads((out / "summary.json").read_bytes())
            self.assertEqual(data["recordings"]["pair"]["sha256"], pin)
            self.assertFalse(data["recordings"]["pair"]["stable"])

    def test_linked_recording_requires_its_original_artifact(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            out = root / "out"
            for linked, source in (("phone", "apk"), ("webview", "web"), ("boundary", "pair"),
                                   ("contrast", "intent"), ("repeat", "activation"), ("live", "frame"),
                                   ("cache", "activation"), ("fxbase", "fx")):
                with self.subTest(linked=linked):
                    args = []
                    for kind in (linked, source):
                        folder = root / f"{linked}-{kind}"
                        folder.mkdir()
                        entry = folder / check.RECORDS[kind]
                        entry.write_bytes(kind.encode())
                        args.append((kind, folder, check.fingerprint(entry)))
                    with self.assertRaisesRegex(ValueError, "incomplete recording"):
                        check.archives_for(args[:1], out)
                    self.assertEqual(set(check.archives_for(args, out)), {linked, source})
                    self.assertEqual(check.archives_for(args, out), check.archives_for(args[::-1], out))
                    for position in (0, 1):
                        kind, path, _ = args[position]
                        swapped = args.copy()
                        swapped[position] = (kind, path, args[1 - position][2])
                        with self.assertRaisesRegex(ValueError, f"wrong {kind} "):
                            check.archives_for(swapped, out)

    def test_order_comparison_rejects_unrelated_menu_in_each_check(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            out = root / "out"
            out.mkdir()
            archives = {}
            for kind, body in (("intent", {"mode": "scripted"}), ("contrast", {"source": "0" * 64})):
                path = root / kind
                path.mkdir()
                entry = path / "summary.json"
                entry.write_text(json.dumps(body), encoding="utf-8")
                archives[kind] = {"path": str(path), "sha256": check.fingerprint(entry)}

            group = check.execute("contrast", out, archives=archives)
            self.assertEqual(group["status"], "failed")
            result = group["result"]
            self.assertEqual((result["ran"], result["failures"], result["errors"], result["skipped"]),
                             (2, 2, 0, 0))
            self.assertIn("order comparison must use the original menu recording",
                          (out / group["log"]).read_text(encoding="utf-8"))
            for row in archives.values():
                self.assertEqual(check.fingerprint(Path(row["path"]) / "summary.json"), row["sha256"])

    def test_reopen_replays_reject_unrelated_builds_and_initial_frames(self):
        # Only the linking groups are under test here. Real captures also have
        # their own complete inventory, image, timing and semantic checks.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            app = {"app/Counter.dll": "a", "runtime/dotnet.exe": "b", "project/types.json": "c"}
            files = {"source/app/Counter.dll": "a", "source/runtime/dotnet.exe": "b",
                     "play/project/types.json": "c", "play/evidence/initial.rgba": "first"}
            archives = {}

            def record(kind, **row):
                path = root / kind
                path.mkdir(exist_ok=True)
                entry = path / "summary.json"
                entry.write_text(json.dumps(row), encoding="utf-8")
                archives[kind] = {"path": str(path), "sha256": check.fingerprint(entry)}

            def verify(kind, expected):
                name = "reopen-" + kind
                out = root / (kind + "-" + expected)
                out.mkdir()
                result = check.execute(name, out, None, archives=archives)
                self.assertEqual(result["status"], expected)
                self.assertEqual(result["result"]["errors"], 0)

            record("kit", buildPin="new", offline={"files": app})
            opened = {"StarlightShop/" + k: v for k, v in app.items()}
            record("reopen", kitPin=archives["kit"]["sha256"], buildPin="new",
                   files=opened | {"evidence/initial.rgba": "first"})
            record("flow", buildPin="new", files=files)
            nested = {"regression/" + k: v for k, v in files.items()}
            record("interaction", buildPin="new", files=nested)
            for kind in ("kit", "flow", "interaction"):
                verify(kind, "passed")
            record("kit", buildPin="new", offline={"files": app}, different=True)
            record("flow", buildPin="old", files=files)
            record("interaction", buildPin="new", files=nested | {"regression/play/evidence/initial.rgba": "other"})
            for kind in ("kit", "flow", "interaction"):
                verify(kind, "failed")

    def test_digest_alone_cannot_validate_frames_or_approval(self):
        with tempfile.TemporaryDirectory() as tmp, redirect_stdout(StringIO()):
            archive = Path(tmp) / "incomplete"
            archive.mkdir()
            report = archive / "summary.json"
            report.write_bytes(b'{"passed":true}')
            pin = check.fingerprint(report)
            for kind in ("merge", "composite", "ui", "fx", "flow", "interaction", "kit", "intent", "revise",
                         "allocation", "reopen", "code"):
                with self.subTest(kind=kind):
                    out = Path(tmp) / kind
                    result = check.main(["--replay", kind, str(archive), pin, "--out", str(out)])
                    self.assertEqual(result, 1)
                    data = json.loads((out / "summary.json").read_bytes())
                    self.assertEqual(data["groups"][0]["status"], "failed")
                    self.assertGreater(data["groups"][0]["result"]["ran"], 0)
                    if kind == "code":
                        # Both consumers must reject the false claim even if the order changes.
                        groups = {item["group"]: item for item in data["groups"]}
                        self.assertEqual(set(groups), {"code", "lab-exercise"})
                        for item in groups.values():
                            self.assertEqual(item["status"], "failed")
                            self.assertGreater(item["result"]["ran"], 0)
                            self.assertEqual(item["result"]["skipped"], 0)
                        lab = groups["lab-exercise"]["result"]
                        self.assertEqual(lab["errors"], 0)
                        self.assertEqual(lab["failures"], lab["ran"])
                    self.assertTrue(data["recordings"][kind]["stable"])
                    self.assertEqual(list(archive.iterdir()), [report])

    def test_replay_and_local_tests_do_not_share_an_unqualified_check_module(self):
        groups = ("checks", "preview-controls")
        plan = check.plan_inputs(groups)
        self.assertEqual(set(plan), {
            "tests/refactor/check.py", "tests/refactor/test_check.py",
            "tests/refactor/consumer/preview/test_check.py",
        })
        self.assertEqual(check.test_drift(plan, []), [])
        # A different test was used in a child, then put back before the end.
        changed = "tests/refactor/consumer/preview/test_check.py"
        result = {"inputs": [{"path": changed, "sha256": "a" * 64}]}
        self.assertEqual(check.test_drift(plan, [{"result": result}]), [changed])

    def test_change_between_groups_invalidates_the_full_run(self):
        with tempfile.TemporaryDirectory() as tmp, redirect_stdout(StringIO()), redirect_stderr(StringIO()):
            root = Path(tmp).resolve() / "repo"
            root.mkdir()
            out, parent, child = root.parent / "out", root / "check.py", root / "test_check.py"
            parent.write_bytes(b"parent")
            child.write_bytes(b"before")

            def other_writer(name, target, catalog):
                child.write_bytes(b"after")
                return {"status": "passed", "seconds": 0.01, "result": {"ran": 1}}

            with patch.object(check, "ROOT", root), patch.object(check, "HERE", root), \
                 patch.object(check, "__file__", str(parent)), patch.object(check, "execute", other_writer):
                self.assertEqual(check.main(["--group", "checks", "--out", str(out)]), 2)
            data = json.loads((out / "summary.json").read_bytes())
            self.assertEqual(data["changedTests"], ["test_check.py"])
            self.assertNotEqual(data["plannedTests"]["test_check.py"], check.fingerprint(child))

    def test_same_module_name_in_two_directories(self):
        with tempfile.TemporaryDirectory() as tmp, redirect_stdout(StringIO()):
            out = Path(tmp) / "两次 链接"
            self.assertEqual(check.main(["--group", "direct", "--group", "mixed", "--out", str(out)]), 0)
            data = json.loads((out / "summary.json").read_text(encoding="utf-8"))
            paths = [item["result"]["inputs"][0]["path"] for item in data["groups"]]
            self.assertEqual(paths, ["tests/refactor/native/test_link_audit.py",
                                     "tests/refactor/native/mixed/test_link_audit.py"])
            for row in data["groups"]:
                self.assertIn("test_link_audit", (out / row["log"]).read_text(encoding="utf-8"))

    def test_continue_after_failure(self):
        with tempfile.TemporaryDirectory() as tmp, redirect_stdout(StringIO()):
            out = Path(tmp) / "new"
            rows = [{"status": state, "seconds": 0.01, "result": {}} for state in ("failed", "incomplete")]
            with patch.object(check, "execute", side_effect=rows) as execute:
                self.assertEqual(check.main(["--group", "types", "--group", "checks", "--out", str(out)]), 1)
            self.assertEqual(execute.call_count, 2)
            self.assertEqual(json.loads((out / "summary.json").read_text("utf-8"))["groups"], rows)

    def test_catalog_change_makes_results_incomplete(self):
        with tempfile.TemporaryDirectory() as tmp, redirect_stdout(StringIO()), redirect_stderr(StringIO()):
            out = Path(tmp) / "test-run"
            types = Path(tmp) / "types.json"
            args = ["--group", "data", "--types", str(types), "--out", str(out)]
            with self.assertRaises(SystemExit):
                check.main(args)
            self.assertFalse(out.exists())
            types.write_bytes(b"{}")
            original = check.fingerprint(types)

            def change_catalog(name, target, path):
                self.assertEqual(path, types.resolve())
                types.write_bytes(b"[]")
                return {"status": "passed", "seconds": 0.01, "result": {"ran": 1}}

            with patch.object(check, "execute", side_effect=change_catalog):
                self.assertEqual(check.main(args), 2)
            report = json.loads((out / "summary.json").read_text("utf-8"))
            self.assertEqual(report["typeCatalog"]["sha256"], original)
            self.assertFalse(report["typeCatalog"]["stable"])


if __name__ == "__main__":
    unittest.main()
