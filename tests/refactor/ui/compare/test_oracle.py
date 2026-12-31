"""RFUI-03. Small synthetic traces for testing the checker itself, never benchmark data."""
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import oracle
import report


def probes(side):
    versions = dict(zip(oracle.CASES, [1, 1, 2, 3, 4, 5, 6, 7, 7, 7, 7, 7]))
    rows = list(oracle.plan(side))
    for i, row in enumerate(rows, 1):
        row["version"] = versions[row["case"]]
        if side == "legacy" and i in (4, 11, 21, 25, 45, 49, 54, 58, 65):
            row["up"] = 1000 + row["key"]
    return rows


def trial(side="legacy", steady=False, origin=20_000):
    warmup = 0 if steady else 1
    warm = origin + 6
    finish = warm + 18_000
    yield dict(kind="start", backend=side, warmup=warmup, sample=3-warmup, hz=60, freq=6000,
               start=origin, open=origin+1, first=origin+5, before=[100, 70, 100, 70], ready=[120, 90, 120, 90])
    for i in range(180):
        begin = warm + i * 100
        layout = begin + (5 if i < warmup * 60 else 1)
        yield dict(kind="step", i=i, width=80 if i % 2 else 120, x=760, y=270,
                   action=0 if i % 2 else 1017, begin=begin, layout=layout, end=layout + 2)
        if (i + 1) % 60 == 0:
            yield dict(kind="memory", second=(i + 1) // 60, tick=layout + 3, values=[130, 100, 140, 105])
    yield dict(kind="stop", warm=warm, measure=warm+warmup*6000, finish=finish,
               closed=finish+3, after=[110, 80, 140, 105])


class OfflineChecks(unittest.TestCase):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)

    def write(self, rows, name="trace"):
        path = self.root / (name + ".jsonl")
        path.write_text("".join(json.dumps(r) + "\n" for r in rows), encoding="utf-8")
        return path

    def test_frozen_counterexamples(self):
        data = oracle.compare(*(self.write(probes(side), side) for side in oracle.SIDES))
        self.assertFalse(data["semanticPass"])
        self.assertFalse(data["workloadComparable"])
        self.assertTrue(data["backends"]["candidate"]["semanticPass"])
        self.assertEqual(data["backends"]["candidate"]["records"], 68)
        differences = data["backends"]["legacy"]["differences"]
        self.assertEqual([d["x"] for d in differences], [740, 740, 780, 740, 1170, 740, 700, 740, 740])
        self.assertEqual([d["observed"] for d in differences], [1017] * 6 + [1018, 1018, 1017])
        self.assertEqual([d["expected"] for d in differences], [0] * 9)

    def test_reject_unregistered_changes(self):
        for side, line, key, value in (
                ("legacy", 4, "up", 0), ("legacy", 54, "up", 1017), ("legacy", 6, "up", 1017),
                ("candidate", 4, "up", 1017), ("candidate", 54, "up", 1018), ("candidate", 53, "up", 0),
                ("candidate", 8, "rect", [660, 238, 120, 64]), ("candidate", 8, "version", 2),
                ("candidate", 15, "version", 1), ("candidate", 1, "version", True),
                ("candidate", 1, "down", False), ("candidate", 54, "source", "17/4/9/11")):
            with self.subTest(side=side, line=line, key=key):
                rows = probes(side)
                rows[line - 1][key] = value
                with self.assertRaises(ValueError):
                    oracle.verify(self.write(rows), side)

    def test_strict_input_and_diagnostics(self):
        for line in ('{"version":1,"version":2}', '{"version":NaN}', '{"x":Infinity}'):
            with self.assertRaises(ValueError):
                oracle.decode(line)
        rows = probes("legacy")
        for i, changed in enumerate((rows[:-1], rows + rows[:1], rows[::-1])):
            out = self.root / str(i)
            with self.assertRaises(ValueError):
                oracle.save(out, oracle.verify, self.write(changed), "legacy")
            self.assertTrue((out / "failure.json").exists())
            self.assertFalse((out / "summary.json").exists())

    def test_rank_and_deadline(self):
        self.assertEqual(report.distribution(range(100, 0, -1), 1000)["ticks"],
                         dict(p50=50, p95=95, p99=99, max=100))
        self.assertEqual(report.distribution([1, 2], 10_000_000)["us"]["p50"], 0.1)
        stats = report.timing([(101, 102, 103), (105, 106, 200), (201, 202, 301)], 0, 305, 6000, "late")
        self.assertEqual((stats["samples"], stats["lateBegin"], stats["lateEnd"], stats["overdueSteps"]),
                         (3, 1, 2, 2))

    def test_prescribed_order_and_separate_warmup(self):
        for i, name in enumerate(report.ORDER, 1):
            phase, side = name.split("-")
            self.write(trial(side, phase == "steady", i * 20_000), name)
        data = report.analyze(self.root)
        self.assertTrue(data["trial"])
        self.assertIsNone(data["winner"])
        pair = data["runs"]["p1-legacy"]
        self.assertEqual(pair["warmup"]["durations"]["layout"]["ticks"]["max"], 5)
        self.assertEqual(pair["sample"]["durations"]["layout"]["ticks"]["max"], 1)
        self.assertEqual(pair["sample"]["samples"], 120)
        self.assertEqual(pair["memoryBytes"]["closedMinusLastSample"]["private"], -20)
        self.assertEqual(data["runs"]["steady-candidate"]["sample"]["samples"], 180)
        self.write(trial("candidate"), "p1-candidate")
        with self.assertRaisesRegex(ValueError, "overlapping"):
            report.analyze(self.root)
        self.write([], "extra")
        with self.assertRaisesRegex(ValueError, "inventory"):
            report.analyze(self.root)

    def test_reject_bad_measurements(self):
        for index, key, value in (
                (0, "hz", 59), (0, "sample", 120), (1, "action", 0), (2, "action", False),
                (1, "i", -1), (1, "width", 80), (1, "begin", 20_005), (1, "layout", 20_001),
                (61, "second", 2), (61, "tick", 20_011), (61, "values", [125, 99, 124, 101]),
                (-1, "finish", 38_005), (-1, "after", [125, 99, 139, 105])):
            with self.subTest(index=index, field=key):
                rows = list(trial())
                rows[index][key] = value
                with self.assertRaises(ValueError):
                    report.measure(self.write(rows), "legacy", False)
        rows = list(trial())
        for bad in (rows[:-1], rows + rows[-1:], rows[:2] + rows[3:], rows[:61] + rows[62:]):
            with self.assertRaises(ValueError):
                report.measure(self.write(bad), "legacy", False)
        with self.assertRaises(ValueError):
            report.measure(self.write(rows), "legacy", False, profile="full")


if __name__ == "__main__":
    unittest.main()
