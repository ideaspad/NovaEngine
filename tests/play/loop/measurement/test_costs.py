"""Contract tests for the offline reader. Synthetic input here is never performance evidence."""
import csv
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from evidence import check_lifetime, inflight, symbols
from metrics import (COUNTERS, Difference, FIELDS, FRAMES, GAMES, HEADER, MODES, SPRITE, WARMUP, compare,
                     digest, distribution, fnv64, load_run, reference, route_summary, split_frames, summarize, tails)
from run import order, peaks, reserve


def packet(*tags):
    return HEADER.pack(len(tags)) + b"".join(SPRITE.pack(0, 0, 0, 0, 0, 0, 0, tag, 0, 1) for tag in tags)


def table(folder, mode, change=None):
    rows = []
    block = packet(7, 8, 9)
    abi = mode in ("mixed", "managed")
    for frame in range(1, FRAMES + 1):
        row = dict.fromkeys(FIELDS, 0)
        row.update(frame=frame, sprites=3, canonicalDigest=fnv64(block), crossings=int(abi),
                   converted=3 if abi else 0, copiedBytes=len(block) if abi else 0,
                   entities={"native": 3, "direct": 0, "managed": 3, "mixed": 2}[mode],
                   startNs=frame * 1000, elapsedNs=850)
        rows.append(row)
    if change:
        rows[19].update(change)
    with (folder / "stats.csv").open("w", encoding="utf-8", newline="") as stream:
        writer = csv.DictWriter(stream, FIELDS)
        writer.writeheader()
        writer.writerows(rows)
    out = folder / "frames.bin"
    out.write_bytes(block * FRAMES)
    return reference(out)


class Costs(unittest.TestCase):
    def test_digest_and_first_different_word(self):
        self.assertEqual(fnv64(b"hello"), "a430d84680aabd0b")
        with self.assertRaises(Difference) as exc:
            compare(12, packet(0, 7, 8), packet(0, 8, 7))
        self.assertEqual(exc.exception.details,
                         dict(frame=12, field="sprite[1].word[7]", expected="00000007", actual="00000008"))

    def test_trailing_and_truncated_streams(self):
        full = packet(8) * FRAMES
        for data, frame in ((full + b"x", FRAMES + 1), (full[:-1], FRAMES), (full[:3], 1)):
            with self.assertRaises(Difference) as exc:
                list(split_frames(data))
            self.assertEqual(exc.exception.details["frame"], frame)

    def test_all_paths_and_counts(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            for mode in MODES:
                observed = load_run(root, mode, table(root, mode))
                self.assertEqual(len(observed), FRAMES - WARMUP)
                self.assertEqual(observed[0]["frame"], WARMUP + 1)
                with self.assertRaisesRegex(Difference, "frame 20, entities"):
                    load_run(root, mode, table(root, mode, dict(entities=1)))

    def test_rejects_bad_accounting_and_clocks(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            for field, value in (("canonicalDigest", "0000"), ("crossings", 0), ("copiedBytes", 120),
                                 ("converted", 1), ("startNs", 19001), ("managedAllocBytes", -1),
                                 ("frame", 0), ("nativeAllocCount", 1 << 64)):
                source = table(root, "managed", {field: value})
                with self.assertRaisesRegex(Difference, f"frame 20, {field}"):
                    load_run(root, "managed", source)

    def test_unknown_allocations_are_not_reported_as_measured_zero(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            for mode in MODES:
                series = [load_run(root, mode, table(root, mode))]
                result = route_summary(mode, series)
                self.assertIsNone(result["nativeAllocBytes"])
                for key in ("nativeAllocBytes", "nativeAllocCount"):
                    self.assertIsNone(result["counters"][key])
                for key in ("managedAllocBytes", "gcPauseNs", "gcCollections"):
                    expected = 0 if mode in ("mixed", "managed") else None
                    self.assertEqual(result["counters"][key], expected)

    def test_warmup_and_last_frame_are_compared(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            for frame in (1, WARMUP, WARMUP + 1, FRAMES):
                source = table(root, "native")
                path = root / "frames.bin"
                raw = bytearray(path.read_bytes())
                pos = (frame - 1) * len(packet(7, 8, 9))
                raw[pos:pos + len(packet(7, 8, 9))] = packet(7, 9, 8)
                path.write_bytes(raw)
                with self.assertRaisesRegex(Difference, f"frame {frame}, sprite"):
                    load_run(root, "native", source)

    def test_nearest_rank_threshold_and_attribution(self):
        self.assertEqual(distribution(range(1, 101))["p99"], 99)
        self.assertEqual(distribution(range(1, 225))["p99"], 222)
        rows = [(10, 0), (0, 10), (11, 0), (1, 11), (11, 11), (9, 2)]
        self.assertEqual(tails(rows, 10), dict(total=4, inside=1, outside=1, both=1, combined=1))

    def test_process_boundaries_do_not_contribute_intervals(self):
        def segment(first, step):
            return [dict(dict.fromkeys(COUNTERS, 0), frame=i + 17, startNs=first + i * step, elapsedNs=8)
                    for i in range(3)]
        result = summarize([segment(101, 10), segment(100_000_000_001, 12)])
        self.assertEqual(result["elapsedNs"]["count"], 6)
        self.assertEqual(result["startIntervalNs"]["count"], 4)
        self.assertEqual(result["startIntervalNs"]["max"], 12)
        self.assertEqual(result["spanNs"], 60)
        self.assertEqual(result["longest"]["trial"], 2)
        self.assertEqual(result["over16ms"]["total"], 0)

    def test_world_values_do_not_imply_a_world_store(self):
        prefix = " 0001:00000000 "
        direct = prefix + "?Draw@direct@nova@@AEAUDrawFrame@world@2@@Z 00 f nova_direct:draw.obj"
        world = prefix + "?DrawObserved@graphics@nova@@AEAUStore@world@2@@Z 00 f nova_graphics:draw.obj"
        self.assertEqual(symbols(direct)["worldFunctions"], 0)
        self.assertEqual(symbols(world)["worldFunctions"], 1)
        with self.assertRaises(ValueError):
            symbols("unrecognized map")

    @staticmethod
    def synthetic_lifetime():
        return dict(limits=dict(frames=10, leases=160, payloadBytes=51200), heldFrames=10,
                    peak=dict(frames=10, leases=20, payloadBytes=200),
                    final=dict(frames=0, leases=0, payloadBytes=0), adapter=dict(vendor=1, device=1),
                    rejected=dict(full="Capacity", last="Stale"), completionChecks=2,
                    sceneChange={"frame": 5, "from": 1, "to": 2})

    def test_incomplete_device_record(self):
        valid = self.synthetic_lifetime()
        check_lifetime("sample", valid)
        for edit in (
            dict(adapter=None), dict(completionChecks=0), dict(rejected={}),
            dict(rejected=dict(full="Capacity", last="Capacity")), dict(heldFrames=1),
            dict(peak=dict(valid["peak"], frames=1)), dict(final=dict(valid["final"], leases=1)),
            dict(peak=dict(valid["peak"], payloadBytes=51201)), dict(limits=dict(valid["limits"], leases=161)),
            dict(sceneChange=dict(valid["sceneChange"], to=1)),
        ):
            with self.subTest(edit=edit), self.assertRaises(ValueError):
                check_lifetime("sample", dict(valid, **edit))

    def test_gpu_pin_pixel_position_and_missing_device_logs(self):
        cpu = dict(games={name: dict(inputSha256="a" * 64) for name in GAMES})
        data = dict(schema="nova.play.inflight.v1", backend="D3D12", games={})
        for game in GAMES:
            routes = {mode: dict(framesSha256="a" * 64, rgbaSha256=[f"{i:064x}" for i in range(1, 241)])
                      for mode in MODES}
            data["games"][game] = dict(self.synthetic_lifetime(), inputSha256="a" * 64, routes=routes,
                                       capturedFrames=list(range(1, FRAMES + 1)), matchedPixels=True,
                                       firstDifference=None)
        pixels = data["games"][GAMES[1]]["routes"]["mixed"]["rgbaSha256"]
        with tempfile.TemporaryDirectory() as work:
            path = Path(work) / "summary.json"
            path.write_text(json.dumps(data), encoding="utf-8")
            for pin in (None, "0" * 64):
                with self.assertRaisesRegex(ValueError, "original GPU summary pin"):
                    inflight(path, cpu, pin)
            with self.assertRaisesRegex(ValueError, "GPU evidence verification failed"):
                inflight(path, cpu, digest(path))
            pixels[22] = "a" * 64
            path.write_text(json.dumps(data), encoding="utf-8")
            with self.assertRaisesRegex(Difference, "frame 23, Starport.mixed.rgbaSha256"):
                inflight(path, cpu, digest(path))
            pixels[:] = ["0" * 64] * FRAMES
            path.write_text(json.dumps(data), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "Incomplete pixel evidence"):
                inflight(path, cpu, digest(path))

    def test_planned_order_and_fresh_output(self):
        self.assertEqual(len(set(order(3))), 24)
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            with self.assertRaises(ValueError):
                reserve(root / "bad", root)
            with self.assertRaises(FileExistsError):
                reserve(root)

    @unittest.skipUnless(os.name == "nt", "Windows process counter")
    def test_peak_survives_child_exit(self):
        with subprocess.Popen([sys.executable, "-I", "-B", "-S", "-c", "data=bytearray(16<<20)"],
                              creationflags=subprocess.CREATE_NO_WINDOW) as child:
            self.assertEqual(child.wait(timeout=30), 0)
            observed = peaks(child)
            self.assertGreaterEqual(observed["peakWorkingSetBytes"], 16 << 20)
            self.assertGreaterEqual(observed["peakCommitBytes"], 16 << 20)


if __name__ == "__main__":
    unittest.main()
