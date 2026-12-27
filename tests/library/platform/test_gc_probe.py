"""Offline counter fixtures. No compiler, desktop, browser or runtime required."""
from hashlib import sha256
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import gc_probe as probe


def write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    raw = json.dumps(data).encode() if not isinstance(data, bytes) else data
    path.write_bytes(raw)
    return sha256(raw).hexdigest()


def samples(highest=1, counts=(0, 1, 1), overhead=16):
    rows = []
    total = 96
    for i in range(1, 7):
        if i in (2, 4):
            total += (4096 if i == 2 else 5120 + 1024 * highest) + overhead
        gc = [min(i // 2, 2) * count for count in counts]
        rows.append(dict(event="sample", frame=i, sdkCalls=8*i, batched=3*i, copiedBytes=24*i,
                         readback=i == 1, managedBytes=total, gc0=gc[0], gc1=gc[1], gc2=gc[2]))
    return rows


class ProbeTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_prepare_matches_measured_frame_and_keeps_the_other_files(self):
        output = self.root / "game"
        files = probe.prepare(output)
        self.assertEqual(files, probe.builder._files(output))
        original = Path(probe.__file__).with_name("project")
        for key in files:
            data = (output / key).read_bytes()
            if key == "Game.cs":
                data = data.replace(b"\r\n", b"\n")
                self.assertEqual(sha256(data).hexdigest(),
                                 "da717280a31ac355568b13d528dfc96b83b196d323427000e041da30f5ad2dc9")
                self.assertEqual(data.replace(probe.PROBE, b"").replace(probe.GUARD, b""),
                                 (original / key).read_bytes().replace(b"\r\n", b"\n"))
            else:
                self.assertEqual(data, (original / key).read_bytes())
        with self.assertRaises(FileExistsError):
            probe.prepare(output)
        self.assertEqual(files, probe.builder._files(output))
        with self.assertRaisesRegex(ValueError, "outside"):
            probe.prepare(original)

    def test_three_ranges_and_array_overhead(self):
        for generation in range(3):
            for extra in (0, 16, 24, 1023):
                out = probe.measure(samples(generation, (1, 1, 1), extra))
                self.assertTrue(out["passed"])
                self.assertEqual(out["inferredMaxGeneration"], generation)
                self.assertEqual(out["positiveAtBoth"], list(range(generation + 1)))

    def test_out_of_range_signal_alone_is_not_a_positive_control(self):
        out = probe.measure(samples(counts=(0, 0, 1)))
        self.assertFalse(out["passed"])
        self.assertEqual(out["missingPositiveAtBoth"], [0, 1])
        self.assertEqual(out["aboveMaxRaw"], {"2": [0, 1, 1, 2, 2]})

    def test_missing_reset_invalid_and_duplicate_samples(self):
        for index, field, bad in ((2, "frame", 2), (2, "gc1", 0), (1, "managedBytes", 100),
                                  (3, "gc2", True), (2, "managedBytes", -1), (3, "gc1", 2**32)):
            rows = samples()
            rows[index][field] = bad
            with self.subTest(field=field, value=bad), self.assertRaises(ValueError):
                probe.measure(rows)
        with self.assertRaises(ValueError):
            probe.measure(samples()[:4])

    def test_repeated_addition_and_late_growth_fail(self):
        for i in (2, 5):
            rows = samples()
            rows[i]["gc1"] += 1
            self.assertFalse(probe.measure(rows)["passed"])

    def test_web_errors_are_not_filtered_out_with_unrelated_events(self):
        for name in ("error", "stopInputError", "interrupted"):
            row = dict(text="NOVA_WEB " + json.dumps(dict(event=name)))
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "Web error event"):
                probe.web_visit(dict(cache="first", errors=[], console=[row]), "A", dict(cache="first"))
        with self.assertRaisesRegex(ValueError, "Web console error"):
            probe.web_visit(dict(cache="first", errors=[], console=[dict(type="error")]), "A",
                            dict(cache="first"))

    def web_fixture(self):
        rows = samples()
        events = [dict(event="application", appBuildId="A", status=0),
                  dict(event="startup", language="managed", profile="dev"),
                  rows[0], dict(rows[0], event="present", managed=True), *rows[1:],
                  dict(event="release", status=0, frame=6, gameFrames=6, runtime=0,
                       sourceReferences=0, display=False, state=False),
                  dict(event="stopped", status=0, frame=6, ok=True)]
        console = [dict(text="NOVA_WEB " + json.dumps(e)) for e in events]
        return events, console, dict(sampleFrame=6, managedBytes=10368, gc=[0, 2, 2])

    def test_web_json_numbers_and_flags_are_not_interchangeable(self):
        events, console, stats = self.web_fixture()
        visit = dict(errors=[], cache="first", console=console)
        stats["cache"] = "first"
        for bad in (dict(gc=[False, 2, 2]), dict(gc=[0, 2.0, 2]), dict(gc=[0, 2]),
                    dict(managedBytes=10368.0), dict(sampleFrame=6.0)):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                probe.web_visit(visit, "A", {**stats, **bad})
        for i, key, value in ((0, "status", False), (2, "frame", True), (3, "frame", True),
                              (2, "readback", 1), (2, "sdkCalls", 8.0), (-2, "runtime", False),
                              (-2, "gameFrames", 6.0), (-1, "status", False)):
            changed = dict(events[i], **{key: value})
            with patch.dict(console[i], text="NOVA_WEB " + json.dumps(changed)):
                with self.subTest(i=i, key=key), self.assertRaises(ValueError):
                    probe.web_visit(visit, "A", stats)

    def test_web_replay_pins_packages_raw_visits_draws_and_stats(self):
        events, console, totals = self.web_fixture()
        receipts = probe.hashes(probe.project())
        sources = {"project/" + k: v for k, v in receipts.items()}
        app = dict(target="web", profile="development", language="managed", buildId="A",
                   sdkBuildId="S", inputs=dict(project=receipts, sources=sources))
        pin = write(self.root / "receipt.json", app)
        tag = "dev-managed"
        path = self.root / "dev-managed-1/raw.json"
        caches = ["first", "repeat"]
        visits = [dict(errors=[], cache=c, console=console) for c in caches]
        raw = dict(tag=tag, receipt=pin, errors=[], visits=visits, profileRetained=False, pid=42,
                   connected=False, listening=False,
                   lifecycle=["listening", "launched", "context-closed", "disconnected", "server-closed"])
        stats = [dict(cache=c, **totals) for c in caches]
        run = dict(tag=tag, name="dev-managed-1", stats=stats, sha256=write(path, raw))
        summary = dict(packages={tag: dict(receipt=pin, buildId="A", sdkBuildId="S")},
                       runs=[run], errors=[], startupOnly=False, variantHalf=False)
        report = self.root / "summary.json"
        expected = write(report, summary)
        with patch.object(probe.builder, "verify") as verify:
            web = probe.check(self.root, pin, report, expected)
            verify.assert_called_once_with(package=self.root, pin=pin)
            self.assertTrue(web["passed"])
            self.assertEqual(web["sessions"]["repeat"]["missingPositiveAtBoth"], [0])
            for app_pin, report_pin in (("", expected), (pin, ""), (pin, "0" * 64)):
                with self.assertRaisesRegex(ValueError, "digest"):
                    probe.check(self.root, app_pin, report, report_pin)
            for key in ("startupOnly", "variantHalf"):
                with self.subTest(key=key), self.assertRaises(ValueError):
                    probe.web(app, pin, self.root, {**summary, key: 0})
            for bad in (dict(connected=True), dict(listening=True), dict(profileRetained=True),
                        dict(lifecycle=raw["lifecycle"][:-1])):
                run["sha256"] = write(path, {**raw, **bad})
                with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "unfinished"):
                    probe.web(app, pin, self.root, summary)
            console[3]["text"] = "NOVA_WEB " + json.dumps(dict(events[3], gc0=1))
            run["sha256"] = write(path, raw)
            with self.assertRaisesRegex(ValueError, "digest"):
                probe.check(self.root, pin, report, expected)
            with self.assertRaisesRegex(ValueError, "draw"):
                probe.check(self.root, pin, report, write(report, summary))

    def test_standard_and_native_are_not_controls(self):
        for language, project in (("managed", probe.builder._files(Path(probe.__file__).with_name("project"))),
                                  ("native", probe.hashes(probe.project()))):
            inputs = dict(project=project, sources={"project/" + k: v for k, v in project.items()})
            app = dict(language=language, profile="development", inputs=inputs)
            pin = write(self.root / "receipt.json", app)
            with self.assertRaisesRegex(ValueError, "diagnostic"):
                probe.check(self.root, pin, self.root / "unused", "0" * 64)

    def test_windows_replay_checks_both_processes_and_raw_digests(self):
        identity = dict(mode="managed", profile="development", hostBuild="A", languageBuild="S",
                        contentBuild="b"*64, revisions=["c"*64, "d"*64])
        runs = {}
        frames = samples(2, (1, 1, 1), 24)
        for pid, name in enumerate(probe.win.RUNS, 1):
            directory = self.root / name
            lines = [f"WIN_START pid={pid} mode=managed profile=development vm=1 id=1 "
                     "runtimeGeneration=1 abi=1 build=A languageBuild=S"]
            for version, revision in enumerate(identity["revisions"]):
                lines.append("WIN_PRESENT id=1 runtimeGeneration=1 target=1 device=1 records=1 "
                             f"doneNs=1 nowNs=0 version={version} revision={revision} build={'b'*64}")
            for row in frames:
                fields = " ".join(f"{k}={v}" for k, v in row.items())
                counters = (f"{fields} batchFrequency=1 callbackFrequency=1 batchTicks=1 "
                            "emptyTicks=1 singleTicks=1 callbackTicks=0")
                lines.append("WIN_SAMPLE " + counters)
            lines.append("WIN_STOP ok=1 released=1 vm=1 closed=1 open=0 run=0 stop=0 sourceReferences=0 "
                         "samples=6 frames=6 "
                         "callbacks=5 settled=6 cancelled=1 inputs=0 receipts=0 dropped=0 " + counters)
            log = write(directory / "stdout.log", "\n".join(lines).encode())
            trace = dict(package=identity, pid=pid, returncode=0, **{"stdout.log": log})
            runs[name] = dict(trace=write(directory / "trace.json", trace),
                              sampleCount=6, frameCount=6, game=frames[-1])
        report = dict(package=identity, runs=runs)
        with patch.object(probe.win, "unpack", return_value=identity):
            actual = probe.windows(self.root, "P", self.root, report)
            self.assertEqual(actual["first"]["positiveAtBoth"], [0, 1, 2])
            for key in ("frameCount", "sampleCount"):
                with patch.dict(runs["restart"], {key: 6.0}), self.assertRaisesRegex(ValueError, "integer"):
                    probe.windows(self.root, "P", self.root, report)
            restart = self.root / "restart/trace.json"
            trace = json.loads(restart.read_bytes())
            for bad in (dict(returncode=False), dict(pid=float(trace["pid"]))):
                runs["restart"]["trace"] = write(restart, {**trace, **bad})
                with self.assertRaisesRegex(ValueError, "integer"):
                    probe.windows(self.root, "P", self.root, report)
            runs["restart"]["trace"] = write(restart, trace)
            write(self.root / "restart/stdout.log", b"changed")
            with self.assertRaisesRegex(ValueError, "digest"):
                probe.windows(self.root, "P", self.root, report)


if __name__ == "__main__":
    unittest.main()
