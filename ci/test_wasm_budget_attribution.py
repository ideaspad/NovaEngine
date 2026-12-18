"""Unit tests for tests/wasm_budget_2d linker-map attribution, Shipping symbol audit, and HUD hash lock."""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import re
import runpy
import subprocess
import sys
import tempfile
import unittest


REPO_ROOT = Path(__file__).resolve().parents[1]
BUDGET_DIR = REPO_ROOT / "tests/wasm_budget_2d"
BUDGET_VERIFY = BUDGET_DIR / "verify.py"
EXPECTED_HUD_HASH = "eaaab5d837696b32f6b40fe64b25a20e74b47e139cfdeebc94965d191a9c0154"

SAMPLE_CLEAN_MAP = """    Addr      Off     Size Out     In      Symbol
       -        8       13 TYPE
       -       1b        a FUNCTION
       -       d5       70 CODE
       -       d6        3         <internal>:(__wasm_call_ctors)
       -       d9       20         C:\\build\\libnova_ui.a(rmlui_render_bridge.cpp.o):(.text.render)
       -       d9       20                 nova::ui::RenderDirtyRect()
       -       d9       20                 _ZN4nova2ui15RenderDirtyRectEv
       -       f9       30         C:\\build\\libnova_runtime_2d.a(runtime_app_step.cpp.o):(.text.step)
       -       f9       30                 nova::runtime2d::Runtime2DApp::StepFixedTicks(unsigned int)
       -      129       1d         C:\\build\\budget_app.cpp.o:(.text.main)
       -      129       1d                 nova_b2d_render
       -      146       50 DATA
     400      147       40 .rodata
     400      147       40         C:\\build\\libnova_ui.a(glyph_atlas.cpp.o):(.rodata)
     400      147       40                 kGlyphLut
     440      187       10 .data
     440      187       10         C:\\build\\libnova_runtime_2d.a(runtime_app_step.cpp.o):(.data)
     440      187       10                 gStepState
"""


class WasmBudgetAttributionTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = runpy.run_path(str(BUDGET_VERIFY))

    def test_hud_factory_hash_and_zero_desktop_rasterizer_in_budget_app(self) -> None:
        contents = (BUDGET_DIR / "budget_app.cpp").read_text(encoding="utf-8")
        begin = contents.find("inline constexpr char kHudRml")
        end = contents.find("[[nodiscard]] Error MakeErr")
        self.assertGreaterEqual(begin, 0)
        self.assertGreater(end, begin)
        actual_hash = hashlib.sha256(contents[begin:end].encode("utf-8")).hexdigest()
        self.assertEqual(actual_hash, EXPECTED_HUD_HASH)
        self.assertNotIn("DesktopGlyphRasterizer", contents)

    def test_wasm_ld_map_attribution_hex_sizes_and_alias_dedup(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            map_path = Path(tmp) / "clean.map"
            map_path.write_text(SAMPLE_CLEAN_MAP, encoding="utf-8")
            result = self.mod["audit_linker_map"](map_path, self.mod["FORBIDDEN_TIER_A_SYMBOLS"])
            self.assertEqual(result["totalHits"], 0)
            self.assertTrue(all(v == 0 for v in result["forbiddenHits"].values()))
            self.assertTrue(all(v == 0 for v in result["shippingForbiddenHits"].values()))

            attr = result["attribution"]
            self.assertEqual(attr["totalCodeBytes"], 0x70)
            self.assertEqual(attr["totalDataBytes"], 0x50)
            self.assertEqual(attr["dataSubsections"], {".rodata": 0x40, ".data": 0x10})
            # Top-level totalMappedBytes must NOT double-count .rodata/.data under DATA.
            self.assertEqual(attr["totalMappedBytes"], 0x13 + 0xA + 0x70 + 0x50)
            by_arc = {row["archive"]: row for row in attr["byArchive"]}
            self.assertEqual(by_arc["libnova_ui.a"]["codeBytes"], 0x20)
            self.assertEqual(by_arc["libnova_ui.a"]["dataBytes"], 0x40)
            self.assertEqual(by_arc["libnova_ui.a"]["bytes"], 0x60)
            self.assertEqual(by_arc["libnova_ui.a"]["objectCount"], 2)
            self.assertEqual(by_arc["libnova_runtime_2d.a"]["codeBytes"], 0x30)
            self.assertEqual(by_arc["libnova_runtime_2d.a"]["dataBytes"], 0x10)
            self.assertEqual(by_arc["libnova_runtime_2d.a"]["bytes"], 0x40)
            self.assertEqual(by_arc["<object>"]["bytes"], 0x1D)
            # Alias on RenderDirtyRect must not be double-counted in topSymbols.
            sym_names = [row["symbol"] for row in attr["topSymbols"]]
            self.assertIn("nova::ui::RenderDirtyRect()", sym_names)
            self.assertIn("kGlyphLut", sym_names)
            self.assertIn("gStepState", sym_names)
            self.assertNotIn("_ZN4nova2ui15RenderDirtyRectEv", sym_names)

    def test_audit_linker_map_rejects_shipping_and_compiler_forbidden_symbols(self) -> None:
        leaked_samples = [
            ("desktop_glyph_demangled", "nova::ui::DesktopGlyphRasterizer::Rasterize()"),
            ("desktop_glyph_mangled", "_ZN4nova2ui22DesktopGlyphRasterizer9RasterizeEv"),
            ("null_device_demangled", "nova::rhi::NullDevice::Create()"),
            ("null_device_mangled", "_ZN4nova3rhi10NullDevice6CreateEv"),
            ("null_device_object", "C:\\build\\libnova_rhi.a(null_device.cpp.o):(.text)"),
            ("for_test_demangled", "nova::runtime2d::Runtime2DApp::CompleteAsyncReadProducerForTest()"),
            ("for_test_mangled", "_ZN4nova3rhi13CommandBuffer22CreateSyntheticForTestEv"),
            ("ai_probe_ns", "nova::probe::LocalProbe::StepHeadless()"),
            ("debug_draw", "nova::diag::DebugDrawCollector::PushLine()"),
            ("debug_draw_2d", "nova::render::DebugDraw2D::Flush()"),
            ("scoped_cpu_zone", "nova::diag::ScopedCpuZone::~ScopedCpuZone()"),
            ("default_sandbox_sim", "nova::runtime2d::DefaultSandboxSimulation::OnFixedTick()"),
            ("probe_wasm_ready", "nova_r2d_probe_wasm_ready"),
            ("compiler_frontend", "das_yyparse"),
            ("retired_animation", "nova_animation"),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for label, leaked_sym in leaked_samples:
                with self.subTest(leak=label):
                    map_path = root / f"{label}.map"
                    map_path.write_text(
                        SAMPLE_CLEAN_MAP + f"       -      200       10                 {leaked_sym}\n",
                        encoding="utf-8",
                    )
                    with self.assertRaisesRegex(RuntimeError, "Forbidden symbols"):
                        self.mod["audit_linker_map"](map_path, self.mod["FORBIDDEN_TIER_A_SYMBOLS"])

    def test_analyze_map_cli_outputs_valid_json_and_matches_perf_gate_contract(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            map_path = Path(tmp) / "tier_a.map"
            map_path.write_text(SAMPLE_CLEAN_MAP, encoding="utf-8")
            proc = subprocess.run(
                [sys.executable, "-B", str(BUDGET_VERIFY), "--analyze-map", str(map_path), "--map-tier", "tier_a"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr)
            parsed = json.loads(proc.stdout)
            self.assertEqual(parsed["totalHits"], 0)
            self.assertIn("attribution", parsed)
            self.assertEqual(parsed["attribution"]["totalCodeBytes"], 0x70)

            perf = runpy.run_path(str(REPO_ROOT / "ci/perf_regression_gate.py"))
            summary = {
                "ok": True,
                "scopeHonesty": {"desktopChromeWebGL2Verified": True, "mobileBrowserWebGL2Verified": False},
                "chrome": {"tier_a": {"ok": True}, "tier_b": {"ok": True}},
                "sizes": {
                    "tier_a": {"wasm": {"brotliBytes": 325320}, "firstLoadBrotliBytes": 350790},
                    "tier_b": {"wasm": {"brotliBytes": 831666}, "firstLoadBrotliBytes": 902955},
                },
                "linkerMaps": {"tier_a": parsed, "tier_b": parsed},
            }
            extracted = perf["extract_wasm_budget_2d"](summary)
            self.assertEqual(extracted["tier_a_forbidden_compiler_symbols"], 0)
            self.assertEqual(extracted["tier_b_forbidden_compiler_symbols"], 0)

            # On leaked symbols, --analyze-map still emits attribution JSON and exits non-zero (fail-closed).
            leaked_map = Path(tmp) / "leaked.map"
            leaked_out = Path(tmp) / "leaked_attr.json"
            leaked_map.write_text(
                SAMPLE_CLEAN_MAP + "       -      200       10                 nova::runtime2d::DefaultSandboxSimulation::Step()\n",
                encoding="utf-8",
            )
            proc_fail = subprocess.run(
                [
                    sys.executable, "-B", str(BUDGET_VERIFY),
                    "--analyze-map", str(leaked_map),
                    "--attribution-out", str(leaked_out),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(proc_fail.returncode, 1)
            leaked_parsed = json.loads(proc_fail.stdout)
            self.assertFalse(leaked_parsed["ok"])
            self.assertEqual(leaked_parsed["shippingForbiddenHits"]["DefaultSandboxSimulation"], 1)
            self.assertEqual(leaked_parsed["attribution"]["totalDataBytes"], 0x50)
            self.assertTrue(leaked_out.is_file())

    def test_wasm_budget_own_cpp_passes_adr0012_static_audit(self) -> None:
        docs_check = runpy.run_path(str(REPO_ROOT / "scripts/check_docs.py"))
        private_bridges = {"bridge_nano_aot.cpp", "bridge_nvprog_restore.cpp", "nvprog_host_module.hpp", "nvprog_writer.cpp"}
        checked = 0
        for p in sorted(BUDGET_DIR.rglob("*")):
            if not p.is_file() or p.suffix not in {".hpp", ".h", ".cpp", ".c"}:
                continue
            rel = p.relative_to(REPO_ROOT).as_posix()
            txt = p.read_text(encoding="utf-8")
            self.assertEqual(list(docs_check["cpp_violations"](rel, txt)), [], f"ADR-0012 violation in {rel}")
            self.assertIsNone(re.search(r"\bstd\s*::", txt), f"Explicit std:: in {rel}")
            if p.name not in private_bridges:
                self.assertIsNone(re.search(r'#\s*include\s*[<"]daScript/|\bdas::', txt), f"daScript leak in {rel}")
            checked += 1
        self.assertGreaterEqual(checked, 7)

    def test_vendor_lock_validation_and_cli_flags(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            good_lock = root / "lock.json"
            digest = "a" * 64
            good_lock.write_text(json.dumps({"libNanoWasmSha256": digest.upper()}), encoding="utf-8")
            parsed = self.mod["load_vendor_lock"](good_lock)
            self.assertEqual(parsed, {"libNanoWasmSha256": digest})

            bad_lock = root / "bad.json"
            bad_lock.write_text(json.dumps({"libNanoWasmSha256": "too-short"}), encoding="utf-8")
            with self.assertRaisesRegex(RuntimeError, "Invalid SHA-256"):
                self.mod["load_vendor_lock"](bad_lock)

            empty_lock = root / "empty.json"
            empty_lock.write_text(json.dumps({"unrelated": digest}), encoding="utf-8")
            with self.assertRaisesRegex(RuntimeError, "no recognized"):
                self.mod["load_vendor_lock"](empty_lock)

        proc = subprocess.run(
            [sys.executable, "-B", str(BUDGET_VERIFY), "--help"],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        for flag in ("--rebuild-vendor", "--das-cache-dir", "--restore-cache-dir", "--vendor-lock", "--analyze-map"):
            self.assertIn(flag, proc.stdout)


if __name__ == "__main__":
    unittest.main()
