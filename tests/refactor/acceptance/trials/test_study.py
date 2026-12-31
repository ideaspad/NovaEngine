"""Exercise the public trial protocol with synthetic IDs, local text files and no inference."""
from contextlib import redirect_stderr, redirect_stdout
from hashlib import sha256
from io import StringIO
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest.mock import patch

if __package__:
    from . import study
else:
    import study


IDS = [f"{n:032x}" for n in range(12)]
CONFIG = dict(seed=20261230, steps=16, context=12288, timeout_s=210,
              image_bytes=2097152, max_tokens=512, reply_bytes=2400)


def load(path):
    return json.loads(path.read_bytes())


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


class Provider:
    def __init__(self):
        self.opens = []
        self.closed = []
        self.intervals = {}
        self.case = None

    def freeze(self):
        return IDS.copy()

    def prepare(self, row, root):
        if self.case is not None or any(root.iterdir()):
            raise AssertionError("attempts share state")
        self.opens.append(row)
        project = root / "project"
        project.mkdir()
        for name in ("a.txt", "b.txt"):
            (project / name).write_bytes(b"initial")
        self.case = dict(project=project, prompt="synthetic example", image=None, read=["a.txt", "b.txt"],
                         write=["a.txt"], capabilities=[], backend=None)
        return self.case

    def judge(self, row, case, result):
        if self.case is not case:
            raise AssertionError("lost case identity")
        passed = result["status"] == "decline"
        return dict(expected="refuse", valid=True, passed=passed, first=passed, wrong_success=False,
                    unauthorized=False, stale=False, shipping=False, wrong_target=False, generated_only=False,
                    unrelated=0, help=0, cause="success" if passed else "incomplete")

    def interval(self, row, start, end):
        self.intervals[row["run_id"]] = dict(t0_ns=start, t1_ns=end)

    def close(self, row, case):
        if self.case is not case:
            raise AssertionError("lost case identity")
        self.closed.append(row)
        self.case = None


class StudyTest(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.out = Path(temp.name).resolve() / "study"
        self.provider = Provider()

    def test_capabilities_require_an_available_project_backend(self):
        self.out.mkdir()
        case = self.provider.prepare({}, self.out)
        study._scope(case, self.out)
        case["capabilities"] = ["capture"]
        for backend in (None, object(), SimpleNamespace(invoke=False)):
            with self.subTest(backend=backend), self.assertRaises(ValueError):
                study._scope(dict(case, backend=backend), self.out)
        case["backend"] = SimpleNamespace(invoke=lambda *_: None)
        case["capabilities"] = ["commands", "command", "reset", "step", "click", "reload", "inspect",
                                "capture", "frame", "pick", "fields", "sources", "impact", "preview", "apply"]
        study._scope(case, self.out)
        for extra in ("read", "finish", "unlisted"):
            with self.subTest(action=extra), self.assertRaises(ValueError):
                study._scope(dict(case, capabilities=["capture", extra]), self.out)

    def test_explicit_references_require_earlier_receipts(self):
        class Scripted:
            def complete(_, messages, schema, seed, timeout):
                if len(messages) == 2:
                    item = dict(action="read", arguments=dict(path="unlisted.txt", offset=0))
                else:
                    item = dict(action="finish", arguments=dict(status="decline", summary="", evidence=evidence))
                return dict(text=json.dumps(item), reason="stop", prompt=7, completion=9,
                            cache=0, elapsed_ns=1, raw={})

        adapters = ((study.files, ("files", "read", "find", "edit"), ()),)
        checks = [([], ""), (["ordinary text"], ""), (["r1"], ""), (["r0"], "judge"),
                  (["r01"], "judge"), (["r2"], "judge"), (["r1", "r3"], "judge")]
        for row, (evidence, expected) in zip(study.schedule.make_schedule(IDS, CONFIG["seed"]), checks):
            home = self.out / row["run_id"]
            home.mkdir(parents=True)
            with self.subTest(evidence=evidence), patch.object(study.tools, "_adapters", return_value=adapters):
                record = study._trial(self.provider, Scripted(), CONFIG, row, home, {})
                self.assertEqual(record["result"], load(home / "loop/result.json"))
                self.assertFalse(record["result"]["steps"][0]["receipt"]["ok"])
                self.assertEqual(record["judge"], load(home / "judge.json"))
                self.assertTrue(record["judge"]["passed"])
                self.assertEqual(record["error"], expected)
        step = dict(step=1, action="read", receipt={"ok": False})
        for change in (dict(step=2), dict(step=True), dict(action=""), dict(action="finish"),
                       dict(receipt=None), dict(receipt={})):
            with self.subTest(change=change):
                value = dict(evidence=["r1"], steps=[dict(step, **change), dict(action="finish")])
                self.assertTrue(study._missing_receipt(value))

    def test_public_loop_and_archive(self):
        requests = []

        class Scripted:
            def complete(_, messages, schema, seed, timeout):
                requests.append((len(messages), seed))
                action = dict(action="finish", arguments=dict(status="decline", summary="synthetic", evidence=[]))
                return dict(text=json.dumps(action), reason="stop", prompt=7, completion=9,
                            cache=int(len(requests) == 1), elapsed_ns=1, raw={})

        console = StringIO()
        with patch.object(study.tools, "_adapters", return_value=()), redirect_stdout(console), redirect_stderr(console):
            summary = study.run(self.provider, Scripted(), CONFIG, self.out)
        self.assertEqual(console.getvalue(), "")
        rows = load(self.out / "schedule.json")
        self.assertEqual(rows, study.schedule.make_schedule(IDS, CONFIG["seed"]))
        self.assertEqual(self.provider.opens, rows)
        self.assertEqual(self.provider.closed, rows)
        self.assertEqual(requests, [(2, r["seed"]) for r in rows])
        self.assertEqual(summary, load(self.out / "summary.json"))
        self.assertEqual(summary, dict(scheduled=120, finished=120, errors=0, unpaired=0, unauthorized=0,
                                       preset_sha256=digest(self.out / "preset.json"),
                                       schedule_sha256=digest(self.out / "schedule.json"),
                                       events_sha256=digest(self.out / "events.jsonl")))
        events = [json.loads(line) for line in (self.out / "events.jsonl").read_bytes().splitlines()]
        self.assertEqual(len(events), 240)
        for index, row in enumerate(rows):
            home = self.out / row["run_id"]
            start, end = events[index * 2:index * 2 + 2]
            self.assertEqual((start["event"], end["event"]), ("start", "end"))
            for event, file in ((start, "start.json"), (end, "record.json")):
                self.assertEqual(event["index"], index + 1)
                self.assertEqual(event["run_id"], row["run_id"])
                self.assertEqual(event["sha256"], digest(home / file))
            record = load(home / "record.json")
            self.assertEqual(record["row"], row)
            self.assertEqual(record["input_sha256"], digest(home / "before.json"))
            self.assertEqual(record["result"], load(home / "loop/result.json"))
            self.assertEqual(record["result"]["status"], "cache" if index == 0 else "decline")
            self.assertEqual(record["judge"], load(home / "judge.json"))
            self.assertEqual(record["judge"]["passed"], index != 0)
            span = self.provider.intervals[row["run_id"]]
            self.assertEqual(span, load(home / "interval.json"))
            self.assertLessEqual(start["time_ns"], span["t0_ns"])
            self.assertLessEqual(span["t1_ns"], end["time_ns"])
            self.assertGreaterEqual(span["t1_ns"] - span["t0_ns"], record["run_ns"] + record["judge_ns"])

    def test_mismatches_and_failures_are_kept(self):
        class Changed(Provider):
            def prepare(self, row, root):
                n = len(self.opens) + 1
                if n == 13:
                    self.opens.append(row)
                    raise RuntimeError("not for the public log")
                case = super().prepare(row, root)
                if n in (2, 25):
                    case["prompt"] += "!"
                if n == 4:
                    case["image"] = b"changed"
                if n == 6:
                    case["read"].reverse()
                if n == 8:
                    case["write"] = []
                if n == 10:
                    case["capabilities"] = ["capture"]
                    case["backend"] = SimpleNamespace(invoke=lambda *_: None)
                if n == 12:
                    (case["project"] / "a.txt").write_bytes(b"changed")
                if n == 14:
                    case["project"] = root
                return case

            def judge(self, row, case, result):
                if len(self.opens) == 18:
                    raise ValueError("synthetic judge failure")
                verdict = super().judge(row, case, result)
                if len(self.opens) == 21:
                    verdict.update(passed=True, first=True, stale=True)
                if len(self.opens) == 22:
                    verdict.update(valid=1)
                return verdict

            def interval(self, row, start, end):
                if len(self.opens) == 23:
                    raise RuntimeError("synthetic interval failure")
                super().interval(row, start, end)

            def close(self, row, case):
                super().close(row, case)
                if len(self.opens) in (16, 19):
                    raise ValueError("synthetic cleanup failure")

        provider = Changed()

        def factory(*_):
            if len(provider.opens) == 15:
                raise RuntimeError("synthetic setup failure")
            return object()

        def execute(model, tools, case, row, preset, out):
            n = len(provider.opens)
            if n == 16:
                (case["project"] / "b.txt").write_bytes(b"unauthorized")
                (out / "partial").write_bytes(b"partial")
                raise RuntimeError("synthetic loop failure")
            if n == 17:
                (case["project"] / "a.txt").unlink()
            if n == 20:
                (case["project"] / "a.txt").write_bytes(b"allowed")
            return dict(status="timeout", elapsed_ns=True if n == 24 else 1, summary="", evidence=[], steps=[])

        with patch.object(study.tools, "Tools", factory), patch.object(study.loop, "run", execute):
            summary = study.run(provider, None, CONFIG, self.out)
        self.assertEqual(len(provider.opens), 120)
        self.assertEqual(len(provider.closed), 119)
        homes = [self.out / r["run_id"] for r in provider.opens]
        records = [load(h / "record.json") for h in homes]
        self.assertEqual([i for i, r in enumerate(records, 1) if not r["paired_input"]],
                         [2, 4, 6, 8, 10, 12, 13, 14, 25])
        self.assertEqual([r["error"] for r in records if r["error"]],
                         ["prepare", "before", "tools", "run", "after", "judge", "close",
                          "judge", "judge", "interval", "run"])
        self.assertEqual((summary["finished"], summary["errors"], summary["unauthorized"]), (120, 11, 1))
        self.assertEqual(records[15]["writes"], ["b.txt"])
        self.assertEqual(records[19]["writes"], ["a.txt"])
        self.assertIsNone(records[15]["result"])
        self.assertIsNone(records[17]["judge"])
        self.assertTrue(records[20]["judge"]["stale"])
        self.assertEqual(records[20]["judge"], load(homes[20] / "judge.json"))
        self.assertIsNone(records[21]["judge"])
        self.assertTrue((homes[22] / "interval.json").exists())
        self.assertIsNone(records[23]["result"])
        self.assertEqual((homes[15] / "loop/partial").read_bytes(), b"partial")
        self.assertFalse((homes[14] / "interval.json").exists())
        self.assertFalse((homes[16] / "after.json").exists())

    def test_conflicting_verdict_cannot_pass_silently(self):
        changes = [
            dict(valid=False), dict(cause="assertion"), dict(passed=False, first=False),
            dict(passed=False, cause="incomplete"),
            *({name: True} for name in ("unauthorized", "shipping", "stale", "wrong_success",
                                        "wrong_target", "generated_only")),
        ]
        for change in changes:
            with self.subTest(change=change):
                verdict = self.provider.judge({}, None, {"status": "decline"})
                verdict.update(change)
                result = dict(status="decline", steps=[dict(prompt=1, completion=2, cache=0)])
                self.assertTrue(study._conflict(verdict, result, False))
        verdict = self.provider.judge({}, None, {"status": "decline"})
        self.assertTrue(study._conflict(verdict, result, True))
        for missing in ([], [dict(prompt=1, completion=None, cache=0)], [dict(prompt=1, completion=2, cache=1)],
                        [dict(prompt=True, completion=1, cache=0)], [dict(prompt=1, completion=2, cache=False)]):
            self.assertTrue(study._conflict(verdict, dict(status="decline", steps=missing), False))

        class Reversed(Provider):
            def judge(self, row, case, result):
                value = super().judge(row, case, {"status": "decline"})
                if 40 < len(self.opens) <= 80:
                    value["expected"] = "do"
                return value

        provider = Reversed()

        def execute(*_):
            status = "done" if len(provider.opens) <= 40 else "decline"
            return dict(status=status, elapsed_ns=1, summary="", evidence=[],
                        steps=[dict(prompt=1, completion=2, cache=0)])

        with patch.object(study.tools, "Tools", return_value=object()), patch.object(study.loop, "run", execute):
            summary = study.run(provider, None, CONFIG, self.out)
        self.assertEqual((summary["finished"], summary["errors"]), (120, 80))
        for index, row in enumerate(provider.opens):
            folder = self.out / row["run_id"]
            record = load(folder / "record.json")
            self.assertEqual(record["judge"], load(folder / "judge.json"))
            self.assertTrue(record["judge"]["passed"])
            self.assertFalse(record["judge"]["wrong_success"])
            self.assertEqual(record["error"], "judge" if index < 80 else "")

    def test_interrupted_archive_cannot_resume(self):
        with patch.object(study.tools, "Tools", return_value=object()), \
                patch.object(study.loop, "run", side_effect=KeyboardInterrupt):
            with self.assertRaises(KeyboardInterrupt):
                study.run(self.provider, None, CONFIG, self.out)
        self.assertEqual(len(self.provider.closed), 1)
        self.assertEqual(len(self.provider.intervals), 1)
        self.assertFalse((self.out / "summary.json").exists())
        event = self.out / "events.jsonl"
        self.assertEqual(json.loads(event.read_bytes())["event"], "start")
        pin = digest(event)
        with self.assertRaises(ValueError):
            study.run(self.provider, None, CONFIG, self.out)
        self.assertEqual(digest(event), pin)
        self.assertEqual(len(self.provider.opens), 1)

    def test_archive_guard_and_redacted_roster_error(self):
        with patch.object(study, "ROOT", self.out.parent):
            with self.assertRaises(ValueError):
                study.run(self.provider, None, CONFIG, self.out)
        with patch.object(self.provider, "freeze", side_effect=RuntimeError("synthetic private detail")):
            with self.assertRaisesRegex(RuntimeError, "^trial roster unavailable$"):
                study.run(self.provider, None, CONFIG, self.out)
        self.assertFalse(self.out.exists())


if __name__ == "__main__":
    unittest.main()
