"""Offline unit tests for TASK-001-08 restore probe envelope, mutations, audits, and accounting."""
import os
import sys

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

import copy
import math
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import unittest
from unittest import mock

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import run as restore_run  # noqa: E402


def make_synthetic_envelope(
    payload: bytes = b"synthetic-ast-payload-1234567890" * 4,
    *,
    magic: bytes = restore_run.ENVELOPE_MAGIC,
    env_ver: int = 1,
    ser_ver: int = 332,
    ptr_size: int = 4,
    flags: int = 2,
    layout_digest: int = 0x1122334455667788,
    binding_digest: int = 0xAABBCCDDEEFF0011,
    payload_fnv64: int | None = None,
    payload_size: int | None = None,
    reserved0: int = 0,
    mod_semantic_hash: int = 0xCAFEBABE12345678,
) -> bytes:
    header = struct.pack(
        "<8sIIIIQQQIIQ",
        magic,
        env_ver,
        ser_ver,
        ptr_size,
        flags,
        layout_digest,
        binding_digest,
        restore_run.fnv1a_64(payload) if payload_fnv64 is None else payload_fnv64,
        len(payload) if payload_size is None else payload_size,
        reserved0,
        mod_semantic_hash,
    )
    return header + payload


def make_valid_restore_report(ptr_size: int = 4) -> dict:
    before_panic = {
        "tick": 2,
        "score": 30,
        "x": 408,
        "y": 640,
        "actionSeq": 3,
        "events": 1,
        "eventCount": 3,
        "lastEventScore": 30,
    }
    after_panic = {
        "tick": 3,
        "score": 40,
        "x": 424,
        "y": 640,
        "actionSeq": 4,
        "events": 1,
        "eventCount": 4,
        "lastEventScore": 40,
    }
    return {
        "layout": {
            "structSize": 48,
            "structAlign": 8,
            "pointerSize": ptr_size,
            "fieldCount": 10,
            "offsets": list(restore_run.EXPECTED_OFFSETS),
        },
        "provenance": {
            "compilerEntryCount": 0,
            "sourceReadCount": 0,
            "dasSerializerVersion": 332,
            "bindingDigest": "0x1122334455667788",
        },
        "negativeTests": {
            "badMagic": -60,
            "truncatedHeader": -66,
            "truncatedPayload": -66,
            "flippedPayload": -66,
            "corruptInnerStream": -67,
            "mismatchedBindingDigest": -65,
            "mismatchedLayoutDigest": -64,
            "mismatchedSerializerVersion": -62,
            "alteredModuleSemanticHash": -67,
            "crossTargetStrictRejected": -63,
            "missingBinding": -40,
        },
        "validLoadRc": 0,
        "firstStepState": {
            "resetRc": 0,
            "stepRc": 0,
            "tick": 1,
            "score": 10,
            "x": 376,
            "y": 640,
            "actionSeq": 1,
            "events": 1,
            "eventCount": 1,
            "lastEventTick": 1,
            "lastEventScore": 10,
            "lastEventX": 376,
            "lastEventWorldKey": restore_run.EXPECTED_WORLD_KEY_HEX,
            "lastEventEntityHandle": restore_run.EXPECTED_ENTITY_HANDLE_HEX,
        },
        "activeAfterRejectState": {
            "rejectRc": -65,
            "nextStepRc": 0,
            "tick": 2,
            "score": 20,
            "x": 392,
            "eventCount": 2,
            "lastEventScore": 20,
        },
        "panicRecovery": {
            "resetRc": 0,
            "step1Rc": 0,
            "step2Rc": 0,
            "beforePanic": before_panic,
            "panicRc": -20,
            "afterPanic": dict(before_panic),
            "nextAfterPanicRc": 0,
            "afterRecovery": after_panic,
        },
        "shutdownRc": 0,
    }


class RestoreProbeUnitTests(unittest.TestCase):
    def test_bytecode_disabled_at_import(self):
        self.assertTrue(sys.dont_write_bytecode)
        self.assertEqual(os.environ.get("PYTHONDONTWRITEBYTECODE"), "1")

    def test_parse_valid_envelope_header(self):
        blob = make_synthetic_envelope()
        parsed = restore_run.parse_envelope_header(blob)
        self.assertEqual(parsed["magic"], "NVPROG01")
        self.assertEqual(parsed["envelopeVersion"], 1)
        self.assertEqual(parsed["dasSerializerVersion"], 332)
        self.assertEqual(parsed["targetPointerSize"], 4)
        self.assertEqual(parsed["flags"], 2)
        self.assertEqual(parsed["payloadSize"], len(blob) - 64)
        self.assertEqual(parsed["envelopeBytes"], len(blob))

    def test_corrupted_envelopes_rejected(self):
        blob = make_synthetic_envelope()
        muts = restore_run.make_mutated_envelopes(blob)

        with self.assertRaisesRegex(ValueError, "Invalid envelope magic"):
            restore_run.parse_envelope_header(muts["badMagic"])
        with self.assertRaisesRegex(ValueError, "Envelope shorter than 64"):
            restore_run.parse_envelope_header(muts["truncatedHeader"])
        with self.assertRaisesRegex(ValueError, "payload length mismatch"):
            restore_run.parse_envelope_header(muts["truncatedPayload"])
        with self.assertRaisesRegex(ValueError, "checksum mismatch"):
            restore_run.parse_envelope_header(muts["flippedPayload"])
        with self.assertRaisesRegex(ValueError, "Unsupported envelope version"):
            restore_run.parse_envelope_header(muts["badEnvelopeVersion"])
        with self.assertRaisesRegex(ValueError, "Invalid target pointer size"):
            restore_run.parse_envelope_header(muts["badPointerSize"])
        with self.assertRaisesRegex(ValueError, "Invalid envelope flags"):
            restore_run.parse_envelope_header(muts["badFlags"])
        with self.assertRaisesRegex(ValueError, "Non-zero reserved header field"):
            restore_run.parse_envelope_header(muts["nonZeroReserved0"])
        with self.assertRaisesRegex(ValueError, "payload length mismatch"):
            restore_run.parse_envelope_header(muts["trailingGarbage"])
        with self.assertRaisesRegex(ValueError, "Invalid envelope payload size"):
            restore_run.parse_envelope_header(muts["zeroPayloadSize"])
        with self.assertRaisesRegex(ValueError, "Invalid envelope payload size"):
            restore_run.parse_envelope_header(muts["oversizedPayloadSize"])

        # Inner stream corruption intentionally keeps a valid envelope checksum so it reaches AstSerializer.
        inner = restore_run.parse_envelope_header(muts["corruptInnerStream"])
        self.assertEqual(inner["payloadSize"], len(blob) - 64)

    def test_envelope_header_adversarial_edge_cases(self):
        with self.assertRaises(TypeError):
            restore_run.parse_envelope_header("not-bytes")
        for short_len in (0, 1, 63):
            with self.assertRaisesRegex(ValueError, "Envelope shorter than 64"):
                restore_run.parse_envelope_header(b"N" * short_len)
        with self.assertRaisesRegex(ValueError, "Invalid serializer version"):
            restore_run.parse_envelope_header(make_synthetic_envelope(ser_ver=0))
        with self.assertRaisesRegex(ValueError, "Invalid zero layoutDigest"):
            restore_run.parse_envelope_header(make_synthetic_envelope(layout_digest=0))
        with self.assertRaisesRegex(ValueError, "Invalid zero bindingDigest"):
            restore_run.parse_envelope_header(make_synthetic_envelope(binding_digest=0))
        with self.assertRaisesRegex(ValueError, "Invalid envelope flags"):
            restore_run.parse_envelope_header(make_synthetic_envelope(flags=3))
        with self.assertRaisesRegex(ValueError, "Envelope shorter than 64"):
            restore_run.make_mutated_envelopes(b"short")

        # 1-byte minimal payload must validate and mutate safely.
        tiny = make_synthetic_envelope(payload=b"Z", ptr_size=8, flags=0)
        parsed = restore_run.parse_envelope_header(tiny)
        self.assertEqual(parsed["payloadSize"], 1)
        tiny_muts = restore_run.make_mutated_envelopes(tiny)
        self.assertEqual(len(tiny_muts["truncatedPayload"]), 64)

    def test_link_map_audit_detects_frontend_symbols(self):
        with tempfile.TemporaryDirectory() as tmp:
            clean = Path(tmp) / "isolated.map"
            clean.write_text("0x1000 nova_restore_load\n0x2000 das::AstSerializer::serializeScript\n", encoding="utf-8")
            res = restore_run.audit_link_map(clean, expect_frontend_absent=True)
            self.assertEqual(res["frontendSymbolCount"], 0)
            self.assertTrue(res["hasAstSerializer"])

            polluted = Path(tmp) / "polluted.map"
            polluted.write_text("0x1000 das2_yyparse\n0x2000 compileDaScript\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "unexpectedly contains frontend symbols"):
                restore_run.audit_link_map(polluted, expect_frontend_absent=True)

            empty_map = Path(tmp) / "empty.map"
            empty_map.write_text("", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "missing or empty"):
                restore_run.audit_link_map(empty_map, expect_frontend_absent=True)

            with self.assertRaisesRegex(ValueError, "missing or empty"):
                restore_run.audit_link_map(Path(tmp) / "missing.map", expect_frontend_absent=True)

    def test_public_header_depfile_audit(self):
        clean_dep = "pub.o: restore_envelope.hpp restore_bridge.hpp /usr/include/stdint.h /usr/include/string.h"
        res = restore_run.verify_depfile_public_header(clean_dep)
        self.assertFalse(res["leaksDaScript"])
        self.assertFalse(res["leaksForbiddenStl"])

        with self.assertRaisesRegex(ValueError, "leaked daScript"):
            restore_run.verify_depfile_public_header("pub.o: include/daScript/ast/ast_serializer.h")
        with self.assertRaisesRegex(ValueError, "empty"):
            restore_run.verify_depfile_public_header("   \n")
        for stl_path in (
            r"pub.obj: C:\Program Files\MSVC\include\vector",
            "pub.o: /usr/include/c++/13/string",
            "pub.o: /emsdk/system/lib/libcxx/include/iostream",
            "pub.o: /usr/include/c++/13/unordered_map",
        ):
            with self.assertRaisesRegex(ValueError, "forbidden STL header"):
                restore_run.verify_depfile_public_header(stl_path)

    def test_account_restore_tier_and_missing_deliverables(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for name, size in (
                ("c40.wasm", 1_000_000),
                ("c40.wasm.br", 500_000),
                ("c40.js", 50_000),
                ("c40.js.br", 12_000),
                ("host_a.nvprog", 10_000),
                ("host_a.nvprog.br", 4_000),
            ):
                (root / name).write_bytes(b"x" * size)

            res = restore_run.account_restore_tier(
                "C40_unit",
                {"wasm": root / "c40.wasm", "js": root / "c40.js", "blob": root / "host_a.nvprog"},
                baseline_raw=578,
                baseline_br=351,
            )
            self.assertEqual(res["shellOnlyBrotliBytes"], 512_000)
            self.assertEqual(res["totalWithBlobBrotliBytes"], 516_000)
            self.assertTrue(res["withinReferenceWasm1_2MB"])
            self.assertTrue(res["withinReferenceWasmPlusBlob1_2MB"])
            self.assertEqual(
                res["netSavingsVsFullInterpreterIncludingBlob"]["brotliBytes"],
                restore_run.TASK_001_01_INTERP_WASM_BR - 504_000,
            )

            with self.assertRaisesRegex(ValueError, "missing required deliverable 'blob'"):
                restore_run.account_restore_tier(
                    "bad_missing_blob",
                    {"wasm": root / "c40.wasm", "js": root / "c40.js"},
                    baseline_raw=578,
                    baseline_br=351,
                )
            with self.assertRaisesRegex(ValueError, "non-negative int"):
                restore_run.account_restore_tier(
                    "bad_bool_baseline",
                    {"wasm": root / "c40.wasm", "js": root / "c40.js", "blob": root / "host_a.nvprog"},
                    baseline_raw=True,
                    baseline_br=351,
                )
            with self.assertRaisesRegex(ValueError, "non-negative int"):
                restore_run.account_restore_tier(
                    "bad_neg_baseline",
                    {"wasm": root / "c40.wasm", "js": root / "c40.js", "blob": root / "host_a.nvprog"},
                    baseline_raw=-1,
                    baseline_br=351,
                )

    def test_gnu_ld_discarded_sections_ignored_in_kept_map(self):
        with tempfile.TemporaryDirectory() as tmp:
            m = Path(tmp) / "gnu.map"
            m.write_text(
                "Discarded input sections\n"
                " .text$das2_yyparse 0x0 0x100 ds2_parser.cpp.obj\n"
                "Linker script and memory map\n"
                " .text$nova_restore_load 0x1000 0x80 restore_reader.cpp.obj\n"
                " .text$AstSerializer 0x2000 0x400 module_builtin_ast_serialize.cpp.obj\n",
                encoding="utf-8",
            )
            res = restore_run.audit_link_map(m, expect_frontend_absent=True)
            self.assertEqual(res["frontendSymbolCount"], 0)
            self.assertTrue(res["hasAstSerializer"])

    def test_parse_linker_undefined_refs(self):
        sample = (
            "ld.exe: libnova.a(module_builtin_ast_serialize.cpp.obj): "
            "undefined reference to `das::extractModuleCacheRecord(std::string const&)'\n"
            "wasm-ld: error: restore_reader.cpp.o: undefined symbol: das::simulateProgram()\n"
        )
        refs = restore_run.parse_linker_undefined_refs(sample)
        self.assertEqual(len(refs), 2)
        self.assertIn("extractModuleCacheRecord", refs[0]["symbol"])
        self.assertIn("simulateProgram", refs[1]["symbol"])

    def test_strict_json_rejects_nan_duplicates_bom_nul(self):
        for bad in (float("nan"), float("inf"), float("-inf")):
            with self.assertRaises(ValueError):
                restore_run.strict_json_dumps({"value": bad})

        for bad_text in (
            '{"a": NaN}',
            '{"a": Infinity}',
            '{"a": -Infinity}',
            '{"a": 1, "a": 2}',
            '{"a": 1e500}',
            '\ufeff{"a": 1}',
            '{"a": "bad\x00val"}',
        ):
            with self.assertRaises(ValueError):
                restore_run.strict_json_loads(bad_text)

        with self.assertRaisesRegex(ValueError, "UTF-8 BOM"):
            restore_run.strict_json_loads(b"\xef\xbb\xbf{\"a\": 1}")
        with self.assertRaisesRegex(ValueError, "NUL byte"):
            restore_run.strict_json_loads(b"{\"a\": 1}\x00")

        with tempfile.TemporaryDirectory() as tmp:
            out_json = Path(tmp) / "manifest.json"
            restore_run.save_json(out_json, {"ok": True, "count": 42})
            raw = out_json.read_text(encoding="utf-8")
            self.assertTrue(raw.endswith("\n"))
            self.assertEqual(restore_run.strict_json_loads(raw), {"ok": True, "count": 42})

    def test_subprocess_validation_and_shell_false(self):
        for bad_timeout in (0, -1, -0.5, True, False, math.nan, math.inf, "10", None):
            with self.assertRaises(ValueError):
                restore_run._validate_timeout(bad_timeout)
        self.assertEqual(restore_run._validate_timeout(30), 30.0)

        for bad_cmd in ("echo hi", [], [""], ["ok", "bad\x00arg"], ["ok", "bad\narg"]):
            with self.assertRaises(ValueError):
                restore_run._validate_cmd(bad_cmd)

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            log_path = root / "cmd.log"
            fake_proc = mock.Mock(returncode=0, stdout="ok-out\n")
            with mock.patch.object(restore_run.subprocess, "run", return_value=fake_proc) as patched:
                out = restore_run.execute(root, log_path, sys.executable, "-c", "print(1)", timeout=15)
            self.assertEqual(out, "ok-out\n")
            _, kwargs = patched.call_args
            self.assertIs(kwargs["shell"], False)
            self.assertEqual(kwargs["timeout"], 15.0)
            self.assertEqual(kwargs["env"]["PYTHONDONTWRITEBYTECODE"], "1")

            # Also execute a real stdlib subprocess verifying PYTHONDONTWRITEBYTECODE propagation.
            real_out = restore_run.execute(
                root,
                log_path,
                sys.executable,
                "-c",
                "import os; print(os.environ.get('PYTHONDONTWRITEBYTECODE', ''))",
                timeout=30,
            )
            self.assertEqual(real_out.strip(), "1")

    def test_validate_output_dir_blocks_repo_ancestors_and_reparse_points(self):
        # Inside script dir or repo root must be rejected.
        with self.assertRaisesRegex(ValueError, "must be outside"):
            restore_run.validate_output_dir(restore_run.SCRIPT_DIR / "out")
        with self.assertRaisesRegex(ValueError, "must be outside"):
            restore_run.validate_output_dir(restore_run.REPO_ROOT / "out")

        # Lexical ancestor of repo root must be rejected.
        with self.assertRaisesRegex(ValueError, "must not be an ancestor"):
            restore_run.validate_output_dir(restore_run.REPO_ROOT.parent)

        # Device prefixes, UNC network/loopback shares, drive-relative, ADS, control chars, empty strings must be rejected.
        for bad in (
            "",
            "   ",
            "bad\x00path",
            r"\\?\C:\temp\out",
            r"\\.\C:\temp\out",
            "//?/C:/temp/out",
            "//./C:/temp/out",
            r"\\127.0.0.1\f$\NovaEngine\probes\restore\out",
            "//127.0.0.1/c$/temp/out",
            r"\\localhost\c$\temp\out",
            "//server/share/out",
            "C:relative_dir",
            r"C:\temp\foo:ads",
        ):
            with self.assertRaises(ValueError):
                restore_run.validate_output_dir(bad)
            with self.assertRaises(ValueError):
                restore_run.validate_existing_input_dir(bad, "--baseline")

        # Existing non-directory file and root paths must be rejected.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            file_path = root / "not_a_dir.txt"
            file_path.write_text("x", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "not a directory"):
                restore_run.validate_output_dir(file_path)

            # Valid clean out-of-repo path must succeed.
            ok_dir = root / "clean_out"
            resolved = restore_run.validate_output_dir(ok_dir)
            self.assertEqual(resolved, ok_dir.resolve(strict=False))

            # Simulated reparse point / junction (including junc/../real lexical traversal) must be rejected.
            junction_candidate = root / "fake_junction"
            real_dir = root / "real_dir"
            real_dir.mkdir()
            orig_is_reparse = restore_run._is_reparse_point

            def fake_reparse(p: Path) -> bool:
                if Path(p) == junction_candidate:
                    return True
                return orig_is_reparse(p)

            with mock.patch.object(restore_run, "_is_reparse_point", side_effect=fake_reparse):
                with self.assertRaisesRegex(ValueError, "symlink or NTFS junction"):
                    restore_run.validate_output_dir(junction_candidate / "nested")
                with self.assertRaisesRegex(ValueError, "symlink or NTFS junction"):
                    restore_run.validate_output_dir(junction_candidate / ".." / "real_dir")
                with self.assertRaisesRegex(ValueError, "symlink or NTFS junction"):
                    restore_run.validate_existing_input_dir(junction_candidate / ".." / "real_dir", "--baseline")

            # Real NTFS junction test on Windows.
            if os.name == "nt":
                target_dir = root / "real_target"
                target_dir.mkdir()
                real_junction = root / "real_junction"
                mk = subprocess.run(
                    ["cmd", "/c", "mklink", "/J", str(real_junction), str(target_dir)],
                    shell=False,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    timeout=30,
                )
                if mk.returncode == 0:
                    try:
                        with self.assertRaisesRegex(ValueError, "symlink or NTFS junction"):
                            restore_run.validate_output_dir(real_junction)
                        with self.assertRaisesRegex(ValueError, "symlink or NTFS junction"):
                            restore_run.validate_output_dir(real_junction / "sub")
                        with self.assertRaisesRegex(ValueError, "symlink or NTFS junction"):
                            restore_run.validate_existing_input_dir(real_junction / ".." / "real_dir", "--dascript")
                    finally:
                        os.rmdir(real_junction)

    def test_assert_restore_checks_strict_types_and_invariants(self):
        good = make_valid_restore_report(ptr_size=4)
        restore_run.assert_restore_checks("unit_good", good, expected_ptr_size=4)

        bad_compiler = copy.deepcopy(good)
        bad_compiler["provenance"]["compilerEntryCount"] = 1
        with self.assertRaisesRegex(ValueError, "compiler/source"):
            restore_run.assert_restore_checks("bad_compiler", bad_compiler, expected_ptr_size=4)

        bad_bool = copy.deepcopy(good)
        bad_bool["firstStepState"]["tick"] = True
        with self.assertRaisesRegex(ValueError, "firstStepState mismatch"):
            restore_run.assert_restore_checks("bad_bool", bad_bool, expected_ptr_size=4)

        bad_neg = copy.deepcopy(good)
        bad_neg["negativeTests"]["badMagic"] = 0
        with self.assertRaisesRegex(ValueError, "negativeTests.badMagic"):
            restore_run.assert_restore_checks("bad_neg", bad_neg, expected_ptr_size=4)

        bad_panic = copy.deepcopy(good)
        bad_panic["panicRecovery"]["panicRc"] = 0
        with self.assertRaisesRegex(ValueError, "panicRecovery mismatch"):
            restore_run.assert_restore_checks("bad_panic", bad_panic, expected_ptr_size=4)

    def test_public_headers_static_zero_stl_and_no_dascript_includes(self):
        forbidden = re.compile(
            r'^\s*#\s*include\s*(?:"[^"]*daScript|<(?:'
            + "|".join(sorted(restore_run.FORBIDDEN_STL_HEADERS))
            + r')>)',
            re.IGNORECASE | re.MULTILINE,
        )
        for name in ("restore_bridge.hpp", "restore_envelope.hpp", "public_header_check.cpp"):
            text = (SCRIPT_DIR / name).read_text(encoding="utf-8")
            self.assertIsNone(forbidden.search(text), f"{name} must not include forbidden STL or daScript headers")


if __name__ == "__main__":
    unittest.main()
