"""Offline counterexamples for the dual-game CPU report. No applications or live timers."""
from copy import deepcopy
import json
from pathlib import Path
import runpy
import unittest

HERE = Path(__file__).resolve().parent
cost = runpy.run_path(str(HERE / "replay.py"))


class Identity(unittest.TestCase):
    def test_pin(self):
        path = HERE / "replay.py"
        with self.assertRaisesRegex(ValueError, "changed"):
            cost["pinned"](path, "0" * 64)

    def test_versions_and_games(self):
        def build(game):
            return dict(profile="app", applicationSdk="a"*64, session=game*64,
                        files={"project/types.json": game*64},
                        libraries={"Nova.Scene.dll": "7"*64, "Nova.Language.dll": "5"*64})

        doc = dict(sdk="a"*64, runtime="b"*64, dotnet="c"*64,
                   builds=dict(starfall=build("1"), starport=build("2")))
        check = cost["check_builds"]
        check(doc)
        for change in (dict(profile="session"), dict(applicationSdk="9"*64), dict(session="1"*64),
                       dict(files={"project/types.json": "1"*64}), dict(session="not a pin"),
                       dict(libraries={"Nova.Scene.dll": "8"*64, "Nova.Language.dll": "5"*64})):
            copy = deepcopy(doc)
            copy["builds"]["starport"].update(change)
            with self.subTest(change=change), self.assertRaises(ValueError):
                check(copy)

    def test_retains_slow_values_and_rejects_unknowns(self):
        self.assertEqual(cost["series"]([1, 99, 3]), dict(count=3, median=3, max=99, samples=[1, 99, 3]))
        for items in ([], [None], [1.5], [-1], [False], [float("nan")], [float("inf")]):
            with self.subTest(items=items), self.assertRaises(ValueError):
                cost["series"](items, integer=True)
        with self.assertRaises(ValueError):
            cost["series"]([float("nan")])


class Edits(unittest.TestCase):
    def setUp(self):
        self.run_data = dict(game="starport", unrelated=0, pid=7, commands=13,
                             processMs=140, cold=dict(ms=102), rows=[])
        self.samples = []
        for tag, width, n in (("open", 378, 2), ("value-0", 420, 4), ("invalid", 420, 4), ("repair", 420, 6)):
            bad = tag == "invalid"
            key = "bad" if bad else str(width)
            state = [dict(id=str(i), dx=0, value=v) for i, v in enumerate((378, 378, width), 16)]
            point = dict(instance=n, source=dict(runtime=width), state=state, stale=bad,
                         digest=str(width), ms=2, allocated=300)
            self.samples.append(dict(game="starport", unrelated=0, step=tag, input=key,
                                     csharp=dict(point, instance=n if bad else n-1),
                                     csharpFull=dict(point, allocated=500)))
            self.run_data["rows"].append(dict(step=tag, instance=n, input=key, value=width, digest=str(width),
                fault=dict(code="field_out_of_range") if bad else None, clientMs=4,
                csharp=dict(reads=10, parsed=1, inventory=10), csharpFull=dict(reads=10, parsed=2, inventory=10)))
        self.run_data["cold"]["state"] = self.samples[0]["csharp"]["state"]

    def replay(self):
        return cost["edits_run"](self.run_data, map(json.dumps, self.samples))

    def test_failures_stay_out_of_edit_samples(self):
        run = self.replay()
        self.assertEqual(run["csharp"]["threadBytes"]["samples"], [300])
        self.assertEqual(run["csharpFull"]["threadBytes"]["samples"], [500])
        self.assertEqual(run["initialLoadMs"], 102)
        self.assertEqual(run["processToFirstReplyMs"], 140)
        self.assertEqual(run["failures"], [dict(step="invalid", input="bad", retained="420",
            restored="420", diagnostic=dict(code="field_out_of_range"), recovery="repair")])

    def test_wrong_identity_or_missing_measurements(self):
        self.samples[1]["game"] = "starfall"
        with self.assertRaisesRegex(ValueError, "mismatched edit"):
            self.replay()
        self.samples[1]["game"] = "starport"
        self.samples[1]["csharp"]["allocated"] = None
        with self.assertRaisesRegex(ValueError, "invalid measurement"):
            self.replay()
        del self.samples[1]["csharp"]["allocated"]
        with self.assertRaisesRegex(ValueError, "starport/value-0/csharp: missing allocated"):
            self.replay()

    def test_incomplete_commands_or_wrong_startup(self):
        self.run_data["commands"] -= 1
        with self.assertRaisesRegex(ValueError, "incomplete"):
            self.replay()
        self.run_data["commands"] += 1
        self.run_data["cold"]["state"] = []
        with self.assertRaisesRegex(ValueError, "initial load"):
            self.replay()

    def test_hold_and_recovery(self):
        for i, delta in ((2, dict(instance=3)), (2, dict(stale=False)), (3, dict(instance=4)),
                         (3, dict(stale=True)), (3, dict(digest="bad")), (3, dict(state=[]))):
            sample = self.samples[i]
            old = sample["csharp"]
            sample["csharp"] = dict(old, **delta)
            with self.subTest(i=i, delta=delta), self.assertRaises(ValueError):
                self.replay()
            sample["csharp"] = old
        self.replay()

    def test_missing_repair(self):
        self.run_data["rows"].pop()
        self.run_data["commands"] -= 2
        with self.assertRaisesRegex(ValueError, "incomplete"):
            self.replay()


if __name__ == "__main__":
    unittest.main()
