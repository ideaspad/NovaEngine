"""Synthetic clocks for the reader only. Never use these as live evidence."""
from pathlib import Path
from runpy import run_path
import unittest

HERE = Path(__file__).resolve().parent
CHECK = run_path(str(HERE / "check.py"))
BUILD = run_path(str(HERE / "build.py"))


def example(version):
    rule = 6 if version == "A" else 8
    request = "d" * 32
    delay = dict(schema="nova.starfall.badge-delay.v1", pid=101, startUtc="start", frequency=1000,
                 request=request, claimed=request, committed=request, name="credential.json." + "e"*32 + ".tmp",
                 minimum=rule, arms=1, delays=1, moves=5, armed=99, blocked=100, resumed=3900, flushed=3901,
                 prepared=3902, claim=4101, adopted=4102, moved=4103, published=4104)
    rows = []
    for i in range(45):
        t = i * 100
        rows.append(dict(Start=t, Submit=t + 1, Draw=t + 2, Surface=t + 3, End=t + 4,
                         Completion=i + 1, **{k: 100 + i for k in CHECK["SUMMARY"]["TOTALS"]}))
    meter = dict(pid=101, startUtc="start", frequency=1000, rows=rows)
    trace = dict(pid=101, steps=[dict(name="launch-up", time=.05), dict(name="claim-up", start=4.1, time=4.11),
                                 dict(name="burst-1", time=4.18)])
    case = dict(version=version, pid=101, before=[], after=[
        dict(requestId=request, crystals=8, state="claimed", minimum=rule)],
        outcome=dict(won=True, gems=8, before="CLAIM", after="OWNED", ownedAfterSeconds=.07,
                     feedback=[dict(button="OWNED", name="burst-1")]))
    return delay, meter, trace, case, version


class Tests(unittest.TestCase):
    def test_source(self):
        root = HERE.parents[3] / "games"
        files = []
        for game in (root / "Starfall", root / "updates/Starfall/B"):
            raw = (game / BUILD["ACCOUNT"]).read_bytes()
            edited = BUILD["instrument"](raw)
            for code in (b"Prepare(files);", b"stream.Flush(flushToDisk: true);", b"Thread.Sleep(3800);",
                         b"File.Move(temp, target, overwrite: true);", b"BadgeDelay.Wait(temp);"):
                self.assertEqual(edited.count(code), 1)
            self.assertLess(edited.index(b"stream.Write(bytes);"), edited.index(b"BadgeDelay.Wait(temp);"))
            self.assertLess(edited.index(b"BadgeDelay.Wait(temp);"), edited.index(b"stream.Flush("))
            with self.assertRaises(ValueError):
                BUILD["instrument"](raw + b"Prepare(files);")
            files.append(edited)
        self.assertEqual(files[0].replace(b"Minimum = 6;", b"Minimum = 8;"), files[1])

    def test_exact_limit_and_both_versions(self):
        for version in ("A", "B"):
            report = CHECK["analyze"](*example(version))
            self.assertEqual(report["delayNs"], 3_800_000_000)
            self.assertEqual(report["framesPerQuarter"], [10, 9, 10, 9])
            self.assertEqual(report["completeFrames"]["managedBytes"], 38)

    def test_wrong_clock_or_request(self):
        for key, value in (("pid", 102), ("startUtc", "another"), ("frequency", 999), ("resumed", 3899),
                           ("flushed", 99), ("prepared", 4101), ("moves", 4), ("delays", 2),
                           ("adopted", 0), ("claimed", "x"), ("minimum", 6), ("committed", "x")):
            with self.subTest(field=key):
                case = example("B")
                case[0][key] = value
                with self.assertRaises(ValueError):
                    CHECK["analyze"](*case)

    def test_missing_frames_and_late_feedback(self):
        args = example("A")
        rows = args[1]["rows"]
        rows[:] = [r for r in rows if not 1000 <= r["Start"] <= 2000]
        with self.assertRaises(ValueError):
            CHECK["analyze"](*args)
        args = example("A")
        args[3]["outcome"]["ownedAfterSeconds"] = .751
        with self.assertRaises(ValueError):
            CHECK["analyze"](*args)


if __name__ == "__main__":
    unittest.main()
