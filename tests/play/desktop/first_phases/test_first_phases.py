"""Offline checks for PLFIRST-03 diagnostic evidence and the measured probe templates."""

import hashlib
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import instrument
from review import review


BUILD = "a" * 64


def log():
    rows = [
        f"WIN_START pid=91 mode=managed backend=d3d12 profile=shipping build={BUILD} qpcHz=10000000",
        "WIN_INPUT serial=1 action=capture x=480 y=366", "WIN_RECEIPT serial=1 frame=1 result=game",
        "WIN_INPUT serial=2 action=uncapture x=480 y=366", "WIN_RECEIPT serial=2 frame=1 result=game",
        "WIN_PRESENT frame=1 nowNs=100 doneNs=2100",
        "S1_PHASE frame=0 stage=start qpc=1 cycles=10", "S1_PHASE frame=0 stage=finish qpc=2 cycles=20",
    ]
    # Separate fixture. Submission occurs inside EndFrame, after DispatchFrame.
    sequence = ("start prepared opened dispatch input managedBegin readBegin readEnd writeBegin writeEnd "
                "managedEnd project dispatched submit drawBegin drawEnd closed inspected content finish").split()
    rows.extend(f"S1_PHASE frame=1 stage={key} qpc={i} cycles={10 * i}" for i, key in enumerate(sequence, 3))
    rows.extend(("WIN_SAMPLE frame=1 startNs=100 tickNs=2000 readback=1 cpuCycles=210",
                 "WIN_STOP ok=1 released=1 closed=1 samples=1 frames=1 dropped=0"))
    return ("\n".join(rows) + "\n").encode()


def digest(raw):
    return hashlib.sha256(raw).hexdigest()


class TestFirstPhases(unittest.TestCase):
    def test_preparation_and_frame(self):
        raw = log()
        result = review(raw, BUILD, digest(raw))
        self.assertEqual(result["pending"], 1)
        self.assertEqual(result["measured"], 1)
        self.assertEqual(result["launch"]["managed"], dict(ns=500, cycles=50))
        self.assertEqual(result["launch"]["graphics"], dict(ns=100, cycles=10))
        self.assertEqual(result["launch"]["residualNs"], 100)

    def test_rejects_wrong_order_and_corruption(self):
        raw = log()
        wrong_order = raw.replace(b"dispatched", b"TEMP").replace(b"submit", b"dispatched").replace(b"TEMP", b"submit")
        for error in (
            wrong_order, raw.replace(b"drawEnd", b"drawBegin"), raw.replace(b"qpc=14", b"qpc=1"),
            raw.replace(b"cycles=150", b"cycles=1"), raw.replace(b"frame=0 stage=finish", b"frame=0 stage=closed"),
            raw.replace(b"dropped=0", b"dropped=1"), raw.replace(b"doneNs=2100", b"doneNs=2110"),
            raw.replace(b"tickNs=2000", b"tickNs=10"), raw.replace(b"readback=1", b"readback=0"),
            raw.replace(b"uncapture", b"capture"), raw.replace(b"stage=finish", b"stage=unknown"),
        ):
            self.assertNotEqual(error, raw)
            with self.assertRaises(ValueError):
                review(error, BUILD, digest(error))

    def test_pins(self):
        raw = log()
        with self.assertRaises(ValueError):
            review(raw, "b" * 64, digest(raw))
        with self.assertRaises(ValueError):
            review(raw + b"\n", BUILD, digest(raw))

    def test_measured_sources(self):
        templates = [(instrument.ROOT / name).read_text(encoding="utf-8") for name in instrument.TEMPLATES.values()]
        sources = instrument.instrument(*templates)
        self.assertEqual({k: digest(v.encode()) for k, v in sources.items()}, {
            "windows/main.cpp": "2833aa80bfeaa0e2118bac9a0decd4f607943d7ea7e0995ebaa4dc55dce22d43",
            "shared/frame.cpp": "6267379b4e3a8401100024ae802054003da6fa284bb7d7ad3a7c54dfcee05317",
            "project/project.cpp": "814d9765963234e4472277144061a0ec2fdbc69706296e85b109b0b72707c693",
            "shared/s1_probe.hpp": "15b686681ee8c42b8d5f7bca2afe2f871d2768b1dda66c636899811232fd5749",
        })
        with self.assertRaises(ValueError):
            instrument.instrument("", *templates[1:])


if __name__ == "__main__":
    unittest.main()
