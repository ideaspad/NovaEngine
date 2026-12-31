"""Offline placement checks. No displays, model calls, approval or disk commits."""
from hashlib import sha256
from importlib.util import module_from_spec, spec_from_file_location
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
from types import SimpleNamespace


def load():
    spec = spec_from_file_location("placement_live", Path(__file__).with_name("live.py"))
    module = module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


live = load()


def menu(token="observed"):
    return [dict(id=token, address={"placements": ["16", "4"]}, point=[200, 258], current=1.0)]


class PlacementLog(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()

    def choices(self):
        return json.loads((self.root / "choices.json").read_bytes())

    def steps(self):
        return [json.loads(line) for line in (self.root / "steps.jsonl").read_bytes().splitlines()]

    def test_dynamic_import_preserves_launcher_and_paths(self):
        before, launcher = sys.path.copy(), sys.modules.get("run")
        module = load()
        self.assertEqual(sys.path, before)
        self.assertIs(sys.modules.get("run"), launcher)
        self.assertEqual(Path(module.host.__file__).resolve(), live.EDITS / "merge_live.py")
        self.assertEqual(Path(module.verify_merge.__file__).resolve(), live.EDITS / "verify_merge.py")

    def test_host_clock_requires_the_native_interval_before_opening(self):
        build = self.root / "build"
        build.mkdir()
        (build / "report.json").write_bytes(b"{}")
        types = build / "types.json"
        types.write_bytes(b"{}")
        # Hardware ticks 30 and 32 at 10 MHz enclose [3000, 3200] ns.
        for stamp in (2999, 3000, 3141, 3200, 3201):
            ticks = iter([30, 32])
            counters = {"QueryPerformanceFrequency": lambda: 10_000_000,
                        "QueryPerformanceCounter": ticks.__next__}
            clock = SimpleNamespace(perf_counter_ns=lambda: stamp)
            with (self.subTest(stamp=stamp), patch.object(live, "time", clock),
                  patch.object(live.pair.drive, "counter", counters.__getitem__)):
                if 3000 <= stamp <= 3200:
                    live._check_host_clock()
                else:
                    out = self.root / str(stamp)
                    with (patch.object(live.host.current, "host"), patch.object(live, "_case") as trial,
                          self.assertRaisesRegex(ValueError, "outside the host QPC interval")):
                        live.run(build, "0" * 64, types, out, self.fail)
                    trial.assert_not_called()
                    self.assertFalse((out / "merge").exists())
                    self.assertEqual((out / "steps.jsonl").read_bytes(), b"")

    def test_record_exact_counts_and_reject_a_tie_or_reversal(self):
        for last in (499, 500, 501):
            folder = self.root / str(last)
            folder.mkdir()
            clock = SimpleNamespace(perf_counter_ns=iter([500, last]).__next__)
            log = live._Log(folder, lambda _: dict(action="propose", id="observed", value=0.5))
            with self.subTest(last=last), patch.object(live, "time", clock):
                if last > 500:
                    self.assertEqual(log.select(menu())["action"], "propose")
                else:
                    with self.assertRaisesRegex(ValueError, "unordered step log"):
                        log.select(menu())
                # Rejected readings remain inspectable, not silently adjusted.
                steps = [json.loads(line) for line in log.steps.read_bytes().splitlines()]
                self.assertEqual([s["time_ns"] for s in steps], [500, last])

    def test_no_replacement_or_shared_state(self):
        calls = []
        wrong = dict(action="propose", id="old", value=0.3)

        def choose(items):
            calls.append(items[0]["id"])
            items[0]["address"]["placements"].reverse()
            return wrong

        record = live._Log(self.root, choose)
        record.case = "normal"
        items = menu()
        answer = record.select(items)
        self.assertEqual(calls, ["observed"])
        self.assertEqual(items, menu())
        self.assertEqual(answer, wrong)
        self.assertIsNot(answer, wrong)
        wrong.clear()
        self.assertEqual(self.choices(), [dict(case="normal", items=menu(), decision=answer)])
        steps = self.steps()
        self.assertEqual([row["step"] for row in steps], ["menu", "decision"])
        self.assertEqual([row["pin"] for row in steps], [live.host._pin(items), live.host._pin(answer)])
        self.assertLessEqual(steps[0]["time_ns"], steps[1]["time_ns"])
        self.assertTrue(all(row.keys() == {"case", "step", "pin", "time_ns"} for row in steps))
        self.assertEqual(record.pins(), {
            "choicesPin": sha256((self.root / "choices.json").read_bytes()).hexdigest(),
            "stepsPin": sha256((self.root / "steps.jsonl").read_bytes()).hexdigest(),
        })

    def test_decline_and_blocked_are_recorded_without_fallback(self):
        for stop in ("decline", "blocked"):
            with self.subTest(stop=stop):
                folder = self.root / stop
                folder.mkdir()
                log = live._Log(folder, lambda items: dict(action=stop))
                log.case = "normal"
                with self.assertRaisesRegex(ValueError, stop):
                    log.select(menu())
                self.assertEqual(json.loads((folder / "choices.json").read_bytes()),
                                 [dict(case="normal", items=menu(), decision=dict(action=stop))])
                self.assertEqual(len((folder / "steps.jsonl").read_bytes().splitlines()), 2)
                self.assertFalse((folder / "merge").exists())

    def test_timeout_leaves_prior_decisions_and_observed_menu(self):
        def choose(items):
            self.assertEqual(self.choices()[-1]["items"], items)
            if items[0]["id"] == "next":
                raise TimeoutError("selector timed out")
            return dict(action="propose", id=items[0]["id"], value=0.5)

        log = live._Log(self.root, choose)
        log.case = "normal"
        first = log.select(menu())
        log.case = "reordered/conflict"
        with self.assertRaisesRegex(TimeoutError, "selector timed out"):
            log.select(menu("next"))
        self.assertEqual(self.choices(), [
            dict(case="normal", items=menu(), decision=first),
            dict(case="reordered/conflict", items=menu("next"), decision=None),
        ])
        self.assertEqual([item["step"] for item in self.steps()], ["menu", "decision", "menu"])

    def test_invalid_json_leaves_no_invented_decision(self):
        log = live._Log(self.root, lambda items: dict(action="propose", id="known", value=float("nan")))
        with self.assertRaises(ValueError):
            log.select(menu())
        self.assertIsNone(self.choices()[0]["decision"])
        self.assertEqual([item["step"] for item in self.steps()], ["menu"])

    def test_changed_records_are_not_sealed(self):
        for filename in ("choices.json", "steps.jsonl"):
            with self.subTest(filename=filename):
                folder = self.root / filename
                folder.mkdir()
                log = live._Log(folder, lambda items: dict(action="blocked"))
                (folder / filename).write_bytes(b"changed")
                with self.assertRaisesRegex(ValueError, "changed placement record"):
                    log.pins()

    @unittest.skipUnless(os.name == "nt", "RFEDIT-03 requires Windows")
    def test_wrong_host_pin_fails_before_choice_and_keeps_evidence(self):
        build, out = self.root / "build", self.root / "out"
        build.mkdir()
        (build / "report.json").write_bytes(b"{}")
        types = build / "types.json"
        types.write_bytes(b"{}")
        with self.assertRaisesRegex(ValueError, "unexpected build report"):
            live.run(build, "0" * 64, types, out, self.fail)
        reason = json.loads((out / "failure.json").read_bytes())
        self.assertEqual(reason["stage"], "preflight")
        self.assertEqual(reason["reason"], "unexpected build report")
        self.assertEqual((out / "choices.json").read_bytes(), b"[]\n")
        self.assertEqual((out / "steps.jsonl").read_bytes(), b"")
        self.assertFalse((out / "merge").exists())
        with self.assertRaisesRegex(ValueError, "new external output"):
            live.run(build, "0" * 64, types, out, self.fail)
        self.assertEqual(reason, json.loads((out / "failure.json").read_bytes()))

    def test_rejects_wrong_project_before_registering(self):
        log = live._Log(self.root, self.fail)
        root = self.root / "merge/normal"
        with self.assertRaisesRegex(ValueError, "wrong test copy"):
            live._trial(None, "", root, self.root, log)
        self.assertFalse(root.exists())

    def test_empty_log_cannot_substitute_for_verified_merge(self):
        live._Log(self.root, self.fail)
        pin = live.pair._write(self.root / "summary.json", dict(task=live.host.TASK, cases={}))
        with self.assertRaisesRegex(ValueError, "unexpected run inventory"):
            live.verify_merge.verify(self.root, pin=pin)


if __name__ == "__main__":
    unittest.main()
