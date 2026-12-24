#!/usr/bin/env python3
"""Unit tests for CORE-27 scriptable binding coverage, width, layout, optional & error-code auditor."""

from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import json
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
GEN_DIR = REPO_ROOT / "tools/binding_generator"
for _p in (str(HERE), str(GEN_DIR)):
    if _p not in sys.path:
        sys.path.insert(0, _p)

import audit_script_bindings as asb  # noqa: E402
import export_schema as bg_exp  # noqa: E402
import generate as bg_gen  # noqa: E402
from export_schema import SchemaError  # noqa: E402


def _make_schema(
    *,
    size: int = 64,
    alignment: int = 8,
    trivially_relocatable: bool = True,
    include_hp: bool = True,
) -> dict:
    props = [
        {
            "stableFieldId": "1001",
            "name": "score",
            "type": "Int64",
            "exactTypeGuid": "0",
            "flags": ["Readable", "Writable", "Save"],
            "defaultValue": {"type": "Int64", "value": "0"},
        }
    ]
    if include_hp:
        props.append(
            {
                "stableFieldId": "1002",
                "name": "hp",
                "type": "Int64",
                "exactTypeGuid": "0",
                "flags": ["Readable", "Writable", "Save"],
                "defaultValue": {"type": "Int64", "value": "100"},
            }
        )
    return {
        "schemaVersion": 1,
        "abi": {"major": 1, "minor": 0},
        "enums": [],
        "types": [
            {
                "guid": "9001",
                "name": "DemoState",
                "size": size,
                "alignment": alignment,
                "triviallyRelocatable": trivially_relocatable,
                "schemaVersion": 1,
                "tombstoneFieldIds": ["1099"],
                "properties": props,
                "methods": [],
                "signals": [],
            }
        ],
    }


class Core27BindingAuditTests(unittest.TestCase):
    def test_self_test_negative_and_positive_controls(self) -> None:
        self.assertEqual(asb.run_self_test(), 0)

    def test_layout_compatibility_pinpoints_size_and_alignment_drift(self) -> None:
        baseline = {
            "types": [
                {"guid": "1", "name": "Demo", "size": 64, "alignment": 8, "triviallyRelocatable": True},
            ]
        }
        same = {
            "types": [
                {"guid": "1", "name": "Demo", "size": 64, "alignment": 8, "triviallyRelocatable": True},
            ]
        }
        bad = {
            "types": [
                {"guid": "1", "name": "Demo", "size": 72, "alignment": 16, "triviallyRelocatable": False},
            ]
        }
        self.assertEqual(asb.check_layout_compatibility(baseline, same), [])
        errs = asb.check_layout_compatibility(baseline, bad)
        self.assertEqual(len(errs), 1)
        self.assertIn("LAYOUT_MISMATCH", errs[0])
        self.assertIn("size=64", errs[0])
        self.assertIn("size=72", errs[0])
        self.assertIn("alignment=8", errs[0])
        self.assertIn("alignment=16", errs[0])

    def test_layout_compatibility_pinpoints_each_axis_independently(self) -> None:
        baseline = {
            "types": [
                {"guid": "10", "name": "StableType", "size": 32, "alignment": 8, "triviallyRelocatable": True},
                {"guid": "20", "name": "MutatedType", "size": 64, "alignment": 8, "triviallyRelocatable": True},
            ]
        }
        # Size-only drift
        cand_size = {
            "types": [
                {"guid": "10", "name": "StableType", "size": 32, "alignment": 8, "triviallyRelocatable": True},
                {"guid": "20", "name": "MutatedType", "size": 80, "alignment": 8, "triviallyRelocatable": True},
            ]
        }
        errs_size = asb.check_layout_compatibility(baseline, cand_size)
        self.assertEqual(len(errs_size), 1)
        self.assertIn("MutatedType", errs_size[0])
        self.assertNotIn("StableType", errs_size[0])
        self.assertIn("size=80", errs_size[0])

        # Alignment-only drift
        cand_align = {
            "types": [
                {"guid": "10", "name": "StableType", "size": 32, "alignment": 8, "triviallyRelocatable": True},
                {"guid": "20", "name": "MutatedType", "size": 64, "alignment": 16, "triviallyRelocatable": True},
            ]
        }
        errs_align = asb.check_layout_compatibility(baseline, cand_align)
        self.assertEqual(len(errs_align), 1)
        self.assertIn("alignment=16", errs_align[0])

        # triviallyRelocatable-only drift
        cand_reloc = {
            "types": [
                {"guid": "10", "name": "StableType", "size": 32, "alignment": 8, "triviallyRelocatable": True},
                {"guid": "20", "name": "MutatedType", "size": 64, "alignment": 8, "triviallyRelocatable": False},
            ]
        }
        errs_reloc = asb.check_layout_compatibility(baseline, cand_reloc)
        self.assertEqual(len(errs_reloc), 1)
        self.assertIn("triviallyRelocatable=False", errs_reloc[0])

        # Omitted candidate type is ignored by check_layout_compatibility (caught by schema compat)
        cand_missing = {"types": [{"guid": "10", "name": "StableType", "size": 32, "alignment": 8, "triviallyRelocatable": True}]}
        self.assertEqual(asb.check_layout_compatibility(baseline, cand_missing), [])

    def test_binding_generator_abi_layout_and_compat_gates(self) -> None:
        base = _make_schema(size=64, alignment=8, trivially_relocatable=True)
        bg_gen.validate_type_layouts(base)
        self.assertEqual(bg_gen.check_schema_layout_and_compatibility(base, base), [])

        # Non-power-of-two alignment rejected fail-closed
        with self.assertRaises(SchemaError):
            bg_gen.validate_type_layouts(_make_schema(size=24, alignment=6))

        # Size not a multiple of alignment rejected fail-closed
        with self.assertRaises(SchemaError):
            bg_gen.validate_type_layouts(_make_schema(size=10, alignment=8))

        # Size/alignment/relocatable drift, misaligned size%alignment, and removed persisted field all rejected
        # BOTH via generate.py wrapper AND directly in export_schema.check_schema_compatibility!
        misaligned_errs = bg_exp.check_schema_compatibility(base, _make_schema(size=72, alignment=16))
        self.assertTrue(
            any("not a multiple of alignment" in e for e in misaligned_errs)
            and any("layout changed" in e for e in misaligned_errs),
            misaligned_errs,
        )
        for label, cand in (
            ("size", _make_schema(size=72, alignment=8)),
            ("alignment", _make_schema(size=64, alignment=16)),
            ("relocatable", _make_schema(size=64, alignment=8, trivially_relocatable=False)),
            ("drop_hp", _make_schema(include_hp=False)),
        ):
            errs = bg_gen.check_schema_layout_and_compatibility(base, cand)
            self.assertTrue(errs, f"expected compatibility failure for {label}")
            exp_errs = bg_exp.check_schema_compatibility(base, cand)
            self.assertTrue(exp_errs, f"expected export_schema compatibility failure for {label}")

    def test_bridge_parity_detects_missing_fn_on_either_side(self) -> None:
        with tempfile.TemporaryDirectory(prefix="wire07_parity_miss_") as tmp:
            base = Path(tmp)
            # Missing in Interpreter (script_bridge_das.cpp)
            d_interp = base / "miss_interp"
            asb._write_clean_synthetic_repo(d_interp)
            p_bridge = d_interp / "engine/runtime_2d/script_bridge_das.cpp"
            p_bridge.write_text(
                "\n".join(
                    ln
                    for ln in p_bridge.read_text(encoding="utf-8").splitlines()
                    if '"read_action_buffered"' not in ln
                )
                + "\n",
                encoding="utf-8",
            )
            rep_i = asb.audit_repository(d_interp)
            parity_i = [f for f in rep_i["findings"] if f["category"] == "BRIDGE_PARITY_DRIFT"]
            self.assertTrue(
                any(f["symbol"] == "read_action_buffered" and "script_bridge_das.cpp" in f["actual"] for f in parity_i),
                f"expected missing interpreter fn finding, got {parity_i}",
            )

            # Missing in NanoAOT (runtime2d_nano_aot_module.das)
            d_nano = base / "miss_nano"
            asb._write_clean_synthetic_repo(d_nano)
            p_nano = d_nano / "templates/web/runtime2d_nano_aot_module.das"
            p_nano.write_text(
                "\n".join(
                    ln
                    for ln in p_nano.read_text(encoding="utf-8").splitlines()
                    if not ln.startswith("def public read_action_buffered(")
                )
                + "\n",
                encoding="utf-8",
            )
            rep_n = asb.audit_repository(d_nano)
            parity_n = [f for f in rep_n["findings"] if f["category"] == "BRIDGE_PARITY_DRIFT"]
            self.assertTrue(
                any(
                    f["symbol"] == "read_action_buffered" and "runtime2d_nano_aot_module.das" in f["actual"]
                    for f in parity_n
                ),
                f"expected missing nano fn finding, got {parity_n}",
            )

    def test_bridge_parity_detects_signature_constant_and_behavioral_drift(self) -> None:
        with tempfile.TemporaryDirectory(prefix="wire07_parity_sig_") as tmp:
            root = Path(tmp) / "drift"
            asb._write_clean_synthetic_repo(root)

            # 1. Return-type mismatch + constant mismatch + asymmetric entity_custom latch + spatial alive-only
            p_bridge = root / "engine/runtime_2d/script_bridge_das.cpp"
            p_bridge.write_text(
                p_bridge.read_text(encoding="utf-8")
                .replace("float ReadActionXFn(", "double ReadActionXFn(")
                .replace(
                    "void Reg() {",
                    "int32_t EntityCustomFn(const ScriptWorldBridgeCtx& ctx, int32_t idx, int32_t slot) { return 0; }\n"
                    "int32_t WorldQueryRectFn(const ScriptWorldBridgeCtx& ctx) { return 0; }\n"
                    "void Reg() {\n"
                    '  das::addExtern<DAS_BIND_FUN(EntityCustomFn)>(*this, lib, "entity_custom", rd, "EntityCustomFn");\n'
                    '  das::addExtern<DAS_BIND_FUN(WorldQueryRectFn)>(*this, lib, "world_query_count_in_rect", rd, "WorldQueryRectFn");',
                ),
                encoding="utf-8",
            )
            p_nano = root / "templates/web/runtime2d_nano_aot_module.das"
            p_nano.write_text(
                p_nano.read_text(encoding="utf-8")
                + "let public SCRIPT_ERR_EXTRA = 99\n"
                + "def public entity_custom(world : Runtime2DWorldCtx; idx : int; slot : int) : int { latch_world_fault(world); return 0 }\n"
                + "def public world_query_count_in_rect(world : Runtime2DWorldCtx) : int { if (entities[i].alive == 0) { return 0 }; return 1 }\n",
                encoding="utf-8",
            )

            rep = asb.audit_repository(root)
            parity = [f for f in rep["findings"] if f["category"] == "BRIDGE_PARITY_DRIFT"]
            syms = {f["symbol"] for f in parity}
            self.assertIn("read_action_x", syms)
            self.assertIn("SCRIPT_* constants", syms)
            self.assertTrue(any("entity_custom" in s for s in syms))
            self.assertTrue(any("world_query_count_in_rect" in s for s in syms))

    def test_negative_width_truncation_and_optional_collapse_matrix(self) -> None:
        with tempfile.TemporaryDirectory(prefix="wire07_trunc_matrix_") as tmp:
            base = Path(tmp)

            # ActionId 64->32 narrowing in runtime_script_world.cpp + bridges
            d_act = base / "trunc_action"
            asb._write_clean_synthetic_repo(d_act)
            p_rsw = d_act / "engine/runtime_2d/runtime_script_world.cpp"
            p_rsw.write_text("if (snap.action > UINT32_MAX) continue;\n", encoding="utf-8")
            rep_act = asb.audit_repository(d_act)
            w_act = {f["symbol"] for f in rep_act["findings"] if f["category"] == "WIDTH_TRUNCATION"}
            self.assertTrue(any("ConsumeBufferedAction" in s for s in w_act))

            # PresSpineSetSkin + PresSpineBindSocket merged validation without UINT32_MAX preflight
            d_spine = base / "trunc_spine"
            asb._write_clean_synthetic_repo(d_spine)
            p_api = d_spine / "engine/runtime_2d/script_world_api.hpp"
            p_api.write_text(
                p_api.read_text(encoding="utf-8")
                + "\nvoid ValidatePresentationCommand() { switch (op) { case ScriptUnifiedOpCode::PresSpineSetSkin: case ScriptUnifiedOpCode::PresSpineBindSocket: break; } }\n",
                encoding="utf-8",
            )
            rep_spine = asb.audit_repository(d_spine)
            w_spine = {f["symbol"] for f in rep_spine["findings"] if f["category"] == "WIDTH_TRUNCATION"}
            self.assertTrue(any("PresSpineSetSkin" in s for s in w_spine))

            # pres_receipt_handle 32-bit slot narrowing + pres_receipt_status NotFound->0 optional ambiguity
            d_rcpt = base / "trunc_rcpt"
            asb._write_clean_synthetic_repo(d_rcpt)
            p_bridge = d_rcpt / "engine/runtime_2d/script_bridge_das.cpp"
            p_bridge.write_text(
                p_bridge.read_text(encoding="utf-8").replace(
                    "void Reg() {",
                    "uint64_t PresReceiptHandleFn(const ScriptWorldBridgeCtx& ctx) { return res.resultHandle.slot; }\n"
                    "int32_t PresReceiptStatusFn(const ScriptWorldBridgeCtx& ctx) { if (res.IsErr()) return 0; return 1; }\n"
                    "void Reg() {\n"
                    '  das::addExtern<DAS_BIND_FUN(PresReceiptHandleFn)>(*this, lib, "pres_receipt_handle", rd, "PresReceiptHandleFn");\n'
                    '  das::addExtern<DAS_BIND_FUN(PresReceiptStatusFn)>(*this, lib, "pres_receipt_status", rd, "PresReceiptStatusFn");',
                ),
                encoding="utf-8",
            )
            p_nano = d_rcpt / "templates/web/runtime2d_nano_aot_module.das"
            p_nano.write_text(
                p_nano.read_text(encoding="utf-8")
                + "def public pres_receipt_handle(world : Runtime2DWorldCtx) : uint64 { return 0ul }\n"
                + "def public pres_receipt_status(world : Runtime2DWorldCtx) : int { return 0 }\n",
                encoding="utf-8",
            )
            rep_rcpt = asb.audit_repository(d_rcpt)
            w_rcpt = {f["symbol"] for f in rep_rcpt["findings"] if f["category"] == "WIDTH_TRUNCATION"}
            o_rcpt = {f["symbol"] for f in rep_rcpt["findings"] if f["category"] == "OPTIONAL_AMBIGUITY"}
            self.assertIn("pres_receipt_handle", w_rcpt)
            self.assertTrue(any("pres_receipt_status" in s for s in o_rcpt))

    def test_missing_formal_api_domain_routing_and_cli_strict_exit_codes(self) -> None:
        with tempfile.TemporaryDirectory(prefix="wire07_missing_cli_") as tmp:
            base = Path(tmp)
            clean_dir = base / "clean"
            asb._write_clean_synthetic_repo(clean_dir)
            self.assertEqual(asb.main(["--repo", str(clean_dir), "--strict"]), 0)

            miss_dir = base / "missing_domains"
            asb._write_clean_synthetic_repo(miss_dir)
            p_api = miss_dir / "engine/runtime_2d/script_world_api.hpp"
            p_api.write_text(
                p_api.read_text(encoding="utf-8").replace(
                    "protected:",
                    "  ScriptUiStateFeedback QueryUiStateFeedback() const noexcept { return {}; }\n"
                    "  bool ConfigureCameraShake() noexcept { return false; }\n"
                    "  uint32_t BufferedActionCount() const noexcept { return 0u; }\n"
                    "  bool ValidateTicketGeneration(uint64_t g) const noexcept { return g != 0u; }\n"
                    "protected:",
                ),
                encoding="utf-8",
            )
            p_pres = miss_dir / "engine/runtime_2d/runtime_presentation_commands.cpp"
            p_pres.write_text("void CommitStagedPresentationCommands() { /* missing PresEffectBurst */ }\n", encoding="utf-8")
            p_rsw = miss_dir / "engine/runtime_2d/runtime_script_world.cpp"
            p_rsw.write_text("case StagedWave12FeelOpKind::TriggerHapticsPulse: break;\n", encoding="utf-8")

            json_out = base / "report.json"
            self.assertEqual(asb.main(["--repo", str(miss_dir), "--strict", "--json-out", str(json_out)]), 2)
            self.assertEqual(asb.main(["--repo", str(miss_dir)]), 0)
            self.assertTrue(json_out.is_file())
            payload = json.loads(json_out.read_text(encoding="utf-8"))
            missing_rows = [f for f in payload["findings"] if f["category"] == "MISSING_API"]
            err_rows = [f for f in payload["findings"] if f["category"] == "ERROR_CODE_GAP"]
            joined_missing = " | ".join(f["symbol"] for f in missing_rows)
            for sym in ("QueryUiStateFeedback", "ConfigureCameraShake", "BufferedActionCount", "ValidateTicketGeneration"):
                self.assertIn(sym, joined_missing)
            joined_err = " | ".join(f["symbol"] for f in err_rows)
            self.assertIn("PresEffectBurst", joined_err)
            self.assertIn("TriggerHapticsPulse", joined_err)

    def test_reflection_cpp_layout_guards_audited_fail_closed(self) -> None:
        with tempfile.TemporaryDirectory(prefix="wire07_refl_layout_") as tmp:
            base = Path(tmp)
            for label, rel, token in (
                ("schema_export_compat", "engine/reflection/registry/schema_export.cpp", "TypeLayoutIncompatible"),
                ("schema_export_strict", "engine/reflection/registry/schema_export.cpp", "CheckLayoutCompatibilityWith"),
                ("schema_evolution", "engine/reflection/registry/schema_evolution.cpp", "TypeLayoutChanged"),
                ("export_schema", "tools/binding_generator/export_schema.py", '"triviallyRelocatable"'),
            ):
                d = base / label
                asb._write_clean_synthetic_repo(d)
                p = d / rel
                p.write_text(p.read_text(encoding="utf-8").replace(token, "REMOVED_GUARD"), encoding="utf-8")
                rep = asb.audit_repository(d)
                layout_findings = [f for f in rep["findings"] if f["category"] == "LAYOUT_MISMATCH"]
                self.assertTrue(layout_findings, f"expected LAYOUT_MISMATCH when {label} guard removed")

    def test_live_repo_audit_enumerates_full_surface_and_pinpoints_known_defects(self) -> None:
        report = asb.audit_repository(REPO_ROOT)
        c = report["counts"]
        self.assertEqual(c["iscriptWorldPublicMethods"], 86)
        # Wave A CORE-05 (42fc2c3) added 7 full 128-bit nearest-entity functions (190 -> 197) with 1:1 parity.
        self.assertEqual(c["interpAddExternCount"], 197)
        self.assertEqual(c["nanoDefPublicCount"], 197)
        self.assertEqual(c["interpConstantCount"], 32)
        self.assertEqual(c["nanoConstantCount"], 32)
        self.assertTrue(c["errorEnumsAligned"])
        self.assertEqual(c["errorCodeEnumCount"], 29)

        by_cat = {}
        for f in report["findings"]:
            by_cat.setdefault(f["category"], []).append(f)

        # Known width truncations & optional collapse (CORE-05 legacy wrapper downgraded P0 -> P2 once 128-bit APIs exist)
        width_by_sym = {f["symbol"]: f for f in by_cat.get("WIDTH_TRUNCATION", [])}
        self.assertTrue(any("HasComboMatch" in s and width_by_sym[s]["severity"] == "P0" for s in width_by_sym))
        self.assertTrue(any("ConsumeBufferedAction" in s and width_by_sym[s]["severity"] == "P0" for s in width_by_sym))
        self.assertTrue(any("world_find_nearest_entity" in s and width_by_sym[s]["severity"] == "P2" for s in width_by_sym))
        self.assertIn("world_fixed_dt", width_by_sym)
        self.assertTrue(any("PresSpineSetSkin" in s and width_by_sym[s]["severity"] == "P0" for s in width_by_sym))

        opt_by_sym = {f["symbol"]: f for f in by_cat.get("OPTIONAL_AMBIGUITY", [])}
        self.assertTrue(any("world_find_nearest_entity" in s and opt_by_sym[s]["severity"] == "P2" for s in opt_by_sym))

        # Reflection C++ & export_schema.py layout guards are CLOSED on live repo (0 LAYOUT_MISMATCH findings!)
        self.assertEqual(by_cat.get("LAYOUT_MISMATCH", []), [])

        # Remaining runtime_2d / script bridge findings (owned by r19-core01/06/08/09/28) stay honestly tracked
        self.assertTrue(by_cat.get("MISSING_API"))
        self.assertTrue(by_cat.get("ERROR_CODE_GAP"))
        parity_syms = {f["symbol"] for f in by_cat.get("BRIDGE_PARITY_DRIFT", [])}
        self.assertTrue(any("entity_custom" in s for s in parity_syms))

    def test_zero_pycache_created(self) -> None:
        self.assertTrue(sys.dont_write_bytecode)
        self.assertFalse((HERE / "__pycache__").exists())
        self.assertFalse((GEN_DIR / "__pycache__").exists())


if __name__ == "__main__":
    unittest.main()
