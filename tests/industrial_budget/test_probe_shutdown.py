"""No browser, process, network, or device access is required."""

import contextlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

import probe_shutdown as probe

_REAL_SUBPROCESS_RUN = subprocess.run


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

    def test_shutdown_strict_schema_u64_and_json_hardening(self):
        u64_max = (1 << 64) - 1
        max_leak = counters(live=u64_max)
        parsed = probe.shutdown(json.dumps(max_leak))
        self.assertEqual(parsed["liveResources"], u64_max)
        self.assertIs(parsed["ok"], False)
        self.assertIs(parsed["deviceClean"], False)

        overflow = 1 << 64
        for field in ("liveResources", "pendingDeferred"):
            bad = counters(live=1) | {field: overflow}
            with self.subTest(overflow=field), self.assertRaises(ValueError):
                probe.shutdown(json.dumps(bad))
        for field in ("activeCount", "activeBytes", "invalidDeallocations"):
            bad = counters(live=1)
            bad["heap"] = bad["heap"] | {field: overflow}
            with self.subTest(overflow_heap=field), self.assertRaises(ValueError):
                probe.shutdown(json.dumps(bad))

        extra_root = counters() | {"extra": 0}
        extra_heap = counters()
        extra_heap["heap"] = extra_heap["heap"] | {"extra": 0}
        for payload in (
            None,
            123,
            "[]",
            "null",
            json.dumps(extra_root),
            json.dumps(extra_heap),
            json.dumps(counters()) + "\x00",
            '{"ok":true,"ok":false,"deviceClean":true,"liveResources":0,"pendingDeferred":0,'
            '"heap":{"activeCount":0,"activeBytes":0,"invalidDeallocations":0}}',
            '{"ok":true,"deviceClean":true,"liveResources":NaN,"pendingDeferred":0,'
            '"heap":{"activeCount":0,"activeBytes":0,"invalidDeallocations":0}}',
            '{"ok":true,"deviceClean":true,"liveResources":Infinity,"pendingDeferred":0,'
            '"heap":{"activeCount":0,"activeBytes":0,"invalidDeallocations":0}}',
            json.dumps(counters() | {"heap": []}),
            json.dumps(counters() | {"ok": False}),
            json.dumps(counters() | {"deviceClean": False}),
        ):
            with self.subTest(payload=payload), self.assertRaises(ValueError):
                probe.shutdown(payload)

    def test_classify_rejects_bad_args_forged_clean_and_contradictory_leaks(self):
        report = self.base / "clean.json"
        report.write_text(json.dumps(dict(tier="tier_a", ok=True, shutdownAllClean=True)), encoding="utf-8")

        # Unknown label/tier, bool-as-int exit code, or non-str log.
        for args in (
            ("bogus", "tier_a", 0, "", report),
            ("delayed", "tier_z", 0, "", report),
            ("delayed", "tier_a", False, "", report),
            ("first", "tier_a", True, "Error: Error: PROBE " + json.dumps(counters()), None),
            ("delayed", "tier_a", 0, None, report),
        ):
            with self.subTest(args=args), self.assertRaises(ValueError):
                probe.classify(*args)

        # Shutdown leak assertion cannot claim clean (ok=True) counters.
        with self.assertRaises(ValueError):
            probe.classify("raf", "tier_a", 1, "Error: Error: ASSERT: shutdown leak: " + json.dumps(counters()), None)

        # Exit 0 cannot hide error/leak markers in log.
        for bad_log in (
            "Error: Error: ASSERT: shutdown leak: " + json.dumps(counters(1)),
            "AssertionError: leak detected",
            "Error: Error: PROBE " + json.dumps(counters(1)),
            "FAIL shutdown check",
        ):
            with self.subTest(bad_log=bad_log), self.assertRaises(ValueError):
                probe.classify("delayed", "tier_a", 0, bad_log, report)

        # Exit 0 report rejects NaN, duplicate keys, non-zero leaks, or dishonest flags.
        bad_reports = (
            '{"tier":"tier_a","ok":true,"ok":true,"shutdownAllClean":true}',
            '{"tier":"tier_a","ok":true,"shutdownAllClean":true,"extra":NaN}',
            json.dumps(dict(tier="tier_a", ok=True, shutdownAllClean=True, shutdown=counters(1))),
            json.dumps(dict(tier="tier_a", ok=True, shutdownAllClean=True, leaks=1)),
            json.dumps(dict(tier="tier_a", ok=True, shutdownAllClean=True, mock=True)),
            json.dumps(dict(tier="tier_a", ok=True, shutdownAllClean=True, gpuReadback=dict(glError=1))),
            json.dumps(dict(tier="tier_a", ok=True, shutdownAllClean=True, chineseHud=dict(domOverflowCount=1))),
            json.dumps(dict(tier="tier_a", ok=True, shutdownAllClean=True, warmSubmit=dict(drawPolls=1))),
        )
        for raw_report in bad_reports:
            bad_path = self.base / "bad_report.json"
            bad_path.write_text(raw_report, encoding="utf-8")
            with self.subTest(raw_report=raw_report), self.assertRaises(ValueError):
                probe.classify("delayed", "tier_a", 0, "", bad_path)

        # Symlinked report file must be rejected.
        orig_is_symlink = Path.is_symlink
        with patch.object(Path, "is_symlink", side_effect=lambda p: p == report or orig_is_symlink(p), autospec=True):
            with self.assertRaises(ValueError):
                probe.classify("delayed", "tier_a", 0, "", report)

    def test_variants_requires_shutdown_assert_and_rejects_probe_or_stray_raf(self):
        legacy = self.source.replace(probe.FRAME_HELPER, "").replace("await renderFrame()", "b.render()")
        legacy = legacy.replace("const warm = b.render();", "")
        for bad_source in (
            None,
            "",
            self.source + "\x00",
            self.source.replace("check(shut.ok === true, 'shutdown leak: ' + JSON.stringify(shut));", ""),
            self.source + "\n// PROBE marker",
            legacy + "\n// requestAnimationFrame",
        ):
            with self.subTest(bad_source=type(bad_source).__name__), self.assertRaises(ValueError):
                probe.variants(bad_source)

    def test_path_safety_rejects_traversal_junctions_and_symlinks(self):
        site = self.base / "site"
        site.mkdir()
        (site / "host.html").touch()

        def run_raw(*argv):
            with contextlib.redirect_stderr(io.StringIO()), contextlib.redirect_stdout(io.StringIO()):
                return probe.main(list(map(str, argv)))

        # Traversal, whitespace-aliased, ADS, and empty paths must fail before touching output or running commands.
        traversal_out = self.base / "sub" / ".." / "escaped"
        self.assertEqual(run_raw("--output", traversal_out, "--prepare-only"), 2)
        self.assertEqual(run_raw("--output", "", "--prepare-only"), 2)
        self.assertEqual(run_raw("--output", str(self.out) + " ", "--prepare-only"), 2)
        self.assertEqual(run_raw("--output", str(self.out) + ":ads", "--prepare-only"), 2)
        self.assertEqual(self.cli("--prepare-only", "--driver", self.base / ".." / "changed.mjs"), 2)
        self.assertEqual(self.cli("--site", site / ".." / "site", "--chrome", probe.DRIVER), 2)
        self.run_mock.assert_not_called()

        # Real NTFS junction tests on Windows (no admin privileges required).
        if os.name == "nt":
            target_dir = self.base / "junc_target"
            target_dir.mkdir()
            junc_out = self.base / "junc_out"
            _REAL_SUBPROCESS_RUN(["cmd", "/c", "mklink", "/J", str(junc_out), str(target_dir)],
                                 check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            self.addCleanup(lambda p=junc_out: p.rmdir() if p.exists() else None)
            self.assertEqual(run_raw("--output", junc_out, "--prepare-only"), 2)
            self.assertEqual(run_raw("--output", junc_out / "child", "--prepare-only"), 2)
            self.assertEqual(list(target_dir.iterdir()), [])

            junc_site = self.base / "junc_site"
            _REAL_SUBPROCESS_RUN(["cmd", "/c", "mklink", "/J", str(junc_site), str(site)],
                                 check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            self.addCleanup(lambda p=junc_site: p.rmdir() if p.exists() else None)
            self.assertEqual(self.cli("--site", junc_site, "--chrome", probe.DRIVER), 2)

        # Symlink rejection for --output, --driver, --chrome, and --site/host.html.
        orig_is_symlink = Path.is_symlink
        host_html = site / "host.html"
        for target_path, cli_args in (
            (self.out, ["--prepare-only"]),
            (probe.DRIVER, ["--prepare-only"]),
            (host_html, ["--site", site, "--chrome", probe.DRIVER]),
            (probe.DRIVER, ["--site", site, "--chrome", probe.DRIVER]),
        ):
            with self.subTest(symlink_target=target_path.name):
                with patch.object(
                    Path, "is_symlink",
                    side_effect=lambda p, t=target_path: p == t or orig_is_symlink(p),
                    autospec=True,
                ):
                    self.assertEqual(self.cli(*cli_args), 2)
        self.assertFalse(self.out.exists())
        self.run_mock.assert_not_called()

    def test_nonzero_heap_leaks_in_probe_fail_cli_exit_code(self):
        site = self.base / "site"
        site.mkdir()
        (site / "host.html").touch()
        heap_leak = dict(
            ok=False, deviceClean=True, liveResources=0, pendingDeferred=0,
            heap=dict(activeCount=1, activeBytes=64, invalidDeallocations=0),
        )

        def simulated(cmd, *, stdout, stderr, timeout):
            variant = Path(cmd[1]).stem
            if variant == "startup":
                stdout.write(("Error: Error: PROBE " + json.dumps(counters(0))).encode())
                return subprocess.CompletedProcess(cmd, 1)
            if variant == "first":
                stdout.write(("Error: Error: PROBE " + json.dumps(heap_leak)).encode())
                return subprocess.CompletedProcess(cmd, 1)
            tier = cmd[cmd.index("--tier") + 1]
            report = cmd[cmd.index("--report-json") + 1]
            report.write_text(json.dumps(dict(tier=tier, ok=True, shutdownAllClean=True)), encoding="utf-8")
            return subprocess.CompletedProcess(cmd, 0)

        self.run_mock.side_effect = simulated
        self.assertEqual(self.cli("--site", site, "--chrome", probe.DRIVER), 1)
