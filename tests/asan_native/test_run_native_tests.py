"""Contract unit tests for tests/asan_native/run_native_tests.py (no MSVC build required)."""
from __future__ import annotations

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
runner = runpy.run_path(str(HERE / "run_native_tests.py"))


def _make_clean_output() -> str:
    return "\n".join(
        [
            "DIM_NORMAL checks=10 failures=0 hash=1111111111111111 active_count=0 active_bytes=0",
            "DIM_BOUNDARY checks=8 failures=0 hash=2222222222222222 active_count=0 active_bytes=0",
            "DIM_FAILURE checks=9 failures=0 hash=3333333333333333 active_count=0 active_bytes=0",
            "DIM_RECOVERY checks=7 failures=0 hash=4444444444444444 active_count=0 active_bytes=0",
            "DIM_PERF checks=6 failures=0 alloc_ops=4096 alloc_us=120.50 scene_ops=2048 scene_us=340.25 "
            "vfx_steps=240 vfx_us=85.10 total_us=545.85 checksum=5555555555555555 active_count=0 active_bytes=0",
            "NATIVE_SAN_PROBE_PASS mode=clean dims=5 checks=40 failures=0 leaks=0 crt_leaks=0 "
            "overall_hash=abcdef0123456789",
        ]
    )


def _make_junit_xml(names: tuple[str, ...], failed_name: str | None = None, skipped_name: str | None = None) -> str:
    failures = 1 if failed_name else 0
    skipped = 1 if skipped_name else 0
    rows = []
    for name in names:
        extra = ""
        status = "run"
        if name == failed_name:
            extra = '<failure message="boom"/>'
        elif name == skipped_name:
            extra = "<skipped/>"
            status = "notrun"
        rows.append(f'  <testcase name="{name}" status="{status}" time="0.01">{extra}</testcase>')
    return (
        f'<testsuite name="NovaWinNativeTests" tests="{len(names)}" failures="{failures}" '
        f'errors="0" skipped="{skipped}">\n' + "\n".join(rows) + "\n</testsuite>\n"
    )


def _make_synthetic_pe(
    machine: bytes = b"\x64\x86",
    characteristics: int = 0x0002,
    opt_magic: bytes = b"\x0b\x02",
    tail: bytes = b"",
) -> bytes:
    buf = bytearray(0x80)
    buf[0:2] = b"MZ"
    buf[60:64] = (0x40).to_bytes(4, "little")
    buf[0x40:0x44] = b"PE\0\0"
    buf[0x44:0x46] = machine
    buf[0x40 + 22 : 0x40 + 24] = characteristics.to_bytes(2, "little")
    buf[0x40 + 24 : 0x40 + 26] = opt_magic
    return bytes(buf) + tail


class RunNativeTestsContract(unittest.TestCase):
    def test_zero_pycache_and_bytecode_suppression(self):
        self.assertTrue(sys.dont_write_bytecode)
        self.assertFalse((HERE / "__pycache__").exists(), "tests/asan_native/__pycache__ must not exist")
        src = (HERE / "run_native_tests.py").read_text(encoding="utf-8")
        self.assertIn("sys.dont_write_bytecode = True", src)
        self.assertIn('env["PYTHONDONTWRITEBYTECODE"] = "1"', src)

    def test_stl_purity_passes_for_probe_and_rejects_stl(self):
        res = runner["check_stl_purity"]()
        self.assertEqual(res["violations"], 0)
        self.assertEqual(len(res["files"]), 1)
        with tempfile.TemporaryDirectory() as tmp:
            for bad_src in ("#include <vector>\n", "#include <chrono>\n", "int f() { std::string s; return 0; }\n"):
                p = Path(tmp) / "bad.cpp"
                p.write_text(bad_src, encoding="utf-8")
                with self.subTest(bad_src=bad_src), self.assertRaises(RuntimeError):
                    runner["check_stl_purity"]([p])

    def test_verify_pe_x64_accepts_valid_and_rejects_corrupt_or_wrong_linkage(self):
        verify_pe = runner["verify_pe_x64"]
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            with self.assertRaises(RuntimeError):
                verify_pe(tmp_dir / "missing.exe")

            plain_exe = tmp_dir / "plain.exe"
            plain_exe.write_bytes(_make_synthetic_pe())
            info = verify_pe(plain_exe, expect_asan_dll=False)
            self.assertEqual(info["arch"], "PE32+ x64 (0x8664)")
            self.assertFalse(info["asan_dll_linked"])
            with self.assertRaises(RuntimeError):
                verify_pe(plain_exe, expect_asan_dll=True)

            asan_exe = tmp_dir / "asan.exe"
            asan_exe.write_bytes(_make_synthetic_pe(tail=b"\0clang_rt.asan_dynamic-x86_64.dll\0"))
            info_asan = verify_pe(asan_exe, expect_asan_dll=True)
            self.assertTrue(info_asan["asan_dll_linked"])
            with self.assertRaises(RuntimeError):
                verify_pe(asan_exe, expect_asan_dll=False)

            for name, payload in (
                ("non_mz.exe", b"NOT_A_PE" * 16),
                ("truncated.exe", b"MZ" + b"\0" * 62),
                ("x86.exe", _make_synthetic_pe(machine=b"\x4c\x01", opt_magic=b"\x0b\x01")),
                ("dll_flag.exe", _make_synthetic_pe(characteristics=0x2002)),
            ):
                bad_path = tmp_dir / name
                bad_path.write_bytes(payload)
                with self.subTest(name=name), self.assertRaises(RuntimeError):
                    verify_pe(bad_path)

    def test_clean_probe_parses_five_dimensions_and_rejects_leaks_or_missing_dim(self):
        parse = runner["parse_clean_probe"]
        good = _make_clean_output()
        parsed = parse(good, "Release")
        self.assertEqual(parsed["checks"], 40)
        self.assertEqual(parsed["overall_hash"], "abcdef0123456789")
        self.assertEqual(parsed["perf"]["alloc_ops"], 4096)
        for bad in (
            good.replace("DIM_RECOVERY", "DIM_OTHER"),
            good.replace("failures=0", "failures=1", 1),
            good.replace("active_bytes=0", "active_bytes=16", 1),
            good.replace("leaks=0", "leaks=1"),
            good.replace("crt_leaks=0", "crt_leaks=1"),
            good.replace("checks=40", "checks=39"),
            good.replace("alloc_us=120.50", "alloc_us=-1.00"),
            good.replace("total_us=545.85", "total_us=nan"),
            good.replace("vfx_us=85.10", "vfx_us=inf"),
            good.replace("alloc_ops=4096", "alloc_ops=0"),
            good.replace("overall_hash=abcdef0123456789", "overall_hash=ABCDEF0123456789"),
            good + "\nERROR: AddressSanitizer: heap-buffer-overflow",
            good + "\nERROR: LeakSanitizer: detected memory leaks",
        ):
            with self.subTest(bad=bad), self.assertRaises(RuntimeError):
                parse(bad, "Release")

    def test_negative_probes_require_live_diagnostics_and_nonzero_exit(self):
        validate = runner["validate_negative_probe"]
        with self.assertRaises(ValueError):
            validate("nonexistent_mode", 1, "")
        for mode, kind in runner["ASAN_DEFECTS"].items():
            log = (
                f"==10==ERROR: AddressSanitizer: {kind} on address 0x1\n"
                f"SUMMARY: AddressSanitizer: {kind} native_san_probe.cpp:412 in main\n"
                "==10==ABORTING\n"
            )
            info = validate(mode, 86, log)
            self.assertEqual(info["status"], "LIVE")
            for code, text in (
                (0, log),
                (1, log),
                (86, log.replace(kind, "other-bug")),
                (86, log.replace("native_san_probe.cpp", "other.cpp")),
                (86, log.replace("ABORTING", "")),
                (86, log + "NOVA_DEFECT_NOT_CAUGHT"),
                (86, log + f"==10==ERROR: AddressSanitizer: {kind} on address 0x2\n"),
            ):
                with self.subTest(mode=mode, code=code), self.assertRaises(RuntimeError):
                    validate(mode, code, text)

        self.assertEqual(
            validate("invalid_handle", 87, "NOVA_NATIVE_INVALID_HANDLE_REJECTED rejected=4/4 leaks=0")["status"],
            "LIVE",
        )
        for bad_code, bad_txt in (
            (0, "NOVA_NATIVE_INVALID_HANDLE_REJECTED rejected=4/4 leaks=0"),
            (87, "NOVA_NATIVE_INVALID_HANDLE_REJECTED rejected=3/4 leaks=0"),
            (87, "NOVA_NATIVE_INVALID_HANDLE_REJECTED rejected=4/4 leaks=1"),
        ):
            with self.subTest(bad_code=bad_code, bad_txt=bad_txt), self.assertRaises(RuntimeError):
                validate("invalid_handle", bad_code, bad_txt)

        self.assertEqual(
            validate("leak_nova", 88, "NOVA_NATIVE_LEAK_DETECTED kind=nova_heap active_count=1 active_bytes=256")[
                "status"
            ],
            "LIVE",
        )
        for bad_code, bad_txt in (
            (0, "NOVA_DEFECT_NOT_CAUGHT mode=leak_nova"),
            (88, "NOVA_NATIVE_LEAK_DETECTED kind=nova_heap active_count=0 active_bytes=0"),
        ):
            with self.subTest(bad_code=bad_code, bad_txt=bad_txt), self.assertRaises(RuntimeError):
                validate("leak_nova", bad_code, bad_txt)

        self.assertEqual(
            validate("leak_raw_debug", 89, "NOVA_NATIVE_RAW_LEAK_PROBE allocated=128 crt_diff_detected=1")["status"],
            "LIVE",
        )
        with self.assertRaises(RuntimeError):
            validate("leak_raw_debug", 0, "NOVA_NATIVE_RAW_LEAK_PROBE allocated=128 crt_diff_detected=0")

    def test_junit_validation_rejects_missing_extra_failed_or_skipped(self):
        validate_junit = runner["validate_junit"]
        expected = runner["BASE_CTEST_NAMES"]
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "ctest.xml"
            with self.assertRaises(RuntimeError):
                validate_junit(p, expected)
            p.write_text(_make_junit_xml(expected), encoding="utf-8")
            info = validate_junit(p, expected)
            self.assertEqual(info["tests"], len(expected))

            nested = _make_junit_xml(expected).replace("</testsuite>", '<testsuite name="inner"/></testsuite>')
            bad_count = _make_junit_xml(expected).replace(f'tests="{len(expected)}"', f'tests="{len(expected) + 1}"')
            for bad_xml in (
                _make_junit_xml(expected[:-1]),
                _make_junit_xml((*expected, "extra_test")),
                _make_junit_xml((*expected, expected[0])),
                _make_junit_xml(expected, failed_name=expected[0]),
                _make_junit_xml(expected, skipped_name=expected[0]),
                nested,
                bad_count,
            ):
                p.write_text(bad_xml, encoding="utf-8")
                with self.assertRaises(RuntimeError):
                    validate_junit(p, expected)

    def test_asan_runtime_probe_reports_available_or_blocked_honestly(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "vc"
            out = Path(tmp) / "out"
            root.mkdir()
            out.mkdir()

            def fake_exec(name, cmd, cwd, env):
                return 2, "LINK : fatal error LNK1104: cannot open file 'clang_rt.asan_dynamic_runtime_thunk-x86_64.lib'"

            with mock.patch("shutil.which", return_value="cl.exe"):
                res = runner["probe_asan_runtime"](root, out, dict(os.environ), fake_exec)
            self.assertEqual(res["status"], "BLOCKED")
            self.assertEqual(len(res["missing_files"]), 5)
            self.assertIn("LNK1104", res["probe_diagnostic"])

            # Populate all 5 required files -> AVAILABLE without invoking cl.exe.
            for rel in (
                "bin/Hostx64/x64/clang_rt.asan_dynamic-x86_64.dll",
                "bin/Hostx64/x64/llvm-symbolizer.exe",
                "lib/x64/clang_rt.asan_dynamic-x86_64.lib",
                "lib/x64/clang_rt.asan_dynamic_runtime_thunk-x86_64.lib",
                "lib/x64/vcasan.lib",
            ):
                f = root / rel
                f.parent.mkdir(parents=True, exist_ok=True)
                f.write_bytes(b"stub")

            def should_not_exec(*_args, **_kwargs):
                raise AssertionError("execute_fn must not be called when ASan runtime files are present")

            avail = runner["probe_asan_runtime"](root, out, dict(os.environ), should_not_exec)
            self.assertEqual(avail["status"], "AVAILABLE")
            self.assertEqual(avail["missing_files"], [])
            self.assertEqual(len(avail["files"]), 5)

    def test_rejects_in_tree_nonempty_file_output_bad_configs_and_missing_vcvars(self):
        in_tree = runner["ROOT"] / "tests/asan_native"
        with self.assertRaises(SystemExit):
            runner["main"](["--output", str(in_tree)])
        with tempfile.TemporaryDirectory() as tmp:
            existing = Path(tmp) / "existing.txt"
            existing.write_text("x", encoding="ascii")
            with self.assertRaises(SystemExit):
                runner["main"](["--output", str(existing)])
            with self.assertRaises(SystemExit):
                runner["main"](["--output", tmp])
            for bad_cfg in ("", ",", "Release,InvalidCfg"):
                with self.subTest(bad_cfg=bad_cfg), self.assertRaises(SystemExit):
                    runner["main"](["--output", str(Path(tmp) / "fresh"), "--configs", bad_cfg])

            out_missing = Path(tmp) / "missing_vcvars_out"
            missing_bat = Path(tmp) / "does_not_exist_vcvars64.bat"
            with mock.patch.object(sys, "platform", "win32"), mock.patch.dict(
                os.environ, {"VSCMD_ARG_TGT_ARCH": "x86"}
            ):
                rc = runner["main"](["--output", str(out_missing), "--vcvars", str(missing_bat)])
            self.assertEqual(rc, 1)
            report = json.loads((out_missing / "summary.json").read_text(encoding="utf-8"))
            self.assertEqual(report["status"], "FAIL")
            self.assertIn("missing vcvars64.bat", report["error"])
            self.assertNotEqual(report.get("asan", {}).get("status"), "LIVE")


if __name__ == "__main__":
    unittest.main()
