"""Independent observations of RFBOOT-02 durable state after real process termination."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


@unittest.skipUnless(os.name == "nt", "Windows-only execution probe")
class RecoveryTests(unittest.TestCase):
    def test_interruption_recovery(self):
        with tempfile.TemporaryDirectory(prefix="nova startup ") as tmp:
            out = Path(tmp) / "恢复"
            script = Path(__file__).with_name("recovery.py")
            subprocess.run([sys.executable, "-B", script, "--out", out], check=True, timeout=600)
            events = [json.loads(line) for line in (out / "events.jsonl").read_text(encoding="utf-8").splitlines()]
            killed = [e for e in events if e["action"] == "killed"]
            self.assertEqual(len(killed), 10)
            for event in killed:
                case = event["case"]
                index = next(i for i in range(events.index(event) + 1, len(events))
                             if events[i]["action"] == "start" and events[i]["case"] == case)
                actual = events[index + 1]["receipt"]
                expected_b = case in ("ready.after", "confirmed.after")
                self.assertEqual(actual["version"], "B" if expected_b else "A")
                self.assertEqual(actual["allowed"][1], not expected_b)
            for case in ("during_A", "stale_confirmation", "confirmed_corrupt"):
                state = json.loads((out / case / "selection.json").read_text(encoding="utf-8"))
                self.assertIsNone(state["Attempt"])
                self.assertIsNone(state["Pending"])
                self.assertEqual(state["Current"] is None, case == "confirmed_corrupt")


if __name__ == "__main__":
    unittest.main()
