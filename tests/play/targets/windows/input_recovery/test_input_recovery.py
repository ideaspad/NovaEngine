"""CPU-only route and negative evidence cases. No HWND calls or child processes."""
from copy import deepcopy
from pathlib import Path
from runpy import run_path
from types import SimpleNamespace
import unittest
from unittest.mock import Mock


driver = run_path(str(Path(__file__).with_name("run.py")))
POINT = (480, 490)


def sample(first=True):
    rows, held, now = [], False, 10.
    for op, name, delay in driver["itinerary"]("Starfall", first):
        now += delay + .03
        step = dict(name=name, op=op, start=now, time=now+.01)
        if op == "capture":
            step.update(buffered=now+.012, clientState=dict(time=now+.015, captured=held,
                        origin=[100, 100], size=[960, 540], dpi=96, pid=15, hwnd=5))
        elif op == "minimize":
            step.update(minimized=True, foreground=False, heldBefore=held)
            held = False
        elif op == "restore":
            step.update(minimized=False, foreground=True, heldAfter=False)
        else:
            down = op == "down"
            step.update(message=513 if down else 514, flags=int(down), result=0,
                        point=POINT, heldBefore=held, heldAfter=down)
            held = down
        rows.append(step)
    return dict(steps=rows, idle=[{}] * (2 if first else 1), observations=[dict(time=10.), dict(start=now+1)],
                dpi=96, size=[960, 540], origin=[100, 100], pid=15, hwnd=5)


class Evidence(unittest.TestCase):
    def test_press_is_visible(self):
        # Exercise the same ink and bounding-box checker on a synthetic legend.
        from player_window import Frame
        for dy in (0, 3):
            rgb = bytearray(960*540*3)
            for i in [*range(693), 18*106-1]:
                p = 3 * ((476 + dy + i//106)*960 + 439 + i%106)
                rgb[p:p+3] = bytes((6, 36, 58))
            image = Frame(None, (960, 540), 1, rgb, 0)
            if dy:
                self.assertEqual(driver["launch"](image, True), {"pressed": True})
            else:
                with self.assertRaises(ValueError):
                    driver["launch"](image, True)

    def test_interruption(self):
        check = driver["check_steps"]
        for first in (False, True):
            check(sample(first), "Starfall", first, POINT)
        for name, field, value in (
            ("pressed", "captured", False), ("minimize-1", "heldBefore", False),
            ("restore-1", "heldAfter", True), ("restore-1", "foreground", False),
            ("cleared", "dpi", 144), ("unchanged", "size", [480, 270]),
            ("late-up", "heldBefore", True), ("late-up", "point", [0, 0]),
            ("fresh-down", "flags", 0), ("fresh-pressed", "hwnd", 4),
            ("active", "pid", 1), ("continuing", "captured", True),
        ):
            with self.subTest(field=field, name=name):
                trace = sample()
                item = next(row for row in trace["steps"] if row["name"] == name)
                item.get("clientState", item)[field] = value
                with self.assertRaises(ValueError):
                    check(trace, "Starfall", True, POINT)

    def test_order_and_count(self):
        for mode in ("extra", "swap", "lost", "short"):
            trace = sample()
            steps = trace["steps"]
            if mode == "extra":
                steps.extend(steps[-5:-2])
            elif mode == "swap":
                steps[5:7] = reversed(steps[5:7])
            elif mode == "lost":
                del steps[2]
            else:
                steps[4]["start"] = steps[3]["time"] + .02
            with self.subTest(mode=mode), self.assertRaises(ValueError):
                driver["check_steps"](trace, "Starfall", True, POINT)

    def test_escape_message(self):
        window = driver["Recovery"]()
        window.trace = dict(observations=[dict(time=0)], hwnd=5, pid=15)
        window.pid, window.hwnd, window.escape = 15, 5, True
        window._visible = lambda: False
        window._lookup = lambda: 5
        window._api = SimpleNamespace(post=Mock(return_value=True))
        window._child = SimpleNamespace(wait=Mock(return_value=0))
        window.work = Mock()
        window.work.__truediv__ = Mock(return_value=Mock())
        (window.work / "stderr.log").stat.return_value.st_size = 0
        window._close()
        window._api.post.assert_called_once_with(5, 256, 27, 65537)
        trace = window.trace
        trace["end"] = trace["escape"]["exited"] + .1
        driver["check_exit"](trace, True)
        for key, value in (("key", 116), ("pid", 16), ("hwnd", 6), ("message", 16), ("exited", 0)):
            bad = deepcopy(trace)
            bad["escape"][key] = value
            with self.subTest(key=key), self.assertRaises(ValueError):
                driver["check_exit"](bad, True)
        for field in ("fallback", "forcedStop"):
            with self.assertRaises(ValueError):
                driver["check_exit"](dict(trace, **{field: True}), True)

    def test_reopen(self):
        a = dict(birth="2027-01-01T12:00:00Z", end=4, local="local", dpi=96, size=[960, 540])
        b = dict(a, birth="2027-01-01T12:00:15Z", start=5)
        driver["check_pair"]([a, b])
        for item in (dict(start=3), dict(local="other"), dict(birth=a["birth"])):
            with self.assertRaises(ValueError):
                driver["check_pair"]([a, dict(b, **item)])
