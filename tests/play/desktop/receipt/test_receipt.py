"""No device or player required. Re-run with -O to exercise the same acceptance checks."""
from copy import deepcopy
from datetime import datetime, timedelta, timezone
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from uuid import uuid4

sys.path.insert(0, str(Path(__file__).resolve().parent))
from audit import actions, check_times, cli_location, game_report, route, selection, window_times
from bundle import tool_bytes
from receipt import GAMES, PIN, Release, digest, fresh, load_review, match_review, parse


class Receipt(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()

    def test_receipt_anchors_live_evidence(self):
        rows = [dict(game=game, rawFiles={"phase0/start.ppm": "a" * 64}, generation=3) for game in GAMES]
        path = self.root / "review.json"
        data = dict(mode="live", release=PIN, results=rows, physicalDisconnectionVerified=False,
                    independentHardwareVerified=False, windowsLaunched=6)
        path.write_text(json.dumps(data), encoding="utf8")
        pin = digest(path.read_bytes())
        expected = load_review(path, pin)
        match_review(rows, expected)
        with self.assertRaisesRegex(ValueError, "wrong review digest"):
            load_review(path, "f" * 64)
        for change in ({"rawFiles": {}}, {"generation": 4}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                match_review([dict(rows[0], **change), rows[1]], expected)
        for field, value in (("mode", "replay"), ("windowsLaunched", 0), ("results", rows[:1]),
                             ("physicalDisconnectionVerified", True), ("release", "b" * 64)):
            path.write_text(json.dumps(dict(data, **{field: value})), encoding="utf8")
            with self.subTest(field=field), self.assertRaises(ValueError):
                load_review(path, digest(path.read_bytes()))

    def test_cli_requires_sibling_install(self):
        tools = r"D:\接收 01\Nova-Update-Tools"
        self.assertEqual(cli_location(tools, r"..\Starfall-01", "Starfall"),
                         cli_location(tools, "d:/接收 01/Starfall-01", "Starfall"))
        cli_location("Nova-Update-Tools", r"..\Starport-01", "Starport")
        for workspace in ("E:/copy/Starfall-01", "D:/other/Starfall-01", "../Starport-01"):
            with self.subTest(workspace=workspace), self.assertRaisesRegex(ValueError, "workspace"):
                cli_location(tools, workspace, "Starfall")

    def test_cross_phase_capture_and_input_order(self):
        start = dict(action="capture", stamp=500_000_000)
        down = dict(action="down", clock=.55)
        up = dict(action="up", clock=.62)
        end = dict(action="capture", stamp=800_000_000)
        self.assertEqual(check_times([start, down, up, end], 0), end["stamp"])
        for trace, previous in (([start, dict(down, clock=.49)], 0), ([end, start], 0),
                                ([start], end["stamp"]), ([down, up, start], 0),
                                ([start, start], 0), ([dict(up, clock=float("nan"))], 0)):
            with self.subTest(trace=trace), self.assertRaises(ValueError):
                check_times(trace, previous)

    def test_bound_window_and_cold_confirm_order(self):
        epoch = datetime(2027, 1, 1, tzinfo=timezone.utc)

        def at(seconds):
            return epoch + timedelta(seconds=seconds)

        trace = [dict(utc=at(s).isoformat()) for s in (.2, .6, .9, 1.9, 2, 2.1)]
        trace[2]["stamp"], trace[3]["stamp"] = 20_000_000_000, 21_000_000_000
        pilot, current = (at(.05), at(.2)), (at(.2), at(.4))
        window_times(trace, epoch)
        window_times(trace, epoch, pilot, pilot=True)
        window_times(trace, epoch, current)
        for interval, legacy in ((pilot, False), (current, True), ((at(.3), at(.5)), False),
                                 ((at(.4), at(.7)), False), ((at(.2), at(.1)), True)):
            with self.subTest(interval=interval, legacy=legacy), self.assertRaises(ValueError):
                window_times(trace, epoch, interval, pilot=legacy)
        for index, instant in ((2, .61), (3, .8)):
            changed = deepcopy(trace)
            changed[index]["utc"] = at(instant).isoformat()
            with self.subTest(index=index), self.assertRaises(ValueError):
                window_times(changed, epoch)

    def test_recorder_and_hardware_claims_in_each_game_report(self):
        report = dict(game="Starfall", baseline=PIN, steps=[{} for _ in range(3)],
                      installationUnchanged=True, withdrawnPriorToFirstColdStart=True,
                      physicalOfflineVerified=False, independentMachineVerified=False)
        self.assertFalse(game_report(report, "Starfall", "portable"))
        for key in ("physicalOfflineVerified", "independentMachineVerified"):
            for value in (True, None, 0):
                with self.subTest(key=key, value=value), self.assertRaisesRegex(ValueError, "hardware"):
                    game_report(dict(report, **{key: value}), "Starfall", "portable")
        report["steps"][0]["action"] = {}
        with self.assertRaisesRegex(ValueError, "recorder"):
            game_report(report, "Starfall", "pilot")
        for step in report["steps"]:
            step["action"] = {}
        self.assertTrue(game_report(report, "Starfall", "pilot"))
        with self.assertRaisesRegex(ValueError, "recorder"):
            game_report(report, "Starfall", "portable")

    def test_bundle_normalizes_only_text(self):
        for name in ("route.json", "receipt.py", "README.md", "picture.png"):
            target = self.root / name
            target.write_bytes(b"a\r\nb\n")
            expected = target.read_bytes() if target.suffix == ".png" else b"a\nb\n"
            self.assertEqual(tool_bytes(target), expected)

    def test_existing_output_and_release_are_untouched(self):
        release = SimpleNamespace(source=self.root / "source")
        release.source.mkdir()
        with self.assertRaises(ValueError):
            fresh(release.source / "nested", release)
        existing = self.root / "existing"
        existing.mkdir()
        (existing / "raw").write_bytes(b"first")
        with self.assertRaises(ValueError):
            fresh(existing, release)
        self.assertEqual((existing / "raw").read_bytes(), b"first")
        self.assertFalse((release.source / "nested").exists())

    def test_untrusted_or_ambiguous_receipt(self):
        with self.assertRaisesRegex(ValueError, "duplicate"):
            parse(b'{"a":1,"a":2}')
        pins = self.root / "wrong.json"
        pins.write_bytes(b"{}")
        with self.assertRaisesRegex(ValueError, "wrong B02"):
            Release(self.root, pins)

    def test_ready_and_confirmed_must_use_the_same_slot(self):
        pin = "1" * 64
        slot = dict(Id=str(uuid4()), Manifest=pin)
        data = dict(Generation=1, Ready=slot, Current=None, Attempt=None, Previous=None, Quarantined=[])
        first = selection(json.dumps(data), 0, pin, None)
        data.update(Generation=3, Current=slot, Ready=None)
        self.assertEqual(selection(json.dumps(data), 1, pin, first), first)
        data["Current"] = dict(slot, Id=str(uuid4()))
        with self.assertRaisesRegex(ValueError, "wrong selected"):
            selection(json.dumps(data), 2, pin, first)
        data.update(Current=slot, Quarantined=[slot])
        with self.assertRaisesRegex(ValueError, "bad selection"):
            selection(json.dumps(data), 2, pin, first)

    def test_exact_route_cardinality(self):
        sequences = [route(game, i) for game in GAMES for i in range(3)]
        self.assertEqual([sum(isinstance(s, tuple) for s in seq) for seq in sequences], [1, 10, 1, 3, 5, 5])
        self.assertEqual([sum(isinstance(s, str) for s in seq) for seq in sequences], [2, 4, 2, 4, 6, 6])
        self.assertEqual([p[0] for p in sequences[1][3:11]], [336, 624, 336, 624, 336, 624, 624, 336])

    def test_early_b_wrong_input_and_replaced_capture(self):
        trace = [dict(action="bound", hwnd=7), dict(action="ready", scale=1, size=[960, 540], origin=[0, 0])]
        for name in ("start", "flight"):
            path = self.root / (name + ".ppm")
            path.write_bytes(name.encode())
            trace.append(dict(action="capture", file=path.name, pin=digest(path.read_bytes()),
                              stamp=1_000_000_000 if name == "start" else 4_000_000_000))
            if name == "start":
                trace += [dict(action="receive B"), dict(action="staged")]
                trace += [dict(action=event, logical=[480, 490], location=[480, 490], clock=2 + i, reply=0)
                          for i, event in enumerate(("down", "up"))]
        trace += [dict(action="stored"), dict(action="closed")]
        self.assertEqual(actions(self.root, trace, "Starfall", 0)[1], 1)
        with self.assertRaises(ValueError):
            actions(self.root, [*trace[:2], trace[3], trace[2], *trace[4:]], "Starfall", 0)
        with self.assertRaisesRegex(ValueError, "wrong player input"):
            actions(self.root, [*trace[:5], dict(trace[5], location=[0, 0]), *trace[6:]], "Starfall", 0)
        (self.root / "flight.ppm").write_bytes(b"other")
        with self.assertRaisesRegex(ValueError, "wrong capture"):
            actions(self.root, trace, "Starfall", 0)

    def timed_route(self, game, phase):
        # Spell out the waits independently of the shared recorder constants.
        # The files are placeholders here. This checks timing, not pixels.
        delays = dict(flight=.26, denied=.65, air=.84, landed=.86, again=.38 if phase else .83,
                      switched=.35, released=.87)
        size, scale = ([960, 540], 1) if game == "Starfall" else ([540, 900], 2)
        trace = [dict(action="bound", hwnd=23), dict(action="ready", scale=scale, size=size, origin=[-200, 0])]
        clock, taps = 10., []
        for event in route(game, phase):
            if isinstance(event, str):
                if event == "won":
                    clock = taps[0] + 25.6
                elif event != "start":
                    clock += delays[event]
                path = self.root / (event + ".ppm")
                path.write_bytes(event.encode())
                trace.append(dict(action="capture", file=path.name, stamp=round(clock * 1e9),
                                  pin=digest(path.read_bytes())))
                if event == "start" and not phase:
                    trace.extend([dict(action="receive B"), dict(action="staged")])
                continue
            clock += .01
            if game == "Starfall" and 1 <= len(taps) <= 8:
                clock = max(clock, taps[0] + 3 * (len(taps) - 1))
            for edge in ("down", "up"):
                if edge == "up":
                    clock += .06
                trace.append(dict(action=edge, clock=clock, logical=list(event), reply=0,
                                  location=[round(x / scale) for x in event]))
            taps.append(clock)
        trace.extend([dict(action="stored"), dict(action="closed")])
        return trace

    def test_each_player_deadline_before_sealing(self):
        for game in GAMES:
            for phase in range(3):
                trace = self.timed_route(game, phase)
                check_times(trace, 0)
                actions(self.root, trace, game, phase)
                for index, row in enumerate(trace):
                    if row["action"] != "capture" or row["file"] == "start.ppm":
                        continue
                    changed = deepcopy(trace)
                    changed[index]["stamp"] = round((trace[index - 1]["clock"] + .01) * 1e9)
                    check_times(changed, 0)
                    with self.subTest(game=game, phase=phase, frame=row["file"]):
                        with self.assertRaisesRegex(ValueError, "early capture"):
                            actions(self.root, changed, game, phase)
                actions(self.root, trace, game, phase)

    def test_window_reply_hold_and_wave(self):
        trace = self.timed_route("Starfall", 1)
        downs = [i for i, row in enumerate(trace) if row["action"] == "down"]
        first, wave = downs[0], downs[2]
        for idx, key, value, reason in ((0, "hwnd", 0, "window"), (0, "hwnd", True, "window"),
                                        (1, "origin", [], "dimensions"), (first, "reply", 1, "reply"),
                                        (first + 1, "reply", False, "reply"),
                                        (first, "clock", trace[first + 1]["clock"] - .0001, "interval"),
                                        (wave, "clock", trace[wave]["clock"] - .4, "early lane")):
            changed = deepcopy(trace)
            changed[idx][key] = value
            check_times(changed, 0)
            with self.subTest(key=key, value=value), self.assertRaisesRegex(ValueError, reason):
                actions(self.root, changed, "Starfall", 1)
        trace[first]["clock"] += .004
        actions(self.root, trace, "Starfall", 1)


if __name__ == "__main__":
    unittest.main()
