"""TEST-010-06/13. Test CI routing and failure reporting independently of .NET."""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch


SCRIPT = Path(__file__).resolve().parents[3] / "ci/library/verify_game.py"
spec = importlib.util.spec_from_file_location("nova_game_checks", SCRIPT)
game = importlib.util.module_from_spec(spec)
spec.loader.exec_module(game)


class GameCheckTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.sdk = self.root / "SDK"
        self.sdk.mkdir()
        (self.sdk / ("dotnet.exe" if os.name == "nt" else "dotnet")).touch()
        # Only the CI command contract is under test here. A real model or
        # frame execution is recorded exclusively by verify_game.py.
        self.scripts = self.root / "circuit"
        model = [f"level={i} shortest=1 path=R" for i in range(1, 4)]
        frames = [f"Circuit {w}x540 frames=20 peakSprites=30 peakSparks=4 peakUI=9" for w in range(960, 966)]
        self.script("model", "\n".join(model + ["Circuit CPU rules passed"]))
        self.script("frames", "\n".join(frames + ["Circuit GameFrame regression passed"]))
        self.enterContext(patch.object(game, "print", create=True))
        self.enterContext(patch.object(game, "CIRCUIT", self.scripts))
        self.enterContext(patch.object(game, "native_and_starfall", side_effect=AssertionError("unexpected native run")))

    def script(self, name, message, code=0):
        folder = self.scripts / name
        folder.mkdir(parents=True, exist_ok=True)
        (folder / "run.py").write_text(f"print({message!r})\nraise SystemExit({code})\n", encoding="utf-8")

    def test_circuit_uses_only_its_own_inputs_and_separate_outputs(self):
        out = self.root / "circuit checks"
        with patch.object(game.shutil, "which", return_value=None):
            game.verify(out, self.sdk, "circuit")
        steps = json.loads((out / "steps.json").read_bytes())
        self.assertEqual(list(steps), ["circuit-model", "circuit-frames"])
        self.assertEqual(steps["circuit-model"]["results"]["shortestSteps"], [1, 1, 1])
        self.assertEqual(steps["circuit-frames"]["results"]["frames"], 120)
        for name, step in steps.items():
            self.assertTrue(step["confirmed"])
            self.assertEqual(step["exit"], 0)
            self.assertEqual(step["command"][-4:], ["--out", str(out / name), "--dotnet", str(self.sdk)])
            self.assertEqual(step["sha256"], hashlib.sha256((out / (name + ".log")).read_bytes()).hexdigest())
        with self.assertRaises(FileExistsError):
            game.verify(out, self.sdk, "circuit")

    def test_successful_exit_is_not_enough(self):
        for i, message in enumerate(("", "Circuit CPU rules passed", "Circuit GameFrame regression passed\nskipped")):
            with self.subTest(message=message):
                self.script("frames", message)
                out = self.root / f"failure-{i}"
                with self.assertRaisesRegex(RuntimeError, "circuit-frames missing final confirmation"):
                    game.verify(out, self.sdk, "circuit")
                steps = json.loads((out / "steps.json").read_bytes())
                self.assertFalse(steps["circuit-frames"]["confirmed"])

    def test_final_confirmation_cannot_replace_coverage(self):
        self.script("frames", "Circuit 960x540 frames=1 peakSprites=1 peakSparks=0 peakUI=0\n" * 6
                    + "Circuit GameFrame regression passed")
        with self.assertRaisesRegex(RuntimeError, "incomplete Circuit frame coverage"):
            game.verify(self.root / "duplicate", self.sdk, "circuit")
        self.script("model", "Circuit CPU rules passed")
        with self.assertRaisesRegex(RuntimeError, "incomplete Circuit solution coverage"):
            game.verify(self.root / "empty", self.sdk, "circuit")

    def test_failed_rules_with_success_text_stop_before_frames(self):
        self.script("model", "Circuit CPU rules passed", 9)
        out = self.root / "failed"
        with self.assertRaisesRegex(RuntimeError, "circuit-model failed with exit code 9"):
            game.verify(out, self.sdk, "circuit")
        steps = json.loads((out / "steps.json").read_bytes())
        self.assertEqual(list(steps), ["circuit-model"])
        self.assertEqual(steps["circuit-model"]["exit"], 9)
