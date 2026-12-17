"""Offline unit tests for TASK-001-08 restore probe envelope, mutations, audits, and accounting."""
from pathlib import Path
import struct
import sys
import tempfile
import unittest

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import run as restore_run  # noqa: E402


def make_synthetic_envelope(payload: bytes = b"synthetic-ast-payload-1234567890" * 4) -> bytes:
    header = struct.pack(
        "<8sIIIIQQQIIQ",
        restore_run.ENVELOPE_MAGIC,
        1,
        332,
        4,
        2,
        0x1122334455667788,
        0xAABBCCDDEEFF0011,
        restore_run.fnv1a_64(payload),
        len(payload),
        0,
        0xCAFEBABE12345678,
    )
    return header + payload


class RestoreProbeUnitTests(unittest.TestCase):
    def test_parse_valid_envelope_header(self):
        blob = make_synthetic_envelope()
        parsed = restore_run.parse_envelope_header(blob)
        self.assertEqual(parsed["magic"], "NVPROG01")
        self.assertEqual(parsed["envelopeVersion"], 1)
        self.assertEqual(parsed["dasSerializerVersion"], 332)
        self.assertEqual(parsed["targetPointerSize"], 4)
        self.assertEqual(parsed["payloadSize"], len(blob) - 64)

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

        # Inner stream corruption intentionally keeps a valid envelope checksum so it reaches AstSerializer.
        inner = restore_run.parse_envelope_header(muts["corruptInnerStream"])
        self.assertEqual(inner["payloadSize"], len(blob) - 64)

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

    def test_public_header_depfile_audit(self):
        self.assertFalse(restore_run.verify_depfile_public_header("pub.o: restore_envelope.hpp restore_bridge.hpp")["leaksDaScript"])
        with self.assertRaisesRegex(ValueError, "leaked daScript"):
            restore_run.verify_depfile_public_header("pub.o: include/daScript/ast/ast_serializer.h")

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


if __name__ == "__main__":
    unittest.main()
