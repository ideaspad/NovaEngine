"""Recording tests use NOVA_REF_{FRAME,LIVE}_{ROOT,PIN}, with external pins."""
from copy import deepcopy
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    from observation import observe, verify_observation, ObservationError, replay
finally:
    del sys.path[0]


class EnvelopeTests(unittest.TestCase):
    def test_malformed_input_never_loads_trace(self):
        with patch.object(replay, "inspect_trace", side_effect=AssertionError):
            for value in (b'{"selection": {}, "selectio\\u006e":{}}', b'{"x":NaN}',
                          b'{"x":"\xff"}', b'{}', {"selection": {"point": [1]}}, []):
                with self.subTest(payload=value), self.assertRaises(ObservationError):
                    verify_observation(Path("."), value, pin="0" * 64)

    def test_summary_pin_and_job_evidence_required(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(replay, "inspect_trace",
                                                               side_effect=AssertionError):
            root = Path(tmp)
            data = b'{"task":"RFEDIT-01-LIVE","records":{}}'
            (root / "summary.json").write_bytes(data)
            for pin in (None, "0" * 64, replay.sha(data)):
                with self.subTest(pin=pin), self.assertRaises(ObservationError):
                    observe(root, pin=pin, frame=1, x=680, y=258)


def capture(name):
    root, pin = (os.environ.get("NOVA_REF_" + name + "_" + key) for key in ("ROOT", "PIN"))
    if not root and not pin:
        raise unittest.SkipTest(f"no {name} recording configured")
    if not root or not pin:
        raise ValueError("recording requires root and independent pin")
    return Path(root), pin


class ArchiveTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.root, cls.pin = capture("FRAME")

    def point(self, frame, x=680, y=258):
        return observe(self.root, pin=self.pin, frame=frame, x=x, y=y)

    def test_stale_and_latest_keep_original_sources(self):
        a, b = self.point(1), self.point(59)
        self.assertNotEqual(a["projectDigest"], b["projectDigest"])
        for observed in (a, b):
            self.assertEqual((observed["mode"], observed["latest"], observed["layout"]), ("archive", 59, 4))
            self.assertIs(observed["hostClosed"], True)
            self.assertEqual(observed["sourceDigest"], observed["projectDigest"])
            self.assertEqual(observed["selection"]["digest"], observed["sourceDigest"])
            self.assertEqual([item["instance"] for item in observed["instances"]],
                             ["UI/16", "Scene/16", "UI/17", "Scene/17"])
            hits = observed["selection"]["hits"]
            address = observed["selection"]["address"]
            self.assertEqual([h["instance"] for h in hits], ["UI/17"])
            self.assertEqual(address["placements"], ["17", "4"])
            self.assertNotEqual(address["rootGuid"], hits[0]["rootGuid"])
            self.assertEqual([address[k] for k in ("node", "component", "field", "stableId")],
                             ["9", "11", "opacity", "2"])
        self.assertEqual(a["pixel"], [255, 0, 0, 255])
        self.assertIn("stale", a["selection"]["reasons"])
        self.assertIsNone(a["selection"]["override"])
        self.assertEqual(a["selection"]["address"]["runtime"], 1)
        self.assertEqual(b["pixel"], [176, 0, 0, 255])
        self.assertEqual(b["selection"]["address"]["runtime"], 0.5)
        self.assertTrue(b["selection"]["override"]["supplied"])
        self.assertEqual(b["selection"]["address"]["path"], "/children/1/overrides/0/value")
        self.assertTrue(b["selection"]["writable"])
        self.assertIn("old_binding", self.point(59, 200)["selection"]["reasons"])

    def test_ui_hit_does_not_imply_sword(self):
        item = self.point(59, 720, 270)
        self.assertEqual(item["pixel"], [96, 0, 0, 255])
        self.assertTrue(item["selection"]["hits"])
        self.assertIsNone(item["selection"]["address"])
        self.assertIn("no_sword", item["selection"]["reasons"])

    def test_failed_present_has_no_visible_address(self):
        item = self.point(33)
        self.assertIs(item["complete"], False)
        self.assertIsNone(item["pixel"])
        self.assertEqual(len(item["instances"]), 4)
        selected = item["selection"]
        self.assertIsNone(selected["address"])
        self.assertIsNone(selected["readback"])
        self.assertFalse(selected["contributors"])
        self.assertIn("unpresented", selected["reasons"])

    def test_changed_readback_between_replay_and_sample(self):
        read = Path.read_bytes
        image = self.root / "readbacks/1.rgba"
        trace = replay.inspect_trace(self.root, pin=self.pin)
        with patch.object(replay, "inspect_trace", return_value=trace), patch.object(
                Path, "read_bytes", lambda path: b"" if path == image else read(path)):
            with self.assertRaisesRegex(ObservationError, "changed readback"):
                self.point(1)

    def test_invalid_points(self):
        for point in ((False, 0, 0), (1, True, 0), (1, -1, 0), (1, 960, 540), (60, 680, 258)):
            with self.subTest(point=point), self.assertRaises(ObservationError):
                self.point(*point)


class CurrentTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.root, cls.pin = capture("LIVE")

    def fresh(self):
        return observe(self.root, pin=self.pin, frame=1, x=680, y=258)

    def test_fresh_capture_recorded_before_close(self):
        observed = self.fresh()
        self.assertEqual((observed["mode"], observed["latest"], observed["layout"]), ("current", 1, 1))
        self.assertIs(observed["hostClosed"], True)
        self.assertTrue(observed["complete"])
        self.assertTrue(observed["selection"]["writable"])
        self.assertFalse(observed["selection"]["override"]["supplied"])
        self.assertEqual(observed["pixel"], [255, 0, 0, 255])
        self.assertEqual([row["runtime"] for row in observed["instances"]], [1] * 4)
        self.assertEqual(verify_observation(self.root, json.dumps(observed).encode(), pin=self.pin), observed)

    def test_receipt_and_recorded_interval_recomputed(self):
        read = Path.read_bytes
        path = self.root / "summary.json"
        original = replay.decode(read(path))
        for key, value in (("hostClosed", False), ("observedQpc", 0), ("recheckedQpc", 2**63),
                           ("livePin", "0" * 64), ("task", "stray")):
            raw = json.dumps({**original, key: value}).encode()
            with self.subTest(key=key), patch.object(Path, "read_bytes", lambda p: raw if p == path else read(p)):
                with self.assertRaises(ObservationError):
                    observe(self.root, pin=replay.sha(raw), frame=1, x=680, y=258)

    def test_live_commands_still_match_at_time_check(self):
        read = Path.read_bytes
        path = self.root / "commands.jsonl"
        trace = replay.inspect_trace(self.root, pin=self.pin)
        with patch.object(replay, "inspect_trace", return_value=trace), patch.object(
                Path, "read_bytes", lambda item: read(item) + b" " if item == path else read(item)):
            with self.assertRaisesRegex(ObservationError, "changed live commands"):
                self.fresh()

    def test_packet_edits_must_be_rejected(self):
        recorded = self.fresh()
        for keys, replacement in (
            (("complete",), 1), (("hostClosed",), False), (("selection", "session"), "foreign"),
            (("selection", "receipt", "submission"), 42), (("selection", "address", "view"), "UI"),
            (("selection", "contributors", 0, "contribution"), 0), (("selection", "hits"), []),
            (("selection", "address", "placements"), ["16", "4"]), (("instances",), recorded["instances"][1:]),
            (("instances", 3, "sourceDigest"), ""), (("pixel", 0), 176), (("mode",), "archive"),
        ):
            packet = deepcopy(recorded)
            slot = packet
            for key in keys[:-1]:
                slot = slot[key]
            slot[keys[-1]] = replacement
            with self.subTest(keys=keys), self.assertRaises(ObservationError):
                verify_observation(self.root, packet, pin=self.pin)


if __name__ == "__main__":
    unittest.main()
