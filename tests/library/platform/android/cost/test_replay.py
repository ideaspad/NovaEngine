"""Synthetic cost records exercise offline parsing only."""
import unittest
from copy import deepcopy

if __package__:
    from . import replay
else:
    import replay

COMPONENT = "org.example.test/org.example.test.Game"
START = """Starting: Intent { flg=0x20000000 cmp=org.example.test/.Game }
Status: ok
LaunchState: COLD
Activity: org.example.test/.Game
TotalTime: 100
WaitTime: 115
Complete"""
DISPLAY = """DisplayDeviceInfo{"Panel": uniqueId="local:12", 100 x 200, modeId 2, renderFrameRate 60.0, defaultModeId 1, supportedModes [{id=1, width=100, height=200, fps=50.0}, {id=2, width=100, height=200, fps=120.0}], type INTERNAL, state ON}
    mActiveModeId=2
    mActiveSfDisplayMode=DisplayMode{id=1, width=100, height=200, refreshRate=120.0, group=0}
    mActiveRenderFrameRate=60.0"""
MEMORY = """** MEMINFO in pid 81 [org.example.test] **
 App Summary
               Pss(KB)        Rss(KB)
   TOTAL PSS:  123  TOTAL RSS:  456  TOTAL SWAP PSS:  0"""


def dump(points):
    return "16666667\n" + "\n".join(f"12 {v} 34" if v is not None else "" for v in points)


class CostReplayTests(unittest.TestCase):
    def test_column_units_and_rank(self):
        points = [1000]
        for n in range(1, 101):
            points.append(points[-1] + n * 1_000_000)
        parsed = replay.intervals(dump(points))
        self.assertEqual(parsed["intervalMs"], {"n": 100, "p50": 50, "p95": 95, "p99": 99, "max": 100})
        self.assertEqual(parsed["intervalsNs"][0], 1_000_000)

    def test_missing_breaks_adjacency(self):
        data = replay.intervals(dump([1, 4, None, 5, 0, 9, 9, 15, (1 << 63) - 1, 20]))
        self.assertEqual(data["intervalsNs"], [3, 6])
        self.assertEqual(data["missingRows"], 3)
        self.assertEqual(data["duplicateAdjacentRows"], 1)
        for points in ([], [0], [2, 0, 4], [5, 5]):
            stats = replay.intervals(dump(points))["intervalMs"]
            self.assertEqual(stats["n"], 0)
            self.assertIsNone(stats["p50"])

    def test_reject_invalid_timestamps(self):
        for bad in ("", "0\n1 2 3", "10\n1 2", "10\n1 2 3 4", dump([-1]), dump([1 << 63]),
                    dump([1, "5ms"]), dump([10, 0, 4])):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                replay.intervals(bad)

    def test_am_identity_and_resume(self):
        resumed = START.replace("Status:", replay._HOT + "\nStatus:").replace("COLD", "HOT")
        self.assertEqual(replay.launch(START, COMPONENT, False)["totalTimeMs"], 100)
        self.assertEqual(replay.launch(resumed, COMPONENT, True)["waitTimeMs"], 115)
        for text, resume in ((resumed, False), (START, True), (resumed.replace("front", "front."), True),
                             (START.replace("100", "-1"), False), (START.replace(".Game", ".Other"), False)):
            with self.assertRaises(ValueError):
                replay.launch(text, COMPONENT, resume)

    def test_pid_and_units(self):
        self.assertEqual(replay.memory(MEMORY, 81, "org.example.test")["rssKiB"], 456)
        for bad in (MEMORY.replace("81", "82"), MEMORY.replace("test]", "other]"),
                    MEMORY.replace("KB", "MB"), MEMORY.replace("123", "123KiB"), MEMORY + MEMORY):
            with self.assertRaises(ValueError):
                replay.memory(bad, 81, "org.example.test")

    def test_mode_render_and_compositor(self):
        info = replay.display(DISPLAY)
        self.assertEqual((info["modeFpsHz"], info["renderFrameRateHz"]), (120, 60))
        for bad in (DISPLAY.replace("type INTERNAL", "type EXTERNAL"), DISPLAY.replace("fps=120", "fps=90"),
                    DISPLAY.replace("id=1, width=100, height=200, fps", "id=2, width=100, height=200, fps"),
                    DISPLAY.replace("mActiveModeId=2", "mActiveModeId=1"), DISPLAY + "\n" + DISPLAY):
            with self.assertRaises(ValueError):
                replay.display(bad)

    def test_window_identity(self):
        uid = "10500"

        def state(t):
            return {"time": f"173000010{t}.100", "focused": True, "splash": False,
                    "windows": [{"pid": 81, "uid": uid, "id": 63, "enabled": True}]}

        row = {"beforeWindow": [state(1), state(2)], "windowA": state(2), "windowB": state(3),
               "pid": 81, "uid": uid, "verifiedWindow": True, "verifiedLayer": True}
        self.assertEqual(replay.check_window(row, 81, uid), 63)
        for patch in ({"pid": 82}, {"uid": "10501"}, {"id": 64}, {"enabled": False}):
            changed = deepcopy(row)
            changed["windowB"]["windows"][0].update(patch)
            with self.assertRaises(ValueError):
                replay.check_window(changed, 81, uid)

    def test_bound_samples_and_raw_changes(self):
        layer = COMPONENT + "#63"
        target = {"pid": 81, "uid": "10500", "id": 63, "enabled": True}
        windows = [{"time": f"173000010{t}.100", "focused": True, "splash": False, "windows": [target]}
                   for t in range(3)]
        raw = {"meminfo": MEMORY, "display": DISPLAY, "battery": "unscored"}
        commands = {"meminfo": "dumpsys meminfo -s 81", "display": "dumpsys display | grep panel"}
        row = {"event": {"managed": False}, "beforeWindow": windows[:2], "windowA": windows[1],
               "windowB": windows[2], "memory": replay.memory(MEMORY, 81, "org.example.test"),
               "display": replay.display(DISPLAY), "pid": 81, "uid": "10500", "surface": layer,
               "verifiedWindow": True, "verifiedLayer": True}
        for side, points in (("A", [1, 5]), ("B", [9, 10, 30])):
            raw["pid" + side] = "81"
            raw["layers" + side] = "99 " + layer + "\n" + layer
            key = "latency" + side
            raw[key] = dump(points)
            row[key] = dict(replay.intervals(raw[key]), invalidRows=[], surface=layer, available=True)
            commands["pid" + side] = "pidof org.example.test"
            commands[key] = f"dumpsys SurfaceFlinger --latency '{layer}'"
        row["calls"] = [{"name": k, "code": 0, "command": commands.get(k, "")} for k in replay._QUERIES]
        result = replay.shot("first", row, raw, 81, "10500", COMPONENT)
        self.assertEqual(result["latencyB"]["intervalsNs"], [1, 20])
        for patch in ({"layersB": layer + "\n" + layer}, {"latencyB": dump([9, 0, 30])}, {"pidA": "80"}):
            with self.assertRaises(ValueError):
                replay.shot("first", row, {**raw, **patch}, 81, "10500", COMPONENT)
