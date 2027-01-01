"""Small artificial timelines. Never open a game, device or recording directory."""
from copy import deepcopy
from pathlib import Path, PureWindowsPath
from runpy import run_path
import unittest
from unittest.mock import MagicMock

api = run_path(str(Path(__file__).with_name("run.py")))
timing, pin, ns = api["timing"], api["pin"], api["ns"]


def fixture():
    rows = ["Application,ProcessID,SwapChainAddress,Runtime,Dropped,QPCTime,msUntilDisplayed,PresentMode"]
    # Pre-request submission displayed during restore, one drop, a fresh frame
    # before focus, another after focus, and a tail call after close.
    for t, dropped, delay in ((750, 0, 9), (990, 0, 20), (1010, 1, 0), (1020, 0, 10),
                              (1060, 0, 8), (1220, 0, 9), (2050, 0, 4)):
        rows.append(f"Starfall.exe,7,0x5,DXGI,{dropped},{t},{delay},Composed: Flip")
    raw = "\n".join(rows).encode()
    trace = dict(schema=timing.PLAYER_SCHEMA["pack"], profile="pack", pid=7, hwnd=8,
                 health=dict(application="starfall", profile="pack"), healthPin="health",
                 app=r"E:\game", argv=[r"E:\game\Starfall.exe"], exePin="exe", divisor=1,
                 size=[960, 540], canvas=[960, 540], ready=.1, closeTime=2., end=2.2,
                 idle=[{}, dict(foregroundAt=1.02, focusedAt=1.05)], steps=[
                     dict(name="minimize-1", op="minimize", start=.8, time=.81,
                          minimized=True, foreground=False, heldBefore=False),
                     dict(name="restore-1", op="restore", start=1., time=1.2,
                          minimized=False, foreground=True, heldAfter=False)])
    meta = {k: trace[k] for k in ("pid", "hwnd", "exePin", "healthPin", "canvas", "size", "divisor")}
    meta.update(frequency=1000, startNs=ns(.2), exitCode=0, presentMon=timing.PRESENTMON,
                command=timing.command("observer.exe", 7, "Nova-PM-test", PureWindowsPath(r"E:\test")))
    pm = timing.read_csv(raw, dict(trace, argv=["Starfall.exe"]), 1000, ns(.2))
    screen = dict(schema="nova.player.display.v1", pid=7, hwnd=8, game="starfall", version="B",
                  divisor=1, size=trace["size"], suspensionsNs=timing.suspensions(trace),
                  presentMonError=None, physicalDisplay=None, presentMon=pm,
                  files={"capture.json": "capture", "observer.json": "meta", "present.csv": pin(raw)})
    inventory = {"play/capture.json": "capture", "play/health.json": "health",
                 "display/observer.json": "meta", "display/present.csv": pin(raw)}
    return trace, meta, screen, raw, inventory, dict(version="B", visible=None)


class RestoreDisplay(unittest.TestCase):
    def test_capture_before_input_and_last_flight(self):
        folder = MagicMock()
        (folder / "any").stat.return_value.st_size = 10
        work = dict(INTERVAL=10, ROUTES=["8"], SIZE=(960, 540), POINTS={"PlayAgain": (480, 366)},
                    pixels={"Frame": MagicMock()}, panel=MagicMock(return_value="OWNED"))
        activity = dict(rounds=[dict(route="8", won=True, gems=8)])
        shot = dict(op="capture", name="r1-8-restored", file="r1-8-restored.ppm", sha256="fixture",
                    bytes=10, start=3, flushed=3.01, pixelStart=3.02, observedNs=ns(3.03),
                    time=3.04, checked=3.05, buffered=3.06)
        args = folder, "starfall", work, activity, 1, 0
        frame, click = api["visible"](*args, [shot])
        self.assertEqual(frame["visual"], dict(won=True, gems=8, badge="OWNED"))
        self.assertEqual((frame["observedNs"], frame["endNs"]), (ns(3.03), ns(3.04)))
        self.assertIsNone(click)
        for bad in (dict(file="other.ppm"), dict(pixelStart=3.07), dict(op="up"),
                    dict(observedNs=None), dict(observedNs=ns(3.01)), dict(observedNs=ns(3.05))):
            with self.assertRaises(ValueError):
                api["visible"](*args, [dict(shot, **bad)])

    def test_port_frame_is_bound_to_the_correct_trajectory(self):
        folder = MagicMock()
        (folder / "any").stat.return_value.st_size = 3
        (folder / "any").read_bytes.return_value = b"ppm"
        name = "port-0001-high"
        shot = dict(op="capture", name=name, file=name+".ppm", sha256=pin(b"ppm"), bytes=3,
                    start=3, flushed=3.01, pixelStart=3.02, observedNs=ns(3.03),
                    time=3.04, checked=3.05, buffered=3.06)
        activity = dict(rounds=[dict(restored=True, sampled=True, airSwitchUp=4.1)],
                        frames={name: dict(time=3.04, sha256=shot["sha256"], pose="air")})
        canvas, point = (1080, 1800), (270, 1530)
        work = dict(RESTORE_EVERY=36, View=MagicMock(), CANVAS=canvas, cards=lambda: {canvas: [point]})
        work["View"].return_value.inspect.return_value = dict(pose="air")
        steps = [shot] + [dict(name="port-0001-en-"+op, op=op, point=point, client=[135, 765],
                               logical=list(point), message=513+i, flags=1-i, heldBefore=bool(i),
                               heldAfter=not i, start=3+i+.1, time=(3.15, 4.1)[i])
                          for i, op in enumerate(("down", "up"))]
        args = folder, "starport", work, activity, 2, 0, steps
        self.assertEqual(api["visible"](*args)[1]["name"], "port-0001-en")
        work["View"].return_value.inspect.assert_called_once_with(b"ppm", "zh", True, "air")
        activity["frames"][name]["pose"] = "ground"
        with self.assertRaises(ValueError):
            api["visible"](*args)

    def test_request_focus_and_delayed_display(self):
        calls, shown = api["series"](*fixture())
        self.assertEqual((len(calls), len(shown)), (6, 5))
        event = api["after"](calls, shown, ns(1), ns(2))
        self.assertEqual(event["firstCall"]["record"], 3)
        self.assertEqual(event["firstDisplay"]["record"], 2)
        self.assertTrue(event["firstDisplayFromEarlierCall"])
        self.assertEqual(event["initialDrops"], 1)
        self.assertEqual(event["firstNewDisplay"]["record"], 4)
        self.assertEqual(event["firstNewDisplayDelayNs"], ns(.030))
        focused = api["after"](calls, shown, ns(1.05), ns(2))
        self.assertEqual(focused["firstNewDisplay"]["record"], 5)
        self.assertEqual(focused["firstNewDisplayDelayNs"], ns(.018))

    def test_never_borrow_from_next_segment(self):
        calls, shown = api["series"](*fixture())
        for end in (1.01, 1.02, 1.03):
            info = api["after"](calls, shown, ns(1), ns(end))
            self.assertIsNone(info["firstNewDisplay"])
            self.assertIsNone(info["firstNewDisplayDelayNs"])

    def test_wrong_observer_or_mixed_identity(self):
        for index, key, value in ((1, "pid", 4), (1, "hwnd", 77), (1, "frequency", 500),
                                  (2, "version", "A"), (2, "physicalDisplay", True),
                                  (4, "display/present.csv", "foreign"), (0, "healthPin", "foreign")):
            sample = fixture()
            sample[index][key] = value
            with self.subTest(key=key), self.assertRaises(ValueError):
                api["series"](*sample)

    def test_mixed_rows_and_unusable_display(self):
        for old, new in ((b"0x5", b"0x9"), (b",7,", b",9,"), (b"Composed", b"Unknown"),
                         (b"Starfall.exe", b"Starport.exe"), (b",1020,", b",1010,")):
            sample = list(fixture())
            sample[3] = sample[3].replace(old, new, 1)
            sample[2]["files"]["present.csv"] = sample[4]["display/present.csv"] = pin(sample[3])
            with self.subTest(change=new), self.assertRaises(ValueError):
                api["series"](*sample)

    def test_all_phases_and_focus_boundaries(self):
        trace = fixture()[0]
        activity = dict(restores=1, pauses=[dict(start=.8, minimized=.81, restoring=1., end=1.2)])
        for window, phase in (((1.1, 1.5), "warmup"), ((.5, 1.5), "measurement"), ((.2, 1.), "tail")):
            (event, _), = api["observations"](trace, activity, list(map(ns, window)))
            self.assertEqual(event["phase"], phase)
            self.assertEqual(event["requestNs"], ns(1))
            self.assertEqual(event["focusedNs"], ns(1.05))
        for broken in ("time", "held", "idle"):
            bad = deepcopy(trace)
            if broken == "time":
                bad["idle"][1]["focusedAt"] = 1.21
            elif broken == "held":
                bad["steps"][0]["heldBefore"] = True
            else:
                bad["idle"].pop()
            with self.subTest(case=broken), self.assertRaises(ValueError):
                list(api["observations"](bad, activity, [0, ns(2)]))

    def test_next_input_and_terminal_battle(self):
        click = api["next_click"]
        point = (270, 1530)
        steps = [dict(name="switch-"+op, op=op, point=point, client=[135, 765], logical=list(point),
                      message=513+i, flags=1-i, heldBefore=bool(i), heldAfter=not i,
                      start=4+i, time=4.1+i) for i, op in enumerate(("down", "up"))]
        self.assertEqual(click(steps, "switch", point, 5.1, 2)["upNs"], ns(5.1))
        self.assertIsNone(click([], None, point, None, 2))
        with self.assertRaises(ValueError):
            click(steps, None, point, None, 2)
        steps[1]["heldBefore"] = False
        with self.assertRaises(ValueError):
            click(steps, "switch", point, 5.1, 2)
