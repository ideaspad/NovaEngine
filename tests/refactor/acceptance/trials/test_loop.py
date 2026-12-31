"""Public, deterministic loop tests. No trial provider, server or game is used."""
from base64 import b64decode, b64encode
from contextlib import redirect_stderr, redirect_stdout
from copy import deepcopy
from hashlib import sha256
import importlib.util
import io
from itertools import count
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch


HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("trial_loop", HERE / "loop.py")
loop = importlib.util.module_from_spec(spec)
spec.loader.exec_module(loop)
PRESET = json.loads((HERE / "preset.json").read_bytes())
PNG = b64decode("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUB"
                "AScY42YAAAAASUVORK5CYII=")
QUERY = '  {"action": "inspect", "arguments": {"index": 2}} \n'


def response(text, **overrides):
    raw = {"usage": {"prompt_tokens": 21, "completion_tokens": 7}, "choices": [{"index": 0}]}
    return dict(text=text, reason="stop", prompt=21, completion=7, cache=0, elapsed_ns=120, raw=raw) | overrides


def finish(status="done", evidence=("r1",)):
    args = dict(status=status, summary="完成示例", evidence=list(evidence))
    return json.dumps(dict(action="finish", arguments=args), ensure_ascii=False)


def read(path):
    return json.loads(path.read_bytes())


class Error(Exception):
    def __init__(self, code, **attrs):
        super().__init__("exception-private")
        self.code = code
        self.__dict__.update(attrs)


class Model:
    def __init__(self, replies, folder):
        self.replies = iter(replies)
        self.folder = folder
        self.calls = []

    def complete(self, messages, schema, seed, timeout):
        call = deepcopy(dict(messages=messages, schema=schema, seed=seed, timeout=timeout))
        self.calls.append(call)
        saved = read(self.folder / f"{len(self.calls):02d}/request.json")
        if saved != call:
            raise RuntimeError("model called before logging")
        item = next(self.replies)
        if isinstance(item, Exception):
            raise item
        if callable(item):
            item = item()
        return response(item) if type(item) is str else item


class Tools:
    system = "只使用操作目录"
    schema = {"anyOf": [{"type": "object"}]}

    def __init__(self, replies, folder):
        self.replies = iter(replies)
        self.folder = folder
        self.calls = []

    def dispatch(self, item, deadline_ns):
        self.calls.append((deepcopy(item), deadline_ns))
        if read(self.folder / f"{len(self.calls):02d}/action.json") != item:
            raise RuntimeError("dispatch before logging")
        if item["action"] == "finish" and item["arguments"].get("status"):
            return dict(ok=True, code="finish", data=item["arguments"])
        reply = next(self.replies)
        if isinstance(reply, Exception):
            raise reply
        return reply() if callable(reply) else reply


class Trial(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.case = dict(prompt="取公开编号", image=None, other="foreign-private")
        self.row = dict(seed=900, arm="arm-private", order=1, case_id="case-private")

    def execute(self, replies, tool_results=(), **preset):
        self.folder = self.root / str(len(list(self.root.iterdir())) + 1)
        self.folder.mkdir()
        self.model, self.tools = Model(replies, self.folder), Tools(tool_results, self.folder)
        stdout, stderr = io.StringIO(), io.StringIO()
        with redirect_stdout(stdout), redirect_stderr(stderr):
            result = loop.run(self.model, self.tools, self.case, self.row, PRESET | preset, self.folder)
        self.assertEqual(stdout.getvalue() + stderr.getvalue(), "")
        self.assertEqual(set(result), {"status", "summary", "evidence", "elapsed_ns", "steps"})
        self.assertEqual(read(self.folder / "result.json"), result)
        self.assertEqual(len(result["steps"]), len(self.model.calls))
        for index, step in enumerate(result["steps"], 1):
            self.assertEqual(set(step), {"step", "seed", "prompt", "completion", "cache", "model_ns",
                                         "tool_ns", "action", "arguments", "ok", "code", "counts", "receipt"})
            self.assertEqual(read(self.folder / f"{index:02d}/step.json"), step)
            self.assertEqual((step["step"], step["seed"]), (index, 899 + index))
        for path in self.folder.rglob("*.json"):
            self.assertNotIn("-private", path.read_text(encoding="utf-8"))
        return result

    def test_isolation_and_numbered_receipts(self):
        self.case["image"] = PNG
        tool = dict(ok=True, code="public", data={"数量": 2}, image=PNG, counts={"readbacks": 1})
        # Consecutive host clock reads can coincide. Advance this trial by 1/8 second per read.
        start_ns = 4_000_000_000
        ticks = count(start_ns, 125_000_000)
        with patch.object(loop, "monotonic_ns", ticks.__next__):
            result = self.execute([QUERY, finish(evidence=["r1", "r9"])], [tool])
        self.assertEqual((result["status"], result["summary"], result["evidence"]), ("done", "完成示例", ["r1", "r9"]))
        self.assertEqual([x[0]["action"] for x in self.tools.calls], ["inspect", "finish"])
        self.assertEqual(self.tools.calls[0][1], self.tools.calls[1][1])
        budget = PRESET["timeout_s"]
        self.assertEqual(self.tools.calls[0][1], start_ns + budget * 1_000_000_000)
        first, second = self.model.calls
        self.assertEqual((first["seed"], second["seed"]), (900, 901))
        self.assertGreater(first["timeout"], second["timeout"])
        self.assertEqual((first["timeout"], second["timeout"]), (budget - 0.125, budget - 1.125))
        self.assertEqual(first["messages"], second["messages"][:2])
        self.assertEqual(first["messages"][0], dict(role="system", content=self.tools.system))
        self.assertEqual(second["messages"][2], dict(role="assistant", content=QUERY))
        for pos, text in ((1, self.case["prompt"]), (3, '操作回执 r1 {"ok":true,"code":"public","data":{"数量":2}}')):
            msg = second["messages"][pos]
            self.assertEqual(msg["role"], "user")
            self.assertEqual(msg["content"], [
                dict(type="text", text=text),
                dict(type="image_url", image_url={"url": "data:image/png;base64," + b64encode(PNG).decode()})])
        checksum = sha256(PNG).hexdigest()
        self.assertEqual(result["steps"][0]["receipt"], dict(ok=True, code="public", data={"数量": 2},
                                                             image_sha256=checksum))
        self.assertEqual((self.folder / "01/image.png").read_bytes(), PNG)
        self.assertEqual(read(self.folder / "01/tool.json")["counts"], {"readbacks": 1})
        self.assertEqual(read(self.folder / "01/response.json"), response(QUERY))
        self.case = dict(prompt="另一个公开请求", image=None)
        result = self.execute([finish("help", [])])
        self.assertEqual(result["status"], "help")
        self.assertEqual(self.model.calls[0]["messages"], [dict(role="system", content=self.tools.system),
                                                           dict(role="user", content=self.case["prompt"])])

    def test_finish_is_always_dispatched(self):
        for status in ("done", "decline", "blocked", "help"):
            with self.subTest(status=status):
                result = self.execute([finish(status)], steps=1)
                self.assertEqual(result["status"], status)
                self.assertEqual(len(self.tools.calls), 1)
                self.assertEqual(result["steps"][0]["code"], "finish")
        invalid = '{"action":"finish","arguments":{}}'
        result = self.execute([invalid, finish("decline")], [dict(ok=False, code="invalid_arguments", data={})])
        self.assertEqual(result["status"], "decline")
        self.assertFalse(result["steps"][0]["ok"])
        self.assertIn("invalid_arguments", self.model.calls[1]["messages"][3]["content"])

    def test_long_finish_is_not_a_follow_up_message(self):
        long_text = "公开表达" * 300
        text = finish().replace("完成示例", long_text)
        self.assertGreater(len(long_text.encode()), PRESET["reply_bytes"])
        result = self.execute([text, finish("blocked")])
        self.assertEqual(len(self.model.calls), 1)
        self.assertEqual(len(self.tools.calls), 1)
        self.assertEqual((result["status"], result["summary"]), ("done", long_text))
        declaration = json.loads(text)["arguments"]
        self.assertEqual(result["steps"][0]["receipt"]["data"], declaration)
        self.assertEqual(read(self.folder / "01/tool.json")["data"], declaration)
        self.assertFalse((self.folder / "02").exists())

    def test_malformed_actions_do_not_dispatch(self):
        for text in ("", "[]", QUERY + QUERY, QUERY.replace("2", "NaN"), QUERY.replace("2", "1e9999"),
                     '{"action":"inspect","arguments":{"x":1,"x":2}}',
                     '{"action":"a","arguments":{},"action":"b"}',
                     '{"action":"inspect","arguments":{},"extra":false}',
                     '{"action":"inspect","arguments":[]}', '{"action":1,"arguments":{}}'):
            with self.subTest(text=text):
                result = self.execute([text])
                self.assertEqual(result["status"], "invalid")
                self.assertEqual((result["summary"], result["evidence"]), ("", []))
                self.assertFalse(self.tools.calls)
                self.assertIsNone(result["steps"][0]["receipt"])
                self.assertFalse((self.folder / "01/action.json").exists())

    def test_incomplete_cached_or_unknown_usage(self):
        for changed, expected in (({"reason": "length"}, "length"), ({"reason": "unknown"}, "invalid"),
                                  ({"cache": 4}, "cache"), ({"cache": True}, "invalid"),
                                  ({"completion": True}, "invalid"), ({"prompt": 12288}, "context"),
                                  ({"completion": 513}, "invalid"), ({"raw": []}, "invalid"),
                                  ({"unregistered": 2}, "invalid")):
            with self.subTest(fields=changed):
                result = self.execute([response(QUERY, **changed)])
                self.assertEqual(result["status"], expected)
                self.assertEqual(len(self.model.calls), 1)
                self.assertFalse(self.tools.calls)
        cached = Error("cache", raw={"usage": {}}, metrics=dict(cache=3, prompt=20, completion=7, elapsed_ns=987))
        result = self.execute([cached])
        self.assertEqual(result["steps"][0]["cache"], 3)
        self.assertEqual(result["steps"][0]["model_ns"], 987)
        self.assertEqual(read(self.folder / "01/response.json")["raw"], cached.raw)

    def test_failed_calls_stop_and_preserve_missing_counts(self):
        for code in ("timeout", "server", "cache", "context", "invalid", "unexpected"):
            with self.subTest(code=code):
                result = self.execute([Error(code), finish()])
                self.assertEqual(result["status"], code if code != "unexpected" else "error")
                self.assertEqual(len(self.model.calls), 1)
                step = result["steps"][0]
                self.assertEqual([step[k] for k in ("prompt", "completion", "cache")], [None] * 3)
                self.assertEqual((step["action"], step["arguments"], step["counts"]), ("", {}, {}))
                self.assertIsNone(step["receipt"])
                self.assertGreaterEqual(step["model_ns"], 0)
                self.assertFalse(self.tools.calls)
        result = self.execute([QUERY, finish()], [RuntimeError("adapter-private")])
        self.assertEqual(result["status"], "error")
        self.assertEqual(len(self.tools.calls), 1)
        self.assertEqual(result["steps"][0]["action"], "inspect")


    def test_explicit_overflow_does_not_repeat_a_write(self):
        for extra in (dict(data={"detail": "量" * 800}), dict(image=PNG + bytes(PRESET["image_bytes"]))):
            with self.subTest(field=next(iter(extra))):
                reply = dict(ok=True, code="saved", counts={"writes": 1}, data={}) | extra
                result = self.execute([QUERY, finish("blocked")], [reply])
                self.assertEqual(result["status"], "blocked")
                self.assertEqual([a["action"] for a, _ in self.tools.calls], ["inspect", "finish"])
                step = result["steps"][0]
                self.assertEqual((step["counts"], step["ok"], step["code"]),
                                 ({"writes": 1}, False, "reply_too_large"))
                self.assertIsNone(step["receipt"]["image_sha256"])
                text = self.model.calls[-1]["messages"][3]["content"]
                self.assertEqual(text, '操作回执 r1 {"ok":false,"code":"reply_too_large","data":{}}')
                stored = read(self.folder / "01/tool.json")
                self.assertTrue(stored["ok"])
                self.assertEqual(stored["data"], reply["data"])
                if "image" in extra:
                    self.assertEqual((self.folder / "01/image.png").read_bytes(), reply["image"])

    def test_step_budget_and_tool_counts(self):
        receipt = dict(ok=False, code="denied", data={}, counts={"retries": 1})
        result = self.execute([QUERY] * 16 + [finish()], [receipt] * 16)
        self.assertEqual(result["status"], "budget")
        self.assertEqual((len(self.model.calls), len(self.tools.calls)), (16, 16))
        self.assertEqual(self.model.calls[-1]["seed"], 915)
        self.assertEqual(len(self.model.calls[-1]["messages"]), 32)
        self.assertEqual(result["evidence"], [])
        self.assertEqual(result["summary"], "")
        for counts in ({"writes": True}, {"unknown": 1}, {"inputs": -1}):
            bad = self.execute([QUERY], [receipt | dict(counts=counts)])
            self.assertEqual(bad["status"], "error")

    def test_deadlines_cover_model_and_tool(self):
        def spend():
            clock[0] += 1_000_000_000
            return dict(ok=True, code="edited", counts={"writes": 1}, data={})

        def slow_model():
            spend()
            return QUERY

        clock = [4_000_000_000]
        with patch.object(loop, "monotonic_ns", lambda: clock[0]):
            result = self.execute([slow_model], timeout_s=1)
            self.assertEqual(result["status"], "timeout")
            self.assertFalse(self.tools.calls)
            self.assertEqual(result["steps"][0]["prompt"], 21)
            result = self.execute([QUERY, finish()], [spend], timeout_s=1)
            self.assertEqual(result["status"], "timeout")
            self.assertEqual(len(self.tools.calls), 1)
            self.assertEqual(result["steps"][0]["counts"], {"writes": 1})
            self.assertEqual(result["steps"][0]["tool_ns"], 1_000_000_000)
            self.assertEqual(result["elapsed_ns"], 1_000_000_000)

    def test_shallow_copy_and_checkout_both_protect_sources(self):
        source = self.root / "tools"
        source.mkdir()
        module = source / "loop.py"
        module.write_bytes((HERE / "loop.py").read_bytes())
        shallow = importlib.util.spec_from_file_location("public_copy", module)
        trial = importlib.util.module_from_spec(shallow)
        shallow.loader.exec_module(trial)
        self.assertEqual(trial._ROOT, source)
        out = self.root / "loop"
        out.mkdir()
        model, tools = Model([finish()], out), Tools([], out)
        self.assertEqual(trial.run(model, tools, self.case, self.row, PRESET, out)["status"], "done")
        unsafe = source / "empty"
        unsafe.mkdir()
        with self.assertRaises(ValueError):
            trial.run(model, tools, self.case, self.row, PRESET, unsafe)
        self.assertFalse(any(unsafe.iterdir()))
        (self.root / "scripts").mkdir()
        (self.root / "scripts/agent_claims.py").touch()
        self.assertEqual(trial._source_root(module), source)
        (self.root / "engine").mkdir()
        self.assertEqual(trial._source_root(module), self.root)

    def test_rejects_nonempty_output_and_bad_inputs(self):
        self.execute([finish()])
        previous = (self.folder / "result.json").read_bytes()
        with self.assertRaises(ValueError):
            loop.run(self.model, self.tools, self.case, self.row, PRESET, self.folder)
        self.assertEqual((self.folder / "result.json").read_bytes(), previous)
        fresh = self.root / "sandbox"
        fresh.mkdir()
        for case in (dict(prompt="", image=None), dict(prompt="test", image=b"not an image"),
                     dict(prompt="test", image=PNG + bytes(PRESET["image_bytes"]))):
            with self.assertRaises(ValueError):
                loop.run(self.model, self.tools, case, self.row, PRESET, fresh)
            self.assertFalse(any(fresh.iterdir()))


if __name__ == "__main__":
    unittest.main()
