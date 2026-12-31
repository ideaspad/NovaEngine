"""Run with python -B tests/refactor/startup/test_startup.py on a Windows .NET SDK host."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


@unittest.skipUnless(os.name == "nt", "Windows-only execution probe")
class StartupTests(unittest.TestCase):
    def test_isolated_signed_business_module(self):
        with tempfile.TemporaryDirectory(prefix="nova startup ") as tmp:
            out = Path(tmp) / "冷启"
            script = Path(__file__).with_name("run.py")
            subprocess.run([sys.executable, "-B", script, "--out", out], check=True, timeout=600)
            result = json.loads((out / "result.json").read_text(encoding="utf-8"))
            events = [json.loads(row) for row in (out / "events.jsonl").read_text(encoding="utf-8").splitlines()]
            order = [(e["action"], e.get("version")) for e in events]
            self.assertLess(order.index(("sealed", None)), order.index(("issued", "B")))
            self.assertNotEqual(result["modules"]["A"], result["modules"]["B"])
            self.assertEqual(next(e["digests"] for e in events if e["action"] == "sealed"), result["install"])
            by_case = {e["case"]: e for e in events if e["action"] == "receipt"}
            self.assertEqual(by_case["before_B"]["pid"], by_case["after_B_staged"]["pid"])
            for name in ("bad_signature", "missing_dependency", "new_field"):
                self.assertEqual(by_case[name]["allowed"], [False, True, True, True])
                self.assertEqual(by_case[name + "_retry"]["allowed"], [False, False, False, True])


if __name__ == "__main__":
    unittest.main()
