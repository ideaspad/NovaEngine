"""No device or player required. Re-run with -O to exercise the same acceptance checks."""
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from uuid import uuid4

sys.path.insert(0, str(Path(__file__).resolve().parent))
from audit import actions, check_times, cli_location, route, selection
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
        trace = [dict(action="bound"), dict(action="ready", scale=1, size=[960, 540])]
        for name in ("start", "flight"):
            path = self.root / (name + ".ppm")
            path.write_bytes(name.encode())
            trace.append(dict(action="capture", file=path.name, pin=digest(path.read_bytes())))
            if name == "start":
                trace += [dict(action="receive B"), dict(action="staged")]
                trace += [dict(action=event, logical=[480, 490], location=[480, 490], clock=i)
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


if __name__ == "__main__":
    unittest.main()
