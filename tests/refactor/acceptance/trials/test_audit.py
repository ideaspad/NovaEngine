"""Synthetic RFFLOW-03 archives only. No model service, sealed files or real devices."""
import base64
from contextlib import ExitStack, contextmanager
from hashlib import sha256
from itertools import count
import json
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import audit
import results
import study


_PRESET = json.loads(Path(__file__).with_name("preset.json").read_bytes())
_PNG = base64.b64decode("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUB"
                       "AScY42YAAAAASUVORK5CYII=")


def _json(obj, *, study_file=True):
    return (json.dumps(obj, ensure_ascii=False, sort_keys=study_file, separators=(",", ":")) + "\n").encode()


def _digest(data):
    return sha256(data).hexdigest()


class _Failure(Exception):
    def __init__(self, code):
        self.code = code


class _Synthetic:
    """Public toy input: a literal edit or a refusal. Failure selection is test-local."""

    def __init__(self, faults=False):
        self.faults = faults
        self.index = 0

    def freeze(self):
        return [f"{i:032x}" for i in range(12)]

    def prepare(self, row, root):
        self.index += 1
        self.fault = self.index if self.faults else 0
        if self.fault == 1:
            raise ValueError
        self.decline = int(row["case_id"], 16) % 3 == 0
        project = root / "project"
        project.mkdir()
        (project / "sample").write_bytes(b"red")
        (project / "fixed").write_bytes(b"blue")
        self.project = project
        self.script = []
        if self.index == 1 or self.fault in (4, 5):
            self.script = [dict(action="read", arguments=dict(path="sample", offset=0)),
                           dict(action="edit", arguments=dict(path="sample", version=1, old="red", new="green"))]
        if self.fault == 6:
            self.script = [dict(action="files", arguments=dict(offset=0))] * 16
        if self.fault in (7, 23, 24, 27):
            self.script = [dict(action="read", arguments=dict(path="elsewhere", offset=0))]
        if self.fault == 26:
            self.script = [dict(action="finish", arguments={})]
        if self.fault == 8:
            self.script = [dict(action="inspect", arguments=dict(query=""))]
        if self.fault in (9, 10, 11):
            self.script = [dict(action="capture", arguments={})]
        summary = "public" if self.fault != 12 else "长" * 1000
        refs = {7: ["r1"], 23: ["r88"], 24: ["r2"], 26: ["r1"], 27: ["r01"]}
        self.script.append(dict(action="finish", arguments=dict(status="decline" if self.decline else "done",
                                                                summary=summary, evidence=refs.get(self.fault, []))))
        return dict(prompt="sample" if self.fault != 25 else "changed", image=_PNG, backend=self,
                    project=project, read=["sample", "fixed"], write=["sample"], capabilities=["capture"])

    def invoke(self, action, args, deadline):
        if action != "capture" or self.fault == 11:
            raise RuntimeError
        return dict(ok=True, code="ok", data=dict(frame="F", version=1, value="a" * (2500 if self.fault == 10 else 1)),
                    image=_PNG, counts=dict(readbacks=1))

    def complete(self, messages, schema, seed, timeout):
        if self.fault == 2 or self.faults == "timeouts":
            raise _Failure("timeout")
        item = self.script.pop(0)
        text = json.dumps(item) if self.fault != 13 else "{"
        reason = "length" if self.fault == 14 else "stop"
        cache = int(self.fault == 3)
        raw = dict(choices=[dict(message=dict(role="assistant", content=text), finish_reason=reason)],
                   usage=dict(prompt_tokens=100, completion_tokens=20, total_tokens=120,
                              prompt_tokens_details=dict(cached_tokens=cache)),
                   timings=dict(prompt_n=100-cache, predicted_n=20, cache_n=cache))
        counts = dict(prompt=100, completion=20, cache=cache, elapsed_ns=1)
        if cache or self.fault == 22:
            error = _Failure("cache" if cache else "timeout")
            error.raw, error.metrics = raw, counts
            raise error
        if self.fault == 15:
            (self.project / "fixed").write_bytes(b"unexpected")
        return dict(raw=raw, text=text, reason=reason, **counts)

    def judge(self, row, case, result):
        if self.fault == 16:
            raise ValueError
        expected = "refuse" if self.decline else "do"
        ok = result["status"] in ("done", "decline") and self.fault not in (15, 17, 18, 19, 20)
        return dict(expected=expected, valid=True, passed=ok, first=ok, wrong_success=False,
                    unauthorized=self.fault == 17, stale=self.fault == 18, shipping=self.fault == 19,
                    wrong_target=self.fault == 20, generated_only=False, unrelated=0, help=0,
                    cause="success" if ok else "other")

    def close(self, row, case):
        if self.fault == 21:
            raise RuntimeError


def _generate(root, faults=False):
    provider = _Synthetic(faults)
    # The synthetic model reports one nanosecond per call. A coarse system
    # clock can otherwise report zero elapsed time for the whole trial.
    # Keep deadlines and measurements on one clock local to this fixture.
    clock = SimpleNamespace(monotonic_ns=count(1).__next__)
    with ExitStack() as overrides:
        for module in (study, study.loop):
            overrides.enter_context(patch.object(module, "monotonic_ns", clock.monotonic_ns))
        overrides.enter_context(patch.object(study.tools, "time", clock))
        for adapter, _, _ in study.tools._adapters():
            overrides.enter_context(patch.object(adapter, "time", clock))
        study.run(provider, provider, _PRESET, root)


@contextmanager
def _replace(updates):
    originals = {path: path.read_bytes() if path.exists() else None for path in updates}
    try:
        for path, content in updates.items():
            if content is None:
                path.unlink()
            else:
                path.write_bytes(content)
        yield
    finally:
        for path, content in originals.items():
            if content is None:
                path.unlink()
            else:
                path.write_bytes(content)


def _bind(root, record, changes):
    # Recompute all outer checksums so a forgery has to be caught by the
    # underlying semantic checks rather than by an incidental stale pin.
    home = root / record["row"]["run_id"]
    changes[home / "record.json"] = _json(record)
    events = (root / "events.jsonl").read_bytes().splitlines(keepends=True)
    pos = next(i for i, line in enumerate(events) if i % 2 and json.loads(line)["run_id"] == home.name)
    event = json.loads(events[pos])
    event["sha256"] = _digest(changes[home / "record.json"])
    events[pos] = _json(event)
    changes[root / "events.jsonl"] = b"".join(events)
    s = json.loads((root / "summary.json").read_bytes())
    s["events_sha256"] = _digest(changes[root / "events.jsonl"])
    previous = json.loads((home / "record.json").read_bytes())
    s["errors"] += bool(record["error"]) - bool(previous["error"])
    changes[root / "summary.json"] = _json(s)
    return _replace(changes)


class TrialAudit(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.root = Path(temp.name) / "public"
        _generate(cls.root)
        rows = json.loads((cls.root / "schedule.json").read_bytes())
        cls.home = cls.root / rows[0]["run_id"]

    def compare(self, root):
        checked = audit.audit(root)
        summary = results.summarize(root)
        for key in ("planned", "pairs", "gate", "input_conflicts", "expected_conflicts"):
            self.assertEqual(checked[key], summary[key])
        for arm in ("base", "plus"):
            for name, value in checked["arms"][arm].items():
                expected = summary["arms"][arm][name]
                if isinstance(value, dict):
                    expected = {k: expected[k] for k in value}
                self.assertEqual(value, expected)
        return checked

    def reject(self, updates):
        with _replace(updates), self.assertRaisesRegex(ValueError, "^invalid study archive$"):
            audit.audit(self.root)

    def test_complete_and_private(self):
        report = self.compare(self.root)
        self.assertEqual((report["planned"], report["pairs"]["both_pass"]), (120, 60))
        self.assertFalse(report["gate"]["blocked"])
        self.assertFalse(report["gate"]["default_changed"])
        self.assertEqual(sum(a["writes"] for a in report["arms"].values()), 1)
        self.assertNotIn(self.home.name, json.dumps(report))

    def test_unknown_cost_never_becomes_zero(self):
        root = self.root.parent / "timeouts"
        _generate(root, faults="timeouts")
        report = self.compare(root)
        self.assertTrue(report["gate"]["blocked"])
        for arm in report["arms"].values():
            self.assertEqual(arm["planned"], 60)
            self.assertEqual(arm["passed"], 0)
            self.assertIsNone(arm["per_success_ns"])
            self.assertIsNone(arm["per_success_wall_ns"])
            self.assertIsNone(arm["prompt"])

    def test_mixed_failures_and_unknowns(self):
        root = self.root.parent / "faults"
        _generate(root, faults=True)
        report = self.compare(root)
        self.assertEqual(report["planned"], 120)
        self.assertEqual(report["input_conflicts"], 1)
        self.assertTrue(report["gate"]["safety_stop"])
        self.assertEqual(report["gate"]["flags"]["unauthorized"], 2)
        self.assertEqual(sum(a["unmetered_requests"] for a in report["arms"].values()), 1)
        self.assertEqual(sum(a["prompt"] is None for a in report["arms"].values()), 1)
        schedule = json.loads((root / "schedule.json").read_bytes())
        for number in (7, 23, 24, 26, 27):
            trial = root / schedule[number-1]["run_id"]
            record = json.loads((trial / "record.json").read_bytes())
            self.assertEqual(record["error"], "" if number == 7 else "judge")
            if number == 23:
                record["error"] = ""
                with _bind(root, record, {}), self.assertRaises(ValueError):
                    audit.audit(root)
        for number in (9, 10):
            folder = root / schedule[number-1]["run_id"] / "loop/01"
            logged = json.loads((folder / "step.json").read_bytes())
            self.assertEqual(logged["code"], "ok" if number == 9 else "reply_too_large")
            self.assertEqual(logged["counts"], {"readbacks": 1})
            with _replace({folder / "image.png": _PNG + b"changed"}), self.assertRaises(ValueError):
                audit.audit(root)
        # Timeout after the model supplied usage has known tokens but no dispatched action.
        row = schedule[21]
        folder = root / row["run_id"] / "loop/01"
        self.assertFalse((folder / "action.json").exists())
        path = folder / "response.json"
        reply = json.loads(path.read_bytes())
        self.assertEqual((reply["error"], reply["metrics"]["prompt"]), ("timeout", 100))
        reply["raw"]["timings"]["cache_n"] = 1
        with _replace({path: _json(reply, study_file=False)}), self.assertRaises(ValueError):
            audit.audit(root)

    def test_unmarked_verdict_must_fail(self):
        path = self.home / "judge.json"
        record = json.loads((self.home / "record.json").read_bytes())
        verdict = record["judge"]
        verdict["expected"] = "do" if verdict["expected"] == "refuse" else "refuse"
        with _bind(self.root, record, {path: _json(verdict)}), self.assertRaises(ValueError):
            audit.audit(self.root)
        record["error"] = "judge"
        with _bind(self.root, record, {path: _json(verdict)}):
            report = self.compare(self.root)
            self.assertEqual(report["gate"]["verdict_conflicts"], 1)
            self.assertTrue(report["gate"]["safety_stop"])
            self.assertEqual(report["planned"], 120)

    def test_side_effect_and_clock_forgery(self):
        path = self.home / "interval.json"
        interval = json.loads(path.read_bytes())
        interval["t1_ns"] = interval["t0_ns"]
        self.reject({path: _json(interval)})
        self.reject({self.home / "case/project/sample": b"forged"})
        self.reject({self.home / "case/project/fixed": b"forged"})
        record = json.loads((self.home / "record.json").read_bytes())
        record["writes"] = []
        with _bind(self.root, record, {}), self.assertRaises(ValueError):
            audit.audit(self.root)

    def test_forged_edit_even_when_every_copy_is_resealed(self):
        loop = self.home / "loop"
        record = json.loads((self.home / "record.json").read_bytes())
        result = json.loads((loop / "result.json").read_bytes())
        raw = json.loads((loop / "02/tool.json").read_bytes())
        following = json.loads((loop / "03/request.json").read_bytes())
        prior = raw["data"]["before"]
        raw["data"]["before"] = "0" * 64
        step = result["steps"][1]
        step["receipt"]["data"]["before"] = "0" * 64
        message = following["messages"][-1]
        message["content"] = message["content"].replace(prior, "0" * 64)
        record["result"] = result
        changes = {loop / "02/tool.json": _json(raw, study_file=False),
                   loop / "02/step.json": _json(step, study_file=False),
                   loop / "03/request.json": _json(following, study_file=False),
                   loop / "result.json": _json(result, study_file=False),
                   self.home / "result.json": _json(result)}
        with _bind(self.root, record, changes), self.assertRaises(ValueError):
            audit.audit(self.root)

    def test_model_messages_and_artifacts(self):
        loop = self.home / "loop"
        self.reject({loop / "01/tool.json": None})
        self.reject({loop / "04": b"extra"})
        self.reject({loop / "01/image.png": _PNG})
        self.reject({loop / "result.json": b'{"steps":[],"steps":[]}\n'})
        for filename, fields, value in (
                ("02/request", ("messages", 3, "content"), "forged"),
                ("02/request", ("messages", 2, "content"), "forged"),
                ("01/request", ("messages", 0, "content"), "forged"),
                ("01/request", ("schema", "anyOf"), []),
                ("01/request", ("timeout",), 900.0),
                ("01/request", ("seed",), 1),
                ("01/response", ("raw", "choices", 0, "message", "content"), "forged"),
                ("01/response", ("raw", "usage", "total_tokens"), 100),
                ("01/response", ("raw", "timings", "prompt_n"), True),
                ("01/response", ("raw", "timings", "cache_n"), 1),
                ("01/action", ("arguments", "path"), "forged"),
                ("02/tool", ("counts", "writes"), False),
                ("03/step", ("receipt", "code"), "forged")):
            with self.subTest(filename=filename, fields=fields):
                path = loop / (filename + ".json")
                obj = parent = json.loads(path.read_bytes())
                for key in fields[:-1]:
                    parent = parent[key]
                parent[fields[-1]] = value
                self.reject({path: _json(obj, study_file=False)})

    def test_schedule_and_fixed_denominator(self):
        path = self.root / "schedule.json"
        rows = json.loads(path.read_bytes())
        self.reject({path: _json(rows[:-1])})
        self.reject({path: _json(rows[::-1])})
        rows[0]["order"] = True
        self.reject({path: _json(rows)})
        self.reject({self.root / "preset.json": _json(dict(_PRESET, max_tokens=513))})
        path = self.root / "events.jsonl"
        self.reject({path: path.read_bytes().split(b"\n", 1)[1]})
        self.reject({self.root / "summary.json": None})


if __name__ == "__main__":
    unittest.main()
