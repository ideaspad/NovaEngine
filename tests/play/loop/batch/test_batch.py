"""CPU-only contract tests for the PLLOOP-04 comparison and evidence readers."""
import hashlib
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from capture import FRAMES, GAMES, ROW, split
from evidence import ROUTES, SWAP, challenge, difference, entities, fnv, pixels


def sprite(tag=1, *, x=0.0, slot=0, identity=0):
    return ROW.pack(1, 0, x, 0, 1, 3, 0xffffffff, tag, slot, identity)


def frame(*rows):
    return struct.pack("<I", len(rows)) + b"".join(rows)


def fixtures():
    digests = [hashlib.sha256(str(i).encode()).hexdigest() for i in range(FRAMES)]
    cpu, gpu = {}, {}
    for game in GAMES:
        pin = hashlib.sha256(game.encode()).hexdigest()
        routes = {mode: dict(framesSha256=pin) for mode in ROUTES}
        cpu[game] = dict(inputSha256=pin, routes=routes)
        gpu[game] = dict(inputSha256=pin, capturedFrames=list(range(1, FRAMES + 1)), matchedPixels=True,
                         firstDifference=None,
                         routes={k: dict(**v, rgbaSha256=digests.copy()) for k, v in routes.items()})
    return dict(games=cpu), dict(schema="nova.play.inflight.v1", backend="D3D12", games=gpu)


class Rows(unittest.TestCase):
    def test_exact_format(self):
        packet = frame(sprite(), sprite(2))
        self.assertEqual(split(packet * FRAMES), [packet] * FRAMES)
        self.assertEqual(fnv(b"foobar"), "85944171f73967e8")
        self.assertEqual([entities(m, 11) for m in ROUTES], [11, 0, 11, 6])

    def test_reject_invalid_last_frame(self):
        prefix = frame(sprite()) * (FRAMES - 1)
        for tail in (b"", frame(), frame(sprite())[:-1], frame(sprite()) + b"\x00",
                     frame(*([sprite()] * 129)), frame(sprite(x=float("nan"))), frame(sprite(slot=16)),
                     frame(sprite(identity=4), sprite(2, identity=4))):
            with self.subTest(size=len(tail)), self.assertRaises(ValueError):
                split(prefix + tail)

    def test_first_error_in_wire_order(self):
        row = frame(sprite())
        self.assertEqual(difference([row], [row]), None)
        self.assertEqual(difference([row], [frame(sprite(), sprite())])["field"], "count")
        actual = difference([row, row, row], [row, frame(sprite(x=-0.0)), frame(sprite(tag=2))])
        self.assertEqual(actual, dict(frame=2, row=0, field="x", expected=0, actual=0x80000000))
        for field, sample in (("texture", sprite(slot=2)), ("objectId", sprite(identity=12)), ("tag", sprite(tag=33))):
            self.assertEqual(difference([row], [frame(sample)])["field"], field)

    def test_invisible_swap_is_detected(self):
        for game, (tick, index, left, right) in SWAP.items():
            frames = [frame(sprite())] * FRAMES
            frames[tick - 1] = frame(*([sprite()] * index), sprite(left), sprite(right))
            swap, invalid, observed = challenge(game, b"".join(frames))
            self.assertEqual(observed, difference(frames, split(swap)))
            self.assertEqual((observed["frame"], observed["row"], observed["field"]), (tick, index, "tag"))
            with self.assertRaisesRegex(ValueError, "frame 240"):
                split(invalid)


class Pixels(unittest.TestCase):
    def test_first_pixel_error_and_missing_frame(self):
        cpu, gpu = fixtures()
        self.assertEqual(pixels(cpu, gpu)["Starfall"]["distinctImages"], FRAMES)
        routes = gpu["games"]["Starfall"]["routes"]
        routes["mixed"]["rgbaSha256"][7] = "0" * 64
        routes["direct"]["rgbaSha256"][50] = "1" * 64
        with self.assertRaisesRegex(ValueError, "mixed: firstDifference frame 8,"):
            pixels(cpu, gpu)
        routes["managed"]["rgbaSha256"].pop()
        with self.assertRaisesRegex(ValueError, "incomplete images"):
            pixels(cpu, gpu)

    def test_wrong_workload_or_backend(self):
        cpu, gpu = fixtures()
        gpu["games"]["Starport"]["routes"]["mixed"]["framesSha256"] = "f" * 64
        with self.assertRaisesRegex(ValueError, "wrong rows"):
            pixels(cpu, gpu)
        gpu["backend"] = "CPU"
        with self.assertRaisesRegex(ValueError, "expected D3D12"):
            pixels(cpu, gpu)


if __name__ == "__main__":
    unittest.main()
