"""Failure modes of the portable SPEC-010 host regression entry."""
from __future__ import annotations

import importlib.util
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

SCRIPT = Path(__file__).resolve().parents[3] / "ci/library/verify_host.py"
spec = importlib.util.spec_from_file_location("nova_host_checks", SCRIPT)
host = importlib.util.module_from_spec(spec)
spec.loader.exec_module(host)


def dashboard(blocked=True):
    checks = [{"id": s.id, "ok": True, "status": "PASS", "returncode": 0, "error": None}
              for s in host.AUDITOR_SPECS]
    return dict(schema="nova.library.readiness.dashboard.v1",
                checks=checks, checks_passed=len(checks), checks_total=len(checks), engineering_gate="PASS",
                product_release_gate="BLOCKED" if blocked else "READY_FOR_FINAL_REVIEW",
                release_blocker_reasons=["missing hardware"] if blocked else [],
                physical_device_blocker_ids=["LBPORT-03"] if blocked else [],
                physical_device_blockers=[{"id": "LBPORT-03"}] if blocked else [],
                release_blocker_ids=["LBPORT-03"] if blocked else [], legacy_gate_blockers=[],
                downstream_audit_blocker_ids=[], downstream_audit_blockers=[], open_package_ids=[], open_packages=[])


class HostRegressionTests(unittest.TestCase):
    def test_all_test_folders_and_non_unittest_controls_selected(self):
        commands = dict(host.plan(["python", "-OB"], "node", "pngjs", Path("here")))
        self.assertEqual(commands["surface"][2], "tests/library/trace/surface/test_host.py")
        self.assertEqual(commands["web-shell"][0], "node")
        self.assertIn("web-controls", commands)
        directories = {args[args.index("-s") + 1] for key, args in commands.items() if key.startswith("lib-")}
        for test in host.LIBRARY.rglob("test_*.py"):
            if test.relative_to(host.LIBRARY).as_posix() != "trace/surface/test_host.py":
                self.assertIn(host.discovery_root(test.parent).relative_to(host.ROOT).as_posix(), directories)
        self.assertNotIn("lib-platform-android-cost", commands)
        self.assertNotIn("lib-platform-windows-runtime_provenance", commands)
        self.assertIn("test_final_review.py", commands["final-review"])

    def test_unittest_output_requires_exact_success_and_positive_count(self):
        raw = b"test_ok (suite.Test.test_ok) ... ok\r\nRan 1 test in 0.005s\r\n\r\nOK\r\n"
        self.assertEqual(host.evaluate("lib-example", 0, raw + b'{"output": true}\n')["tests"], 1)
        for code, data in (
            (1, raw), (0, b"OK"), (0, raw + raw), (0, raw.replace(b"1 test", b"0 tests")),
            (0, raw.replace(b"1 test", b"2 tests")), (0, b"test_ok (suite.Test.test_ok)\n" + raw),
            (0, raw.replace(b"test_ok", b"test_other", 1)),
            (0, raw.replace(b"OK", b"OK (skipped=1)")), (0, raw.replace(b"OK", b"FAILED")),
        ):
            with self.subTest(code=code, data=data), self.assertRaises(ValueError):
                host.evaluate("lib-example", code, data)

    def test_removed_module_or_entire_suite_fails_before_first_command(self):
        original = Path.is_file
        for relative in ("build/test_distribution.py", "platform/android/cost/test_replay.py"):
            absent = host.LIBRARY / relative
            with self.subTest(path=relative), patch.object(Path, "is_file", lambda p: p != absent and original(p)):
                with self.assertRaisesRegex(ValueError, "missing required test file"):
                    next(host.plan(["python"], "node", "pngjs", Path("here")))
        with patch.dict(host.REQUIRED_MODULES, {"lib-removed": "test_removed"}):
            with self.assertRaisesRegex(ValueError, "missing required suites.*lib-removed"):
                next(host.plan(["python"], "node", "pngjs", Path("here")))

    def test_real_discovery_accepts_additions_and_rejects_substituted_consumers(self):
        suite = "lib-managed-windows"
        case = "test_run_probe.WindowsProbeTests.test_ninja_uses_configured_compiler_and_release_layout"
        self.assertIn(case, host.REQUIRED_CASES[suite])
        with TemporaryDirectory() as temp:
            folder = Path(temp)
            source = folder / "test_run_probe.py"
            source.write_text((host.LIBRARY / "managed/windows/test_run_probe.py").read_text(encoding="utf-8"),
                              encoding="utf-8")
            (folder / "test_more.py").write_text(
                "import unittest\nclass Extra(unittest.TestCase):\n    def test_added(self): pass\n", encoding="utf-8")

            def discover():
                proc = subprocess.run([sys.executable, "-OB", "-m", "unittest", "discover", "-s", temp, "-v"],
                                      cwd=host.LIBRARY / "managed/windows", stdout=subprocess.PIPE,
                                      stderr=subprocess.STDOUT)
                self.assertEqual(proc.returncode, 0, proc.stdout)
                return host.evaluate(suite, proc.returncode, proc.stdout)

            self.assertGreater(discover()["tests"], 1)
            source.write_text(source.read_text(encoding="utf-8").replace(case.rsplit(".", 1)[1], "test_replacement"),
                              encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "missing required test cases.*test_ninja"):
                discover()
            source.unlink()
            with self.assertRaisesRegex(ValueError, "missing required test modules.*test_run_probe"):
                discover()

    def test_vulkan_shipping_cannot_reuse_development_report(self):
        doc = {"status": "PASSED", "totalAssertions": 6, "stlViolations": 0, "shipping": False,
               "checks": {"classic": 1, "modern": 2, "enhanced": 3}}
        self.assertEqual(host.cpu_result("vulkan-development", doc)["assertions"], 6)
        with self.assertRaises(ValueError):
            host.cpu_result("vulkan-shipping", doc)
        with self.assertRaises(ValueError):
            host.cpu_result("vulkan-development", doc | {"totalAssertions": 5})

    def test_standalone_controls_must_actually_report_results(self):
        for key in ("web-shell", "surface", "web-controls"):
            with self.subTest(key=key), self.assertRaises(ValueError):
                host.evaluate(key, 0, b"OK")
        with self.assertRaises(ValueError):
            host.evaluate("web-controls", 0, b"62 invented counterexamples rejected, no browser launched\n")

    def test_history_default_partial_and_rebuilt_selection(self):
        self.assertEqual(host.historical_selection({})["android"]["source"], "default")
        env = {"NOVA_REBUILT_WEB_MATRIX": "candidate"}
        with self.assertRaises(ValueError):
            host.historical_selection(env)
        for pin in ("", "untrusted", "A" * 64):
            with self.subTest(pin=pin), self.assertRaises(ValueError):
                host.historical_selection(dict(env, NOVA_REBUILT_WEB_PIN=pin))
        selection = host.historical_selection(dict(env, NOVA_REBUILT_WEB_PIN="a" * 64))
        self.assertEqual(selection["web"], {"source": "rebuilt", "pins": ["a" * 64]})
        log = "\n".join(f"test ({case}) ... ok" for case in host.WEB_CASES)
        announcement = json.dumps({"inputs": "rebuilt", "suite": "web", "originalFrozenBytesVerified": False,
                                  "deviceExecution": "not_run", "selection": dict(env, NOVA_REBUILT_WEB_PIN="a" * 64)})
        host.check_history("lib-platform-web", log + "\n" + announcement, selection)
        for bad in (log, announcement, log + "\n" + announcement.replace("a" * 64, "b" * 64)):
            with self.assertRaises(ValueError):
                host.check_history("lib-platform-web", bad, selection)

    def test_removed_or_ambiguous_historical_modules_are_not_silently_skipped(self):
        cases = host.historical_cases()
        self.assertCountEqual([case for group in cases.values() for case in group],
                              host.WEB_CASES + host.ANDROID_CASES)
        with patch.object(host, "WEB_CASES", ("test_absent.Suite.test_missing",)):
            with self.assertRaisesRegex(ValueError, "missing or ambiguous"):
                host.historical_cases()
        with patch.dict(host.HISTORY_SUITES, {"other": ("web", "platform/web")}):
            with self.assertRaisesRegex(ValueError, "missing or ambiguous"):
                host.historical_cases()

    def test_release_exit_two_is_only_valid_for_a_consistent_blocker(self):
        blocked = json.dumps(dashboard())
        ready = json.dumps(dashboard(False))
        self.assertEqual(host.gate_result("release", 2, blocked)["product_release_gate"], "BLOCKED")
        host.gate_result("release", 0, ready)
        for name, code, raw in (("release", 0, blocked), ("release", 2, ready),
                                ("engineering", 2, blocked), ("release", 1, blocked)):
            with self.subTest(name=name, code=code), self.assertRaises(ValueError):
                host.gate_result(name, code, raw)
        for field, bad in (("checks", []), ("checks_passed", 1), ("release_blocker_reasons", [])):
            with self.subTest(field=field), self.assertRaises(ValueError):
                host.gate_result("release", 2, json.dumps(dashboard() | {field: bad}))
        doc = dashboard()
        doc["checks"][0]["ok"] = False
        with self.assertRaises(ValueError):
            host.gate_result("release", 2, json.dumps(doc))
        for bad in ({"release_blocker_reasons": [None]}, {"physical_device_blocker_ids": []},
                    {"release_blocker_ids": []}, {"product_release_gate": "READY_FOR_FINAL_REVIEW",
                                                   "release_blocker_reasons": []}):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                host.gate_result("release", 0 if "product_release_gate" in bad else 2,
                                 json.dumps(dashboard() | bad))
        steps = {"engineering": {"gate": host.gate_result("engineering", 0, blocked)},
                 "release": {"gate": host.gate_result("release", 0, ready)}}
        self.assertEqual(host.summarize(steps)["failedSteps"], ["gate-disagreement"])

    def test_replay_never_executes_commands_and_rejects_tampered_or_missing_logs(self):
        plan = [("scripts", []), ("engineering", []), ("release", [])]
        with TemporaryDirectory() as temp, patch.object(host, "plan", return_value=plan), \
                patch.dict(host.REQUIRED_MODULES, {"scripts": "example"}), \
                patch.dict(host.REQUIRED_CASES, {"scripts": ("example.T.test_a",)}), \
                patch.object(host.subprocess, "run", side_effect=AssertionError("must be offline")):
            out = Path(temp)
            steps = {}
            for name, _ in plan:
                data = (b"test_a (example.T.test_a) ... ok\ntest_b (example.T.test_b) ... ok\nRan 2 tests in 0.1s\n\nOK\n"
                        if name == "scripts" else json.dumps(dashboard()).encode())
                (out / (name + ".log")).write_bytes(data)
                code = 2 if name == "release" else 0
                steps[name] = dict(host.evaluate(name, code, data), exit=code, sha256=host.digest(data), command=[])
            paths = dict(interpreter="python", node="node", pngjs="pngjs", out=temp)
            report = dict(schema=host.SCHEMA, python="3.12", paths=paths, history=host.historical_selection({}),
                          mode="-OB", steps=steps, summary=host.summarize(steps))
            raw = json.dumps(report).encode()
            (out / "report.json").write_bytes(raw)
            pin = host.digest(raw)
            self.assertEqual(host.verify(out, pin)["tests"], 2)
            with patch.dict(host.REQUIRED_CASES, {"scripts": ("example.T.test_absent",)}):
                with self.assertRaisesRegex(ValueError, "missing required test cases.*test_absent"):
                    host.verify(out, pin)
            with self.assertRaisesRegex(ValueError, "report digest"):
                host.verify(out, "0" * 64)
            steps["scripts"]["command"] = ["never", "execute"]
            tampered = json.dumps(report).encode()
            (out / "report.json").write_bytes(tampered)
            with self.assertRaisesRegex(ValueError, "command mismatch"):
                host.verify(out, host.digest(tampered))
            (out / "report.json").write_bytes(raw)
            (out / "scripts.log").write_bytes(b"Ran 3 tests in 0.1s\n\nOK\n")
            with self.assertRaisesRegex(ValueError, "log digest"):
                host.verify(out, pin)
            (out / "scripts.log").unlink()
            with self.assertRaises(FileNotFoundError):
                host.verify(out, pin)


if __name__ == "__main__":
    unittest.main()
