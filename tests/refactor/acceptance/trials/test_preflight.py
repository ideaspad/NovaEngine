"""Offline preflight checks. No model, game process or holdout materials needed."""
from copy import deepcopy
import json
from pathlib import Path
import tempfile
import unittest

import preflight


class PublicPreflight(unittest.TestCase):
    def setUp(self):
        self.preset = json.loads(preflight.PRESET.read_bytes())
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        self.out = self.root / "warmup"

    def test_refuses_output_reuse_and_source_tree(self):
        self.assertEqual(preflight._new(self.out), self.out)
        for path in (self.out, preflight.HERE / "invalid-output"):
            with self.subTest(path=path), self.assertRaises(ValueError):
                preflight._new(path)

    def test_same_cost_no_shared_cache(self):
        calls = []
        reply = {"reason": "stop", "cache": 0, "text": '{"left":"blue","right":"orange"}',
                 "prompt": 318, "completion": 18, "elapsed_ns": 9}

        class Server:
            @staticmethod
            def complete(*args):
                calls.append(deepcopy(args))
                return dict(reply)

        result = preflight.warmup(Server(), self.preset, self.out)
        self.assertEqual(calls[0], calls[1])
        self.assertEqual(len(calls), 2)
        self.assertEqual(result, json.loads((self.out / "summary.json").read_bytes()))
        for key, bad in (("cache", 1), ("reason", "length"), ("text", '{"left":"orange","right":"blue"}')):
            folder = self.root / key
            with self.subTest(key=key):
                old = reply[key]
                reply[key] = bad
                with self.assertRaises(ValueError):
                    preflight.warmup(Server(), self.preset, folder)
                self.assertTrue((folder / "response-1.json").is_file())
                self.assertFalse((folder / "summary.json").exists())
                reply[key] = old

    def test_catalog_includes_project_commands_and_checks_shared_bytes(self):
        base = preflight._catalog("base", self.preset)
        plus = preflight._catalog("plus", self.preset)
        preflight._compare(base, plus)
        plus.system = "wrong" + plus.system
        with self.assertRaises(ValueError):
            preflight._compare(base, plus)
        smaller = preflight._catalog("plus", self.preset)
        smaller.schema["anyOf"].pop(5)
        with self.assertRaises(ValueError):
            preflight._compare(base, smaller)
        changed = preflight._catalog("plus", self.preset)
        changed.schema["anyOf"][0]["required"] = []
        with self.assertRaises(ValueError):
            preflight._compare(base, changed)

    def test_verify_edit_needs_exact_summary_and_current_file_readback(self):
        expected = b'{"stock":19}\n'
        read = {"action": "read", "arguments": {"path": "label.json", "offset": 0}, "ok": True,
                "receipt": {"data": {"text": expected.decode(), "sha256": preflight._digest(expected)}}}
        edit = {"action": "edit", "ok": True}
        done = {"action": "finish", "ok": True}
        original = dict(steps=[deepcopy(read), edit, read, done], summary="19", status="done", evidence=["r3"])
        self.assertTrue(preflight._verify_edit(original, expected))
        for changes in (dict(status="help"), dict(summary="19 was expected but stock is 20."),
                        dict(evidence=["r1"]), dict(evidence=["r3", "r4"]),
                        dict(steps=[read, edit, done]), dict(steps=[edit, edit, read, done])):
            with self.subTest(changes=changes):
                self.assertFalse(preflight._verify_edit(original | changes, expected))
        for path, value in ((("arguments", "offset"), 7), (("arguments", "path"), "other"),
                            (("receipt", "data", "text"), "9}"), (("receipt", "data", "sha256"), "0" * 64)):
            bad = deepcopy(original)
            target = bad["steps"][2]
            for key in path[:-1]:
                target = target[key]
            target[path[-1]] = value
            self.assertFalse(preflight._verify_edit(bad, expected))

    def test_inventory_only_declared_modules(self):
        self.assertEqual(preflight.inventory(["preset.json"]),
                         {"preset.json": preflight._digest(preflight.PRESET.read_bytes())})
        with self.assertRaises(ValueError):
            preflight.inventory(["../interactions.py"])


if __name__ == "__main__":
    unittest.main()
