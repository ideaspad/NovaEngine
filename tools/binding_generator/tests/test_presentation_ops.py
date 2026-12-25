import copy
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = Path(__file__).resolve().parents[3]
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import export_schema  # noqa: E402
import generate  # noqa: E402
import presentation_ops  # noqa: E402
import verify_generated  # noqa: E402

FIXTURES = Path(__file__).resolve().parent / "fixtures"
RAW_FIXTURE = FIXTURES / "sample_api_schema.json"
TMP_ROOT = os.environ.get("NOVA_BINDING_TMP") or None


def temporary_directory():
    if TMP_ROOT:
        Path(TMP_ROOT).mkdir(parents=True, exist_ok=True)
    return tempfile.TemporaryDirectory(dir=TMP_ROOT)


class PresentationOpsTests(unittest.TestCase):
    def test_protocol_document_and_digest_are_deterministic(self):
        doc1 = presentation_ops.canonical_protocol_document()
        doc2 = presentation_ops.canonical_protocol_document()
        self.assertEqual(doc1, doc2)
        d1 = presentation_ops.presentation_protocol_digest(doc1)
        d2 = presentation_ops.presentation_protocol_digest(doc2)
        self.assertEqual(len(d1), 64)
        self.assertEqual(d1, d2)

        # Verify exact V17 & TD-017 capacities frozen in the protocol.
        caps = doc1["capacities"]
        self.assertEqual(caps["uiInboundActionsPerStep"], 32)
        self.assertEqual(caps["sceneOpsPerStep"], 1024)
        self.assertEqual(caps["uiOpsPerStep"], 256)
        self.assertEqual(caps["vfxOpsPerStep"], 64)
        self.assertEqual(caps["totalOpsPerStep"], 2048)
        self.assertEqual(caps["persistentFields"], 16)

        # All 64 unified opcodes 1..64 exist with all 5 presentation families covered.
        opcodes = [op["opcode"] for op in doc1["operations"]]
        self.assertEqual(opcodes, list(range(1, 65)))
        families = {op["family"] for op in doc1["operations"]}
        self.assertEqual(
            families,
            {"CoreWorld", "CreateAssemble", "CharacterSkill", "PropertyDraw", "CameraRtUi", "StopRecycle"},
        )

    def test_digest_changes_on_any_contract_mutation(self):
        base = presentation_ops.canonical_protocol_document()
        base_digest = presentation_ops.presentation_protocol_digest(base)

        mutated_cap = copy.deepcopy(base)
        mutated_cap["capacities"]["vfxOpsPerStep"] = 65
        self.assertNotEqual(presentation_ops.presentation_protocol_digest(mutated_cap), base_digest)

        mutated_op = copy.deepcopy(base)
        mutated_op["operations"][15]["opcode"] = 99
        self.assertNotEqual(presentation_ops.presentation_protocol_digest(mutated_op), base_digest)

        mutated_field = copy.deepcopy(base)
        mutated_field["operations"][25]["fields"][0]["unit"] = "px"
        self.assertNotEqual(presentation_ops.presentation_protocol_digest(mutated_field), base_digest)

        mutated_err = copy.deepcopy(base)
        mutated_err["errorMapping"][1]["code"] = 99
        self.assertNotEqual(presentation_ops.presentation_protocol_digest(mutated_err), base_digest)

    def test_generated_header_zero_stl_and_cli_determinism(self):
        hdr = presentation_ops.render_presentation_ops_cpp()
        self.assertEqual(verify_generated.scan_generated_source("presentation_ops_generated.hpp", hdr), [])

        with temporary_directory() as temporary:
            root = Path(temporary)
            out1 = root / "run1"
            out2 = root / "run2"
            for out_dir in (out1, out2):
                res = subprocess.run(
                    [sys.executable, "-B", str(TOOLS_DIR / "presentation_ops.py"), "--out-dir", str(out_dir)],
                    capture_output=True,
                    text=True,
                    encoding="utf-8",
                    errors="replace",
                )
                self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(
                (out1 / "presentation_ops_generated.hpp").read_bytes(),
                (out2 / "presentation_ops_generated.hpp").read_bytes(),
            )
            self.assertEqual(
                (out1 / "presentation_protocol_manifest.json").read_bytes(),
                (out2 / "presentation_protocol_manifest.json").read_bytes(),
            )
            manifest = json.loads((out1 / "presentation_protocol_manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["protocolDigestSha256"], presentation_ops.presentation_protocol_digest())
            self.assertEqual(
                manifest["generatedHeaderSha256"],
                hashlib.sha256((out1 / "presentation_ops_generated.hpp").read_bytes()).hexdigest(),
            )

    def test_repo_bridge_parity_and_digest_sync(self):
        errors = presentation_ops.verify_repo_parity(REPO_ROOT)
        self.assertEqual(errors, [], "\n".join(errors))

    def test_validate_protocol_table_rejects_missing_mismatched_and_duplicate_entries(self):
        self.assertEqual(presentation_ops.validate_protocol_table(), [])

        # Missing opcode (gap in 1..64)
        missing_op = [copy.deepcopy(op) for op in presentation_ops.UNIFIED_OPS if op["opcode"] != 10]
        errs = presentation_ops.validate_protocol_table(ops=missing_op)
        self.assertTrue(any("non-contiguous opcodes" in e and "10" in e for e in errs), errs)

        # Duplicate opcode
        dup_op = [copy.deepcopy(op) for op in presentation_ops.UNIFIED_OPS]
        dup_op[5]["opcode"] = dup_op[4]["opcode"]
        errs = presentation_ops.validate_protocol_table(ops=dup_op)
        self.assertTrue(any("duplicate opcode" in e for e in errs), errs)

        # Duplicate cppEnum & duplicate dasFn
        dup_names = [copy.deepcopy(op) for op in presentation_ops.UNIFIED_OPS]
        dup_names[2]["cppEnum"] = dup_names[1]["cppEnum"]
        dup_names[3]["dasFn"] = dup_names[1]["dasFn"]
        errs = presentation_ops.validate_protocol_table(ops=dup_names)
        self.assertTrue(any("duplicate cppEnum" in e for e in errs), errs)
        self.assertTrue(any("duplicate dasFn" in e for e in errs), errs)

        # Duplicate field name & unknown field type
        bad_fields = [copy.deepcopy(op) for op in presentation_ops.UNIFIED_OPS]
        bad_fields[0]["fields"] = (("x", "f32", "world_px"), ("x", "f128", "world_px"))
        errs = presentation_ops.validate_protocol_table(ops=bad_fields)
        self.assertTrue(any("duplicate field name 'x'" in e for e in errs), errs)
        self.assertTrue(any("unknown type 'f128'" in e for e in errs), errs)

        # Unknown family / domain & invalid capacity
        bad_meta = [copy.deepcopy(op) for op in presentation_ops.UNIFIED_OPS]
        bad_meta[0]["family"] = "GhostFamily"
        bad_meta[0]["budgetDomain"] = "GhostDomain"
        bad_caps = dict(presentation_ops.BATCH_CAPACITIES)
        bad_caps["vfxOpsPerStep"] = 0
        errs = presentation_ops.validate_protocol_table(ops=bad_meta, capacities=bad_caps)
        self.assertTrue(any("unknown family" in e for e in errs), errs)
        self.assertTrue(any("unknown budgetDomain" in e for e in errs), errs)
        self.assertTrue(any("positive integer" in e for e in errs), errs)

        # Duplicate / non-contiguous errorMapping code and name
        bad_err_map = list(presentation_ops.ERROR_MAPPING)
        bad_err_map[2] = ("InvalidArgument", 99)
        errs = presentation_ops.validate_protocol_table(error_mapping=bad_err_map)
        self.assertTrue(any("duplicate errorMapping name" in e for e in errs), errs)
        self.assertTrue(any("contiguous" in e for e in errs), errs)

    def _copy_bridge_files_to_temp(self, dst_root: Path) -> None:
        rels = (
            "engine/runtime_2d/script_world_api.hpp",
            "engine/runtime_2d/script_bridge_das.cpp",
            "templates/web/runtime2d_nano_aot_module.das",
            "templates/web/runtime2d_nano_aot_host.cpp.tmpl",
            "engine/foundation/sequence/error.hpp",
            "engine/runtime_2d/presentation/contract/tickets.hpp",
            "engine/input/input_router.hpp",
        )
        for rel in rels:
            src = REPO_ROOT / rel
            dst = dst_root / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_text(src.read_text(encoding="utf-8"), encoding="utf-8", newline="\n")

    def test_verify_repo_parity_catches_opcode_signature_error_and_duplicate_drift(self):
        with temporary_directory() as temporary:
            root = Path(temporary)
            self._copy_bridge_files_to_temp(root)
            self.assertEqual(presentation_ops.verify_repo_parity(root), [])

            # 1. Mismatched opcode value in ScriptUnifiedOpCode
            api_p = root / "engine/runtime_2d/script_world_api.hpp"
            orig_api = api_p.read_text(encoding="utf-8")
            api_p.write_text(orig_api.replace("PresScopeRetire = 64u,", "PresScopeRetire = 65u,"), encoding="utf-8")
            errs = presentation_ops.verify_repo_parity(root)
            self.assertTrue(any("ScriptUnifiedOpCode mismatch" in e and "PresScopeRetire" in e for e in errs), errs)
            api_p.write_text(orig_api, encoding="utf-8")

            # 2. Missing opcode in ScriptUnifiedOpCode
            api_p.write_text(orig_api.replace("    PresEffectBurst = 27u,\n", ""), encoding="utf-8")
            errs = presentation_ops.verify_repo_parity(root)
            self.assertTrue(any("ScriptUnifiedOpCode missing 'PresEffectBurst'" in e for e in errs), errs)
            api_p.write_text(orig_api, encoding="utf-8")

            # 3. Interpreter vs NanoAOT parameter/return width mismatch
            nano_p = root / "templates/web/runtime2d_nano_aot_module.das"
            orig_nano = nano_p.read_text(encoding="utf-8")
            float_sig = "def public world_fixed_dt(world : Runtime2DWorldCtx) : float {"
            double_sig = "def public world_fixed_dt(world : Runtime2DWorldCtx) : double {"
            if float_sig in orig_nano:
                mutated_nano = orig_nano.replace(float_sig, double_sig, 1)
            elif double_sig in orig_nano:
                mutated_nano = orig_nano.replace(double_sig, float_sig, 1)
            else:
                self.fail("expected world_fixed_dt float or double signature in runtime2d_nano_aot_module.das")
            self.assertNotEqual(orig_nano, mutated_nano)
            nano_p.write_text(mutated_nano, encoding="utf-8")
            errs = presentation_ops.verify_repo_parity(root)
            self.assertTrue(any("signature mismatch for 'world_fixed_dt'" in e for e in errs), errs)
            nano_p.write_text(orig_nano, encoding="utf-8")

            # 4. Duplicate function definition in NanoAOT
            nano_p.write_text(
                orig_nano + "\ndef public world_fixed_dt(world : Runtime2DWorldCtx) : float { return 0.0f }\n",
                encoding="utf-8",
            )
            errs = presentation_ops.verify_repo_parity(root)
            self.assertTrue(any("duplicate NanoAOT public function 'world_fixed_dt'" in e for e in errs), errs)
            nano_p.write_text(orig_nano, encoding="utf-8")

            # 5. ErrorCode enum drift against ERROR_MAPPING
            err_p = root / "engine/foundation/sequence/error.hpp"
            orig_err = err_p.read_text(encoding="utf-8")
            err_p.write_text(orig_err.replace("BufferTooSmall", "BufferTooSmallRenamed"), encoding="utf-8")
            errs = presentation_ops.verify_repo_parity(root)
            self.assertTrue(any("ErrorCode enum mismatch" in e for e in errs), errs)
            err_p.write_text(orig_err, encoding="utf-8")

    def test_width_truncation_audit_catches_narrowing_and_passes_clean_contract(self):
        # Live repo check: legacy world_find_nearest_entity wrapper always truncates 128->64;
        # fixedDt / ComboId / ActionId must be flagged iff the live sources still carry narrowed signatures
        # and NOT flagged once widened (CORE27-W01/W02/W03).
        live_width_errs = presentation_ops.audit_bridge_width_truncations(REPO_ROOT)
        self.assertTrue(any("world_find_nearest_entity" in e for e in live_width_errs), live_width_errs)

        live_api = (REPO_ROOT / "engine/runtime_2d/script_world_api.hpp").read_text(encoding="utf-8")
        live_bridge = (REPO_ROOT / "engine/runtime_2d/script_bridge_das.cpp").read_text(encoding="utf-8")
        live_nano = (REPO_ROOT / "templates/web/runtime2d_nano_aot_module.das").read_text(encoding="utf-8")

        live_fixed_dt_narrowed = bool(
            re.search(r"\bfloat\s+WorldFixedDtFn\s*\(", live_bridge)
            or re.search(r"def\s+public\s+world_fixed_dt\s*\([^)]*\)\s*:\s*float\b", live_nano)
        )
        live_combo_narrowed = bool(
            re.search(r"bool\s+HasComboMatch\s*\(\s*uint32_t\b", live_api)
            or re.search(r"InputHasComboMatchFn\s*\([^)]*uint32_t\b", live_bridge)
            or re.search(r"def\s+public\s+input_has_combo_match\s*\([^)]*:\s*uint\b", live_nano)
        )
        live_buf_narrowed = bool(
            re.search(r"bool\s+ConsumeBufferedAction\s*\(\s*uint32_t\b", live_api)
            or re.search(r"InputConsumeBufferedFn\s*\([^)]*uint32_t\b", live_bridge)
            or re.search(r"def\s+public\s+input_consume_buffered\s*\([^)]*:\s*uint\b", live_nano)
        )

        self.assertEqual(
            any("world_fixed_dt" in e for e in live_width_errs),
            live_fixed_dt_narrowed,
            live_width_errs,
        )
        self.assertEqual(
            any("HasComboMatch" in e or "input_has_combo_match" in e for e in live_width_errs),
            live_combo_narrowed,
            live_width_errs,
        )
        self.assertEqual(
            any("ConsumeBufferedAction" in e or "input_consume_buffered" in e for e in live_width_errs),
            live_buf_narrowed,
            live_width_errs,
        )

        # Synthetic clean contract must report 0 width truncations, and injected narrowing must fail-closed.
        with temporary_directory() as temporary:
            root = Path(temporary)
            (root / "engine/input").mkdir(parents=True)
            (root / "engine/runtime_2d").mkdir(parents=True)
            (root / "templates/web").mkdir(parents=True)
            (root / "engine/input/input_router.hpp").write_text("using ComboId = uint64_t;\n", encoding="utf-8")
            (root / "engine/runtime_2d/script_world_api.hpp").write_text(
                "struct ScriptStepInfo { double fixedDt = 0.0; };\n"
                "class IScriptWorldContext {\n"
                "  virtual int ReadAction(uint64_t actionId) = 0;\n"
                "  bool ConsumeBufferedAction(uint64_t actionId);\n"
                "  bool HasComboMatch(uint64_t comboId) const;\n"
                "};\n",
                encoding="utf-8",
            )
            (root / "engine/runtime_2d/script_bridge_das.cpp").write_text(
                "double WorldFixedDtFn(const ScriptWorldBridgeCtx& ctx) { return ctx.dt; }\n"
                "bool InputHasComboFn(const ScriptWorldBridgeCtx& ctx, uint64_t id) { return false; }\n"
                "bool InputConsumeFn(ScriptWorldBridgeCtx& ctx, uint64_t id) { return false; }\n"
                "bool FindNearestFn(ScriptWorldBridgeCtx& ctx, float x, float y) { return false; }\n"
                "void Reg() {\n"
                '  das::addExtern<DAS_BIND_FUN(WorldFixedDtFn)>(*this, lib, "world_fixed_dt", rd, "WorldFixedDtFn");\n'
                '  das::addExtern<DAS_BIND_FUN(InputHasComboFn)>(*this, lib, "input_has_combo_match", rd, "InputHasComboFn");\n'
                '  das::addExtern<DAS_BIND_FUN(InputConsumeFn)>(*this, lib, "input_consume_buffered", mod, "InputConsumeFn");\n'
                '  das::addExtern<DAS_BIND_FUN(FindNearestFn)>(*this, lib, "world_find_nearest_entity", mod, "FindNearestFn");\n'
                "}\n",
                encoding="utf-8",
            )
            (root / "templates/web/runtime2d_nano_aot_module.das").write_text(
                "def public world_fixed_dt(world : Runtime2DWorldCtx) : double { return 0.0lf }\n"
                "def public input_has_combo_match(world : Runtime2DWorldCtx; id : uint64) : bool { return false }\n"
                "def public input_consume_buffered(var world : Runtime2DWorldCtx; id : uint64) : bool { return false }\n"
                "def public world_find_nearest_entity(var world : Runtime2DWorldCtx; x : float; y : float) : bool { return false }\n",
                encoding="utf-8",
            )
            self.assertEqual(presentation_ops.audit_bridge_width_truncations(root), [])

            # Inject f64->f32 and u64->u32 width truncations and verify fail-closed detection.
            bridge_p = root / "engine/runtime_2d/script_bridge_das.cpp"
            bridge_p.write_text(
                bridge_p.read_text(encoding="utf-8")
                .replace("double WorldFixedDtFn", "float WorldFixedDtFn")
                .replace("InputHasComboFn(const ScriptWorldBridgeCtx& ctx, uint64_t id)", "InputHasComboFn(const ScriptWorldBridgeCtx& ctx, uint32_t id)"),
                encoding="utf-8",
            )
            errs = presentation_ops.audit_bridge_width_truncations(root)
            self.assertTrue(any("world_fixed_dt" in e for e in errs), errs)
            self.assertTrue(any("input_has_combo_match" in e for e in errs), errs)

    def test_generated_string_view_layout_assertions_and_schema_layout_gate(self):
        raw = json.loads(RAW_FIXTURE.read_text(encoding="utf-8"))
        outputs = generate.generate_all(raw)
        c_header = outputs["engine_c_api.h"]
        das_header = outputs["das_bindings.hpp"]

        # Verify explicit 12B wasm32 vs 16B x64 StringView / NovaStringView layout assertions exist.
        self.assertEqual(verify_generated.verify_string_view_layout_assertions("engine_c_api.h", c_header), [])
        self.assertEqual(verify_generated.verify_string_view_layout_assertions("das_bindings.hpp", das_header), [])
        self.assertIn("sizeof(StringView) == (sizeof(const char*) == 4u ? 12u : 16u)", das_header)
        self.assertIn("alignof(StringView) == (sizeof(const char*) == 4u ? 4u : 8u)", das_header)
        self.assertIn("sizeof(NovaStringView) == (sizeof(const char*) == 4u ? 12u : 16u)", c_header)

        # Negative control: stripped StringView assertions must be rejected.
        stripped = "\n".join(
            line for line in das_header.splitlines() if "static_assert" not in line or "StringView" not in line
        )
        sv_errs = verify_generated.verify_string_view_layout_assertions("das_bindings.hpp", stripped)
        self.assertGreaterEqual(len(sv_errs), 2)

        # Layout alignment/size multiple violation fails closed in generate_all.
        bad_size = copy.deepcopy(raw)
        bad_size["types"][0]["size"] = 66
        bad_size["types"][0]["alignment"] = 8
        with self.assertRaises(export_schema.SchemaError) as ctx:
            generate.generate_all(bad_size)
        self.assertIn("not a multiple of alignment", str(ctx.exception))

        # Baseline layout drift (size 64 -> 80, align 8 -> 16) fails closed via generate.py --baseline without writing outputs.
        drifted = copy.deepcopy(raw)
        drifted["types"][0]["size"] = 80
        drifted["types"][0]["alignment"] = 16
        compat_errs = generate.check_schema_layout_and_compatibility(raw, drifted)
        self.assertTrue(any("layout changed" in e and "size=64" in e and "size=80" in e for e in compat_errs), compat_errs)

        with temporary_directory() as temporary:
            root = Path(temporary)
            base_p = root / "baseline.json"
            cand_p = root / "candidate.json"
            out_dir = root / "out_should_not_exist"
            base_p.write_text(json.dumps(raw), encoding="utf-8")
            cand_p.write_text(json.dumps(drifted), encoding="utf-8")
            res = subprocess.run(
                [
                    sys.executable,
                    "-B",
                    str(TOOLS_DIR / "generate.py"),
                    "--schema",
                    str(cand_p),
                    "--baseline",
                    str(base_p),
                    "--out-dir",
                    str(out_dir),
                ],
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
            )
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("layout changed", res.stderr)
            self.assertFalse(out_dir.exists())

    def test_generator_error_codes_entity_uuid_and_optional_parity(self):
        # Verify generate.NOVA_ERROR_CODES aligns 1:1 with presentation_ops.ERROR_MAPPING
        # and engine/foundation/sequence/error.hpp (all 29 codes 0..28).
        expected_pairs = [(name, val) for name, val in presentation_ops.ERROR_MAPPING]
        gen_pairs = [(name, val) for name, _c_macro, val in generate.NOVA_ERROR_CODES]
        foundation_pairs = verify_generated.parse_foundation_error_codes()
        self.assertEqual(len(gen_pairs), 29)
        self.assertEqual(gen_pairs, expected_pairs)
        self.assertEqual(gen_pairs, foundation_pairs)

        raw = json.loads(RAW_FIXTURE.read_text(encoding="utf-8"))
        outputs = generate.generate_all(raw)
        c_header = outputs["engine_c_api.h"]
        das_header = outputs["das_bindings.hpp"]

        # Positive assertions for ErrorCode, 128-bit EntityUuid, and all 7 Optional types.
        self.assertEqual(verify_generated.verify_error_code_definitions("engine_c_api.h", c_header, foundation_pairs), [])
        self.assertEqual(verify_generated.verify_error_code_definitions("das_bindings.hpp", das_header, foundation_pairs), [])
        self.assertEqual(verify_generated.verify_uuid_and_optional_layout_assertions("engine_c_api.h", c_header), [])
        self.assertEqual(verify_generated.verify_uuid_and_optional_layout_assertions("das_bindings.hpp", das_header), [])
        self.assertIn("EntityUuid", generate.TYPE_MAP)
        self.assertEqual(generate.TYPE_MAP["EntityUuid"]["c"], "NovaEntityUuid")
        self.assertEqual(generate.TYPE_MAP["EntityUuid"]["cpp"], "EntityUuid")
        for opt_type in (
            "OptionalBool",
            "OptionalI32",
            "OptionalI64",
            "OptionalU64",
            "OptionalF32",
            "OptionalF64",
            "OptionalEntityUuid",
        ):
            self.assertIn(opt_type, generate.TYPE_MAP)

        # Negative control: mutated ErrorCode or stripped Optional layout assertion must be caught.
        mutated_c = c_header.replace("NOVA_ERR_INVALID_ARGUMENT = 1", "NOVA_ERR_INVALID_ARGUMENT = 99")
        self.assertTrue(verify_generated.verify_error_code_definitions("engine_c_api.h", mutated_c, foundation_pairs))
        stripped_cpp = das_header.replace("template <typename T>\nstruct Optional {", "// stripped")
        self.assertTrue(verify_generated.verify_uuid_and_optional_layout_assertions("das_bindings.hpp", stripped_cpp))


if __name__ == "__main__":
    unittest.main()
