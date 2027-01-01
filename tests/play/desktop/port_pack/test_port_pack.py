"""CPU checks for the player-only B acceptance. No window, app call or signer."""
from pathlib import Path
import sys
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
from run import _forced_window, check_inputs, check_process, operate
from flights import CANVAS, CASES, route, switch_prompt
from scenarios import cards
from visual import View

ORIGINAL, PUBLIC_ROOT = "7"*64, "4"*64


class PortPackTests(unittest.TestCase):
    def setUp(self):
        self.controls = cards()[CANVAS]

    def test_each_launch_starts_grounded_but_only_b_rejects_after_landing(self):
        left, right = self.controls
        for case in CASES:
            events = route(case, self.controls)
            names = [e.name for e in events]
            self.assertEqual(len(names), len(set(names)))
            self.assertEqual(events[0].value, ("en", False, "ground"))
            taps = [(e.name, e.value) for e in events if e.op == "up"]
            self.assertEqual(taps[0 if case == "interrupted" else 1], ("launch-up", right))
            if case == "reverse":
                self.assertEqual(taps[-1], ("late-up", right))
                self.assertNotIn("landed", names)
            else:
                self.assertLess(names.index("landed"), names.index("settled"))
                if case in ("baseline", "staged"):
                    self.assertEqual(taps[-1], ("relaunch-up", right))
                    self.assertEqual("pad-up" in names, case == "baseline")
                    self.assertNotIn("denied", names)
                else:
                    self.assertLess(names.index("settled"), names.index("held"))
                    self.assertLess(names.index("held"), names.index("denied"))
                    self.assertLess(names.index("blocked-up"), names.index("still-down"))
                    if case == "interrupted":
                        self.assertEqual(taps[-2:], [("mid-up", left), ("blocked-up", right)])
                        self.assertEqual(names[-1], "still-down")
                    else:
                        self.assertEqual(taps[-4:], [("unlock-up", left), ("fresh-up", right),
                                                     ("descend-up", right), ("last-up", right)])
                        self.assertLess(names.index("changed"), names.index("idle"))
                        self.assertLess(names.index("idle"), names.index("fresh-down"))
                        self.assertLess(names.index("second-quiet"), names.index("last-down"))
                        if case == "cold":
                            self.assertLess(names.index("suspend"), names.index("denied-again"))

    def test_stage_once_between_visible_ground_and_suspension(self):
        for case in CASES:
            steps = []
            player = Mock()
            player.read.side_effect = steps.append
            player.minimize.side_effect = lambda: steps.append("suspend")
            player.down.return_value = player.up.return_value = 1.
            operate(player, case, self.controls, lambda: steps.append("stage"))
            self.assertEqual(player.arm.call_count, int(case == "interrupted"))
            if case == "staged":
                self.assertEqual(steps[:4], ["ground", "stage", "suspend", "resumed"])
                self.assertEqual(steps.count("stage"), 1)
            else:
                self.assertNotIn("stage", steps)

    def test_near_ground_switch_and_turn_share_the_same_dispatch_window(self):
        left, right = self.controls
        for case in CASES:
            with self.subTest(case=case):
                events = {e.name: e for e in route(case, self.controls)}
                if case == "interrupted":
                    self.assertNotIn("late-down", events)
                    self.assertEqual(events["mid-down"].after, "land-up")
                    self.assertLess(events["mid-down"].delay + events["mid-up"].delay, .29)
                    continue
                down, up = events["late-down"], events["late-up"]
                target = right if case == "reverse" else left
                self.assertEqual((down.value, up.value), (target, target))
                self.assertEqual((down.after, up.after), ("land-up", "late-down"))
                self.assertAlmostEqual(up.delay, .04)
                self.assertAlmostEqual(down.delay + up.delay, .39)
                self.assertLess(events["closing"].delay, down.delay)

    @unittest.skipUnless(sys.platform == "win32", "Windows player driver")
    def test_forced_stop_only_uses_the_verified_live_b_child(self):
        cls = _forced_window()
        for valid, child_pid, version, owned in ((True, 12, "B", True), (False, 35, "B", True),
                                                (False, 12, "A", True), (False, 12, "B", False)):
            player = object.__new__(cls)
            player.armed = True
            player.trace = dict(steps=[dict(name="still-down")], health=dict(pid=12, version=version))
            player.pid, player.hwnd, player.exe = 12, 99, Path("Starport.exe")
            player._api, player._child = Mock(), Mock()
            player._api.owned.return_value = owned
            player._child.pid, player._child.args = child_pid, [str(player.exe)]
            player._child.poll.return_value = None
            player._child.wait.return_value = 1
            with patch.object(cls.__base__, "_close") as normal:
                if valid:
                    player._close()
                    player._child.kill.assert_called_once_with()
                    self.assertTrue(player.trace["forcedStop"])
                    normal.assert_not_called()
                else:
                    with self.assertRaisesRegex(ValueError, "identify"):
                        player._close()
                    player._child.kill.assert_not_called()
                    normal.assert_called_once_with()

    def test_reject_misstaged_replaced_or_unrelated_installation(self):
        pins = dict(exePin="1"*64, hostPin="2"*64, sdkPin="3"*64, trustPin=PUBLIC_ROOT, baselinePin="5"*64,
                    A=dict(version="A", modulePin="6"*64, manifestPin=ORIGINAL, signaturePin="8"*64),
                    B=dict(version="B", modulePin="9"*64, manifestPin="a"*64, signaturePin="b"*64),
                    application="starport", profile="pack")
        check_inputs(pins, ORIGINAL, PUBLIC_ROOT)
        for change in (dict(application="starfall"), dict(profile="preview"), dict(trustPin="d"*64),
                       dict(A={**pins["A"], "manifestPin": "c"*64})):
            with self.assertRaises(ValueError):
                check_inputs({**pins, **change}, ORIGINAL, PUBLIC_ROOT)
        trace = dict(argv=["E:/installed/Starport.exe"], app="E:/installed", exePin=pins["exePin"],
                     manifestPin=ORIGINAL, modulePin=pins["A"]["modulePin"], health=dict(application="starport"),
                     observations=[{"modulePins": {"nova.desktop.dll": pins["hostPin"]}}],
                     steps=[dict(name="ground", buffered=1.), dict(op="minimize", start=2.)],
                     local="E:/user", saveRoot="E:/user/Nova/starport/pack", cwd="E:/one", end=7.)
        ready = dict(beginNs=1100000000, endNs=1800000000)
        check_process(trace, pins, None, ready)
        for changed in (dict(beginNs=999999999), dict(endNs=2000000001), dict(endNs=1000000000)):
            with self.assertRaises(ValueError):
                check_process(trace, pins, None, {**ready, **changed})
        next_run = {**trace, "start": 8., "cwd": "E:/two"}
        check_process(next_run, pins, trace, None)
        for change in (dict(start=6.), dict(cwd="E:/one"), dict(local="E:/other"),
                       dict(saveRoot="E:/other"), dict(modulePin=pins["B"]["modulePin"]),
                       dict(observations=[dict(modulePins={})])):
            with self.assertRaises(ValueError):
                check_process({**next_run, **change}, pins, trace, None)

    def test_prompt_needs_visible_ink_in_the_right_language(self):
        # Explicitly exercise the two typefaces, a one-cell substitution,
        # and a stale notice after an otherwise successful language change.
        masks = {
            "zh": (23, 4, [0x200110, 0x23F13C, 0x211748, 0x2D1110, 0x71117E, 0x211152,
                           0x211352, 0x2915FF, 0x321110, 0x241128, 0x86347]),
            "en": (35, 6, [0x3D17DF3D1, 0x411104411, 0x411104411, 0x39510441F,
                           0x55104411, 0x55104411, 0x78A7C43D1]),
        }
        view = View(*CANVAS, 2)
        pixels = bytearray(3 * view.size[0] * view.size[1])
        switch_prompt(view, pixels, "en", False)
        for lang, (width, cell, rows) in masks.items():
            for line, row in enumerate(rows):
                for i, ink in enumerate(format(row, f"0{width}b")):
                    x, y = 270 + (i-width//2)*cell, 1378 + (line-len(rows)//2)*cell
                    index = 3 * (y//2 * view.size[0] + x//2)
                    pixels[index:index+3] = bytes((23, 36, 77) if ink == "1" else (76, 228, 202))
            switch_prompt(view, pixels, lang, True)
            with self.assertRaises(ValueError):
                switch_prompt(view, pixels, lang, False)
            with self.assertRaises(ValueError):
                switch_prompt(view, pixels, "en" if lang == "zh" else "zh", True)
            pixels[index:index+3] = bytes((76, 228, 202))
            with self.assertRaises(ValueError):
                switch_prompt(view, pixels, lang, True)
            pixels = bytearray(len(pixels))


if __name__ == "__main__":
    unittest.main()
