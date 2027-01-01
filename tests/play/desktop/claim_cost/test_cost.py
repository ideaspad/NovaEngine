"""CPU fixtures: delayed input return, absent frames, and misleading screen evidence."""
from pathlib import Path
from runpy import run_path
import unittest

cost = run_path(str(Path(__file__).with_name("check.py")))
perf = cost["PERF"]


def fixture():
    trace = dict(pid=2, start=.8, ready=1.04, end=6.1, closeTime=6, divisor=1, ok=True, exitCode=0,
                 health=dict(pid=2, application="starfall", profile="pack", version="B", submission=17,
                             moduleSha256="abc", startUtc="2027-01-02T00:00:00Z"), steps=[])
    meter = dict(pid=2, startUtc=trace["health"]["startUtc"], frequency=1000, schema=perf["V2"],
                 startupStages=perf["BOOT"], sampleStages=perf["POINTS"], sampleFields=perf["FIELDS"],
                 startup=[], samples=[], rows=[], edges=[], capacity=32768, peakWorkingSetBytes=9, peakPagedBytes=9)
    for i in range(8):
        meter["startup"].extend([0]*9+[950+i])
    csv = ["QPCTime,msInPresentAPI,Dropped,msUntilDisplayed,PresentMode"]
    for i in range(49):
        t = 1000+i*100
        row = dict(Frame=i+1, Completion=17+i, ClockNs=i*100_000_000, ElapsedNs=100_000_000 if i else 0,
                   Device=1, Epoch=1, Attempts=1, Records=8, DrawCalls=1, Start=t, Update=t+1,
                   Submit=t+3, Draw=t+6, Surface=t+7, Presented=t+8, End=t+9)
        if i == 24:
            row.update(Submit=t+50, Draw=t+65, Surface=t+66, Presented=t+67, End=t+68)
        for key in perf["POINTS"]:
            gc = int(row[key] >= 3450)
            meter["samples"].extend([0, 0, 0, 0, 0, gc*5, gc, 0, 0, row[key]])
        row.update(zip(perf["TOTALS"], meter["samples"][-7:-1]))
        meter["rows"].append(row)
        if i:
            csv.append(f"{row['Draw']-1},0.1,{int(i == 24)},1,Flip")

    def action(name, index):
        for i, op in enumerate(("down", "up"), index):
            trace["steps"].append(dict(op=op, name=name+"-"+op, start=1+i/10-.002, time=1+i/10+.001))
            trace["steps"][-1]["logical"] = [1, 2]
            meter["edges"].append(dict(FrameIndex=i, Down=op == "down", X=1, Y=2))

    def shot(name, time):
        trace["steps"].append(dict(op="capture", name=name, start=time-.005, observedNs=round(time*1e9),
                                   time=time+.005, sha256="pin"))

    action("r1-8-start", 2)
    shot("flight", 2.5)
    action("claim", 23)
    shot("owned", 4.94)
    pm = dict(rows=48, dropped=1, osDisplay=True, unknown=0)
    activity = dict(rounds=[dict(won=True, gems=8, button="CLAIM", after="OWNED")], entry={})
    return [trace, activity, pm, ("\n".join(csv)+"\n").encode(), 1000, meter,
            perf["evaluate_detailed"](meter, trace)]


class TestCost(unittest.TestCase):
    def test_overlapping_receipt_and_longest(self):
        report = cost["analyze"](*fixture())
        self.assertEqual(report["boot"]["firstFrame"]["presents"], [])
        self.assertEqual(report["launch"]["up"]["frame"]["index"], 3)
        claim = report["claim"]
        self.assertEqual(claim["down"]["frame"]["index"], 23)
        self.assertEqual(claim["up"]["frame"]["offsetNs"]["Start"], -1_000_000)
        self.assertEqual(claim["after300ms"]["frames"]["count"], 4)
        window = claim["after750ms"]
        self.assertEqual(window["frames"]["longest"]["index"], 24)
        self.assertEqual(window["frames"]["phasePeaks"]["UpdateToSubmit"]["wallNs"], 49_000_000)
        self.assertEqual(window["frames"]["counters"]["gcPauseNs"], 500)
        self.assertEqual(window["frames"]["counters"]["gcCollections"], [1, 0, 0])
        self.assertEqual(window["presentation"]["dropped"], 1)
        self.assertEqual(window["presentation"]["displayGap"]["maximumNs"], 200_000_000)
        rows = claim["pressToObservation"]["frames"]["timeline"]
        self.assertEqual(rows[1]["workNs"], 68_000_000)
        self.assertIsNone(rows[1]["presents"][0]["displayNs"])
        self.assertEqual(rows[1]["presents"][0]["apiNs"], 100_000)

    def test_no_inferred_badge_time(self):
        args = fixture()
        for before in ("CLAIM", "OWNED"):
            args[1]["rounds"][0]["button"] = before
            claim = cost["analyze"](*args)["claim"]
            self.assertEqual(claim["alreadyOwned"], before == "OWNED")
            self.assertEqual(claim["observationOffsetNs"], 1_539_000_000)
            for key in ("firstOwnedNs", "ownedWithin750ms", "durableWriteNs"):
                self.assertIsNone(claim[key])

    def test_release_has_no_diagnostic_counters(self):
        result = cost["analyze"](*fixture()[:5])
        self.assertIsNone(result["boot"]["firstFrame"])
        self.assertIsNone(result["claim"]["up"]["frame"])
        self.assertIsNone(result["claim"]["after750ms"]["frames"])
        self.assertEqual(result["claim"]["after750ms"]["presentation"]["calls"], 8)

    def test_no_nearest_frame_inference(self):
        args = fixture()
        args[3] = args[3].replace(b"3464,", b"3490,")
        report = cost["analyze"](*args)
        self.assertEqual(report["claim"]["up"]["frame"]["presents"], [])
        self.assertIsNone(cost["gap"]([], 0, 2, 0))
        self.assertEqual(cost["gap"]([1, 9], 3, 5, 3)["startOffsetNs"], -2)

    def test_unknown_display_does_not_make_an_interval(self):
        args = fixture()
        args[2].update(unknown=1, osDisplay=None)
        args[3] = args[3].replace(b"3505,0.1,0,1,Flip", b"3505,0.1,0,0,Flip")
        report = cost["analyze"](*args)
        pm = report["claim"]["after750ms"]["presentation"]
        self.assertIsNone(pm["displayGap"])
        self.assertEqual(pm["calls"], 8)
        self.assertIsNotNone(pm["callGap"])

    def test_one_stall_covers_window(self):
        args = fixture()
        presentation = cost["Presentation"](args[3], args[4], 6_000_000_000, args[2])
        frames = cost["Frames"](args[5], args[6], presentation, args[4])
        # The input receipt starts before SendMessage returns and finishes
        # after the end boundary. The entire measured work must remain.
        region = frames.window(3_401_000_000, 3_405_000_000, 3_401_000_000)
        self.assertEqual(region["count"], 1)
        self.assertEqual(region["longest"]["work"]["wallNs"], 68_000_000)
        self.assertEqual(frames.window(3_468_000_000, 3_500_000_000, 0)["count"], 0)

    def test_reject_inconsistent_clocks_and_identity(self):
        for changes in (lambda a: a[0]["health"].update(application="starport"),
                        lambda a: a[5].update(frequency=10),
                        lambda a: a[2].update(dropped=0),
                        lambda a: a[0]["health"].update(submission=42),
                        lambda a: a[0]["steps"][-1].update(observedNs=0),
                        lambda a: a[6].update(incompleteInputs=1),
                        lambda a: a[0]["steps"].append(a[0]["steps"][0]),
                        lambda a: a[1]["rounds"][0].update(after="CLAIM")):
            args = fixture()
            changes(args)
            with self.assertRaises(ValueError):
                cost["analyze"](*args)


if __name__ == "__main__":
    unittest.main()
