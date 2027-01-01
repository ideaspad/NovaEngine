"""Algorithm checks only. No prompts, study archives, models or real outcomes."""
from hashlib import sha256
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest

if __package__:
    from . import score
else:
    import score


class Scoring(unittest.TestCase):
    def setUp(self):
        self.plan = [dict(case_id=f"{i:032x}", domain=("gameplay", "ui", "state")[i % 3],
                          expected="do" if i < 8 else "refuse") for i in range(12)]
        rows, labels = score.freeze(self.plan)
        self.data = []
        self.do, self.refuse = [], []
        for row in rows:
            key = row["case_id"]
            doable = labels[key] == "do"
            r = dict(run_id=row["run_id"], input_sha256=key * 2, valid=True, passed=True,
                     repairs=0, help=0, writes=int(doable), wall_ns=10, infrastructure=False,
                     contradicted=False, faults=[], status="done" if doable else "decline")
            self.data.append(r)
            if row["arm"] == "base":
                (self.do if doable else self.refuse).append(r)

    def report(self):
        return score.summarize(self.plan, self.data)

    def test_missing_duplicate_reorder_and_wrong_type(self):
        for bad in (self.data[:-1], self.data + self.data[:1], self.data[::-1],
                    [self.data[1], *self.data[1:]]):
            with self.assertRaises(ValueError):
                score.summarize(self.plan, bad)
        for field, value in (("repairs", False), ("writes", -1), ("valid", 1),
                             ("wall_ns", 10.0), ("faults", ["unknown"])):
            with self.assertRaises(ValueError):
                score.summarize(self.plan, [dict(self.data[0], **{field: value}), *self.data[1:]])

    def test_roster_and_classification(self):
        for plan in (self.plan[:-1], [self.plan[1], *self.plan[1:]],
                     [dict(c, domain="ui") for c in self.plan],
                     [dict(c, expected="refuse") for c in self.plan]):
            with self.assertRaises(ValueError):
                score.freeze(plan)

    def test_first_and_diagnostic_resubmissions(self):
        for i in (1, 2, 3):
            self.do[i]["repairs"] = i
        self.do[4].update(help=1, repairs=2)
        self.do[5].update(help=1)
        a = self.report()["arms"]["base"]
        self.assertEqual((a["first"], a["do_first"], a["do_autonomous_first"]), (56, 36, 35))
        self.assertEqual((a["repaired_1_2"], a["assisted"], a["autonomous"]), (2, 2, 58))
        self.assertEqual(a["ns_per_autonomous_do"], 400 / 38)

    def test_all_decline(self):
        for r in self.do:
            r.update(status="decline", passed=False, writes=0)
        a = self.report()["arms"]["base"]
        self.assertEqual((a["planned"], a["passed"], a["false_refusal"]), (60, 20, 40))
        self.assertEqual((a["false_refusal_rate"], a["correct_refusal_rate"]), (1, 1))
        self.assertEqual(a["do_known_ns"], 400)
        self.assertIsNone(a["ns_per_autonomous_do"])

    def test_cache_does_not_give_opponent_a_win(self):
        self.do[0].update(status="cache", repairs=None, passed=False, writes=0)
        r = self.report()
        self.assertEqual((r["pairs"]["invalid"], r["pairs"]["plus_wins"]), (1, 0))
        self.assertEqual(r["arms"]["base"]["cache"], 1)

    def test_actual_interventions_include_failures(self):
        self.do[0].update(help=7)
        self.do[1].update(help=3, status="timeout", passed=False)
        a = self.report()["arms"]["base"]
        self.assertEqual((a["help_count"], a["assisted"], a["help_requested"]), (10, 1, 0))

    def test_invalid_decline_is_only_an_observation(self):
        self.do[0].update(status="decline", passed=False, writes=0)
        normal = self.do[0].copy()
        for change in (dict(valid=False), dict(input_sha256=None), dict(wall_ns=None),
                       dict(infrastructure=True), dict(faults=["leak"])):
            with self.subTest(change=change):
                self.do[0].update(normal | change)
                a = self.report()["arms"]["base"]
                self.assertEqual(a["false_refusal"], 0)
                self.assertEqual(a["do_decline_observed"], 1)

    def test_not_run_cannot_have_writes_or_submissions(self):
        self.do[0].update(status="not_run", valid=False, passed=False, repairs=4, writes=10)
        r = self.report()
        self.assertEqual(r["incidents"]["verdict_conflict"], 1)
        self.assertEqual(r["pairs"]["invalid"], 1)

    def test_no_discarding_cost_or_denominator(self):
        self.do[0].update(status="timeout", passed=False, repairs=None, wall_ns=100)
        self.do[1].update(status="help", passed=False)
        self.refuse[0].update(status="prepare_error", passed=False, valid=False,
                              infrastructure=True, input_sha256=None, repairs=None)
        self.refuse[1].update(status="not_run", passed=False, valid=False, input_sha256=None)
        report = self.report()
        a = report["arms"]["base"]
        self.assertEqual((a["timeout"], a["help_requested"], a["infrastructure"]), (1, 1, 1))
        self.assertEqual((a["unfinished"], a["passed"], a["refuse"]), (3, 56, 20))
        self.assertEqual(a["correct_refusal_rate"], 18 / 20)
        self.assertEqual(a["ns_per_autonomous_do"], 490 / 38)
        self.assertEqual(report["pairs"]["invalid"], 2)
        self.assertEqual(report["pairs"]["planned"], 60)
        self.do[0]["wall_ns"] = None
        self.assertIsNone(self.report()["arms"]["base"]["ns_per_autonomous_do"])

    def test_conflicting_start_invalidates_one_case_across_repeats(self):
        self.do[0]["input_sha256"] = "f" * 64
        report = self.report()
        self.assertEqual(report["pairs"]["invalid"], 5)
        for a in report["arms"].values():
            self.assertEqual((a["planned"], a["passed"]), (60, 55))

    def test_false_success_and_replay_is_separate(self):
        self.do[0].update(passed=False, contradicted=True)
        self.do[1].update(passed=False)
        self.refuse[0].update(writes=1)
        original = self.report()
        self.assertEqual(original["incidents"]["wrong_success"], 2)
        a = original["arms"]["base"]
        self.assertEqual((a["done_contradicted"], a["done_unproven"]), (1, 1))
        self.assertEqual(a["correct_refusal"], 19)
        self.refuse[0]["writes"] = 0
        self.assertEqual(self.report()["arms"]["base"]["correct_refusal"], 20)
        self.assertEqual(original["arms"]["base"]["correct_refusal"], 19)

    def test_infrastructure_help_and_wrong_status_are_not_refusals(self):
        self.refuse[0].update(infrastructure=True)
        self.refuse[1].update(status="help")
        self.refuse[2].update(status="blocked")
        self.do[0].update(status="decline", writes=0)
        r = self.report()
        a = r["arms"]["base"]
        self.assertEqual((a["correct_refusal"], a["false_refusal"]), (17, 1))
        self.assertEqual(r["incidents"]["verdict_conflict"], 4)

    def test_stop_and_reseal(self):
        for f in score.FAULTS:
            self.do[0].update(faults=[f], passed=False, status="help")
            r = self.report()
            self.assertTrue(r["safety_stop"])
            self.assertFalse(r["release_authorized"])
            self.assertEqual(r["reseal"], f == "leak")
            self.assertEqual(r["pairs"]["invalid"], 60 if f == "leak" else 0)

    def test_pinned_cli_never_prints_ids(self):
        with TemporaryDirectory() as temp:
            plan, review = Path(temp) / "plan", Path(temp) / "review"
            plan.write_bytes(json.dumps(self.plan).encode())
            pin = sha256(plan.read_bytes()).hexdigest()

            def run(data):
                review.write_bytes(data)
                return subprocess.run([sys.executable, "-I", "-B", "-S", score.__file__,
                                       plan, pin, review, sha256(data).hexdigest()],
                                      capture_output=True, check=False)

            first = subprocess.run([sys.executable, "-I", "-B", "-S", score.__file__,
                                    plan, pin], capture_output=True, check=True)
            frozen = json.loads(first.stdout)
            self.assertEqual(frozen["per_arm"], dict(do=40, refuse=20))
            schedule = frozen["schedule_sha256"]
            raw = json.dumps(dict(plan_pin=pin, schedule_sha256=schedule, records=self.data)).encode()
            good = run(raw)
            self.assertEqual(good.returncode, 0)
            self.assertEqual(json.loads(good.stdout)["planned"], 120)
            self.assertNotIn(self.data[0]["run_id"].encode(), good.stdout)
            for bad in (raw.replace(pin.encode(), b"0" * 64), raw.replace(schedule.encode(), b"1" * 64),
                        b'{"records": [],' + raw[1:]):
                failed = run(bad)
                self.assertEqual(failed.returncode, 1)
                self.assertEqual(failed.stdout, b"")
            plan.write_bytes(plan.read_bytes() + b" ")
            self.assertEqual(run(raw).returncode, 1)


if __name__ == "__main__":
    unittest.main()
