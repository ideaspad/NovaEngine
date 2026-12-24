#!/usr/bin/env python3
"""Unit tests for CORE-27 scriptable binding coverage, width, layout, optional & error-code auditor."""

from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import audit_script_bindings as asb  # noqa: E402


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

    def test_live_repo_audit_enumerates_full_surface_and_pinpoints_known_defects(self) -> None:
        report = asb.audit_repository(REPO_ROOT)
        c = report["counts"]
        self.assertEqual(c["iscriptWorldPublicMethods"], 86)
        self.assertEqual(c["interpAddExternCount"], 190)
        self.assertEqual(c["nanoDefPublicCount"], 190)
        self.assertEqual(c["interpConstantCount"], 32)
        self.assertEqual(c["nanoConstantCount"], 32)
        self.assertTrue(c["errorEnumsAligned"])
        self.assertEqual(c["errorCodeEnumCount"], 29)

        by_cat = {}
        for f in report["findings"]:
            by_cat.setdefault(f["category"], []).append(f)

        # Known P0 width truncations & optional collapse
        width_syms = {f["symbol"] for f in by_cat.get("WIDTH_TRUNCATION", [])}
        self.assertTrue(any("HasComboMatch" in s for s in width_syms))
        self.assertTrue(any("ConsumeBufferedAction" in s for s in width_syms))
        self.assertIn("world_find_nearest_entity", width_syms)
        self.assertIn("world_fixed_dt", width_syms)
        self.assertTrue(any("PresSpineSetSkin" in s for s in width_syms))

        opt_syms = {f["symbol"] for f in by_cat.get("OPTIONAL_AMBIGUITY", [])}
        self.assertIn("world_find_nearest_entity", opt_syms)

        # Layout & missing APIs & error-code / parity findings
        self.assertTrue(by_cat.get("LAYOUT_MISMATCH"))
        self.assertTrue(by_cat.get("MISSING_API"))
        self.assertTrue(by_cat.get("ERROR_CODE_GAP"))
        parity_syms = {f["symbol"] for f in by_cat.get("BRIDGE_PARITY_DRIFT", [])}
        self.assertTrue(any("entity_custom" in s for s in parity_syms))


if __name__ == "__main__":
    unittest.main()
