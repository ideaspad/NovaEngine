"""Offline rejection and pairing tests. Optional --full01 replays five real runs read-only."""
import argparse
from collections import Counter
import json
from pathlib import Path
import sys
import tempfile
import unittest

import metrics as m


def write_run(root, spec, count):
    folder = root / "runs" / spec["name"]
    folder.mkdir(parents=True)
    timed = spec["target"] == "timed"
    freq = 1_000_000
    start = freq * 2
    end = start + freq * 2

    def snapshot(at):
        return dict.fromkeys(m.PROCESS, 0) | dict(qpc=at, gc0=1, handles=20)

    doc = dict(version=1, processId=44, mode="cost", variant=spec["side"], timed=timed, frequency=freq,
               begin=1, warmupStart=2, warmupEnd=freq+2, warmup=1, warmupFrames=5, warmupStamps=5 if timed else 0,
               warmupStepCalls=10, warmupReadCalls=10, duration=2, sampleStart=start, sampleEnd=end, end=end+3,
               buildId="app", contentRevision="data", closed=True, frames=count, stamps=count if timed else 0,
               stepCalls=2*count, readCalls=2*count, width=960, height=540, vendor=m.PLAN.ADAPTER[0],
               adapter=m.PLAN.ADAPTER[1], fields=m.FIELDS, stampFields=m.STAMP_FIELDS, before=snapshot(start-1),
               after=snapshot(end+1), final=snapshot(end+2))
    (folder / "evidence.json").write_text(json.dumps(doc))
    with (folder / "frames.bin").open("wb") as stream, (folder / "stamps.bin").open("wb") as timing:
        for i in range(count):
            phase = i % 5
            tick = i + 1
            qpc = start + i * (2 * freq // count)
            births = 12 if not phase else 0
            quads = (12, 12, 8, 0, 0)[phase]
            pixels = (768, 432, 64, 0, 0)[phase]
            if i == 2:
                quads, pixels = 11, 176
            if i == 3:
                quads, pixels = 4, 14
            event = i // 5 + 1 if phase < 2 else 0
            frame = m.Frame(tick, phase, tick*125000, event, int(phase == 1), births, births, 0,
                12 if phase < 4 else 0, 0, quads, pixels, 800+quads, 5, i+6, 10, 1, 2, i+7,
                1, 1, 0, 0, qpc, qpc+1, qpc+4, qpc+7, qpc+9, qpc+20, qpc+24, qpc+25, 100+i*50, 1, 0, 0)
            stream.write(m.FRAME.pack(*frame))
            if timed:
                t = 5000+i*100
                timing.write(m.STAMP.pack(i+6, 10, 1, i+7, t, t+tick, freq, 0, i % 2, qpc+24))
    return folder


def alter(folder, index=0, stamp=False, **fields):
    name, layout, kind = ("stamps.bin", m.STAMP, m.Stamp) if stamp else ("frames.bin", m.FRAME, m.Frame)
    path = folder / name
    raw = bytearray(path.read_bytes())
    pos = index * layout.size
    updated = kind(*layout.unpack_from(raw, pos))._replace(**fields)
    layout.pack_into(raw, pos, *updated)
    path.write_bytes(raw)


class Metrics(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        schedule = m.PLAN.schedule("smoke")
        (self.root / "schedule.json").write_text(json.dumps(dict(profile="smoke", runs=schedule)))
        self.spec = schedule[0]
        self.a = write_run(self.root, self.spec, 10)
        for spec in schedule[1:]:
            write_run(self.root, spec, 15)

    def test_exact_ranks(self):
        self.assertIsNone(m.quantiles(Counter(), 0))
        values = Counter({1: 50, 2: 45, 3: 4, 4: 1})
        self.assertEqual(m.quantiles(values, 2_000_000),
                         dict(samples=100, p50=.5, p95=1, p99=1.5, max=2))

    def test_full_runs_and_common_prefix(self):
        report = m.verify(self.root)
        self.assertFalse(report["fullComparison"])
        self.assertTrue(report["workloadMatched"] and report["gpuComplete"])
        self.assertEqual(report, json.loads(json.dumps(report)))
        pair = report["pairs"][0]
        self.assertEqual(pair["excluded"], {"pair1-A": 0, "pair1-B": 5})
        self.assertEqual(pair["gpuDeltaUs"]["max"], 0)
        self.assertEqual(report["runs"]["pair1-B"]["gpu"]["intervalUs"]["max"], 15)
        run = report["prefixes"]["pair1-A"]["10"]
        self.assertEqual(run["cpuUs"]["startInterval"]["samples"], 9)
        self.assertEqual(run["cpuUs"]["draw"]["p50"], 11)
        self.assertEqual(run["cpuUs"]["frame"]["p50"], 25)
        self.assertEqual(run["phases"][3]["fullyClipped"], 1)
        self.assertIsNone(report["runs"]["control-A"]["gpu"]["coverage"])
        self.assertEqual(len(report["timedMinusPlain"]), 6)
        self.assertTrue(all(pair["gpuDeltaUs"] is None for pair in report["timedMinusPlain"]))

    def test_non_ready_samples_never_count_as_zero(self):
        for i in range(6):
            alter(self.a, i, stamp=True, state=i+1, begin=0, end=0, frequency=0)
        report = m.verify(self.root)
        self.assertFalse(report["gpuComplete"])
        self.assertIsNone(report["pairs"][0]["gpuDeltaUs"])
        gpu = report["runs"]["pair1-A"]["gpu"]
        self.assertEqual((gpu["coverage"], gpu["ready"], gpu["missing"]), (.4, 4, 6))
        self.assertEqual(gpu["intervalUs"]["p50"], 8)
        for i in range(6, 10):
            alter(self.a, i, stamp=True, state=2, begin=0, end=0, frequency=0)
        self.assertIsNone(m.measure(self.a, self.spec)["gpu"]["intervalUs"])

    def test_gpu_timeline_regression(self):
        alter(self.a, 1, stamp=True, begin=4900, end=4910)
        data = m.measure(self.a, self.spec)
        self.assertEqual(data["phases"][1]["gpuStates"]["clockRegression"], 1)
        self.assertEqual(data["gpu"]["missing"], 1)

    def test_coverage_difference_blocks_comparison(self):
        alter(self.a, 7, fxPixels=63)
        report = m.verify(self.root)
        self.assertFalse(report["workloadMatched"])
        self.assertIsNone(report["pairs"][0]["cpuDeltaUs"])
        self.assertIsNone(report["pairs"][0]["gpuDeltaUs"])

    def test_seed_restart_after_warmup(self):
        alter(self.a, 3, fxPixels=13)
        with self.assertRaisesRegex(ValueError, "coverage"):
            m.measure(self.a, self.spec)

    def test_bad_rows(self):
        for stamp, fields in [
                (True, dict(frame=22)), (True, dict(completion=999)), (True, dict(begin=0)),
                (True, dict(frequency=0)), (True, dict(state=7)), (True, dict(pollQpc=1)),
                (False, dict(drawCalls=6)), (False, dict(readback=1)), (False, dict(duplicate=1)),
                (False, dict(stepQpc=1)), (False, dict(eventId=42)), (False, dict(accepted=0))]:
            with self.subTest(stamp=stamp, fields=fields):
                path = self.a / ("stamps.bin" if stamp else "frames.bin")
                original = path.read_bytes()
                alter(self.a, stamp=stamp, **fields)
                with self.assertRaises(ValueError):
                    m.measure(self.a, self.spec)
                path.write_bytes(original)

    def test_dispose_and_duration(self):
        path = self.a / "evidence.json"
        doc = json.loads(path.read_bytes())
        for patch in (dict(closed=False), dict(warmupStart=3), dict(sampleEnd=3999999),
                      dict(frames=5), dict(stamps=5), dict(adapter=0), dict(stepCalls=12)):
            path.write_text(json.dumps(doc | patch))
            with self.assertRaises(ValueError):
                m.measure(self.a, self.spec)

    def test_negative_estimate_at_each_point_and_recovery(self):
        path = self.a / "evidence.json"
        doc = json.loads(path.read_bytes())
        for point, value in zip(m.POINTS, (100, 40, 90)):
            doc[point]["managedBytes"] = value
        doc["after"]["allocated"] = doc["final"]["allocated"] = 27
        doc["before"]["heapSize"] = 21
        path.write_text(json.dumps(doc))
        baseline = m.verify(self.root)
        self.assertTrue(baseline["managedEstimateComplete"])
        for point, process, dispose in (("before", None, None), ("after", None, -10), ("final", -60, None)):
            changed = doc | {point: doc[point] | {"managedBytes": -427800}}
            path.write_text(json.dumps(changed))
            report = m.verify(self.root)
            run = report["runs"]["pair1-A"]
            self.assertFalse(run["managedEstimate"]["complete"])
            self.assertFalse(report["managedEstimateComplete"])
            gap = dict(point=point, qpc=doc[point]["qpc"], raw=-427800,
                       reason="negative GC.GetTotalMemory(false) estimate")
            self.assertEqual(run["managedEstimate"]["missing"], [gap])
            self.assertEqual(report["managedEstimateGaps"], [dict(run="pair1-A", **gap)])
            self.assertEqual(run["evidence"], changed)
            self.assertEqual(run["processDelta"]["managedBytes"], process)
            self.assertEqual(run["afterDisposeDelta"]["managedBytes"], dispose)
            self.assertEqual(run["processDelta"]["allocated"], 27)
            self.assertEqual(run["processDelta"]["heapSize"], -21)
            self.assertEqual(report["pairs"], baseline["pairs"])
        path.write_text(json.dumps(doc))
        self.assertEqual(m.verify(self.root), baseline)

    def test_estimate_type_and_counter_limits(self):
        path = self.a / "evidence.json"
        doc = json.loads(path.read_bytes())
        for point in m.POINTS:
            for n in (-(1 << 63), 0, (1 << 63) - 1):
                doc[point]["managedBytes"] = n
                path.write_text(json.dumps(doc))
                self.assertEqual(m.metadata(self.a, self.spec)[point]["managedBytes"], n)
            for n in (True, False, None, 0.0, -1.0, "1", -(1 << 63) - 1, 1 << 63):
                doc[point]["managedBytes"] = n
                path.write_text(json.dumps(doc))
                with self.assertRaisesRegex(ValueError, f"{point}.managedBytes"):
                    m.metadata(self.a, self.spec)
            doc[point]["managedBytes"] = -1
            for key in set(m.PROCESS) - {"managedBytes"}:
                path.write_text(json.dumps(doc | {point: doc[point] | {key: -1}}))
                with self.assertRaisesRegex(ValueError, f"{point}.{key}"):
                    m.metadata(self.a, self.spec)

    def test_truncation_and_reordered_schedule(self):
        path = self.root / "schedule.json"
        doc = json.loads(path.read_bytes())
        doc["runs"].reverse()
        path.write_text(json.dumps(doc))
        with self.assertRaisesRegex(ValueError, "protocol"):
            m.verify(self.root)
        (self.a / "frames.bin").write_bytes(b"partial")
        with self.assertRaisesRegex(ValueError, "length"):
            m.measure(self.a, self.spec)


def verify_full01(folder):
    """Replay the interrupted run as a prefix only. It cannot qualify as a full campaign."""
    specs = m.PLAN.schedule("full")[:5]
    schedule = json.loads((folder / "schedule.json").read_bytes())
    m.require(schedule["runs"][:5] == specs and schedule["profile"] == "full", "wrong prefix")
    for spec in specs:
        name = spec["name"]
        row = m.measure(folder / "runs" / name, spec)
        m.require(row["managedEstimate"]["complete"] == (name != "pair3-A"), f"{name}: estimate status")
        if name == "pair3-A":
            m.require(row["frames"] == 157460 and row["evidence"]["before"]["managedBytes"] == -427800,
                      "not the original interrupted sample")
            m.require(row["processDelta"]["managedBytes"] is None and
                      row["afterDisposeDelta"]["managedBytes"] is None, "invalid estimate in deltas")
        print(name, row["frames"], row["managedEstimate"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--full01", type=Path)
    args, rest = parser.parse_known_args()
    if not unittest.main(argv=[sys.argv[0], *rest], exit=False).result.wasSuccessful():
        sys.exit(1)
    if args.full01:
        verify_full01(args.full01)
