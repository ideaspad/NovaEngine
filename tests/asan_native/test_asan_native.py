"""Runner contract tests. No Windows SDK or intentionally crashing process required."""
import json
import os
from pathlib import Path
import runpy
import tempfile
import unittest
from unittest import mock


runner = runpy.run_path(str(Path(__file__).with_name("verify.py")))


class NativeAsanTests(unittest.TestCase):
    def test_probe_requires_expected_defect_exit_source_and_complete_log(self):
        check = runner["validate_probe"]
        clean = "SUST01_SAN_PROBE mode=clean ok=1 leaks=0"
        check("clean", 0, clean)
        for mode, kind in runner["DEFECTS"].items():
            log = (f"==1==ERROR: AddressSanitizer: {kind} on address 0x1\n"
                   f"SUMMARY: AddressSanitizer: {kind} sust01_san_probe.cpp:40\n==1==ABORTING")
            check(mode, 86, log)
            for code, text in ((0, log), (1, log), (86, clean), (86, log.replace(kind, "wrong")),
                               (86, log.replace("sust01_san_probe.cpp", "foreign.cpp")),
                               (86, log.replace("ABORTING", "")), (86, log + " DEFECT_NOT_CAUGHT")):
                with self.subTest(mode=mode, code=code, text=text), self.assertRaises(RuntimeError):
                    check(mode, code, text)
            with self.assertRaises(RuntimeError):
                check("clean", 0, clean + "\n" + log)

    def test_container_summary_rejects_missing_suites_bad_totals_and_leaks(self):
        check = runner["validate_suite"]
        lines = [f"{name} cases=1 checks=3 failures=0 hash=1234567890abcdef"
                 for name in runner["SUST"]["SUITE_PREFIXES"]]
        lines += ["ALLOC_DETAIL total_allocs=9 total_frees=9 active_count=0 active_bytes=0 "
                  "invalid_deallocs=0 unexpected_cross=0 align_violations=0",
                  "SUST01_CONTAINER_SAN_PASS suites=8 checks=24 failures=0 alloc_balanced=1 "
                  "overall_hash=1234567890abcdef"]
        log = "\n".join(lines)
        check("asan", 0, log)
        for bad in ("\n".join(lines[1:]), log.replace("checks=24", "checks=1"),
                    log.replace("active_bytes=0", "active_bytes=4"), log + "\n" + lines[0],
                    log + "\nERROR: AddressSanitizer: heap-buffer-overflow"):
            with self.subTest(bad=bad), self.assertRaises(RuntimeError):
                check("asan", 0, bad)

    def test_missing_environment_writes_failure_and_refuses_reuse(self):
        with tempfile.TemporaryDirectory() as tmp, mock.patch.dict(os.environ, {"VSCMD_ARG_TGT_ARCH": "x86"}):
            args = ["--output", tmp]
            self.assertEqual(runner["main"](args), 1)
            path = Path(tmp) / "summary.json"
            original = path.read_bytes()
            report = json.loads(original)
            self.assertEqual(report["status"], "FAIL")
            self.assertIn("x64 MSVC", report["error"])
            self.assertFalse(report["commands"])
            with self.assertRaises(SystemExit):
                runner["main"](args)
            self.assertEqual(path.read_bytes(), original)
