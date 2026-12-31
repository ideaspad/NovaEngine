"""Public interface tests. Set NOVA_REF_TYPES to RFTYPE-03 full/types.json
for the additional in-memory RFEDIT project example.
"""

import json
import os
from pathlib import Path
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

import assets


def success(**data):
    return {"ok": True, "code": "ok", "data": data}


def refusal(code):
    return {"ok": False, "code": code, "data": {}}


class Recorder:
    def __init__(self):
        self.calls = []
        self.reply = success()

    def invoke(self, action, args, deadline_ns):
        self.calls.append((action, args.copy(), deadline_ns))
        if isinstance(self.reply, Exception):
            raise self.reply
        return self.reply


class Adapter(unittest.TestCase):
    def setUp(self):
        self.backend = Recorder()
        self.case = dict(backend=self.backend, project=Path("project"),
                         read=["a", "b"], write=["a"],
                         capabilities=["fields", "sources", "impact", "preview", "apply"])
        self.state = dict(arm="plus", deadline_ns=time.monotonic_ns() + 30_000_000_000)

    def call(self, action, **args):
        return assets.execute(action, args, self.case, self.state)

    def preview(self):
        self.backend.reply = success(proposal="first")
        self.assertTrue(self.call("preview", target="public", value="1")["ok"])

    def test_definitions_and_discovery(self):
        for arm in ("base", "", None):
            self.assertEqual(assets.definitions(arm, self.case), {})
        self.assertEqual(assets.definitions("plus", self.case | {"backend": None}), {})
        allowed = assets.definitions("plus", self.case)
        self.assertEqual(set(allowed), set(self.case["capabilities"]))
        for spec in allowed.values():
            self.assertEqual(spec.keys(), {"help", "params"})
            self.assertTrue(spec["help"])
            self.assertTrue(all(v["type"] == "string" for v in spec["params"].values()))
        allowed["preview"]["params"].clear()
        self.assertEqual(assets.definitions("plus", self.case)["preview"]["params"].keys(),
                         {"target", "value"})
        self.case["capabilities"] = ["fields", "unknown"]
        self.assertEqual(set(assets.definitions("plus", self.case)), {"fields"})
        self.assertTrue(self.call("fields", query="")["ok"])

    def test_scope_and_expiry_precede_invocation(self):
        for action in ("apply", "preview", "unknown", "invoke", [], None):
            self.assertFalse(assets.execute(action, {}, self.case, self.state)["ok"])
        self.state["arm"] = "base"
        self.assertFalse(self.call("fields", query="")["ok"])
        self.state["arm"] = "plus"
        for expired in (False, None, -1, 0, float("inf")):
            self.state["deadline_ns"] = expired
            self.assertFalse(self.call("fields", query="")["ok"])
        self.state["deadline_ns"] = time.monotonic_ns() + 10_000_000_000
        for changes in ({"backend": None}, {"capabilities": []}, {"capabilities": "fields"}):
            result = assets.execute("fields", {"query": ""}, self.case | changes, self.state)
            self.assertFalse(result["ok"])
        self.assertEqual(self.backend.calls, [])

    def test_exact_arguments_and_strict_json(self):
        for raw in ("", " ", "01", "true false", "NaN", "[Infinity]", "-Infinity",
                    "\ufeff1", "1e309", "{'x':1}", '{"x":1,"\\u0078":2}', '"\\ud800"',
                    '{"key":{"a":1,"a":2}}', "[" * 2000 + "]" * 1999, [], True, None, 1):
            with self.subTest(raw_type=type(raw)):
                self.assertFalse(self.call("preview", target="public", value=raw)["ok"])
        for bad in (None, [], {"query": ""}, {"target": 0}, {"target": "\ud800"},
                    {"target": " "}, {"target": "public", "version": 1}):
            self.assertFalse(assets.execute("impact", bad, self.case, self.state)["ok"])
        self.assertEqual(self.backend.calls, [])

    def test_deep_valid_json_respects_interpreter_limit(self):
        # Some Python versions support nesting deeper than getrecursionlimit.
        raw = "[" * 2000 + "]" * 2000
        self.backend.reply = success(proposal="nested")
        try:
            json.dumps(json.loads(raw), ensure_ascii=False)
        except RecursionError:
            expected = False
        else:
            expected = True
        self.assertIs(self.call("preview", target="public", value=raw)["ok"], expected)
        self.assertEqual(len(self.backend.calls), int(expected))

    def test_controller_gets_original_arguments_and_deadline(self):
        for i, raw in enumerate(("  1.2300e+2 ", "false", "null", '"中文"', '[1, {"b": 2}]')):
            self.backend.reply = success(proposal=str(i))
            args = {"target": "opaque/value", "value": raw}
            result = self.call("preview", **args)
            self.assertIs(result, self.backend.reply)
            self.assertEqual(self.backend.calls[-1], ("preview", args, self.state["deadline_ns"]))

    def test_read_only_preview_never_authorizes_a_write(self):
        self.case["write"] = []
        self.assertNotIn("apply", assets.definitions("plus", self.case))
        self.preview()
        for write in ([], ["unreadable"], ["a"]):
            self.case["write"] = write
            self.assertFalse(self.call("apply", proposal="first")["ok"])
        self.assertEqual(len(self.backend.calls), 1)

    def test_unknown_token_and_cross_trial_rejected(self):
        self.preview()
        self.assertFalse(self.call("apply", proposal="other")["ok"])
        new_state = dict(arm="plus", deadline_ns=self.state["deadline_ns"])
        self.assertFalse(assets.execute("apply", {"proposal": "first"}, self.case, new_state)["ok"])
        other = Recorder()
        self.case["backend"] = other
        self.assertFalse(self.call("apply", proposal="first")["ok"])
        self.assertEqual(other.calls, [])
        self.assertEqual(len(self.backend.calls), 1)

    def test_project_and_permission_changes_expire_proposal(self):
        for key, changed in (("read", ["a"]), ("project", Path("other")),
                             ("write", ["a", "b"]), ("capabilities", ["apply"])):
            self.backend.reply = success(proposal=key)
            self.assertTrue(self.call("preview", target="public", value="1")["ok"])
            with patch.dict(self.case, {key: changed}):
                self.assertEqual(self.call("apply", proposal=key)["code"], "stale_proposal")
            self.assertFalse(self.call("apply", proposal=key)["ok"])
        self.assertNotIn("apply", [x[0] for x in self.backend.calls])

    def test_repeated_and_invalid_proposals_fail_closed(self):
        self.preview()
        for value in (success(), success(proposal="  "), success(proposal=3), success(proposal="first")):
            self.backend.reply = value | {"counts": {"readbacks": 1}}
            result = self.call("preview", target="public", value="2")
            self.assertFalse(result["ok"])
            self.assertEqual(result["counts"], {"readbacks": 1})
        self.assertFalse(self.call("apply", proposal="first")["ok"])
        self.backend.reply = {"ok": False, "code": "stale", "data": {"proposal": "second"}}
        self.assertIs(self.call("preview", target="public", value="2"), self.backend.reply)
        self.assertFalse(self.call("apply", proposal="second")["ok"])
        self.assertNotIn("apply", [x[0] for x in self.backend.calls])

    def test_no_replay_after_unknown_outcome(self):
        self.preview()
        self.backend.reply = TimeoutError()
        with self.assertRaises(TimeoutError):
            self.call("apply", proposal="first")
        self.assertFalse(self.call("apply", proposal="first")["ok"])
        self.assertEqual(len(self.backend.calls), 2)

    @unittest.skipUnless(os.environ.get("NOVA_REF_TYPES"), "requires RFTYPE-03 full/types.json")
    def test_source_only_rfedit(self):
        root = Path(__file__).resolve().parents[4]
        paths = ["tests/refactor/data", "tools/asset_baker", "tools/binding_generator"]
        with patch.object(sys, "path", [str(root / name) for name in paths] + sys.path):
            import card_fixture as card
            from nova_baker.asset_impact import analyze_source
            from nova_baker.placement_patch import plan_patch, verify_patch

        with tempfile.TemporaryDirectory() as work:
            folder = Path(work) / "project"
            card.make_project(folder, Path(os.environ["NOVA_REF_TYPES"]))
            initial = {p.relative_to(folder).as_posix(): p.read_bytes()
                       for p in folder.rglob("*") if p.is_file()}

        # Controller-owned field mapping and permissions, never a user path.
        # This source-only example has no concurrent writers or live process.
        address = dict(rootGuid=card.SCENE_GUID, placements=["16", "4"], node="9",
                       component="11", typeGuid="d100000000000001", stableId="2", field="opacity")

        class Snapshot:
            def __init__(self):
                self.files = initial.copy()
                self.plans = {}

            def invoke(self, action, args, deadline_ns):
                if time.monotonic_ns() >= deadline_ns:
                    return refusal("timeout")
                if action == "fields":
                    return success(targets=["left.opacity"] if args["query"] in "left.opacity" else [])
                if action != "apply" and args["target"] != "left.opacity":
                    return refusal("unknown_target")
                facts = analyze_source(self.files, address)
                if action == "sources":
                    return success(layer=facts["layer"], value=facts["authored"])
                if action == "impact":
                    return success(references=facts["references"])
                if action == "preview":
                    expected = dict(effective=facts["authored"], overrideExists=facts["override"]["supplied"])
                    params = dict(expected=expected, raw_value=args["value"].encode())
                    candidate, edit = plan_patch(self.files, address, **params)
                    if edit["file"] != card.SCENE_PATH:
                        return refusal("outside_scope")
                    token = str(len(self.plans) + 1)
                    self.plans[token] = facts["readSet"], candidate, params
                    return success(proposal=token)
                read_set, candidate, params = self.plans[args["proposal"]]
                if facts["readSet"] != read_set:
                    return refusal("version_changed")
                verify_patch(self.files, candidate, address, **params)
                self.files = candidate
                return success() | {"counts": {"writes": 1}}

        project = Snapshot()
        self.case.update(backend=project, read=list(initial), write=[card.SCENE_PATH])
        target, = self.call("fields", query="")["data"]["targets"]
        self.assertFalse(self.call("sources", target=card.SCENE_PATH)["ok"])
        self.assertEqual(self.call("sources", target=target)["data"]["value"], 1)
        self.assertGreater(self.call("impact", target=target)["data"]["references"]["inRoot"], 1)
        stale = self.call("preview", target=target, value="0.75")["data"]["proposal"]
        self.assertEqual(project.files, initial)
        project.files[card.CARD_PATH] += b"\n"
        self.assertEqual(self.call("apply", proposal=stale)["code"], "version_changed")
        self.assertEqual(project.files[card.SCENE_PATH], initial[card.SCENE_PATH])
        fresh = self.call("preview", target=target, value="0.75")["data"]["proposal"]
        before = project.files.copy()
        self.assertEqual(self.call("apply", proposal=fresh)["counts"], {"writes": 1})
        self.assertFalse(self.call("apply", proposal=fresh)["ok"])
        self.assertEqual(self.call("sources", target=target)["data"], {"layer": "placement", "value": 0.75})
        self.assertEqual({key for key in before if before[key] != project.files[key]}, {card.SCENE_PATH})
        scene = json.loads(project.files[card.SCENE_PATH])
        self.assertEqual(scene["children"][1], json.loads(initial[card.SCENE_PATH])["children"][1])


if __name__ == "__main__":
    unittest.main()
