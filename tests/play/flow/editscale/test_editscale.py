"""Counterexamples for the offline verifier. No timing claims are made from synthetic rows."""
import importlib.util
from pathlib import Path
import unittest


spec = importlib.util.spec_from_file_location("editscale_verify", Path(__file__).with_name("verify.py"))
verify = importlib.util.module_from_spec(spec)
spec.loader.exec_module(verify)


class OfflineTests(unittest.TestCase):
    def setUp(self):
        self.state = [dict(id="16", value=40, dx=20), dict(id="17", value=40, dx=20), dict(id="18", value=80, dx=40)]
        self.data = {"input": "x", "ledger": dict(ms=.3, bytes=100),
                     "current": dict(ms=5, digest="x", state=self.state)}
        self.row = dict(step="value-0", value=80, ledgerMs=.3, clientMs=5, checkedMs=2, scopeMs=1)
        for role in ("python", "csharp", "pythonFull", "csharpFull"):
            full = role.endswith("Full")
            files = ["Assets/hangar.json", "Assets/ship.json", "assets.ids.json", "types.json", "nova.project.json"]
            if full:
                files.append("Assets/extra/f0.json")
            decoded = [name for name in files if name.startswith("Assets/")] if full else files[:1]
            mode = "full" if full else "incremental"
            self.row[role] = dict(ms=3, inventory=12, bytes=120, mode=mode, ledgerBytes=100,
                                  parsed=len(decoded), reads=2*len(files))
            self.data[role] = dict(ms=3, digest="x", state=self.state,
                                   stats=dict(mode=mode, inventoryCount=12, readFiles=files*2,
                                              parsedFiles=decoded, bytesRead=120))
        for op, ms in (("edit", 2), ("scope", 1)):
            self.data["noWrite-" + op] = dict(ms=ms, digest="x", state=self.state, stats=dict(parsedCount=0))
        self.check_value()

    def check_value(self):
        verify.check_value("starfall", 1, self.data, self.row)

    def test_wrong_placement_same_total(self):
        self.state[0]["value"], self.state[2]["value"] = 80, 40
        self.state[0]["dx"], self.state[2]["dx"] = 40, 20
        with self.assertRaisesRegex(ValueError, "current loader"):
            self.check_value()

    def test_no_inventory(self):
        self.data["csharp"]["stats"]["inventoryCount"] = self.row["csharp"]["inventory"] = 6
        with self.assertRaisesRegex(ValueError, "inventory"):
            self.check_value()

    def test_unrelated_decoded(self):
        self.data["python"]["stats"]["parsedFiles"] = ["Assets/extra/f0.json"]
        with self.assertRaisesRegex(ValueError, "unexpected ordinary read"):
            self.check_value()

    def test_repeated_definition_on_full(self):
        self.data["csharpFull"]["stats"]["parsedFiles"][2] = "Assets/ship.json"
        with self.assertRaisesRegex(ValueError, "incomplete full check"):
            self.check_value()

    def test_switched_revision(self):
        self.data["pythonFull"]["digest"] = "y"
        with self.assertRaisesRegex(ValueError, "wrong revision"):
            self.check_value()

    def test_unverified_input_counted_as_checked(self):
        self.row["checkedMs"] = self.row["scopeMs"]
        with self.assertRaisesRegex(ValueError, "no-write control"):
            self.check_value()


if __name__ == "__main__":
    unittest.main()
