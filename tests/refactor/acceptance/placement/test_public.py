"""Check the exercise harness offline. No local server, window or game process."""
from __future__ import annotations

from copy import deepcopy
from importlib.util import module_from_spec, spec_from_file_location
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

spec = spec_from_file_location("public_placement", Path(__file__).with_name("run.py"))
app = module_from_spec(spec)
spec.loader.exec_module(app)


def candidates():
    def choice(identifier, chain, x):
        target = dict(rootGuid="abc", placements=[chain, "4"], node="9", component="11",
                      field="opacity", typeGuid="def", stableId="2")
        return dict(id=identifier, current=1, point=[x, 258], address=target)
    return [choice("first", "17", 680), choice("second", "16", 200)]


class Server:
    def __init__(self, result):
        self.calls = []
        self.result = result

    def complete(self, messages, schema, seed, timeout):
        self.calls.append((messages, schema, seed, timeout))
        if isinstance(self.result, Exception):
            raise self.result
        return dict(text=self.result, reason="stop", prompt=51, completion=9, cache=0, elapsed_ns=13, raw={})


class PublicRun(unittest.TestCase):
    def test_scripted_has_no_model_and_never_uses_array_index(self):
        rows = candidates()
        result = app.scripted(rows)
        self.assertEqual(result, app.scripted(rows[::-1]))
        self.assertEqual(result["decision"], {"action": "propose", "id": "first", "value": 0.5})
        self.assertIsNone(result["response"])
        with self.assertRaises(ValueError):
            app.scripted(rows[:1] * 2)
        with self.assertRaises(ValueError):
            app.scripted(rows[1:])

    def test_model_can_be_wrong_or_stop_and_never_get_a_replacement(self):
        for response in (dict(action="propose", id="second", value=0.3),
                         dict(action="decline"), dict(action="blocked")):
            with self.subTest(decision=response), tempfile.TemporaryDirectory() as folder:
                server = Server(json.dumps(response))
                choose = app.Selector(Path(folder), server)
                with patch.object(app, "scripted", side_effect=AssertionError("fallback")):
                    answer = choose(candidates())
                self.assertEqual(answer, response)
                answer["action"] = "changed"
                self.assertEqual(choose.turns[0]["decision"], response)
                self.assertEqual(len(server.calls), 1)
                self.assertEqual(json.loads((Path(folder) / "decision-01.json").read_bytes()), choose.turns[0])

    def test_invalid_or_missing_reply_is_kept_once(self):
        for response in ('{"action":"done"}', '{"action":"propose","id":"old","value":0.5}',
                         app.model.ModelError("timeout")):
            with self.subTest(response=response), tempfile.TemporaryDirectory() as folder:
                choose = app.Selector(Path(folder), Server(response))
                with self.assertRaises((app.select_intent.TurnError, app.model.ModelError)):
                    choose(candidates())
                self.assertEqual(len(choose.server.calls), 1)
                record = app.meter._load(Path(folder) / "decision-01.json")
                self.assertIsNone(record["decision"])
                if isinstance(response, str):
                    self.assertEqual(record["response"]["text"], response)
                else:
                    self.assertEqual(record["response"]["error"], "timeout")

    def test_warmup_and_request_accounting_cannot_be_combined(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            choose = app.Selector(root, Server('{"action":"decline"}'))
            for _ in range(3):
                choose(candidates())
            self.assertEqual([row[2] for row in choose.server.calls], [20261230, 20261231, 20261232])
            with self.assertRaises(ValueError):
                choose(candidates())
            self.assertEqual(len(choose.server.calls), 3)
            with patch.object(app.meter, "_host", return_value=([{}] * 4, {})):
                with self.assertRaisesRegex(ValueError, "incomplete request ledger"):
                    app.costs(root, choose.turns)

    def test_live_model_uses_the_display_time_base(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder).resolve()
            build, home, out = root / "build", root / "home", root / "run"
            build.mkdir()
            home.mkdir()
            (build / "report.json").write_bytes(b"{}")
            types = build / "types.json"
            types.write_bytes(b"{}")
            with (patch.object(app.model, "Server", side_effect=RuntimeError("stop before service")) as server,
                  self.assertRaisesRegex(RuntimeError, "stop before service")):
                app.run(build, app.sha256(b"{}").hexdigest(), types, out, home)
            server.assert_called_once_with(home, out / "server", app.meter._load(app.TRIALS / "preset.json"),
                                           presentation_timing=True)
            self.assertTrue((out / "failure.json").is_file())
            self.assertFalse((out / "live").exists())

    def test_independent_verification_cannot_be_skipped(self):
        import sys
        from types import SimpleNamespace

        with tempfile.TemporaryDirectory() as folder, patch.object(app, "inputs", return_value={}):
            root = Path(folder)
            choose = app.Selector(root)
            for _ in range(3):
                choose(candidates())
            app.save(root / "turns.json", choose.turns)
            summary = dict(inputs={}, prompt=app.PROMPT, mode="scripted", meter=None)
            pin = app.save(root / "summary.json", summary)
            unverified = SimpleNamespace(verify=lambda *_: {"verified": False, "frameEvidence": True})
            with patch.dict(sys.modules, {"verify_intent": unverified}):
                with self.assertRaisesRegex(ValueError, "no independent"):
                    app.verify(root, pin)
                fake = deepcopy(choose.turns[0])
                fake["decision"]["id"] = "second"
                (root / "decision-01.json").write_bytes(app.meter._pack(fake))
                with self.assertRaisesRegex(ValueError, "meter mismatch"):
                    app.verify(root, pin)

    def test_one_unchangeable_output_per_turn(self):
        with tempfile.TemporaryDirectory() as folder:
            p = Path(folder) / "decision-01.json"
            p.write_bytes(b"earlier")
            choose = app.Selector(p.parent)
            with self.assertRaises(FileExistsError):
                choose(candidates())
            self.assertEqual(p.read_bytes(), b"earlier")
            self.assertEqual(choose.turns, [])


if __name__ == "__main__":
    unittest.main()
