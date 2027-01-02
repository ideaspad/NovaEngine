"""Offline soak comparison. All test events and timestamps are synthetic."""
from copy import deepcopy
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import unittest
from unittest.mock import patch

spec = spec_from_file_location("action_soak_run", Path(__file__).with_name("run.py"))
tool = module_from_spec(spec)
spec.loader.exec_module(tool)
rounds = tool.soak_rounds
MS = 1_000_000
WINDOW = [0, 10_000*MS]
ACTIVE = [[100*MS, 400*MS], [2_000*MS, 10_000*MS]]
SMALL = ("hangar", "result", 1, 2, 2, 1)


def sample():
    steps = []

    def add(start, end, op, name, xy=None):
        steps.append(dict(start=start/1000, time=end/1000, op=op, name=name, logical=xy))

    add(100, 120, "capture", "hangar")
    add(200, 220, "down", "a-down", [4, 7])
    add(250, 260, "up", "a-up", [4, 7])
    add(400, 410, "minimize", "minimize-1")
    add(1800, 2000, "restore", "restore-1")
    add(2100, 2110, "down", "b-down", [1, 2])
    add(2130, 2140, "up", "b-up", [1, 2])
    add(2200, 2300, "capture", "result")
    add(9600, 9610, "down", "next-down", [3, 3])
    add(10200, 10210, "up", "next-up", [3, 3])
    return steps


def events():
    raw = (b"ProcessID,Runtime,SwapChainAddress,QPCTime,Dropped,msUntilDisplayed,PresentMode\n"
           b"7,DXGI,0x1,99,0,3,Flip\n7,DXGI,0x1,120,1,0,Flip\n7,DXGI,0x1,270,0,1,Flip\n"
           b"7,DXGI,0x1,399,0,5,Flip\n7,DXGI,0x1,1300,0,7,Flip\n"
           b"7,DXGI,0x1,2001,0,4,Flip\n7,DXGI,0x1,2100,0,4,Flip\n"
           b"7,DXGI,0x1,2299,0,4,Flip\n7,DXGI,0x1,4200,0,3,Flip\n")
    return raw, tool.tails.records(raw, 1000, 7, 1, 11000*MS)


class SoakRounds(unittest.TestCase):
    def setUp(self):
        self.enterContext(patch.dict(rounds.PREFIXES, starfall=SMALL))

    def test_prefix_keeps_both_foreground_sections_and_drops_the_partial_round(self):
        items = sample()
        spans, actions = rounds.prefix("starfall", items, WINDOW, ACTIVE)
        self.assertEqual(spans, [[100*MS, 400*MS], [2000*MS, 2300*MS]])
        self.assertEqual([q[0] for q in actions], [s["op"] for s in items[:8]])
        self.assertEqual(actions[4], ["restore", "restore-1", None])
        self.assertEqual(ACTIVE[-1][-1], WINDOW[1])

    def test_starport_ends_when_landing_is_released(self):
        with patch.dict(rounds.PREFIXES, starport=("pad", "b-up", 1, 2, 1, 1)):
            items = sample()
            items[0]["name"] = "pad"
            spans, actions = rounds.prefix("starport", items, WINDOW, ACTIVE)
            self.assertEqual(spans[-1], [2000*MS, 2140*MS])
            self.assertEqual(actions[-1], ["up", "b-up", [1, 2]])
            items[6]["name"] = "other-up"
            with self.assertRaises(ValueError):
                rounds.prefix("starport", items, WINDOW, ACTIVE)

    def test_wrong_window_or_ambiguous_endpoint(self):
        steps = sample()
        for events_in, bounds in ((steps[1:], WINDOW), (steps[:-3], WINDOW), (steps + [steps[7]], WINDOW),
                                  (steps, [0, 2299*MS]), (steps, [101*MS, 10000*MS])):
            with self.subTest(bounds=bounds), self.assertRaises(ValueError):
                rounds.prefix("starfall", events_in, bounds, ACTIVE)

    def test_hidden_or_disordered_operations(self):
        for i, key, bad in ((1, "name", "a-up"), (2, "logical", [4, 9]), (5, "logical", [True, 2]),
                            (4, "name", "restore-2"), (4, "time", 2.2), (5, "start", 1.99)):
            with self.subTest(i=i, key=key), self.assertRaises(ValueError):
                items = sample()
                items[i][key] = bad
                rounds.prefix("starfall", items, WINDOW, ACTIVE)
        items = sample()
        items[2]["op"], items[3]["op"] = items[3]["op"], items[2]["op"]
        with self.assertRaises(ValueError):
            rounds.prefix("starfall", items, WINDOW, ACTIVE)

    def test_minimize_restore_times_must_match_observed_boundaries(self):
        for boundaries in ([], [[100*MS, 9000*MS]], [[100*MS, 401*MS], ACTIVE[1]],
                           [ACTIVE[0], [1800*MS, 9000*MS]]):
            with self.subTest(boundaries=boundaries), self.assertRaisesRegex(ValueError, "boundaries"):
                rounds.prefix("starfall", sample(), WINDOW, boundaries)

    def test_no_interpolation_no_removed_tail_and_independent_clocks(self):
        _, (calls, displays) = events()
        spans, _ = rounds.prefix("starfall", sample(), WINDOW, ACTIVE)
        present = rounds.measure("presentCall", calls, spans)
        visible = rounds.measure("osDisplay", displays, spans)
        self.assertEqual((present["samples"], present["intervals"], present["dropped"]), (6, 4, 1))
        self.assertEqual((visible["samples"], visible["intervals"], visible["excludedPairs"]), (4, 2, 1))
        self.assertEqual((visible["maxMs"], visible["over100ms"], visible["uncoveredMs"]), (169, 1, 332))
        self.assertEqual([p["firstRecord"] for p in visible["segments"]], [1, 6])
        self.assertEqual([p["lastRecord"] for p in visible["segments"]], [3, 7])
        self.assertNotIn("dropped", visible)

    def test_empty_or_single_event_segment_rejected(self):
        _, (_, rows) = events()
        for end in (2004*MS, 2005*MS):
            with self.subTest(end=end), self.assertRaises(ValueError):
                rounds.measure("osDisplay", rows, [ACTIVE[0], [2000*MS, end]])

    def test_original_foreground_is_verified_before_cutting(self):
        encode = tool.aggregate.encode
        raw, (calls, visible) = events()
        foreground = {k: tool.budget.select(s, ACTIVE, frames=True)[0]
                      for k, s in (("presentCall", calls), ("osDisplay", visible))}
        foreground["presentCall"].update(dropped=1, unknown=0)
        contents = {
            "display/present.csv": raw,
            "display/report.json": encode(dict(pid=7, files={"present.csv": tool.pin(raw)},
                presentMon=dict(osDisplay=True, rows=9, dropped=1, unknown=0, swapChain="0x1"))),
            "display/observer.json": encode(dict(pid=7, frequency=1000)),
            "play/capture.json": encode(dict(pid=7, steps=sample(), closeTime=11)),
        }
        r = dict(period=dict(start=0, warmup=0, duration=10),
                 workload=dict(foreground=[dict(start=.1, end=.4), dict(start=2, end=10)]),
                 performance=dict(windowNs=WINDOW, foregroundNs=ACTIVE))
        contents["report.json"] = encode(dict(result=r, inventory={k: tool.pin(v) for k, v in contents.items()}))
        row = dict(reportPin=tool.pin(contents["report.json"]), route="fall_pack", version="A",
                   windowActionsPin="a"*64, presentMonError=None, foreground=foreground)
        with patch.object(Path, "read_bytes", lambda path: contents[path.as_posix()]):
            result = tool.trial(Path("report.json"), row, 1, {}, soak=True)
            self.assertEqual((result["originalWindowActions"], result["activeMs"]), (9, 600))
            self.assertEqual(result["osDisplay"]["maxMs"], 169)
            corrupted = deepcopy(row)
            corrupted["foreground"]["osDisplay"]["maxMs"] = 169
            with self.assertRaisesRegex(ValueError, "original foreground"):
                tool.trial(Path("report.json"), corrupted, 1, {}, soak=True)

    def test_incomplete_index_cannot_supply_soaks(self):
        with patch.object(tool.aggregate, "aggregate", return_value=dict(reports=32)) as reader:
            with self.assertRaisesRegex(ValueError, "eight full soaks"):
                tool.run(Path(__file__), "a"*64, tool.aggregate.ROOT.parent / "unused.json", "b"*64, soak=True)
            self.assertFalse(reader.call_args.args[1])


if __name__ == "__main__":
    unittest.main()
