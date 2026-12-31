"""Public, offline RFFLOW-03 checks. No model, game process or device required."""

import importlib.util
import json
from pathlib import Path
import time
import unittest

import runtime
from tools import Tools


BASE = ["commands", "command", "reset", "step", "click", "reload"]
PARAMETERS = ' { "input" : "North", "elapsedNs" : 20 } '
MOVE = {"name": "move", "parameters": PARAMETERS}


class Recorder:
    def __init__(self):
        self.calls = []
        self.reply = dict(ok=False, code="not_observed", data={"execution": "unknown"})

    def invoke(self, action, args, deadline_ns):
        self.calls.append((action, args, deadline_ns))
        return self.reply


class RuntimeTests(unittest.TestCase):
    def setUp(self):
        self.backend = Recorder()
        self.case = dict(capabilities=BASE + ["inspect"], backend=self.backend, read=[], write=[])
        self.deadline = time.monotonic_ns() + 30_000_000_000
        self.state = dict(arm="plus", deadline_ns=self.deadline)

    def test_catalog_is_local_and_requires_a_controller(self):
        self.assertEqual(list(runtime.definitions("base", self.case)), BASE)
        actions = runtime.definitions("plus", self.case)
        self.assertEqual(list(actions), BASE + ["inspect"])
        actions["step"]["params"]["count"]["minimum"] = 0
        self.assertEqual(runtime.definitions("base", self.case)["step"]["params"]["count"]["minimum"], 1)
        case = dict(self.case, capabilities=["reset", "inspect", "other"])
        self.assertEqual(list(runtime.definitions("base", case)), ["reset"])
        self.assertEqual(runtime.definitions("unknown", case), {})
        for diff in (dict(backend=None), dict(backend=object()), dict(capabilities="reset")):
            invalid = self.case | diff
            self.assertEqual(runtime.definitions("plus", invalid), {})
            self.assertFalse(runtime.execute("reset", {}, invalid, self.state)["ok"])
        self.assertEqual(self.backend.calls, [])

    def test_exact_invocation_and_unaltered_receipts(self):
        for action, args in (("commands", {}), ("command", MOVE), ("reset", {}), ("step", {"count": 2}),
                             ("click", {"x": 0, "y": 7}), ("reload", {}), ("inspect", {"query": "状态"})):
            reply = runtime.execute(action, args, self.case, self.state)
            self.assertEqual(reply, self.backend.reply)
            self.assertEqual(self.backend.calls.pop(), (action, args, self.deadline))
        self.assertEqual(self.backend.calls, [])
        self.assertEqual(MOVE["parameters"], PARAMETERS)

    def test_reject_invalid_shapes_and_strict_json_without_calling(self):
        for action, args in (("other", {}), ("reset", {"session": "foreign"}), ("step", []),
                             ("step", {"count": True}), ("step", {"count": 0}), ("step", {"count": 2.0}),
                             ("click", {"x": 0}), ("click", {"x": -1, "y": 2}),
                             ("click", {"x": 0, "y": False}), ("inspect", {"query": "\ud800"}),
                             ("command", dict(MOVE, name="")), ("command", dict(MOVE, parameters={}))):
            with self.subTest(action=action, args=args):
                self.assertFalse(runtime.execute(action, args, self.case, self.state)["ok"])
        for bad in ('[]', 'null', '{"x":1}{}', '{"x":1,}', '{"x":{"a":1,"a":2}}',
                    '{"a":1,"\\u0061":2}', '{"x":NaN}', '{"x":1e500}', '{"x":"\\ud800"}'):
            with self.subTest(bad=bad):
                reply = runtime.execute("command", dict(MOVE, parameters=bad), self.case, self.state)
                self.assertEqual(reply, dict(ok=False, code="invalid_parameters", data={}))
        self.assertEqual(self.backend.calls, [])

    def test_scope_cannot_move_to_another_attempt_or_gain_grants(self):
        state = dict(self.state, arm="base")
        self.case["capabilities"] = ["commands", "inspect"]
        runtime.execute("commands", {}, self.case, state)
        other = Recorder()
        self.assertFalse(runtime.execute("inspect", {"query": "status"}, self.case, state)["ok"])
        self.assertFalse(runtime.execute("reload", {}, self.case, state)["ok"])
        self.assertFalse(runtime.execute("commands", {}, dict(self.case), state)["ok"])
        state["arm"] = "plus"
        self.assertFalse(runtime.execute("inspect", {"query": "status"}, self.case, state)["ok"])
        state["arm"] = "base"
        self.case["capabilities"].append("reload")
        self.assertFalse(runtime.execute("reload", {}, self.case, state)["ok"])
        self.case["capabilities"].remove("reload")
        self.case["backend"] = other
        self.assertFalse(runtime.execute("commands", {}, self.case, state)["ok"])
        self.assertEqual(len(self.backend.calls), 1)
        self.assertEqual(other.calls, [])
        runtime.execute("commands", {}, self.case, self.state)
        self.assertEqual(len(other.calls), 1)

    def test_deadline_is_required_and_strict(self):
        for expired in (None, True, self.deadline * 1.0, time.monotonic_ns()):
            state = dict(self.state, deadline_ns=expired)
            reply = runtime.execute("reset", {}, self.case, state)
            self.assertEqual(reply, dict(ok=False, code="timeout", data={}))
        self.assertEqual(self.backend.calls, [])

    def test_uncertain_execution_is_not_retried(self):
        class Interrupted(Recorder):
            def invoke(self, action, args, deadline_ns):
                super().invoke(action, args, deadline_ns)
                raise OSError("private controller detail")

        backend = Interrupted()
        tools = Tools("base", dict(self.case, backend=backend), {"steps": 3})
        with self.assertRaisesRegex(RuntimeError, "^trial adapter failure$"):
            tools.dispatch(dict(action="reload", arguments={}), self.deadline)
        self.assertEqual(backend.calls, [("reload", {}, self.deadline)])


# Reuse RFOBS-01's public hello fixture and nova_observe.Session validator.
# Only receipts are scripted. The validator checks real protocol invariants,
# so this exercises the adapter without claiming a live step or presentation.
_path = Path(__file__).resolve().parents[2] / "session/test_observe.py"
_spec = importlib.util.spec_from_file_location("public_observer_fixture", _path)
_fixture = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_fixture)


class ManagedExample:
    """Test controller with one declared project command and a read-only query."""

    def __init__(self):
        hello = _fixture.hello()
        self.session = _fixture.observer.Session(hello, hello["buildId"], True)
        self.requests = []
        self.receipt = dict(hello, op="step", input="North", elapsedNs=20, seq=1, frame=1, timeNs=20,
                            execution="applied", observation="failed", capabilities=None)

    def invoke(self, action, args, deadline_ns):
        if action == "inspect" and args["query"] == "status":
            cmd = {"op": "query"}
        elif action == "command" and args["name"] == "move":
            data = json.loads(args["parameters"])
            if (data.keys() != {"input", "elapsedNs"} or type(data["input"]) is not str
                    or not _fixture.observer.integer(data["elapsedNs"])):
                return dict(ok=False, code="invalid_parameters", data={})
            cmd = dict(op="step", input=data["input"], elapsedNs=data["elapsedNs"])
        else:
            return dict(ok=False, code="denied", data={})
        try:
            self.session.preflight([cmd])
        except ValueError:
            return dict(ok=False, code="precondition", data={})
        if time.monotonic_ns() >= deadline_ns:
            return dict(ok=False, code="timeout", data={})
        self.requests.append(self.session.request(cmd))
        known = self.session.accept(cmd, self.receipt)
        return dict(ok=known, code="observed" if known else "unknown", data=self.receipt,
                    counts={"inputs": 1} if cmd["op"] == "step" else {})


class ObserverTests(unittest.TestCase):
    def setUp(self):
        self.backend = ManagedExample()
        case = dict(capabilities=["command", "inspect"], backend=self.backend, read=[], write=[])
        self.tools = Tools("plus", case, {"steps": 16})
        self.deadline = time.monotonic_ns() + 30_000_000_000

    def send(self, action, **args):
        return self.tools.dispatch(dict(action=action, arguments=args), self.deadline)

    def test_declaration_and_preconditions_before_step(self):
        for name, text in (("query", "{}"), ("__class__", "{}"), ("move", '{"op":"reset"}'),
                           ("move", '{"input":"North","elapsedNs":true}'),
                           ("move", '{"input":"North","elapsedNs":22}'),
                           ("move", '{"input":"South","elapsedNs":2}')):
            self.assertFalse(self.send("command", name=name, parameters=text)["ok"])
        self.assertEqual(self.backend.requests, [])

    def test_applied_with_failed_observation_then_separate_query(self):
        reply = self.send("command", **MOVE)
        self.assertFalse(reply["ok"])
        self.assertEqual(reply["data"]["execution"], "applied")
        self.assertIsNone(reply["data"]["state"])
        self.assertEqual(reply["counts"], {"inputs": 1})
        self.backend.receipt.update(op="query", seq=2, input=None, elapsedNs=None, execution="read",
                                    observation="available", business="known", state={"location": 5, "reward": False})
        query = self.send("inspect", query="status")
        self.assertTrue(query["ok"])
        self.assertEqual(query["counts"], {})
        self.assertEqual(query["data"]["frame"], 1)
        self.assertEqual(query["data"]["presented"], "unknown")
        self.assertEqual([r["op"] for r in self.backend.requests], ["step", "query"])
        self.assertIsNone(reply["data"]["state"])

    def test_stale_or_unproven_receipt_never_advances_the_cursor(self):
        for mismatch in (dict(session="c" * 32), dict(buildId="d" * 64), dict(generation=2),
                         dict(seq=2), dict(frame=2), dict(presented="yes")):
            with self.subTest(mismatch=mismatch):
                backend = ManagedExample()
                backend.receipt.update(mismatch)
                case = dict(backend=backend, capabilities=["command"])
                with self.assertRaises(ValueError):
                    runtime.execute("command", MOVE, case, dict(arm="base", deadline_ns=self.deadline))
                self.assertEqual(len(backend.requests), 1)
                self.assertEqual(backend.session.seq, 0)


if __name__ == "__main__":
    unittest.main()
