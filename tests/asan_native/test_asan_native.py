"""Runner contract tests. No Windows SDK or intentionally crashing process required."""
import sys

sys.dont_write_bytecode = True

import json
import os
from pathlib import Path
import runpy
import tempfile
import unittest
from unittest import mock


HERE = Path(__file__).resolve().parent
runner = runpy.run_path(str(HERE / "verify.py"))


class NativeAsanTests(unittest.TestCase):
    def test_zero_pycache_and_bytecode_disabled(self):
        self.assertTrue(sys.dont_write_bytecode)
        self.assertFalse((HERE / "__pycache__").exists(), "tests/asan_native/__pycache__ must not exist")

    def test_probe_requires_expected_defect_exit_source_and_complete_log(self):
        check = runner["validate_probe"]
        clean = "SUST01_SAN_PROBE mode=clean ok=1 leaks=0"
        check("clean", 0, clean)
        for bad_code, bad_text in ((1, clean), (0, ""), (0, clean + "\nextra"), (0, clean.replace("leaks=0", "leaks=1"))):
            with self.subTest(bad_code=bad_code, bad_text=bad_text), self.assertRaises(RuntimeError):
                check("clean", bad_code, bad_text)
        with self.assertRaises(KeyError):
            check("unknown_mode", 86, "")
        for mode, kind in runner["DEFECTS"].items():
            log = (f"==1==ERROR: AddressSanitizer: {kind} on address 0x1\n"
                   f"SUMMARY: AddressSanitizer: {kind} sust01_san_probe.cpp:40\n==1==ABORTING")
            check(mode, 86, log)
            for code, text in ((0, log), (1, log), (86, clean), (86, log.replace(kind, "wrong")),
                               (86, log.replace("sust01_san_probe.cpp", "foreign.cpp")),
                               (86, log.replace("ABORTING", "")), (86, log + " DEFECT_NOT_CAUGHT"),
                               (86, log + f"\n==1==ERROR: AddressSanitizer: {kind} on address 0x2")):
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
        with self.assertRaises(RuntimeError):
            check("asan", 1, log)
        reordered = "\n".join([lines[1], lines[0], *lines[2:]])
        for bad in ("\n".join(lines[1:]), reordered, log.replace("checks=24", "checks=1"),
                    log.replace("cases=1", "cases=0", 1), log.replace("checks=3", "checks=0", 1),
                    log.replace("overall_hash=1234567890abcdef", "overall_hash=12345"),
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

    def test_rejects_in_tree_nonempty_and_file_outputs(self):
        with self.assertRaises(SystemExit) as cm:
            runner["main"](["--output", str(HERE)])
        self.assertNotEqual(cm.exception.code, 0)

        with tempfile.TemporaryDirectory() as tmp:
            existing_file = Path(tmp) / "marker.txt"
            existing_file.write_text("keep", encoding="ascii")
            with self.assertRaises(SystemExit):
                runner["main"](["--output", str(existing_file)])
            with self.assertRaises(SystemExit):
                runner["main"](["--output", tmp])
            self.assertEqual(existing_file.read_text(encoding="ascii"), "keep")

    def test_missing_asan_component_and_foreign_cl_fail_deterministically(self):
        with tempfile.TemporaryDirectory() as tmp:
            vc_dir = Path(tmp) / "vc"
            cl_in_vc = vc_dir / "bin" / "Hostx64" / "x64" / "cl.exe"
            cl_in_vc.parent.mkdir(parents=True)
            cl_in_vc.write_bytes(b"MZ")
            foreign_cl = Path(tmp) / "foreign" / "cl.exe"
            foreign_cl.parent.mkdir(parents=True)
            foreign_cl.write_bytes(b"MZ")

            env_patch = {"VSCMD_ARG_TGT_ARCH": "x64", "VCToolsInstallDir": str(vc_dir)}
            out_foreign = Path(tmp) / "out_foreign"
            with mock.patch.object(sys, "platform", "win32"), mock.patch.dict(os.environ, env_patch), \
                    mock.patch("shutil.which", return_value=str(foreign_cl)):
                self.assertEqual(runner["main"](["--output", str(out_foreign)]), 1)
            rep_foreign = json.loads((out_foreign / "summary.json").read_text(encoding="utf-8"))
            self.assertEqual(rep_foreign["status"], "FAIL")
            self.assertIn("outside VCToolsInstallDir", rep_foreign["error"])
            self.assertFalse(rep_foreign["commands"])

            out_missing = Path(tmp) / "out_missing"
            with mock.patch.object(sys, "platform", "win32"), mock.patch.dict(os.environ, env_patch), \
                    mock.patch("shutil.which", return_value=str(cl_in_vc)):
                self.assertEqual(runner["main"](["--output", str(out_missing)]), 1)
            rep_missing = json.loads((out_missing / "summary.json").read_text(encoding="utf-8"))
            self.assertEqual(rep_missing["status"], "FAIL")
            self.assertIn("missing x64 ASan component", rep_missing["error"])
            self.assertFalse(rep_missing["commands"])


if __name__ == "__main__":
    unittest.main()
