"""TEST-010-06/13. Test CI routing and failure reporting independently of .NET."""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import tempfile
from types import SimpleNamespace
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

    @staticmethod
    def portrait_log():
        rows = ["Starport entry, reentrant start, rebind, stale stop and restart passed"]
        for size in ("1080x1800", "1080x2400", "720x1600", "768x1024", "393x853"):
            rows.append(f"Starport {size} 120Hz: 120 steady frames, minimum left=6 right=6")
            rows.append(f"Starport {size}: frames=191 peakParticles=48 peakSprites=56")
        return "\n".join([*rows, "Starport command regression passed"])

    def test_default_runs_starport_and_preserves_failure_record(self):
        # Keep the native compiler check isolated on non-Windows machines.
        (self.sdk / "dotnet.exe").touch()
        self.enterContext(patch.object(game, "os", SimpleNamespace(name="nt", environ=os.environ)))
        self.enterContext(patch.object(game.shutil, "which", return_value="fake"))
        native = self.enterContext(patch.object(game, "native_and_starfall"))
        self.enterContext(patch.object(game, "STARPORT", self.scripts / "port"))
        self.script("port/model", self.portrait_log())
        out = self.root / "default"
        game.verify(out, self.sdk)
        native.assert_called_once()
        steps = json.loads((out / "steps.json").read_bytes())
        self.assertEqual(list(steps), ["starport", "circuit-model", "circuit-frames"])
        self.assertTrue(steps["starport"]["confirmed"])
        self.assertEqual(steps["starport"]["results"]["steadyFrames120Hz"], 600)
        self.assertEqual(steps["starport"]["results"]["frames"], 955)
        self.script("port/model", "Starport command regression passed")
        out = self.root / "incomplete"
        with self.assertRaisesRegex(RuntimeError, "missing Starport lifecycle"):
            game.verify(out, self.sdk)
        steps = json.loads((out / "steps.json").read_bytes())
        self.assertEqual(list(steps), ["starport"])
        self.assertFalse(steps["starport"]["confirmed"])
        self.assertIn("lifecycle", steps["starport"]["error"])

    def test_starport_rejects_missing_duplicate_and_inconsistent_observations(self):
        for old, new in (("Starport command regression passed", "skipped"),
                         ("1080x1800", "393x853"), ("720x1600:", "768x1024:"), ("768x1024 120Hz", "768x1024 60Hz"),
                         ("191", "190"), ("peakParticles=48", "peakParticles=49"),
                         ("left=6", "left=2"), ("right=6", "right=0"), ("peakSprites=56", "peakSprites=55")):
            with self.subTest(change=new), self.assertRaises(ValueError):
                game.starport_results(self.portrait_log().replace(old, new, 1).encode())

    def test_starfall_rejects_incomplete_coverage(self):
        complete = (b"routes=256 wins=37 missedGoal=56 depletedLives=163\ndistinctObjects=154 across two rounds\n"
                    b"Idle 60Hz offset=0 won=False elapsed=23 gems=4 lives=0 kills=4 score=600\n"
                    b"Collect 60Hz offset=0 won=True elapsed=25 gems=8 lives=3 kills=8 score=1200\n"
                    b"Crash 60Hz offset=0 won=False elapsed=11 gems=0 lives=0 kills=4 score=200\n"
                    b"Starfall CPU rules passed")
        self.assertEqual(game.starfall_model(complete)["routes"], 256)
        for change in (b"routes=256", b"distinctObjects", b"gems=4", b"elapsed=25", b"Crash"):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "Starfall route"):
                game.starfall_model(complete.replace(change, b""))
        with self.assertRaisesRegex(ValueError, "Starfall flight"):
            game.starfall_flight(b"PASS CPU frames=35136 pauses=1 maxFlight=50/78 maxSparks=12 events=15")
        with self.assertRaisesRegex(ValueError, "Starfall HUD"):
            game.starfall_hud(b"Starfall HUD 960x540 passed, peak HUD=25, frame=75\n" * 4)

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
