"""Small, in-memory checks. No original captures, files or device sessions needed."""
from copy import deepcopy
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import unittest
from unittest.mock import patch

spec = spec_from_file_location("action_window_run", Path(__file__).with_name("run.py"))
tool = module_from_spec(spec)
spec.loader.exec_module(tool)
MS = 1_000_000


def steps(game):
    first, last, count, captures = tool.BOUNDS[game]
    items = []

    def add(op, name, xy=None):
        a = 1 + len(items) / 100
        items.append(dict(op=op, name=name, logical=xy, start=a, time=a+.005))

    taps = (count-captures)//2
    for i in range(taps):
        if 0 < i <= captures:
            add("capture", f"frame-{i}")
        name = first[:-5] if i == 0 else last[:-3] if i == taps-1 else f"press-{i}"
        add("down", name + "-down", [i, 5])
        add("up", name + "-up", [i, 5])
    return items


class ActionWindow(unittest.TestCase):
    def test_game_boundaries_and_foreground(self):
        for game in tool.BOUNDS:
            items = steps(game)
            a, b = tool.ns(items[0]["start"]), tool.ns(items[-1]["time"])
            bounds, actions = tool.action_window(game, items, [a, b], [[a, b]])
            self.assertEqual(bounds, [a, b])
            self.assertEqual(len(actions), len(items))
            for window, spans in (([a+1, b], [[a, b]]), ([a, b-1], [[a, b]]),
                                  ([a, b], [[a, a+1], [a+2, b]]), ([a, b], [])):
                with self.subTest(game=game, spans=spans), self.assertRaises(ValueError):
                    tool.action_window(game, items, window, spans)

    def test_missing_or_ambiguous_operations(self):
        original = steps("starfall")
        for remove in (0, 2, 4, -1):
            with self.subTest(remove=remove), self.assertRaises(ValueError):
                items = deepcopy(original)
                items.pop(remove)
                tool.action_window("starfall", items, [0, 5_000*MS], [[0, 5_000*MS]])
        with self.assertRaisesRegex(ValueError, "ambiguous"):
            tool.action_window("starfall", original * 2, [0, 5_000*MS], [[0, 5_000*MS]])
        original[1]["time"] = 2
        with self.assertRaisesRegex(ValueError, "out-of-order"):
            tool.action_window("starfall", original, [0, 5_000*MS], [[0, 5_000*MS]])

    def test_coordinates_and_capture_identity_are_compared(self):
        groups = {}
        for i in range(3):
            items = steps("starport")
            if i == 1:
                items[2]["name"] = "different-frame"
            if i == 2:
                items[0]["logical"] = items[1]["logical"] = [100, 2]
            _, actions = tool.action_window("starport", items, [0, 5_000*MS], [[0, 5_000*MS]])
            if not i:
                tool.match(groups, "starport", actions)
            else:
                with self.assertRaisesRegex(ValueError, "different actions"):
                    tool.match(groups, "starport", actions)

    def test_long_tails_drops_and_independent_display_edges(self):
        data = (b"ProcessID,Runtime,SwapChainAddress,QPCTime,Dropped,msUntilDisplayed,PresentMode\n"
                b"7,DXGI,0x1,95,0,8,Flip\n7,DXGI,0x1,110,0,5,Flip\n7,DXGI,0x1,145,1,0,Flip\n"
                b"7,DXGI,0x1,255,0,5,Flip\n7,DXGI,0x1,265,0,10,Flip\n")
        calls, displays = tool.tails.records(data, 1000, 7, 1, 300*MS)
        bounds = [100*MS, 270*MS]
        call = tool.measure("presentCall", calls, bounds)
        display = tool.measure("osDisplay", displays, bounds)
        self.assertEqual((call["samples"], call["dropped"], call["maxMs"]), (4, 1, 110))
        self.assertEqual((display["samples"], display["p99Ms"], display["maxMs"]), (3, 145, 145))
        self.assertEqual((display["over50ms"], display["over100ms"]), (1, 1))
        self.assertEqual((display["headMs"], display["tailMs"], display["uncoveredMs"]), (3, 10, 13))
        with self.assertRaisesRegex(ValueError, "missing intervals"):
            tool.measure("osDisplay", displays, [101*MS, 104*MS])

    def test_missing_budget_trial_cannot_be_replaced_by_extra_soak(self):
        fake = dict(reports=32, matrix=[])
        with patch.object(tool.aggregate, "aggregate", return_value=fake):
            with self.assertRaisesRegex(ValueError, "24 budgets"):
                tool.run(Path(__file__), "a"*64, tool.aggregate.ROOT.parent / "unused.json", "b"*64)

    def test_recompute_full_foreground_before_cropping(self):
        encode = tool.aggregate.encode
        csv = (b"ProcessID,Runtime,SwapChainAddress,QPCTime,Dropped,msUntilDisplayed,PresentMode\n"
               b"7,DXGI,0x1,800,0,3,Flip\n7,DXGI,0x1,1100,0,3,Flip\n"
               b"7,DXGI,0x1,1300,0,3,Flip\n7,DXGI,0x1,2100,0,3,Flip\n")
        samples = tool.tails.records(csv, 1000, 7, 1, 3000*MS)
        active = [[0, 3000*MS]]
        foreground = {k: tool.budget.select(s, active, frames=True)[0]
                      for k, s in zip(("presentCall", "osDisplay"), samples)}
        foreground["presentCall"].update(dropped=0, unknown=0)
        files = {
            "display/present.csv": csv,
            "display/report.json": encode(dict(pid=7, files={"present.csv": tool.pin(csv)},
                presentMon=dict(osDisplay=True, rows=4, dropped=0, unknown=0, swapChain="0x1"))),
            "display/observer.json": encode(dict(pid=7, frequency=1000)),
            "play/capture.json": encode(dict(pid=7, steps=steps("starfall"), closeTime=3)),
        }
        result = dict(period=dict(start=0, warmup=0, duration=3), workload=dict(foreground=[dict(start=0, end=3)]),
                      performance=dict(windowNs=active[0], foregroundNs=active))
        files["report.json"] = encode(dict(result=result, inventory={k: tool.pin(v) for k, v in files.items()}))
        row = dict(reportPin=tool.pin(files["report.json"]), route="fall_pack", version="A",
                   presentMonError=None, foreground=foreground)
        with patch.object(Path, "read_bytes", lambda path: files[path.as_posix()]):
            measured = tool.trial(Path("report.json"), row, 1, {})
            self.assertEqual(measured["osDisplay"]["samples"], 2)
            self.assertEqual(measured["presentCall"]["maxMs"], 200)
            foreground["osDisplay"]["maxMs"] = 200
            with self.assertRaisesRegex(ValueError, "original foreground"):
                tool.trial(Path("report.json"), row, 1, {})
