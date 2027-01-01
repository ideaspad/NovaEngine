"""Synthetic replay failures only. No assemblies, signers, windows or SDK required."""
from pathlib import Path
from runpy import run_path
import unittest

TOOL = run_path(str(Path(__file__).with_name("run.py")))
check, pin = TOOL["summarize"], TOOL["pin"]
HASHES = [pin(b"one"), pin(b"two")]


def fixture(fall, repeat=True):
    events, frame = [], 0

    def send(kind, **attrs):
        events.append(dict(kind=kind, time=len(events), frames=frame, **attrs))

    def phase(name):
        send("phase", name=name)

    def graph(broken=False):
        send("graph", stack=["decoder"])
        for i, digest in enumerate(HASHES):
            file = f"Assets/{i}.json"
            fail = broken and i == 1
            send("attempt", path=file, value=pin(b"{") if fail else digest)
            send("failure" if fail else "success", path=file)

    def tap(label, x, y):
        nonlocal frame
        for down in (True, False):
            phase(label + ("Down" if down else "Up"))
            frame += 1
            if label == "launch" and not down and fall and repeat:
                graph()
                graph()
            send("edge", down=down, x=x, y=y)

    phase("construct")
    phase("start")
    graph()
    graph()
    phase("firstUpdate")
    frame += 1
    if fall:
        send("sprite", tag=3101, value=8)
        tap("launch", 480, 490)
        phase("enter")
        send("sprite", tag=2100, value=1)
        phase("battle")
        for i in range(2499):
            frame += 1
            if i < 2400 and i % 300 < 2:
                send("edge", down=i % 300 == 0, x=336 if i % 600 < 2 else 624, y=400)
        send("sprite", tag=2100, value=1)
        phase("settlement")
        frame += 1
        send("sprite", tag=3110, value=0)
        send("sprite", tag=3406, value=0)
        tap("return", 480, 490)
        phase("hangar")
        frame += 1
        send("sprite", tag=3101, value=8)
    else:
        send("sprite", tag=7, value=7)
        send("sprite", tag=11, value=11)
        tap("language", 270, 1530)
        phase("translated")
        frame += 1
        send("sprite", tag=7, value=8)
        send("sprite", tag=11, value=13)
        tap("launch", 810, 1530)
        phase("flight")
        frame += 100
        send("sprite", tag=11, value=14)
        tap("land", 810, 1530)
        phase("descent")
        frame += 100
        send("sprite", tag=11, value=13)
    phase("dispose")
    phase("negative")
    graph(True)
    send("rejected", path="Assets/1.json", code="invalid_json")
    phase("end")
    return events


class DecodeCost(unittest.TestCase):
    def test_launch_and_return(self):
        for repeat in (False, True):
            data = check(fixture(True, repeat), "starfall", HASHES)
            self.assertEqual(data["phases"]["launchUp"]["succeeded"], 4 if repeat else 0)
            self.assertEqual(data["phases"]["returnUp"]["attempts"], 0)
            self.assertEqual(data["negative"]["failed"], 1)
            self.assertEqual(sum(x["failed"] for x in data["phases"].values()), 0)

    def test_port(self):
        data = check(fixture(False), "starport", HASHES)
        self.assertEqual(data["phases"]["start"]["attempts"], 4)
        self.assertEqual(data["phases"]["flight"]["attempts"], 0)

    def test_must_pair_read_and_result_and_keep_fault(self):
        for kind in ("attempt", "success", "failure", "rejected", "phase", "edge", "sprite", "graph"):
            with self.subTest(kind=kind), self.assertRaises(ValueError):
                events = fixture(True)
                events.remove(next(e for e in events if e["kind"] == kind))
                check(events, "starfall", HASHES)

    def test_tampering(self):
        for kind, key, value in [("attempt", "value", pin(b"other")), ("graph", "stack", []),
                                 ("edge", "x", 0), ("failure", "kind", "success"),
                                 ("success", "frames", 7), ("phase", "time", 100)]:
            with self.subTest(kind=kind), self.assertRaises(ValueError):
                events = fixture(False)
                next(e for e in events if e["kind"] == kind)[key] = value
                check(events, "starport", HASHES)

    def test_fail_closed_on_sdk_drift(self):
        stub = (TOOL["BEGIN"] + "\n" + TOOL["SITE"]).encode()
        self.assertIn(b'log("success"', TOOL["instrument"](stub))
        for raw in (stub*2, b"", stub.replace(b"Read(doc)", b"Read(v2)")):
            with self.assertRaises(ValueError):
                TOOL["instrument"](raw)


if __name__ == "__main__":
    unittest.main()
