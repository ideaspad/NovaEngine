"""Offline unit tests for TASK-001-01 script probe accounting, audits, and hardening."""
from __future__ import annotations

import os
import sys

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

import ast
import math
from pathlib import Path
import re
import subprocess
import tempfile
import unittest
from unittest import mock

SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parents[1]
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import run as script_run  # noqa: E402


def _make_valid_layout(ptr_size: int = 8) -> dict:
    return {
        "structSize": 48,
        "structAlign": 8,
        "pointerSize": ptr_size,
        "fieldCount": 10,
        "offsets": list(script_run.EXPECTED_OFFSETS),
        "checks": {
            "valid": 0,
            "misalignedWorldKey": -10,
            "truncatedSize": -10,
            "loweredAlign": -10,
        },
    }


def _make_valid_neg(is_interpreter: bool = True) -> dict:
    pol = -12 if is_interpreter else -50
    before = {
        "tick": 2, "score": 30, "x": 408, "y": 640,
        "actionSeq": 3, "events": 1, "eventCount": 3, "lastEventScore": 30,
    }
    after = {
        "tick": 3, "score": 40, "x": 424, "y": 640,
        "actionSeq": 4, "events": 1, "eventCount": 4, "lastEventScore": 40,
    }
    return {
        "missingBinding": -40,
        "policy": {"globalVar": pol, "initFn": pol, "unsafeBlock": pol},
        "resetRc": 0,
        "step1Rc": 0,
        "knownProgramRc": 0,
        "unknownProgramRc": -30,
        "afterUnknownStepRc": 0,
        "beforePanic": dict(before),
        "panicRc": -20,
        "afterPanic": dict(before),
        "nextAfterPanicRc": 0,
        "afterRecovery": dict(after),
        "shutdownRc": 0,
    }


class ScriptProbeAccountingTests(unittest.TestCase):
    def test_account_tier_deliverables_computes_exact_deltas(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            wasm = root / "tier.wasm"
            wasm_br = root / "tier.wasm.br"
            js = root / "tier.js"
            js_br = root / "tier.js.br"
            wasm.write_bytes(b"w" * 1000)
            wasm_br.write_bytes(b"b" * 400)
            js.write_bytes(b"j" * 250)
            js_br.write_bytes(b"g" * 100)

            res = script_run.account_tier_deliverables(
                "unit_tier", {"wasm": wasm, "js": js}, baseline_raw=578, baseline_br=351
            )
            self.assertEqual(res["totalRawBytes"], 1250)
            self.assertEqual(res["totalBrotliBytes"], 500)
            self.assertEqual(res["deltaWasmOnlyVsCommonShell"], {"rawBytes": 422, "brotliBytes": 49})
            self.assertEqual(res["deltaTotalWithGlueVsCommonShell"], {"rawBytes": 672, "brotliBytes": 149})
            self.assertTrue(res["withinReferenceWasm1_2MB"])

    def test_missing_glue_triggers_manifest_failure(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            wasm = root / "tier.wasm"
            wasm_br = root / "tier.wasm.br"
            wasm.write_bytes(b"w" * 1000)
            wasm_br.write_bytes(b"b" * 400)

            with self.assertRaisesRegex(ValueError, "missing required deliverable 'js'"):
                script_run.account_tier_deliverables("bad", {"wasm": wasm}, 578, 351)

            with self.assertRaisesRegex(ValueError, "missing or empty deliverable"):
                script_run.account_tier_deliverables(
                    "bad2", {"wasm": wasm, "js": root / "missing.js"}, 578, 351
                )

            neg = script_run.verify_missing_glue_rejected(wasm, 578, 351)
            self.assertIn("missing required deliverable 'js'", neg["rejectedOmittedKey"])
            self.assertIn("missing or empty deliverable", neg["rejectedMissingFile"])

    def test_account_tier_deliverables_rejects_empty_and_bad_baselines(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            wasm = root / "tier.wasm"
            wasm_br = root / "tier.wasm.br"
            js = root / "tier.js"
            js_br = root / "tier.js.br"
            wasm.write_bytes(b"w" * 10)
            wasm_br.write_bytes(b"b" * 5)
            js.write_bytes(b"")
            js_br.write_bytes(b"g" * 5)

            with self.assertRaisesRegex(ValueError, "missing or empty deliverable"):
                script_run.account_tier_deliverables("empty_js", {"wasm": wasm, "js": js}, 1, 1)

            js.write_bytes(b"j" * 10)
            js_br.write_bytes(b"")
            with self.assertRaisesRegex(ValueError, "missing or empty Brotli"):
                script_run.account_tier_deliverables("empty_br", {"wasm": wasm, "js": js}, 1, 1)

            js_br.write_bytes(b"g" * 5)
            for bad_raw, bad_br in ((-1, 1), (1, -1), (True, 1), (1, False)):
                with self.assertRaisesRegex(ValueError, "non-negative integers"):
                    script_run.account_tier_deliverables("bad_base", {"wasm": wasm, "js": js}, bad_raw, bad_br)

    def test_nano_header_shadow_audit_rejects_full_header_leak(self):
        with tempfile.TemporaryDirectory() as tmp:
            dep = Path(tmp) / "bridge.d"
            dep.write_text(
                "bridge.o: bridge.cpp /deps/nano/include/daScript/simulate/simulate.h "
                "/deps/nano/include/daScript/das_config.h\n",
                encoding="utf-8",
            )
            ok = script_run.verify_depfile_nano_shadow(dep)
            self.assertTrue(ok["nanoSimulateHeaderSelected"])

            dep_bad = Path(tmp) / "bad.d"
            dep_bad.write_text(
                "bridge.o: bridge.cpp /deps/include/daScript/simulate/simulate.h "
                "/deps/nano/include/daScript/das_config.h\n",
                encoding="utf-8",
            )
            with self.assertRaisesRegex(ValueError, "Nano header shadow audit failed"):
                script_run.verify_depfile_nano_shadow(dep_bad)

            dep_top = Path(tmp) / "top.d"
            dep_top.write_text(
                "bridge.o: bridge.cpp /deps/nano/include/daScript/simulate/simulate.h "
                "/deps/nano/include/daScript/das_config.h /deps/include/DaScript/DaScript.h\n",
                encoding="utf-8",
            )
            with self.assertRaisesRegex(ValueError, "Nano header shadow audit failed"):
                script_run.verify_depfile_nano_shadow(dep_top)

            with self.assertRaisesRegex(ValueError, "empty depfile"):
                script_run.verify_depfile_nano_shadow("   \n")

    def test_public_header_audit_rejects_dascript_leak(self):
        with tempfile.TemporaryDirectory() as tmp:
            dep_ok = Path(tmp) / "ok.d"
            dep_ok.write_text("pub.o: public_header_check.cpp host_state.hpp script_bridge.hpp\n", encoding="utf-8")
            self.assertFalse(script_run.verify_depfile_public_header(dep_ok)["leaksDaScript"])

            dep_bad = Path(tmp) / "bad.d"
            dep_bad.write_text(
                "pub.o: public_header_check.cpp host_state.hpp script_bridge.hpp daScript/daScript.h\n",
                encoding="utf-8",
            )
            with self.assertRaisesRegex(ValueError, "leaked daScript"):
                script_run.verify_depfile_public_header(dep_bad)

            dep_gen = Path(tmp) / "gen.d"
            dep_gen.write_text(
                "pub.o: public_header_check.cpp host_state.hpp script_bridge.hpp host_a_nano.das.h\n",
                encoding="utf-8",
            )
            with self.assertRaisesRegex(ValueError, "leaked daScript"):
                script_run.verify_depfile_public_header(dep_gen)

            with self.assertRaisesRegex(ValueError, "empty"):
                script_run.verify_depfile_public_header("")

            with self.assertRaisesRegex(ValueError, "missing expected public headers"):
                script_run.verify_depfile_public_header("pub.o: public_header_check.cpp\n")

    def test_link_map_audit_detects_compiler_symbols_in_nano(self):
        with tempfile.TemporaryDirectory() as tmp:
            clean_map = Path(tmp) / "nano.map"
            clean_map.write_text("0x00001000 nova_step\n0x00001040 ctx_host_a_nano::Standalone\n", encoding="utf-8")
            res = script_run.audit_link_map(clean_map, expect_compiler_absent=True)
            self.assertEqual(res["matchedCompilerSymbols"], [])

            polluted_map = Path(tmp) / "polluted.map"
            polluted_map.write_text("0x00001000 das2_yyparse\n0x00002000 compileDaScript\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "unexpectedly contains compiler symbols"):
                script_run.audit_link_map(polluted_map, expect_compiler_absent=True)

            interp_ok = script_run.audit_link_map(polluted_map, expect_compiler_absent=False)
            self.assertEqual(interp_ok["matchedCompilerSymbols"], ["das2_yyparse", "compileDaScript"])

            with self.assertRaisesRegex(ValueError, "missing expected compiler symbols"):
                script_run.audit_link_map(clean_map, expect_compiler_absent=False)

            empty_map = Path(tmp) / "empty.map"
            empty_map.write_bytes(b"")
            with self.assertRaisesRegex(ValueError, "missing or empty"):
                script_run.audit_link_map(empty_map, expect_compiler_absent=True)


class ScriptProbeCommonChecksTests(unittest.TestCase):
    def test_assert_common_checks_accepts_valid_and_rejects_empty_policy(self):
        script_run.assert_common_checks(
            "native_interp", _make_valid_layout(8), _make_valid_neg(True), expected_ptr_size=8, is_interpreter=True
        )
        script_run.assert_common_checks(
            "wasm_nano", _make_valid_layout(4), _make_valid_neg(False), expected_ptr_size=4, is_interpreter=False
        )

        bad_neg = _make_valid_neg(True)
        bad_neg["policy"] = {}
        with self.assertRaisesRegex(ValueError, "missing required keys"):
            script_run.assert_common_checks("bad_pol", _make_valid_layout(8), bad_neg, 8, True)

        mutated_neg = _make_valid_neg(True)
        mutated_neg["afterPanic"]["score"] = 999
        with self.assertRaisesRegex(ValueError, "state mutated on panic"):
            script_run.assert_common_checks("bad_panic", _make_valid_layout(8), mutated_neg, 8, True)

        with self.assertRaisesRegex(ValueError, "expected_ptr_size"):
            script_run.assert_common_checks("bad_ptr", _make_valid_layout(8), _make_valid_neg(True), 16, True)


class ScriptProbeStrictJsonTests(unittest.TestCase):
    def test_strict_json_dumps_rejects_nan_and_infinity(self):
        self.assertEqual(script_run.strict_json_dumps({"a": 1}, indent=None), '{"a": 1}')
        for bad in (math.nan, math.inf, -math.inf):
            with self.assertRaises(ValueError):
                script_run.strict_json_dumps({"v": bad})

    def test_strict_json_loads_rejects_constants_duplicates_bom_and_nul(self):
        self.assertEqual(script_run.strict_json_loads('{"x": 1.5}'), {"x": 1.5})
        for payload in (
            '{"x": NaN}',
            '{"x": Infinity}',
            '{"x": -Infinity}',
            '{"x": 1e500}',
            '{"x": -1e500}',
            '{"a": 1, "a": 2}',
        ):
            with self.assertRaises(ValueError):
                script_run.strict_json_loads(payload)
        with self.assertRaisesRegex(ValueError, "BOM"):
            script_run.strict_json_loads("\ufeff{}")
        with self.assertRaisesRegex(ValueError, "BOM"):
            script_run.strict_json_loads(b"\xef\xbb\xbf{}")
        with self.assertRaisesRegex(ValueError, "NUL"):
            script_run.strict_json_loads('{"a": "\x00"}')
        with self.assertRaisesRegex(ValueError, "NUL"):
            script_run.strict_json_loads(b'{"a": "\x00"}')
        with self.assertRaises(TypeError):
            script_run.strict_json_loads(123)


class ScriptProbeSubprocessTests(unittest.TestCase):
    def test_timeout_and_command_validation(self):
        self.assertEqual(script_run._validate_timeout(30), 30.0)
        for bad_timeout in (None, 0, -5, True, False, math.nan, math.inf, "10"):
            with self.assertRaises(ValueError):
                script_run._validate_timeout(bad_timeout)

        for bad_cmd in ([], "echo hi", ["   "], ["ok", "bad\x00arg"]):
            with self.assertRaises(ValueError):
                script_run._validate_cmd(bad_cmd)

    def test_execute_uses_shell_false_and_dont_write_bytecode(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            log_path = root / "cmd.log"
            fake_proc = subprocess.CompletedProcess(args=["python"], returncode=0, stdout="ok\n", stderr="")
            with mock.patch("subprocess.run", return_value=fake_proc) as mocked_run:
                out = script_run.execute(root, log_path, sys.executable, "-c", "print('ok')", timeout=15)
            self.assertEqual(out, "ok\n")
            mocked_run.assert_called_once()
            kwargs = mocked_run.call_args.kwargs
            self.assertIs(kwargs["shell"], False)
            self.assertEqual(kwargs["timeout"], 15.0)
            self.assertEqual(kwargs["env"]["PYTHONDONTWRITEBYTECODE"], "1")

            real_out = script_run.execute(
                root,
                log_path,
                sys.executable,
                "-c",
                "import os; print(os.environ.get('PYTHONDONTWRITEBYTECODE', ''))",
                timeout=30,
            )
            self.assertEqual(real_out.strip(), "1")

    def test_wrap_command_handles_windows_batch_files(self):
        if os.name == "nt":
            self.assertEqual(script_run.wrap_command(["C:\\sdk\\emcmake.bat", "cmake"]), ["cmd", "/c", "C:\\sdk\\emcmake.bat", "cmake"])
        self.assertEqual(script_run.wrap_command(["cmake", "--version"]), ["cmake", "--version"])


class ScriptProbeOutputContainmentTests(unittest.TestCase):
    def test_validate_output_dir_accepts_out_of_repo_and_rejects_in_repo_and_ancestors(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "evidence"
            validated = script_run.validate_output_dir(out, repo_root=REPO_ROOT)
            self.assertEqual(validated, out.resolve())

            for bad in (
                REPO_ROOT,
                SCRIPT_DIR,
                SCRIPT_DIR / "nested",
                REPO_ROOT.parent,
                Path(REPO_ROOT.anchor),
                "",
                "   ",
                "bad\x00path",
                "\\\\?\\C:\\temp\\out",
                "\\\\127.0.0.1\\f$\\NovaEngine\\probes\\script\\out",
                "//127.0.0.1/c$/temp/out",
                "\\/127.0.0.1/c$/temp/out",
                "/\\127.0.0.1\\c$\\temp\\out",
                "C:relative_drive",
                str(Path(tmp) / "stream:ads"),
            ):
                with self.assertRaises(ValueError, msg=f"expected rejection for {bad!r}"):
                    script_run.validate_output_dir(bad, repo_root=REPO_ROOT)

            regular_file = Path(tmp) / "not_a_dir.txt"
            regular_file.write_text("x", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "not a directory"):
                script_run.validate_output_dir(regular_file, repo_root=REPO_ROOT)
            with self.assertRaisesRegex(ValueError, "not a directory"):
                script_run.validate_output_dir(regular_file / "child", repo_root=REPO_ROOT)

    def test_validate_output_dir_rejects_ntfs_junction_and_symlink(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            real_target = root / "real_target"
            real_target.mkdir()
            if os.name == "nt":
                junction_out = root / "junction_out"
                junction_repo = root / "junction_repo"
                proc1 = subprocess.run(
                    ["cmd", "/c", "mklink", "/J", str(junction_out), str(real_target)],
                    capture_output=True,
                    text=True,
                    shell=False,
                    timeout=30,
                )
                proc2 = subprocess.run(
                    ["cmd", "/c", "mklink", "/J", str(junction_repo), str(REPO_ROOT)],
                    capture_output=True,
                    text=True,
                    shell=False,
                    timeout=30,
                )
                try:
                    self.assertEqual(proc1.returncode, 0, proc1.stderr)
                    self.assertEqual(proc2.returncode, 0, proc2.stderr)
                    existing_sub = real_target / "existing_sub"
                    existing_sub.mkdir()
                    with self.assertRaisesRegex(ValueError, "junction"):
                        script_run.validate_output_dir(junction_out, repo_root=REPO_ROOT)
                    with self.assertRaisesRegex(ValueError, "junction"):
                        script_run.validate_output_dir(junction_out / "sub", repo_root=REPO_ROOT)
                    with self.assertRaisesRegex(ValueError, "junction"):
                        script_run.validate_output_dir(junction_out / "existing_sub" / "out", repo_root=REPO_ROOT)
                    with self.assertRaisesRegex(ValueError, "junction"):
                        script_run.validate_output_dir(junction_repo / "sub", repo_root=REPO_ROOT)
                finally:
                    if junction_out.exists() or script_run._is_reparse_point(junction_out):
                        os.rmdir(junction_out)
                    if junction_repo.exists() or script_run._is_reparse_point(junction_repo):
                        os.rmdir(junction_repo)
            else:
                link_out = root / "link_out"
                link_out.symlink_to(real_target, target_is_directory=True)
                with self.assertRaisesRegex(ValueError, "symlink"):
                    script_run.validate_output_dir(link_out, repo_root=REPO_ROOT)

    def test_ensure_within_dir_blocks_escape(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp) / "out"
            base.mkdir()
            inside = script_run.ensure_within_dir(base, base / "manifest.json")
            self.assertEqual(inside, (base / "manifest.json").resolve())
            with self.assertRaisesRegex(ValueError, "escapes output directory"):
                script_run.ensure_within_dir(base, base / ".." / "escaped.json")

    def test_cli_main_rejects_in_repo_output_without_creating_it(self):
        bad_out = SCRIPT_DIR / "_should_not_be_created"
        self.assertFalse(bad_out.exists())
        with self.assertRaises(SystemExit):
            script_run.main(["--output", str(bad_out)])
        self.assertFalse(bad_out.exists())


class ScriptProbeSourceHygieneTests(unittest.TestCase):
    def test_public_headers_have_zero_stl_containers_and_zero_dascript_includes(self):
        forbidden_stl = re.compile(
            r"#\s*include\s*<\s*(vector|string|string_view|map|unordered_map|set|unordered_set|"
            r"list|deque|memory|functional|iostream|sstream|fstream|algorithm|regex|tuple|optional|variant)\s*>"
        )
        forbidden_das = re.compile(r'#\s*include\s*[<"][^>"]*dascript', re.IGNORECASE)
        for name in ("host_state.hpp", "script_bridge.hpp", "mingw_aligned_alloc.hpp", "public_header_check.cpp"):
            text = (SCRIPT_DIR / name).read_text(encoding="utf-8")
            self.assertIsNone(forbidden_stl.search(text), f"{name} must not include STL containers")
            self.assertIsNone(forbidden_das.search(text), f"{name} must not include daScript headers")

    def test_python_scripts_suppress_bytecode_and_forbid_shell_true(self):
        for name in ("run.py", "test_script_probe.py"):
            text = (SCRIPT_DIR / name).read_text(encoding="utf-8")
            self.assertIn("sys.dont_write_bytecode = True", text)
            self.assertIn('os.environ["PYTHONDONTWRITEBYTECODE"] = "1"', text)
            tree = ast.parse(text, filename=name)
            for node in ast.walk(tree):
                if isinstance(node, ast.Call):
                    for kw in node.keywords:
                        if kw.arg == "shell" and isinstance(kw.value, ast.Constant) and kw.value.value is True:
                            self.fail(f"{name} uses shell=True")


if __name__ == "__main__":
    unittest.main()
