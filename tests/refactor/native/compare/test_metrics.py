"""RFCORE-03 CPU-only sample matrix. No GPU or managed runtime needed."""

import json
import unittest

from metrics import analyze


HZ = 10_000_000
# Keep expectations explicit, including the partial triple at 128 sprites.
SHAPES = {
    3: {"direct": (0, 2), "native": (3, 4), "mixed": (2, 4), "mirror": (3, 2)},
    128: {"direct": (0, 2), "native": (128, 129), "mixed": (85, 87), "mirror": (128, 2)},
}


def samples(first=19):
    rows = []
    for count, modes in SHAPES.items():
        for mode, (entities, readers) in modes.items():
            for i in range(1, 121):
                frame = first + i - 1
                rows.append(dict(
                    mode=mode, count=count, frame=frame, tokenFrame=frame + 1, state=frame,
                    batches=frame, calls=2 * frame, copiedBytes=(160 if count == 3 else 5160) * frame,
                    entities=entities, records=count, draws=1, readers=readers, cpuBytes=64,
                    frameTicks=1000 + 10 * i + (41 if mode == "mirror" else 0), playTicks=121 - i,
                    syncTicks=0 if mode == "direct" else i, submitTicks=3 * i, threadCycles=5000 + 2 * i,
                ))
    return rows


class FrameMetrics(unittest.TestCase):
    def test_complete_matrix_and_warmup_exclusion(self):
        rows = samples(first=37)
        original = json.dumps(rows)
        result = analyze(rows, HZ)
        self.assertEqual(json.dumps(rows), original)
        self.assertEqual(result["firstFrame"], 37)
        self.assertEqual(result["lastFrame"], 156)
        self.assertEqual(result["framesPerRun"], 120)
        self.assertEqual(result["frequency"], HZ)
        for count, modes in SHAPES.items():
            reports = result["runs"][str(count)]
            self.assertEqual(set(reports), set(modes))
            for mode, (entities, readers) in modes.items():
                with self.subTest(mode=mode, count=count):
                    report = reports[mode]
                    self.assertEqual((report["entities"], report["readers"]), (entities, readers))
                    self.assertEqual((report["records"], report["draws"], report["cpuBytes"]), (count, 1, 64))
                    self.assertEqual(report["sampleTotals"], {
                        "calls": 240, "batches": 120, "copiedBytes": 19200 if count == 3 else 619200,
                    })
                    self.assertEqual(report["perFrame"]["calls"], 2)
                    self.assertEqual(report["deltaVsMirror"]["entities"], entities - count)
                    self.assertEqual(report["deltaVsMirror"]["sampleTotals"]["copiedBytes"], 0)

    def test_nearest_rank_units_and_independent_mirror_deltas(self):
        report = analyze(samples(), HZ)["runs"]["3"]["direct"]
        self.assertEqual(report["timingUs"], {
            "frame": {"p50": 160, "p95": 214, "max": 220},
            "play": {"p50": 6, "p95": 11.4, "max": 12},
            "sync": {"p50": 0, "p95": 0, "max": 0},
            "submit": {"p50": 18, "p95": 34.2, "max": 36},
        })
        self.assertEqual(report["threadCycles"], {"p50": 5120, "p95": 5228, "max": 5240})
        self.assertEqual(report["deltaVsMirror"]["timingUs"]["frame"]["p95"], -4.1)
        self.assertEqual(report["deltaVsMirror"]["timingUs"]["sync"]["max"], -12)

    def test_interleaved_runs_and_extra_telemetry(self):
        rows = samples(first=1)
        for row in rows:
            row["label"] = "sample"
        rows.sort(key=lambda row: row["frame"])
        report = analyze(rows, 1_000_000)["runs"]["128"]["native"]
        self.assertEqual(report["threadCycles"]["p95"], 5228)
        self.assertEqual(report["timingUs"]["frame"]["p50"], 1600)

    def test_independent_distributions_need_no_frame_pairing(self):
        rows = samples()
        for row in rows:
            if row["mode"] == "mirror":
                row["frameTicks"] = 1000 + 10 * (120 - (row["frame"] - 19))
        report = analyze(rows, HZ)["runs"]["3"]["direct"]
        self.assertEqual(report["deltaVsMirror"]["timingUs"]["frame"], {"p50": 0, "p95": 0, "max": 0})

    def test_reject_missing_duplicate_reordered_or_shifted_streams(self):
        rows = samples()
        for corrupt in (
            rows[:-1], rows + rows[:1], rows[120:] + rows[120:240],
            rows[:12] + rows[11:12] + rows[13:],
            rows[:50] + rows[51:52] + rows[50:51] + rows[52:],
            rows[:120] + samples(first=20)[120:],
        ):
            with self.assertRaises(ValueError):
                analyze(corrupt, HZ)

    def test_every_mode_rejects_wrong_update_or_transport(self):
        rows = samples()
        for start in range(0, len(rows), 120):
            index = start + 40
            prior = rows[index]
            for field in ("state", "batches", "calls", "copiedBytes", "tokenFrame",
                          "entities", "records", "draws", "readers", "cpuBytes"):
                with self.subTest(mode=prior["mode"], count=prior["count"], field=field):
                    rows[index] = {**prior, field: prior[field] + 1}
                    with self.assertRaisesRegex(ValueError, field):
                        analyze(rows, HZ)
            rows[index] = prior

    def test_reject_update_on_recovery_even_when_counters_agree(self):
        rows = samples()
        # A second Update during the render-only step makes the two frame
        # sequences coincide. All absolute workload counters still agree.
        for row in rows:
            row["tokenFrame"] = row["frame"]
        with self.assertRaisesRegex(ValueError, "tokenFrame"):
            analyze(rows, HZ)

    def test_incomplete_or_impossible_measurements(self):
        for key, value in (
            ("mode", "other"), ("count", 3.0), ("draws", True), ("frame", 0),
            ("cpuBytes", 0), ("threadCycles", -1), ("frameTicks", 1), ("playTicks", -1),
            ("syncTicks", 1.0), ("syncTicks", 1), ("frameTicks", 1 << 63), ("copiedBytes", 1 << 64),
        ):
            with self.subTest(field=key, value=value):
                rows = samples()
                rows[0][key] = value
                with self.assertRaises(ValueError):
                    analyze(rows, HZ)
        for key in ("mode", "count", "frame", "submitTicks", "copiedBytes", "tokenFrame", "threadCycles"):
            with self.subTest(missing=key):
                rows = samples()
                del rows[39][key]
                with self.assertRaises(ValueError):
                    analyze(rows, HZ)
        for bad_clock in (False, 0, -1, 1.5, 1 << 63):
            with self.assertRaisesRegex(ValueError, "QPC frequency"):
                analyze(samples(), bad_clock)

    def test_missing_capture_clock_or_recovery_evidence(self):
        rows = samples()
        rows[20].update(frameTicks=0, playTicks=0, syncTicks=0, submitTicks=0)
        with self.assertRaisesRegex(ValueError, "frameTicks"):
            analyze(rows, HZ)
        for field in ("threadCycles", "tokenFrame"):
            rows = samples()
            for row in rows:
                del row[field]
            with self.assertRaisesRegex(ValueError, field):
                analyze(rows, HZ)


if __name__ == "__main__":
    unittest.main()
