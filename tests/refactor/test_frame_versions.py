"""Small offline controls for comparisons across independently sized FX recordings."""

import copy
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import call, patch

import frame_versions as versions
from effects.compare import metrics

# Reuse the binary writer from the formal protocol's tests.
sys.path.insert(0, str(Path(metrics.__file__).parent))
try:
    from effects.compare.test_metrics import alter, write_run
finally:
    sys.path.pop(0)


class SameWork(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.old = Path(temp.name) / "old"
        self.new = Path(temp.name) / "new"

    def prepare(self, target="timed"):
        self.spec = next(x for x in metrics.PLAN.schedule("smoke") if x["target"] == target)
        self.a = write_run(self.old, self.spec, 10)
        self.b = write_run(self.new, self.spec, 15)
        self.left = metrics.measure(self.a, self.spec)
        self.right = metrics.measure(self.b, self.spec)

    def compare(self):
        return versions.pair(self.old, self.new, self.spec, self.left, self.right)

    def test_equal_prefix_and_independent_tails(self):
        self.prepare()
        result = self.compare()
        self.assertEqual((result["frames"], result["before"]["excluded"], result["after"]["excluded"]), (10, 0, 5))
        self.assertEqual(result["after"]["threadAllocDeltaBytes"]["samples"], 9)
        self.assertEqual(result["after"]["gpuUs"]["max"], 10)
        self.assertEqual(self.right["gpu"]["intervalUs"]["max"], 15)
        self.assertEqual(result["before"]["work"], result["after"]["work"])

    def test_complete_sampling_window_includes_unmatched_frames_and_outer_gaps(self):
        self.prepare()
        result = self.compare()
        for key, n in (("before", 10), ("after", 15)):
            row = result[key]["wholeRun"]
            ticks = row["ticks"]
            self.assertEqual(row["frames"], n)
            self.assertEqual(row["elapsedTicks"], 2_000_000)
            self.assertEqual(sum(ticks.values()), row["elapsedTicks"])
            self.assertEqual([ticks[k] for k in ("compose", "draw", "other", "before")],
                             [3*n, 11*n, 11*n, 0])
            self.assertEqual(ticks["after"], 2_000_000 - (2_000_000 // n) * (n - 1) - 25)
            for bucket in row["startIntervalsOverMs"].values():
                self.assertEqual((bucket["intervals"], bucket["gapOnly"]), (n-1, n-1))

    def test_only_exact_binary_stream_can_contribute_to_elapsed_time(self):
        self.prepare("plain")
        alter(self.a, index=0, fxPixels=65)
        with self.assertRaisesRegex(ValueError, "changed CPU data"):
            versions._elapsed(self.a, self.left)

    def test_elapsed_buckets_split_slowness_and_use_strict_thresholds(self):
        self.prepare("plain")
        from hashlib import sha256
        # CPU duration and gap in milliseconds. The last frame has no next start.
        cases = [(16, 0), (17, 1), (2, 17), (17, 17), (9, 8), (1, 100), (100, 0)]
        start, data = 3, bytearray()
        for ms, gap in cases:
            stamps = {"beginQpc": start, "readQpc": start, "composeQpc": start + 1,
                      "drawBeginQpc": start + 1, "drawQpc": start + ms, "endQpc": start + ms}
            data.extend(metrics.FRAME.pack(*(stamps.get(k, 0) for k in metrics.FIELDS)))
            start += ms + gap
        (self.a / "frames.bin").write_bytes(data)
        record = dict(evidence=dict(frequency=1000, sampleStart=1, sampleEnd=start+7), frames=len(cases),
                      rawSha256={"frames.bin": sha256(data).hexdigest()})
        result = versions._elapsed(self.a, record)
        self.assertEqual(result["startIntervalsOverMs"][16],
                         dict(intervals=5, frameOnly=1, gapOnly=2, both=1, combined=1))
        self.assertEqual(result["startIntervalsOverMs"][100],
                         dict(intervals=1, frameOnly=0, gapOnly=0, both=0, combined=1))
        self.assertEqual(result["maxStartInterval"],
                         dict(afterTick=6, ticks=101, frameTicks=1, gapTicks=100))
        self.assertEqual((result["ticks"]["before"], result["ticks"]["after"]), (2, 7))
        record["evidence"]["sampleEnd"] = start - 1
        with self.assertRaisesRegex(ValueError, "invalid CPU span"):
            versions._elapsed(self.a, record)

    def test_plain_preserves_absence_of_gpu_queries(self):
        self.prepare("plain")
        result = self.compare()
        self.assertIsNone(result["before"]["gpuUs"])
        self.assertIsNone(result["after"]["gpuUs"])

    def test_valid_but_different_work_is_rejected(self):
        self.prepare()
        alter(self.b, index=7, fxPixels=65)
        self.right = metrics.measure(self.b, self.spec)
        with self.assertRaisesRegex(ValueError, "different workload"):
            self.compare()

    def test_change_in_excluded_frames_cannot_hide(self):
        self.prepare()
        alter(self.b, index=12, fxPixels=65)
        with self.assertRaisesRegex(ValueError, "changed full run"):
            self.compare()
        self.right = metrics.measure(self.b, self.spec)
        self.assertEqual(self.compare()["frames"], 10)

    def test_either_broken_archive_stops_cross_version_reporting(self):
        for errors in ([ValueError("old capture")], [None, ValueError("new capture")]):
            with patch.object(versions.run, "verify", side_effect=errors) as verify, \
                    patch.object(versions, "_read") as read, self.assertRaisesRegex(ValueError, "capture"):
                versions.compare(self.old, "old", self.new, "new")
            self.assertEqual(verify.call_args_list, [call(self.old, "old"), call(self.new, "new")][:len(errors)])
            read.assert_not_called()
        with self.assertRaisesRegex(ValueError, "distinct"):
            versions.compare(self.old, "same", self.new, "same")

    def test_reject_short_or_incomplete_captures(self):
        self.old.mkdir()
        for profile in ("smoke", "full"):
            pin = versions.run.write(self.old / (profile + ".json"),
                                     dict(task="RFFX-03", profile=profile, fullComparison=False))
            (self.old / (profile + ".json")).replace(self.old / "summary.json")
            with self.assertRaisesRegex(ValueError, "complete formal"):
                versions._read(self.old, pin)

    def test_sdk_change_does_not_authorize_another_game_or_input(self):
        app = {"Nova.Ui.dll": "u1", "NovaCompose.dll": "native", "Consumer.dll": "game", "data/startup.pack": "p"}
        original = dict(buildId="build", contentRevision="contents", runner={}, dotnet="runtime", gpu={},
                        reports={"fixture/summary.json": "fixture"},
                        apps={k: app.copy() for k in ("plain", "timed")})
        with self.assertRaisesRegex(ValueError, "unexpected changes"):
            versions._inputs(original, original)
        updated = copy.deepcopy(original)
        for app in updated["apps"].values():
            app["Nova.Ui.dll"] = "u2"
            app["NovaCompose.dll"] = "recompiled"
        changes = versions._inputs(original, updated)
        self.assertEqual(changes["timed"], ["Nova.Ui.dll", "NovaCompose.dll"])
        for name in ("Consumer.dll", "data/startup.pack", "extra"):
            modified = copy.deepcopy(updated)
            modified["apps"]["plain"][name] = "changed"
            with self.subTest(name=name), self.assertRaises(ValueError):
                versions._inputs(original, modified)
        for name in ("dotnet", "contentRevision", "gpu", "runner", "buildId"):
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "different"):
                versions._inputs(original, updated | {name: "other"})
