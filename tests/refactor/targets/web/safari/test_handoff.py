"""Receiver-only offline exercises on the real Android artifacts. Never produce an iOS result."""

import argparse
import copy
import shutil
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch
from uuid import uuid4

sys.path.insert(0, str(Path(__file__).resolve().parent))
import receive
import replay
from handoff import HERE, ORDER, canonical, parse, signatures, validate


class Offline(unittest.TestCase):
    pin = None

    @classmethod
    def setUpClass(cls):
        if cls.pin is None:
            raise unittest.SkipTest("run from the assembled kit with --inventory-pin")
        cls.kit = validate(HERE, cls.pin)
        cls.rows = [parse(v) for v in (HERE / "android/events.jsonl").read_bytes().splitlines()]
        cls.marks = {r["action"]: r for r in cls.rows}
        cls.first = cls.kit.reports[0]

    def test_delivery_on_disk(self):
        self.assertEqual(self.kit.summary()["safari"], "unmeasured")
        self.assertEqual(len(self.kit.files), 212)
        self.assertEqual(len(self.kit.excluded), 36)
        self.assertEqual(len(self.rows[0]["scripts"]), 11)
        self.assertFalse((HERE / "android/tools").exists())

    def test_pin_and_unlisted_file(self):
        with self.assertRaises(ValueError):
            validate(HERE, "f" * 64)
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "kit"
            shutil.copytree(HERE, path)
            wrong = path / "extra"
            wrong.write_text("unexpected", encoding="utf8")
            with self.assertRaises(ValueError):
                validate(path, self.pin)
            wrong.unlink()
            with (path / "delivery/install/site/boot.js").open("ab") as stream:
                stream.write(b" ")
            with self.assertRaises(ValueError):
                validate(path, self.pin)

    def test_signature(self):
        data = dict(self.kit.blobs)
        data["/packages/B/manifest.sig"] += b" "
        with self.assertRaises(ValueError):
            signatures(HERE / "signatures.cjs", data, parse(data["/client.json"]), self.kit.identity)

    def test_authorized_private_route_only(self):
        self.assertEqual(replay.origin("https://rfport.test"), "rfport.test")
        self.assertEqual(replay.origin("http://127.0.0.1:43300"), "127.0.0.1:43300")
        for value in (
            "http://rfport.test",
            "http://0.0.0.0:40001",
            "https://outside.example",
            "https://rfport.test/?x",
            "https://rfport.test:443",
            "https://name@rfport.test",
            "https://rfport.test/path",
        ):
            with self.subTest(value=value), self.assertRaises(ValueError):
                replay.origin(value)

    def test_no_device_or_listener_without_explicit_field_conditions(self):
        denied = argparse.Namespace(paired_single_device=False, approved_private_route=False)
        with patch.object(receive, "paired") as probe, patch.object(receive, "Loopback") as listener:
            with self.assertRaises(ValueError):
                receive.capture(denied)
            probe.assert_not_called()
            listener.assert_not_called()

    def test_failed_or_unfinished_directory(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp)
            for name in ("events.jsonl", "failure.json", "result.json", "other.txt"):
                (path / name).write_bytes(b"{}")
                if name == "other.txt":
                    (path / "failure.json").unlink()
                with self.subTest(name=name), self.assertRaisesRegex(ValueError, "incomplete or failed"):
                    replay.replay(path, "f" * 64, self.kit)

    def test_android_is_not_safari(self):
        with self.assertRaises(ValueError):
            replay.review(self.rows, self.kit)
        with self.assertRaises(ValueError):
            replay.hardware(self.marks["device"]["identity"])
        with self.assertRaises(ValueError):
            replay.business(self.kit.reports, self.kit)
        self.assertEqual(tuple(r["event"] for r in self.kit.reports), ORDER)

    def test_wrong_platform_and_retained_storage(self):
        fields = {
            "agent": self.first["browser"],
            "platform": self.first["platform"],
            "secure": True,
            "controlledBy": None,
            "locks": True,
            "storage": True,
            "crypto": True,
            "cacheCount": 0,
            "workers": 0,
            "databases": 0,
        }
        for agent in (
            self.first["browser"],
            "Mozilla/5.0 (Macintosh; Intel Mac OS X) AppleWebKit/1 Version/1 Safari/1",
            "iPhone AppleWebKit/1 Mobile/1 Version/1 CriOS/1 Safari/1",
            "iPhone AppleWebKit/1 Mobile/1 Version/1 Safari/1 WKWebView",
            "iPhone AppleWebKit/1 Mobile/1 Version/1 Safari/1 WebView",
        ):
            with self.subTest(agent=agent), self.assertRaises(ValueError):
                replay.browser(
                    {**fields, "agent": agent, "platform": "iPhone"}, {"family": "iPhone"}, True, "invalid"
                )
        # A partial Safari-like string here tests a metadata predicate only.
        shape = {**fields, "agent": "iPhone AppleWebKit/1 Mobile/1 Version/1 Safari/1", "platform": "iPhone"}
        for key, val in (
            ("workers", 1),
            ("databases", 1),
            ("cacheCount", 1),
            ("secure", False),
            ("locks", False),
            ("controlledBy", "wrong"),
        ):
            with self.subTest(key=key), self.assertRaises(ValueError):
                replay.browser({**shape, key: val}, {"family": "iPhone"}, True, "invalid")

    def test_no_routes_before_validation_or_first_a(self):
        session = receive.Session(self.kit, "https://rfport.test", 43300, {}, Mock())
        with self.assertRaises(ValueError):
            session.get("/index.html?gesture")
        with self.assertRaises(ValueError):
            session.get(session.control + "/finish")
        session.loaded = True
        session.first_meta = {"agent": self.first["browser"], "platform": self.first["platform"]}
        self.assertEqual(session.get("/index.html?gesture")[1], self.kit.blobs["/index.html"])
        with self.assertRaises(ValueError):
            session.report(canonical(self.first).encode())
        self.assertEqual(session.phase, 0)
        for route in ("/packages/B/manifest.json", "/worker.js?pin=wrong", "/../android/events.jsonl"):
            with self.subTest(route=route), self.assertRaises(ValueError):
                session.get(route)
        session.phase = 1
        self.assertEqual(session.get("/packages/B/Rule.dll")[1], self.kit.blobs["/packages/B/Rule.dll"])
        with self.assertRaises(ValueError):
            session.get("/packages/B4/Rule.dll")

    def test_reachable_probe_recorded_only_in_its_phase(self):
        journal = Mock()
        session = receive.Session(self.kit, "https://rfport.test", 43300, {}, journal)
        session.loaded = True
        route = session.control + "?probe=" + str(uuid4())
        with self.assertRaises(ValueError):
            session.get(route)
        session.phase = 4
        with self.assertRaises(ValueError):
            session.get(session.control + "?probe=malformed")
        journal.assert_not_called()
        self.assertEqual(session.get(route)[0], 204)
        journal.assert_called_once_with("probe")

    def test_first_frame_gate_in_memory_only(self):
        # Exercise only this transition. No device metadata or iOS receipt is fabricated.
        journal = Mock()
        session = receive.Session(self.kit, "https://rfport.test", 43300, {}, journal)
        session.loaded = True
        session.first_meta = {"agent": self.first["browser"], "platform": self.first["platform"]}
        frame = copy.deepcopy(self.first)
        frame["receipt"]["result"]["instance"] = str(uuid4())
        frame["receipt"]["result"]["frame"] = 2
        with self.assertRaises(ValueError):
            session.report(canonical(frame).encode())
        with self.assertRaises(ValueError):
            session.get("/packages/B/manifest.json")
        journal.assert_not_called()
        frame["receipt"]["result"]["frame"] = 1
        for key, value in (("heap", 0), ("transfer", -1), ("startMs", False), ("navigationMs", 0)):
            invalid = copy.deepcopy(frame)
            invalid["receipt"][key] = value
            with self.subTest(field=key), self.assertRaises(ValueError):
                session.report(canonical(invalid).encode())
            with self.assertRaises(ValueError):
                session.get("/packages/B/manifest.json")
            journal.assert_not_called()
        self.assertEqual(session.report(canonical(frame).encode()), "first")
        journal.assert_called_once_with("report", data=frame)
        self.assertEqual(session.get("/packages/B/manifest.json")[0], 200)

    def test_nonce_and_clock_order_in_memory_only(self):
        session = receive.Session(self.kit, "https://rfport.test", 43300, {}, Mock())
        # The clock test is independent of the Safari capability guard, tested separately.
        with (
            patch.object(receive, "browser"),
            patch.object(receive.time, "time_ns", side_effect=[100, 200, 300, 400, 500, 600, 700]),
        ):
            packet, _ = session.sample({"step": "before", "description": {}})
            first = packet["challenge"]
            with self.assertRaises(ValueError):
                session.sample({"challenge": "stale", "wallMs": 5})
            for n in range(3):
                self.assertFalse(session.loaded)
                packet, _ = session.sample({"challenge": packet["challenge"], "wallMs": n + 1})
                self.assertNotEqual(first, packet.get("challenge"))
        self.assertTrue(session.loaded)
        self.assertEqual(
            packet["launch"], "/index.html?gesture#" + session.token + "." + self.kit.identity["site"]
        )
        self.assertEqual(len(session.samples), 3)

    def test_real_android_http_subset(self):
        # Exercise only order and file hashes. No Safari UA or handset is invented.
        stream = []
        for row in self.rows:
            name = row["action"]
            if name == "frozen":
                stream.append({"action": "prepared"})
            elif name == "empty":
                stream.append({"action": "before"})
            elif name in ("report", "ready"):
                stream.append({"action": name, "data": row["report"]})
            elif name == "ping":
                stream.append({"action": "probe"})
            elif name == "popup":
                stream.append({"action": "after"})
            elif name == "finished":
                stream.append({"action": "returned"})
            elif name in (
                "get",
                "bound",
                "closed",
                "reopen",
                "clockBefore",
                "clockAfter",
                "launch",
                "released",
            ):
                stream.append(row)
        self.assertEqual(replay.delivery(stream, self.kit), self.kit.reports)
        idx = next(i for i, row in enumerate(stream) if row.get("path") == "/packages/B4/manifest.json")
        for altered in (
            stream[:idx] + stream[idx + 1 :],
            stream[:5] + [stream[idx]] + stream[5:],
            stream[:-1],
        ):
            with self.assertRaises(ValueError):
                replay.delivery(altered, self.kit)

    def test_actual_measured_clock_and_transfer_errors(self):
        m = self.marks
        offset = replay.bounds(m["clockBefore"]["samples"], m["clockAfter"]["samples"])
        frame = self.kit.reports[4]
        self.assertGreater(replay.outage(m["closed"], m["reopen"], frame, offset), 20_000_000_000)
        with self.assertRaises(ValueError):
            replay.bounds([], m["clockAfter"]["samples"])
        with self.assertRaises(ValueError):
            replay.outage(m["closed"], m["closed"], frame, offset)
        for field in ("proxy", "bytes", "time"):
            bad = copy.deepcopy(frame)
            if field == "bytes":
                bad["receipt"]["transfer"] = 1
            if field == "proxy":
                bad["failures"][0]["failure"] = "HTTP 502"
            if field == "time":
                bad["offlineEnd"] = 1
            with self.subTest(field=field), self.assertRaises(ValueError):
                replay.outage(m["closed"], m["reopen"], bad, offset)

    def test_real_android_gesture_errors(self):
        ready = self.marks["ready"]["report"]
        late = self.kit.reports[6]
        route = late["activation"]["origin"]
        replay.activation(ready, late, route)
        for key, val in [
            ("origin", "https://rfport.test"),
            ("visible", False),
            ("trusted", False),
            ("active", False),
            ("accepted", False),
            ("matched", False),
            ("clickMs", 1),
        ]:
            bad = copy.deepcopy(late)
            bad["activation"][key] = val
            with self.subTest(key=key), self.assertRaises(ValueError):
                replay.activation(ready, bad, route)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--inventory-pin", required=True)
    args, extra = p.parse_known_args()
    Offline.pin = args.inventory_pin
    unittest.main(argv=[__file__, *extra])
