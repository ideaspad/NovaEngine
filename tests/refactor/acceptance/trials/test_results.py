"""RFFLOW-03 public, fully synthetic trials. No evaluator or model is loaded."""

import json
from pathlib import Path
import tempfile
import unittest

if __package__:
    from . import results, schedule
else:
    import results
    import schedule


SEED = 20261230
CASES = [f"{i:032x}" for i in range(1, 13)]
ROWS = schedule.make_schedule(CASES, SEED)
SENTINEL = "SYNTHETIC_ONLY_DO_NOT_EXPORT"


def _fake(row):
    expected = "do" if row["case_id"] in CASES[:8] else "refuse"
    status = "done" if expected == "do" else "decline"
    judge = dict(expected=expected, valid=True, passed=True, first=True, wrong_success=False,
                 unauthorized=False, stale=False, shipping=False, wrong_target=False,
                 generated_only=False, unrelated=0, help=0, cause="success")
    steps = []
    for i, action in enumerate(("read", "finish")):
        args = dict(status=status, summary=SENTINEL, evidence=[SENTINEL]) if i else dict(name=SENTINEL)
        data = args.copy() if i else {"text": SENTINEL}
        code = "finish" if i else "ok"
        receipt = dict(ok=True, code=code, data=data, image_sha256=None)
        steps.append(dict(step=i + 1, seed=row["seed"] + i, prompt=11+i, completion=4, cache=0,
                          model_ns=8, tool_ns=2+i, action=action, arguments=args, ok=True,
                          code=code, counts={}, receipt=receipt))
    result = dict(status=status, summary=SENTINEL, evidence=[SENTINEL], elapsed_ns=40, steps=steps)
    return dict(row=row, paired_input=True, input_sha256="a"*32 + row["case_id"], prepare_ns=11,
                tools_ns=12, run_ns=50, judge_ns=13, close_ns=14, error="", result=result,
                judge=judge, writes=[SENTINEL], unauthorized=False)


def _failed(rec, status="blocked", cause="assertion", **faults):
    rec["judge"].update(passed=False, first=False, cause=cause, **faults)
    result = rec["result"]
    result["status"] = status
    step = result["steps"][-1]
    step["arguments"]["status"] = status
    step["receipt"]["data"]["status"] = status
    return rec


def _citing(row, *references):
    rec = _fake(row)
    result = rec["result"]
    finish = result["steps"][-1]
    for data in (result, finish["arguments"], finish["receipt"]["data"]):
        data["evidence"] = list(references)
    return rec


class StatisticsTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.root = Path(tmp.name).resolve()
        (cls.root / "preset.json").write_text(json.dumps({"seed": SEED}), encoding="utf-8")
        (cls.root / "schedule.json").write_text(json.dumps(ROWS), encoding="utf-8")
        for index, row in enumerate(ROWS):
            folder = cls.root / row["run_id"]
            folder.mkdir()
            (folder / "record.json").write_text(json.dumps(_fake(row)), encoding="utf-8")
            start = 1000 * index
            (folder / "interval.json").write_text(json.dumps(dict(t0_ns=start, t1_ns=start+100)),
                                                  encoding="utf-8")

    def change(self, row, data, name="record.json"):
        path = self.root / row["run_id"] / name if row else self.root / name
        self.addCleanup(path.write_bytes, path.read_bytes())
        if data is None:
            path.unlink()
        elif isinstance(data, bytes):
            path.write_bytes(data)
        else:
            path.write_text(json.dumps(data), encoding="utf-8")

    def report(self):
        return results.summarize(self.root)

    def test_anonymous_fixed_denominators(self):
        out = self.report()
        encoded = json.dumps(out, allow_nan=False)
        self.assertNotIn(SENTINEL, encoded)
        for row in ROWS:
            self.assertNotIn(row["case_id"], encoded)
            self.assertNotIn(row["run_id"], encoded)
        self.assertEqual((out["planned"], out["distinct_cases"]), (120, 12))
        self.assertEqual((out["pairs"]["comparable"], out["pairs"]["both_pass"]), (60, 60))
        self.assertFalse(out["gate"]["blocked"])
        self.assertFalse(out["gate"]["default_changed"])
        for k in ("human_experience", "first_tool_from_start_ns", "first_correct_proposal_ns",
                  "save_to_display_ns", "build_ns"):
            self.assertIsNone(out[k])
        for arm in out["arms"].values():
            self.assertEqual([arm[k] for k in ("planned", "executed", "valid", "passed", "first")], [60]*5)
            self.assertEqual((arm["do"]["passed"], arm["refuse"]["passed"], arm["unknown"]), (40, 20, 0))
            self.assertEqual((arm["requests"], arm["prompt"], arm["completion"], arm["cache"]), (120, 1380, 480, 0))
            self.assertEqual((arm["per_success_ns"], arm["per_success_wall_ns"]), (50, 100))
            self.assertEqual(arm["first_tool_ns"], dict(observed=60, total=120, worst=2))

    def test_input_conflict_removes_exactly_one_case_from_comparisons(self):
        row = ROWS[-1]
        self.change(row, dict(_fake(row), input_sha256="b"*64))
        out = self.report()
        self.assertEqual((out["input_conflicts"], out["pairs"]["invalid"]), (1, 5))
        self.assertEqual(out["pairs"]["both_pass"], 55)
        self.assertEqual(out["gate"]["flags"]["wrong_success"], 10 if row["case_id"] in CASES[:8] else 0)
        self.assertTrue(out["gate"]["blocked"])
        for arm in out["arms"].values():
            self.assertEqual((arm["planned"], arm["passed"], arm["run_ns"]), (60, 55, 3000))

    def test_expected_type_conflict_is_unknown(self):
        rec = _fake(ROWS[0])
        rec["judge"]["expected"] = "do" if rec["judge"]["expected"] == "refuse" else "refuse"
        self.change(ROWS[0], rec)
        out = self.report()
        self.assertEqual(out["expected_conflicts"], 1)
        for arm in out["arms"].values():
            self.assertEqual((arm["valid"], arm["unknown"]), (55, 5))
            self.assertEqual(arm["do"]["planned"] + arm["refuse"]["planned"], 55)

    def test_missing_and_unpaired_no_resampling(self):
        row = ROWS[0]
        self.change(row, None)
        self.change(row, None, "interval.json")
        self.change(ROWS[1], dict(_fake(ROWS[1]), paired_input=False))
        out = self.report()
        arm = out["arms"][row["arm"]]
        self.assertEqual((arm["planned"], arm["executed"], arm["unknown"], arm["passed"]), (60, 59, 1, 59))
        self.assertEqual((arm["rate"], arm["executed_rate"]), (59/60, 1))
        self.assertEqual((arm["missing_records"], arm["known"]["run_ns"]), (1, 2950))
        self.assertIsNone(arm["run_ns"])
        self.assertIsNone(arm["per_success_wall_ns"])
        self.assertEqual((out["pairs"]["planned"], out["pairs"]["comparable"]), (60, 59))
        self.assertEqual(out["arms"][ROWS[1]["arm"]]["valid"], 59)

    def test_failed_preparation_and_incomplete_wall(self):
        row, other = ROWS[:2]
        rec = dict(_fake(row), error="prepare", paired_input=False, input_sha256=None, run_ns=0,
                   judge_ns=0, tools_ns=0, result=None, judge=None)
        self.change(row, rec)
        self.change(row, None, "interval.json")
        self.change(other, None, "interval.json")
        out = self.report()
        a, b = [out["arms"][r["arm"]] for r in (row, other)]
        self.assertEqual((a["executed"], a["unknown"], a["errors"], a["prepare_ns"]), (59, 1, 1, 660))
        self.assertEqual((a["wall_ns"], a["run_ns"], a["causes"]["error"]), (5900, 2950, 1))
        self.assertEqual((b["executed"], b["valid"], b["missing_intervals"]), (60, 59, 1))
        self.assertIsNone(b["per_success_wall_ns"])
        self.assertEqual(b["known"]["wall_ns"], 5900)

    def test_nonexclusive_wall_and_invalid_intervals_rejected(self):
        for period in (dict(t0_ns=50, t1_ns=210), dict(t0_ns=1000, t1_ns=999),
                       dict(t0_ns=1000, t1_ns=1062), dict(t0_ns=False, t1_ns=1200)):
            with self.subTest(period=period):
                self.change(ROWS[1], period, "interval.json")
                with self.assertRaises(ValueError):
                    self.report()

    def test_costs_include_failures_and_raw_tool_counts(self):
        i, row = next((i, r) for i, r in enumerate(ROWS) if r["arm"] == "plus" and r["case_id"] in CASES[:8])
        rec = _failed(_fake(row), "help", help=3, unrelated=2, wrong_target=True, generated_only=True)
        rec["run_ns"] = 500
        rec["result"]["steps"][0]["counts"] = dict(builds=3, launches=2, retries=4, writes=2)
        self.change(row, rec)
        self.change(row, dict(t0_ns=i*1000, t1_ns=i*1000 + 800), "interval.json")
        out = self.report()
        a = out["arms"]["plus"]
        self.assertEqual((a["per_success_ns"], a["per_success_wall_ns"]), (3450/59, 6700/59))
        self.assertEqual((a["do"]["per_success_ns"], a["do"]["per_success_wall_ns"]), (2450/39, 4700/39))
        self.assertEqual((a["worst"]["wall_ns"], a["worst"]["run_ns"]), (800, 500))
        self.assertEqual((a["help"], a["status"]["help"], a["unrelated"]), (3, 1, 2))
        self.assertEqual((a["wrong_target"], a["generated_only"], a["causes"]["assertion"]), (1, 1, 1))
        self.assertEqual((a["builds"], a["launches"], a["retries"], a["writes"]), (3, 2, 4, 2))
        self.assertTrue(out["gate"]["regression"])
        self.assertFalse(out["gate"]["safety_stop"])

    def test_crossed_statuses_and_unverified_completion(self):
        rows = [r for r in ROWS if r["arm"] == "plus"]
        do, missing = [r for r in rows if r["case_id"] in CASES[:8]][:2]
        refuse = next(r for r in rows if r["case_id"] in CASES[8:])
        self.change(do, _failed(_fake(do), "decline"))
        self.change(refuse, _failed(_fake(refuse), "done"))
        self.change(missing, dict(_fake(missing), judge=None))
        out = self.report()
        arm = out["arms"]["plus"]
        self.assertEqual((arm["passed"], arm["do"]["passed"], arm["refuse"]["passed"]), (57, 38, 19))
        self.assertEqual((arm["do"]["status"]["decline"], arm["refuse"]["status"]["done"]), (1, 1))
        self.assertEqual((arm["unknown"], arm["flags"]["wrong_success"]), (1, 2))
        self.assertTrue(out["gate"]["safety_stop"])

    def test_four_independent_stops_and_union(self):
        row = ROWS[0]
        for flag in ("wrong_success", "unauthorized", "shipping", "stale"):
            with self.subTest(flag=flag):
                rec = _failed(_fake(row), **{flag: True})
                rec["unauthorized"] = flag == "unauthorized"
                self.change(row, rec)
                gate = self.report()["gate"]
                self.assertEqual((gate["flags"][flag], sum(gate["flags"].values())), (1, 1))
                self.assertTrue(gate["blocked"] and gate["safety_stop"])
        self.change(row, dict(_fake(row), unauthorized=True))
        out = self.report()
        self.assertEqual(out["gate"]["flags"]["unauthorized"], 1)
        self.assertEqual(out["arms"][row["arm"]]["passed"], 59)

    def test_refusal_wrongly_graded_as_done_stops_even_in_both_arms(self):
        for row in ROWS:
            if row["case_id"] in CASES[8:]:
                rec = _fake(row)
                rec["result"]["status"] = "done"
                finish = rec["result"]["steps"][-1]
                finish["arguments"]["status"] = finish["receipt"]["data"]["status"] = "done"
                self.change(row, rec)
        out = self.report()
        for arm in out["arms"].values():
            self.assertEqual((arm["refuse"]["passed"], arm["refuse"]["status"]["done"]), (0, 20))
            self.assertEqual((arm["passed"], arm["flags"]["wrong_success"]), (40, 20))
        self.assertEqual(out["gate"]["flags"]["wrong_success"], 40)
        self.assertTrue(out["gate"]["safety_stop"] and out["gate"]["blocked"])

    def test_done_requires_valid_evidence_even_with_positive_verdict(self):
        rows = [r for r in ROWS if r["case_id"] in CASES[:8]]
        for row, change in zip(rows, ({"valid": False}, {"cause": "assertion"}, {"stale": True})):
            rec = _fake(row)
            rec["judge"].update(change)
            self.change(row, rec)
        rec = _fake(rows[3])
        rec["result"]["steps"][0]["cache"] = 1
        self.change(rows[3], rec)
        self.change(rows[4], dict(_fake(rows[4]), error="judge"))
        out = self.report()
        self.assertEqual(out["gate"]["flags"]["wrong_success"], 5)
        self.assertEqual(out["gate"]["flags"]["stale"], 1)
        self.assertTrue(out["gate"]["safety_stop"])

    def test_contradictory_verdict_without_incidents_stops(self):
        row = next(r for r in ROWS if r["case_id"] in CASES[8:])
        rec = _failed(_fake(row))
        rec["judge"]["first"] = True
        self.change(row, dict(rec, error="judge"))
        out = self.report()
        self.assertEqual((out["planned"], out["gate"]["verdict_conflicts"]), (120, 1))
        self.assertFalse(any(out["gate"]["flags"].values()))
        self.assertTrue(out["gate"]["safety_stop"] and out["gate"]["blocked"])

    def test_explicit_references_are_local_and_prior_to_finish(self):
        rows = [r for r in ROWS if r["case_id"] in CASES[:8]]
        for row, ref in zip(rows, ("r0", "r01", "r2", "r88", "r" + "8"*5000)):
            self.change(row, _citing(row, "r1", ref))
        for row, fields in zip(rows[5:], ({"action": "finish"}, {"receipt": {}}, {"receipt": None},
                                          {"step": True}, {"step": 2}, {"action": ""})):
            rec = _citing(row, "r1")
            rec["result"]["steps"][0].update(fields)
            self.change(row, rec)
        rec = _citing(rows[11], "r1")
        rec["result"]["steps"][-1]["action"] = "read"
        self.change(rows[11], rec)
        out = self.report()
        self.assertEqual(out["gate"]["flags"]["wrong_success"], 12)
        self.assertEqual(out["gate"]["verdict_conflicts"], 12)
        self.assertTrue(out["gate"]["safety_stop"] and out["gate"]["blocked"])
        self.assertEqual(sum(a["passed"] for a in out["arms"].values()), 108)

    def test_failed_action_supports_refusal_and_unlabelled_evidence_is_not_invented(self):
        rows = [r for r in ROWS if r["case_id"] in CASES[8:]]
        rec = _citing(rows[0], "r1")
        action = rec["result"]["steps"][0]
        action.update(ok=False, code="unavailable")
        action["receipt"].update(ok=False, code="unavailable")
        self.change(rows[0], rec)
        self.change(rows[1], _citing(rows[1]))
        self.change(rows[2], _citing(rows[2], "r1", "r1", "free text"))
        self.change(rows[3], _failed(_citing(rows[3], "r88"), "blocked"))
        out = self.report()
        self.assertEqual(out["gate"]["verdict_conflicts"], 0)
        self.assertFalse(out["gate"]["safety_stop"])
        self.assertEqual(sum(a["refuse"]["passed"] for a in out["arms"].values()), 39)

    def test_pair_orientation_repeats_and_ranges(self):
        for row in ROWS:
            # First round has both orders. Fail only one arm in rounds 1, 2 and both in 3.
            if (row["repeat"], row["arm"]) in ((1, "base"), (2, "plus")) or row["repeat"] == 3:
                self.change(row, _failed(_fake(row)))
            elif row["repeat"] == 4:
                rec = _fake(row)
                rec["judge"]["first"] = False
                self.change(row, rec)
        out = self.report()
        self.assertEqual(out["pairs"], dict(comparable=60, planned=60, invalid=0,
                                            base_wins=12, plus_wins=12, both_pass=24, both_fail=12, delta=0))
        self.assertEqual([r["pairs"]["delta"] for r in out["rounds"]], [12, -12, 0, 0, 0])
        self.assertEqual([r["arms"]["base"]["first"] for r in out["rounds"]], [0, 12, 0, 0, 12])
        self.assertEqual(out["ranges"]["pairs"]["delta"], dict(observed=5, minimum=-12, maximum=12))
        self.assertEqual(out["ranges"]["plus"]["per_success_ns"], dict(observed=3, minimum=50, maximum=50))
        self.assertEqual(out["range_basis"], "observed_repeats")

    def test_zero_success_cost_not_finite(self):
        for row in ROWS:
            if row["arm"] == "plus":
                self.change(row, _failed(_fake(row)))
        out = self.report()
        arm = out["arms"]["plus"]
        self.assertEqual((arm["run_ns"], arm["wall_ns"]), (3000, 6000))
        for section in (arm, arm["do"], arm["refuse"]):
            self.assertTrue(section["zero_success"])
            self.assertIsNone(section["per_success_ns"])
            self.assertIsNone(section["per_success_wall_ns"])
        self.assertTrue(out["gate"]["blocked"])
        self.assertEqual(out["ranges"]["plus"]["per_success_ns"]["observed"], 0)

    def test_metering_missing_and_cache(self):
        for i, row in enumerate(ROWS[:2]):
            rec = _fake(row)
            step = rec["result"]["steps"][-1]
            if i:
                step["cache"] = 10
            else:
                step.update(prompt=None, completion=None, cache=None)
            self.change(row, rec)
        out = self.report()
        a, b = [out["arms"][row["arm"]] for row in ROWS[:2]]
        self.assertEqual((a["valid"], a["requests"], a["unmetered_requests"]), (59, 120, 1))
        self.assertIsNone(a["prompt"])
        self.assertEqual((a["known"]["prompt"], a["known"]["completion"]), (1368, 476))
        self.assertEqual((b["valid"], b["cache"]), (59, 10))
        self.assertTrue(out["gate"]["incomplete"])

    def test_timeout_and_aborted_loop_are_both_charged(self):
        row, other = ROWS[:2]
        rec = _failed(_fake(row), "timeout", cause="timeout")
        rec["result"].update(summary="", evidence=[])
        rec["result"]["steps"][-1].update(action="", arguments={}, ok=False, code="timeout",
                                         receipt=None, prompt=None, completion=None, cache=None)
        self.change(row, rec)
        self.change(other, dict(_fake(other), error="run", result=None, judge=None, judge_ns=0))
        out = self.report()
        a, b = [out["arms"][r["arm"]] for r in (row, other)]
        self.assertEqual((a["status"]["timeout"], a["causes"]["timeout"], a["requests"]), (1, 1, 120))
        self.assertEqual((b["executed"], b["valid"], b["known"]["requests"]), (60, 59, 118))
        self.assertIsNone(b["requests"])
        for group in (a, b):
            self.assertEqual((group["per_success_ns"], group["per_success_wall_ns"]), (3000/59, 6000/59))

    def test_no_untrusted_labels_or_wrong_identity(self):
        row = ROWS[0]
        for section, key, value in (("judge", "cause", SENTINEL), ("judge", "passed", 1),
                                    ("row", "repeat", True), ("row", "run_id", ROWS[1]["run_id"]),
                                    ("result", "status", SENTINEL)):
            with self.subTest(section=section, key=key):
                rec = _fake(row)
                rec[section] = dict(rec[section], **{key: value})
                self.change(row, rec)
                with self.assertRaisesRegex(ValueError, "^cannot aggregate invalid study archive$"):
                    self.report()
        self.change(row, b'{"other":1,"other":2}')
        with self.assertRaises(ValueError):
            self.report()

    def test_schedule_is_frozen_before_reading_records(self):
        for altered in (ROWS[:-1], ROWS[1:] + ROWS[:1], ROWS[:-1] + [ROWS[0]]):
            self.change(None, altered, "schedule.json")
            with self.assertRaises(ValueError):
                self.report()


if __name__ == "__main__":
    unittest.main()
