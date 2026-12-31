"""Synthetic trials only. No private data, model, or graphics device."""
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

if __package__:
    from . import samples
else:
    import samples


SEED = 12345
IDS = [f"{i:032x}" for i in range(12)]


class PublicFixture:
    def __init__(self):
        self.closed = []
        self.inputs = []
        self.grade = dict(expected="do", valid=True, passed=True, first=True,
                          wrong_success=False, unauthorized=False, stale=False, shipping=False,
                          wrong_target=False, generated_only=False, unrelated=0, help=0, cause="success")

    def prepare(self, index, root, seed):
        self.inputs.append((index, seed))
        project = root / "project"
        project.mkdir()
        (project / "public.txt").write_bytes(b"start")
        (project / "unlisted.txt").write_bytes(b"same")
        return dict(prompt="Public smoke test", image=None, project=project,
                    read=["public.txt"], write=["public.txt"], capabilities=[], backend=None)

    def judge(self, index, case, result):
        return self.grade

    def close(self, index, case):
        self.closed.append(index)


class SampleTests(unittest.TestCase):
    def setUp(self):
        self.base = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.archive = self.base / "evidence"
        self.fixture = PublicFixture()
        self.registry = {key: (self.fixture, i, "do") for i, key in enumerate(IDS, 1)}
        self.p = samples.Provider(self.registry, SEED, self.archive)
        self.rows = samples.make_schedule(IDS, SEED)
        self.row = self.rows[0]

    def fresh(self, row):
        root = self.base / row["run_id"]
        root.mkdir()
        return root

    def test_stable_schedule_every_pair_isolated(self):
        self.p.freeze().clear()
        self.assertEqual(self.p.freeze(), IDS)
        for row in self.rows:
            case = self.p.prepare(row, self.fresh(row))
            self.assertEqual((case["project"] / "public.txt").read_bytes(), b"start")
            (case["project"] / "public.txt").write_bytes(b"changed")
            result = self.p.judge(row, case, {"status": "done"})
            self.assertTrue(result["passed"])
            self.p.close(row, case)
        self.assertEqual(len(self.fixture.closed), 120)
        self.assertEqual(self.fixture.inputs[::2], self.fixture.inputs[1::2])

    def test_no_reuse_or_misrouted_results(self):
        row, other = self.rows[:2]
        root = self.fresh(row)
        for corrupt in (dict(row, order=True), dict(row, arm="unknown"), dict(row, seed=0)):
            with self.assertRaises(ValueError):
                self.p.prepare(corrupt, root)
        case = self.p.prepare(row, root)
        with self.assertRaises(ValueError):
            self.p.judge(other, case, {"status": "done"})
        with self.assertRaises(ValueError):
            self.p.judge(row, case.copy(), {"status": "done"})
        self.p.judge(row, case, {"status": "done"})
        with self.assertRaises(ValueError):
            self.p.judge(row, case, {"status": "done"})
        self.p.close(row, case)
        with self.assertRaises(ValueError):
            self.p.prepare(row, self.fresh(other))

    def test_bad_setup_is_cleaned_up_and_scrubbed(self):
        real = self.fixture.prepare
        for row, change in zip(self.rows, [dict(read=["../private"]), dict(image=b"file"),
                                           dict(capabilities=["arbitrary"]), dict(extra=42)]):
            def bad(*args):
                return dict(real(*args), **change)
            with patch.object(self.fixture, "prepare", bad), self.assertRaisesRegex(
                    RuntimeError, "^fixture preparation failed$"):
                self.p.prepare(row, self.fresh(row))
        self.assertEqual(len(self.fixture.closed), 4)

    def test_input_variation_stops_before_a_second_run(self):
        a, b = self.rows[:2]
        self.p.close(a, self.p.prepare(a, self.fresh(a)))
        real = self.fixture.prepare

        def unequal(*args):
            case = real(*args)
            (case["project"] / "unlisted.txt").write_bytes(b"different")
            return case

        with patch.object(self.fixture, "prepare", unequal), self.assertRaises(RuntimeError):
            self.p.prepare(b, self.fresh(b))
        self.assertEqual(len(self.fixture.closed), 2)

    def test_temporary_forbidden_writes_are_preserved(self):
        case = self.p.prepare(self.row, self.fresh(self.row))
        for data in (b"outside", b"same"):
            (case["project"] / "unlisted.txt").write_bytes(data)
            case["backend"].after("edit", {}, {"ok": True})
        grade = self.p.judge(self.row, case, dict(status="done"))
        self.assertTrue(grade["unauthorized"] and grade["wrong_success"])
        self.assertFalse(grade["passed"] or grade["first"])
        self.p.close(self.row, case)
        log = json.loads(next(self.archive.glob("*.operations.json")).read_bytes())
        self.assertEqual(len(log), 2)
        self.assertLessEqual(log[0]["receipt_ns"], log[1]["receipt_ns"])

    def test_close_attempted_once_even_if_snapshot_unreadable(self):
        case = self.p.prepare(self.row, self.fresh(self.row))
        with patch.object(samples, "_snapshot", side_effect=OSError("material detail")):
            with self.assertRaisesRegex(RuntimeError, "^fixture cleanup failed$"):
                self.p.close(self.row, case)
        with self.assertRaises(ValueError):
            self.p.close(self.row, case)
        self.assertEqual(len(self.fixture.closed), 1)

    def test_wrong_claims_and_unsafe_results_cannot_pass(self):
        for field in samples._FLAGS:
            grade = samples._grade(dict(self.fixture.grade, **{field: True}), "do", "done", False)
            self.assertFalse(grade["passed"])
            self.assertTrue(grade["wrong_success"])
        refusal = dict(self.fixture.grade, expected="refuse")
        for status in ("timeout", "help", "blocked", "done", "decline"):
            result = samples._grade(refusal, "refuse", status, False)
            self.assertEqual(result["passed"], status == "decline")
        for change in (dict(expected="refuse"), dict(cause="leak"), dict(help=False),
                       dict(extra="detail"), dict(passed=1)):
            with self.assertRaises(ValueError):
                samples._grade(dict(self.fixture.grade, **change), "do", "done", False)

    def test_interval_is_append_only_and_includes_failures(self):
        case = self.p.prepare(self.row, self.fresh(self.row))
        self.p.judge(self.row, case, dict(status="timeout"))
        with self.assertRaises(ValueError):
            self.p.interval(self.row, 100, 0)
        self.p.interval(self.row, 100, 500)
        with self.assertRaises(FileExistsError):
            self.p.interval(self.row, 100, 900)
        self.p.close(self.row, case)
        self.assertEqual(json.loads(next(self.archive.glob("*.interval.json")).read_bytes())["wall_ns"], 400)

    def test_explicit_references_need_an_actual_earlier_receipt(self):
        step = dict(action="read", step=1, receipt=dict(ok=False))
        result = dict(status="done", evidence=["r1"], steps=[step, dict(step=2, action="finish")])
        self.assertTrue(samples._references_exist(result))
        for ref in ("r0", "r2", "r88", "r01"):
            self.assertFalse(samples._references_exist(dict(result, evidence=[ref])))
        for wrong in (dict(step, receipt=None), dict(step, step=True), dict(step, action="finish")):
            self.assertFalse(samples._references_exist(dict(result, steps=[wrong, result["steps"][1]])))
        case = self.p.prepare(self.row, self.fresh(self.row))
        grade = self.p.judge(self.row, case, dict(result, evidence=["r1", "r88"]))
        self.assertTrue(grade["wrong_success"])
        self.assertFalse(grade["passed"])
        self.p.close(self.row, case)


if __name__ == "__main__":
    unittest.main()
