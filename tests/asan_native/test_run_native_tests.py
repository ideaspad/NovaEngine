"""Contract unit tests for tests/asan_native/run_native_tests.py (no MSVC build required)."""
from __future__ import annotations

import os
from pathlib import Path
import runpy
import tempfile
import unittest
from unittest import mock

runner = runpy.run_path(str(Path(__file__).with_name("run_native_tests.py")))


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


class RunNativeTestsContract(unittest.TestCase):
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
            good + "\nERROR: AddressSanitizer: heap-buffer-overflow",
        ):
            with self.subTest(bad=bad), self.assertRaises(RuntimeError):
                parse(bad, "Release")

    def test_negative_probes_require_live_diagnostics_and_nonzero_exit(self):
        validate = runner["validate_negative_probe"]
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
            ):
                with self.subTest(mode=mode, code=code), self.assertRaises(RuntimeError):
                    validate(mode, code, text)

        self.assertEqual(
            validate("invalid_handle", 87, "NOVA_NATIVE_INVALID_HANDLE_REJECTED rejected=4/4 leaks=0")["status"],
            "LIVE",
        )
        with self.assertRaises(RuntimeError):
            validate("invalid_handle", 0, "NOVA_NATIVE_INVALID_HANDLE_REJECTED rejected=4/4 leaks=0")

        self.assertEqual(
            validate("leak_nova", 88, "NOVA_NATIVE_LEAK_DETECTED kind=nova_heap active_count=1 active_bytes=256")[
                "status"
            ],
            "LIVE",
        )
        with self.assertRaises(RuntimeError):
            validate("leak_nova", 0, "NOVA_DEFECT_NOT_CAUGHT mode=leak_nova")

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
            p.write_text(_make_junit_xml(expected), encoding="utf-8")
            info = validate_junit(p, expected)
            self.assertEqual(info["tests"], len(expected))

            for bad_xml in (
                _make_junit_xml(expected[:-1]),
                _make_junit_xml((*expected, "extra_test")),
                _make_junit_xml(expected, failed_name=expected[0]),
                _make_junit_xml(expected, skipped_name=expected[0]),
            ):
                p.write_text(bad_xml, encoding="utf-8")
                with self.assertRaises(RuntimeError):
                    validate_junit(p, expected)

    def test_missing_asan_runtime_reports_blocked_honestly(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "empty_vc"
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

    def test_rejects_in_tree_and_nonempty_output(self):
        in_tree = runner["ROOT"] / "tests/asan_native"
        with self.assertRaises(SystemExit):
            runner["main"](["--output", str(in_tree)])
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / "existing.txt").write_text("x", encoding="ascii")
            with self.assertRaises(SystemExit):
                runner["main"](["--output", tmp])


if __name__ == "__main__":
    unittest.main()
