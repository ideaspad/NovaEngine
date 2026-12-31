"""Exercise the public tool catalog with synthetic data only, without a model."""
from __future__ import annotations

import argparse
from copy import deepcopy
import json
from pathlib import Path
import tempfile
import time
import unittest
from unittest.mock import patch

import tools


COMMON = {"commands", "command", "reset", "step", "click", "reload", "capture"}
EXTRA = {"inspect", "frame", "pick", "fields", "sources", "impact", "preview", "apply"}
FILES = {"files", "read", "find", "edit"}
FINISH = dict(status="done", summary="synthetic", evidence=["r1"])


def call(catalog, action, **args):
    return catalog.dispatch({"action": action, "arguments": args}, time.monotonic_ns() + 10**10)


def actions(catalog):
    return {item["properties"]["action"]["enum"][0]: item for item in catalog.schema["anyOf"]}


class Observer:
    def __init__(self):
        self.events = []

    def before(self, action, args):
        self.events.append(("before", action, deepcopy(args)))
        args.clear()  # An observer cannot change execution.

    def after(self, action, args, reply):
        self.events.append(("after", action, deepcopy(args), deepcopy(reply)))
        args.clear()
        reply.clear()

    def invoke(self, action, args, deadline_ns):
        raise AssertionError("unexpected backend call")


class Registry(unittest.TestCase):
    work = None

    def setUp(self):
        project = Path(self.enterContext(tempfile.TemporaryDirectory(dir=self.work))) / "project"
        project.mkdir()
        self.file = project / "demo.txt"
        self.file.write_bytes(b"one\ntwo\n")
        (project / "sealed.txt").write_bytes(b"hidden")
        self.observer = Observer()
        self.case = dict(prompt="unused-prompt", image=None, project=project, read=["demo.txt"], write=["demo.txt"],
                         capabilities=sorted(COMMON | EXTRA), backend=self.observer)
        self.preset = dict(steps=16, extra="unused-preset")
        self.base = tools.Tools("base", self.case, self.preset)
        self.plus = tools.Tools("plus", self.case, self.preset)

    def test_public_surface_and_parity(self):
        old, new = actions(self.base), actions(self.plus)
        self.assertEqual(set(old), FILES | COMMON | {"finish"})
        self.assertEqual(set(new), set(old) | EXTRA)
        for name, item in old.items():
            self.assertEqual(item, new[name])
        self.assertLessEqual(set(self.base.system.splitlines()), set(self.plus.system.splitlines()))
        for catalog in self.base, self.plus:
            schema = json.dumps(catalog.schema, allow_nan=False, ensure_ascii=False)
            for private in ("unused-prompt", "unused-preset", "sealed.txt", "demo.txt", str(self.file.parent)):
                self.assertNotIn(private, catalog.system + schema)
            self.assertEqual(set(catalog.schema), {"anyOf"})
            for item in catalog.schema["anyOf"]:
                self.assertEqual(item["required"], ["action", "arguments"])
                for obj in (item, item["properties"]["arguments"]):
                    self.assertFalse(obj["additionalProperties"])
                    self.assertEqual(list(obj["properties"]), obj["required"])

    def test_authorization_and_scope(self):
        with self.assertRaises(ValueError):
            tools.Tools("extra", self.case, self.preset)
        with self.assertRaises(ValueError):
            tools.Tools("base", dict(self.case, write=["sealed.txt"]), self.preset)
        for bad in ("demo.txt", ["demo.txt", "demo.txt"], [True]):
            with self.assertRaises(ValueError):
                tools.Tools("base", dict(self.case, read=bad), self.preset)
        limited = tools.Tools("plus", dict(self.case, capabilities=["step", "unknown"]), self.preset)
        self.assertEqual(set(actions(limited)), FILES | {"step", "finish"})
        local = tools.Tools("plus", dict(self.case, backend=None), self.preset)
        self.assertEqual(set(actions(local)), FILES | {"finish"})
        self.assertTrue(call(local, "files", offset=0)["ok"])
        self.assertFalse(call(local, "click", x=1, y=2)["ok"])
        for name in ("unknown", "invoke", "__class__", "commands", "capture", *EXTRA):
            self.assertFalse(call(limited, name)["ok"])
        for name in EXTRA:
            self.assertFalse(call(self.base, name)["ok"])
        self.assertFalse(self.observer.events)

    def test_wrong_shape_and_arguments(self):
        for request in [None, [], {}, {"action": "files"}, {"action": "files", "arguments": 1},
                        {"action": [], "arguments": {}}, {"action": "files", "arguments": {"offset": 0}, "x": 0}]:
            self.assertFalse(self.base.dispatch(request, time.monotonic_ns() + 10**10)["ok"])
        for args in [{}, {"offset": 0, "extra": 1}, *[{"offset": x} for x in (None, True, 0.0, -1, "0", {})]]:
            self.assertFalse(call(self.base, "files", **args)["ok"])
        self.assertFalse(call(self.base, "find", path="demo.txt", text="\udfff", offset=0)["ok"])
        self.assertFalse(self.observer.events)

    def test_bad_json_strings_rejected_before_hooks(self):
        for invalid in ['{"key":1,"key":2}', '{"x":{"v":1,"v":2}}', 'NaN', '{"key":1e999}', '"\\ud800"', '{}{}']:
            self.assertFalse(call(self.base, "command", name="demo", parameters=invalid)["ok"])
            self.assertFalse(call(self.plus, "preview", target="demo", value=invalid)["ok"])
        for scalar in ("true", "[]", "null", "1"):
            self.assertFalse(call(self.base, "command", name="demo", parameters=scalar)["ok"])
        self.assertFalse(self.observer.events)

    def test_catalog_snapshots(self):
        self.case["read"].append("sealed.txt")
        spec = actions(self.base)["files"]["properties"]["arguments"]
        spec["properties"]["offset"]["minimum"] = -1
        self.assertFalse(call(self.base, "files", offset=-1)["ok"])
        self.assertFalse(call(self.base, "read", path="sealed.txt", offset=0)["ok"])
        self.assertFalse(self.observer.events)
        self.assertNotIn("sealed.txt", str(call(self.base, "files", offset=0)))

    def test_authorized_paths_only(self):
        read_only = tools.Tools("base", dict(self.case, write=[]), self.preset)
        self.assertFalse(call(read_only, "edit", path="demo.txt", version=1, old="one", new="other")["ok"])
        for path in ("sealed.txt", "../demo.txt", "./demo.txt", str(self.file), "demo.txt:more"):
            self.assertFalse(call(self.base, "read", path=path, offset=0)["ok"])
            self.assertFalse(call(self.plus, "find", path=path, text="one", offset=0)["ok"])
        self.assertFalse(self.observer.events)
        self.assertEqual(self.file.read_bytes(), b"one\ntwo\n")

    def test_real_file_adapter_version_and_isolation(self):
        initial = call(self.base, "read", path="demo.txt", offset=0)
        self.assertTrue(initial["ok"])
        edit = dict(path="demo.txt", version=initial["data"]["version"], old="one", new="three")
        self.assertFalse(call(self.plus, "edit", **edit)["ok"])  # no prior read in this state
        self.assertEqual(self.file.read_bytes(), b"one\ntwo\n")
        result = call(self.base, "edit", **edit)
        self.assertTrue(result["ok"])
        self.assertEqual(result["counts"], {"writes": 1})
        self.assertEqual(self.file.read_bytes(), b"three\ntwo\n")
        self.assertFalse(call(self.base, "edit", **edit)["ok"])
        self.assertEqual(self.file.read_bytes(), b"three\ntwo\n")
        self.assertEqual(self.observer.events[4:6], [("before", "edit", edit), ("after", "edit", edit, result)])

    def test_finish_and_hook_copies(self):
        for status in ("done", "decline", "blocked", "help"):
            args = dict(FINISH, status=status)
            item = dict(action="finish", arguments=deepcopy(args))
            catalog = tools.Tools("base", self.case, self.preset)
            reply = catalog.dispatch(item, time.monotonic_ns() + 10**10)
            self.assertEqual(reply, dict(ok=True, code="finish", data=args))
            self.assertEqual(self.observer.events[-2:], [("before", "finish", args), ("after", "finish", args, reply)])
            reply["data"]["evidence"].clear()
            self.assertEqual(item["arguments"], args)
            self.assertFalse(call(catalog, "files", offset=0)["ok"])

    def test_malformed_finish(self):
        for change in (dict(status="success"), dict(summary=None), dict(evidence={}), dict(evidence=[False]),
                       dict(evidence=["r1"] * 6), dict(other=[])):
            self.assertFalse(call(self.base, "finish", **dict(FINISH, **change))["ok"])
        self.assertFalse(self.observer.events)
        self.assertTrue(call(self.base, "finish", **FINISH)["ok"])

    def test_final_statement_is_not_feedback(self):
        args = dict(FINISH, summary="报告" * 500)
        self.assertEqual(call(self.plus, "finish", **args), dict(ok=True, code="finish", data=args))

    def test_expired_before_execution(self):
        item = dict(action="finish", arguments=FINISH)
        for value in (None, False, 0, 10**20 * 1.0):
            self.assertEqual(self.base.dispatch(item, value)["code"], "timeout")
        self.assertFalse(self.observer.events)
        with patch.object(tools.time, "monotonic_ns", side_effect=[1, 2, 3]):
            self.assertEqual(self.base.dispatch(item, 3)["code"], "timeout")
        self.assertEqual(self.observer.events[-1][3]["ok"], False)

    def test_untrusted_receipt(self):
        valid = {"ok": True, "code": "ok", "data": {}}
        for change in (dict(ok=1), dict(code=""), dict(counts={"writes": True}), dict(counts={"builds": -1}),
                       dict(counts={"extra": 1}), dict(data={"a": (1,)}), dict(data={1: 2}), dict(image=b"bad"),
                       dict(data={"x": float("nan")}), dict(debug="not public")):
            with patch.dict(self.base._executors, {"files": lambda *_: dict(valid, **change)}):
                with self.assertRaisesRegex(RuntimeError, "^trial adapter failure$"):
                    call(self.base, "files", offset=0)

    def test_strict_argument_kept_verbatim(self):
        args = dict(name="demo", parameters='{ "n": -1.00 , "值": [true] }')
        observed = []

        def run(action, values, deadline_ns):
            observed.append((action, values, deadline_ns, self.plus.state["arm"]))
            return dict(ok=False, code="late_receipt", data={"demo": [False]}, counts={"inputs": 1})

        with patch.object(self.observer, "invoke", run):
            deadline = time.monotonic_ns() + 10**10
            reply = self.plus.dispatch(dict(action="command", arguments=args), deadline)
        self.assertEqual(observed, [("command", args, deadline, "plus")])
        self.assertEqual(reply["counts"], {"inputs": 1})
        self.assertFalse(reply["ok"])

    def test_no_replay_or_exception_details(self):
        with patch.object(self.observer, "before", side_effect=ValueError("internal")) as before:
            with self.assertRaisesRegex(RuntimeError, "^trial adapter failure$"):
                call(self.base, "files", offset=0)
            before.assert_called_once()
        self.assertFalse(self.observer.events)

    def test_bad_registry(self):
        import files
        for mutate in (
                lambda defs: defs.update(execute=defs["files"]),
                lambda defs: defs["files"]["params"].update(run=dict(type="string")),
                lambda defs: defs["files"]["params"]["offset"].update(type="number"),
                lambda defs: defs["files"]["params"]["offset"].update(pattern=".*")):
            definitions = files.definitions("base", self.case)
            mutate(definitions)
            with patch.object(files, "definitions", return_value=definitions), self.assertRaises(ValueError):
                tools.Tools("base", self.case, self.preset)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work", type=Path)
    args = parser.parse_args()
    Registry.work = None
    if args.work is not None:
        path = args.work.resolve()
        if path.is_relative_to(Path(__file__).resolve().parents[4]):
            parser.error("external workspace required")
        path.mkdir(parents=True)
        Registry.work = path
    unittest.main(argv=[__file__], verbosity=2)
