"""Offline unit tests for TASK-001-01 script probe accounting, audits, and negative checks."""
from pathlib import Path
import sys
import tempfile
import unittest

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import run as script_run  # noqa: E402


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

    def test_public_header_audit_rejects_dascript_leak(self):
        with tempfile.TemporaryDirectory() as tmp:
            dep_ok = Path(tmp) / "ok.d"
            dep_ok.write_text("pub.o: public_header_check.cpp host_state.hpp script_bridge.hpp\n", encoding="utf-8")
            self.assertFalse(script_run.verify_depfile_public_header(dep_ok)["leaksDaScript"])

            dep_bad = Path(tmp) / "bad.d"
            dep_bad.write_text("pub.o: public_header_check.cpp daScript/daScript.h\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "leaked daScript"):
                script_run.verify_depfile_public_header(dep_bad)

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


if __name__ == "__main__":
    unittest.main()
