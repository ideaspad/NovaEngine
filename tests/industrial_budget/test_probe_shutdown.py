"""No browser, process, network, or device access is required."""

import contextlib
import io
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import probe_shutdown as probe


def counters(live=0):
    return dict(ok=not live, deviceClean=not live, liveResources=live, pendingDeferred=0,
                heap=dict(activeCount=0, activeBytes=0, invalidDeallocations=0))


class ShutdownProbeTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name)
        self.out = self.base / "diagnostics"
        self.source = probe.DRIVER.read_text("utf-8")
        self.run_mock = self.enterContext(patch.object(probe.subprocess, "run", side_effect=AssertionError))

    def cli(self, *args):
        with contextlib.redirect_stderr(io.StringIO()), contextlib.redirect_stdout(io.StringIO()):
            return probe.main(["--output", str(self.out), *map(str, args)])

    def test_prepare_and_timing(self):
        self.assertEqual(self.cli("--prepare-only"), 0)
        self.run_mock.assert_not_called()
        summary = json.loads((self.out / "summary.json").read_text("utf-8"))
        self.assertEqual(summary["cases"], [])
        self.assertEqual(summary["tiers"], ["tier_a", "tier_b"])
        scripts = {p.stem: p.read_text("utf-8") for p in self.out.glob("*.mjs")}
        self.assertEqual(set(scripts), {"original", "raf", "first", "startup", "delayed"})
        for label, src in scripts.items():
            self.assertEqual(src.count("--use-angle=swiftshader"), 1)
            sync = label == "original"
            self.assertEqual(src.count("b.render()"), 6 if sync else 1)
            self.assertEqual(src.count("resolve(b.render())"), 0 if sync else 1)
            self.assertEqual(src.count("await renderFrame()"), 0 if sync else 6)
            self.assertIn("const warm = " + ("b.render();" if sync else "await renderFrame();"), src)
            self.assertIn("check(polls === snapshotPolls,", src)
            self.assertEqual(src.count("PROBE "), int(label in ("startup", "first")))
        self.assertLess(scripts["startup"].index("PROBE "), scripts["startup"].index("const initSnap ="))
        self.assertLess(scripts["first"].index("const initSnap ="), scripts["first"].index("PROBE "))
        self.assertLess(scripts["first"].index("PROBE "), scripts["first"].index("const initRb ="))
        self.assertIn("setTimeout(r, 500)); const shut = b.shutdown();", scripts["delayed"])

    def test_legacy_synchronous_driver(self):
        source = self.source.replace(probe.FRAME_HELPER, "").replace("await renderFrame()", "b.render()")
        source = source.replace("const warm = b.render();", "")
        for label, src in probe.variants(source).items():
            self.assertEqual(src.count("b.render()"), 5)
            self.assertEqual(src.count("resolve(b.render())"), 0 if label == "original" else 5)

    def test_anchor_drift_rejected_before_output(self):
        driver = self.base / "changed.mjs"
        for text in (self.source.replace("const midSnap =", "const renamed ="),
                     self.source + "\nconst shut = b.shutdown();",
                     self.source.replace("const initRb =", "// const initRb ="),
                     self.source.replace("const warm = await renderFrame();", ""),
                     self.source.replace("requestAnimationFrame(", "queueMicrotask("),
                     self.source + "\nawait renderFrame();",
                     self.source + "\n'--enable-unsafe-swiftshader',",
                     self.source.replace("'--enable-webgl',", "'--use-angle=d3d11',")):
            driver.write_text(text, encoding="utf-8")
            self.assertEqual(self.cli("--prepare-only", "--driver", driver), 2)
            self.assertFalse(self.out.exists())

    def test_output_is_exclusive_and_external(self):
        self.out.mkdir()
        marker = self.out / "marker"
        marker.write_text("preserve")
        self.assertEqual(self.cli("--prepare-only"), 2)
        self.assertEqual(marker.read_text(), "preserve")
        self.assertTrue(probe.ROOT in probe.DRIVER.parents)
        self.assertEqual(self.cli("--output", probe.ROOT, "--prepare-only"), 2)

    def test_replay_dispatch(self):
        site = self.base / "site"
        site.mkdir()
        (site / "host.html").touch()
        args = ["--site", site, "--chrome", probe.DRIVER]

        def simulated(cmd, *, stdout, stderr, timeout):
            variant = Path(cmd[1]).stem
            if variant == "original":
                stdout.write(b"Error: Error: render failed: slots in flight\n")
            elif variant == "raf":
                stdout.write(("Error: Error: ASSERT: shutdown leak: " + json.dumps(counters(1))).encode())
            elif variant in ("first", "startup"):
                stdout.write(("Error: Error: PROBE " + json.dumps(counters(int(variant == "first")))).encode())
            else:
                tier = cmd[cmd.index("--tier") + 1]
                report = cmd[cmd.index("--report-json") + 1]
                report.write_text(json.dumps(dict(tier=tier, ok=True, shutdownAllClean=True)))
                return subprocess.CompletedProcess(cmd, 0)
            return subprocess.CompletedProcess(cmd, 1)

        self.run_mock.side_effect = simulated
        self.assertEqual(self.cli(*args), 1)
        cases = json.loads((self.out / "summary.json").read_text("utf-8"))["cases"]
        self.assertEqual(len(cases), 10)
        for tier in probe.TIERS:
            rows = {c["variant"]: c for c in cases if c["tier"] == tier}
            self.assertEqual(rows["original"]["status"], "driver_error")
            self.assertEqual(rows["raf"]["shutdown"]["liveResources"], 1)
            self.assertEqual(rows["first"]["status"], "probe")
            self.assertFalse(rows["first"]["shutdown"]["ok"])
            self.assertTrue(rows["startup"]["shutdown"]["ok"])
            self.assertEqual(rows["delayed"]["status"], "clean")

    def test_broken_tool_and_unexpected_probe(self):
        for label, message in (("first", "SyntaxError"), ("startup", "Error: Error: PROBE malformed"),
                               ("raf", "Error: Error: PROBE " + json.dumps(counters()))):
            with self.assertRaises(ValueError):
                probe.classify(label, "tier_a", 1, message, None)
        with self.assertRaises(ValueError):
            probe.shutdown(json.dumps(dict(counters(1), ok=True)))
        with self.assertRaises(ValueError):
            probe.shutdown(json.dumps(dict(counters(), liveResources=False)))

    def test_timeout_keeps_evidence(self):
        (self.base / "host.html").touch()
        self.run_mock.side_effect = subprocess.TimeoutExpired("node", 120)
        self.assertEqual(self.cli("--site", self.base, "--chrome", probe.DRIVER), 2)
        self.run_mock.assert_not_called()  # profiles would be served by the local site
        self.out = self.base / "independent"
        site = self.base / "site"
        site.mkdir()
        (site / "host.html").touch()
        self.assertEqual(self.cli("--site", site, "--chrome", probe.DRIVER), 2)
        cases = json.loads((self.out / "summary.json").read_text("utf-8"))["cases"]
        self.assertEqual(len(cases), 10)
        self.assertTrue(all(c["status"] == "tool_error" for c in cases))
