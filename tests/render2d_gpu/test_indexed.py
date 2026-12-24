"""Pure-stdlib, GPU-free contract checks for WebGL2 Render2D indexed draw and Special-A batching verification.

Honest host-only boundary:
  - Validates `verify.py` capture/batching gate logic (`verify_indexed_draws`, `verify_special_a`,
    `parse_kv_lines`) using pure Python stdlib without requiring Pillow, Emscripten, or headless Chrome.
  - Real GPU WebGL2 execution and pixel readback require running `tests/render2d_gpu/verify.py` with
    the full shader/Emscripten/Chrome/Pillow toolchain.
"""
from __future__ import annotations

from pathlib import Path
import runpy
import sys
import types
import unittest


def _load_verify_namespace() -> dict:
    verify_path = str(Path(__file__).with_name("verify.py"))
    had_pil = "PIL" in sys.modules
    prev_pil = sys.modules.get("PIL")
    injected = False
    if not had_pil:
        try:
            __import__("PIL")
        except ModuleNotFoundError:
            stub = types.ModuleType("PIL")
            stub.Image = types.SimpleNamespace(__version__="0-stdlib-stub")
            stub.ImageChops = types.SimpleNamespace()
            sys.modules["PIL"] = stub
            injected = True
    try:
        return runpy.run_path(verify_path)
    finally:
        if injected:
            sys.modules.pop("PIL", None)
        elif had_pil and sys.modules.get("PIL") is not prev_pil:
            sys.modules["PIL"] = prev_pil


_VERIFY = _load_verify_namespace()
verify_indexed_draws = _VERIFY["verify_indexed_draws"]
verify_special_a = _VERIFY["verify_special_a"]
parse_kv_lines = _VERIFY["parse_kv_lines"]


class IndexedRibbonTest(unittest.TestCase):
    def setUp(self):
        self.mesh = dict(inputs=[[0, 0x8B52, 1], [1, 0x8B52, 1]], count=66, instances=1)
        self.first = dict(self.mesh, kind="indexed", indexBound=True, indexOffset=0, indexType=0x1403,
                          restored=False)
        self.restored = dict(self.first, restored=True)
        self.quad_instanced = dict(
            inputs=[[i, 0x8B52, 1] for i in range(5)],
            kind="instanced",
            count=6,
            instances=1000,
            restored=False,
        )

    def test_indexed_before_and_after_restore(self):
        verify_indexed_draws([self.first, self.restored])

    def test_mixed_quad_and_indexed_ribbon_draws_accepted(self):
        verify_indexed_draws([self.quad_instanced, self.first, self.quad_instanced, self.restored])

    def test_expanded_arrays_rejected(self):
        # run-hp5y1r4q used this 66-vertex draw signature in both phases.
        expanded = dict(self.mesh, kind="instanced")
        with self.assertRaises(RuntimeError):
            verify_indexed_draws([expanded, expanded])

    def test_bad_first_draw_rejected(self):
        bad_fields = dict(
            kind="instanced",
            indexBound=False,
            indexOffset=2,
            indexType=0x1405,
            restored=True,
            count=24,
            instances=2,
        )
        for field, value in bad_fields.items():
            with self.subTest(field=field), self.assertRaises(RuntimeError):
                verify_indexed_draws([{**self.first, field: value}, self.restored])

        for missing_key in ("kind", "indexBound", "indexType", "indexOffset", "restored"):
            broken = dict(self.first)
            broken.pop(missing_key)
            with self.subTest(missing=missing_key), self.assertRaises(RuntimeError):
                verify_indexed_draws([broken, self.restored])

    def test_bad_second_draw_rejected(self):
        for field, value in dict(kind="instanced", indexBound=False, indexOffset=2, indexType=0x1405,
                                 restored=False, count=24, instances=2).items():
            with self.subTest(field=field), self.assertRaises(RuntimeError):
                verify_indexed_draws([self.first, {**self.restored, field: value}])

    def test_missing_restore_rejected(self):
        with self.assertRaises(RuntimeError):
            verify_indexed_draws([self.first])

    def test_swapped_restore_order_rejected(self):
        with self.assertRaises(RuntimeError):
            verify_indexed_draws([self.restored, self.first])

    def test_zero_or_extra_ribbon_draws_rejected(self):
        for label, draws in (
            ("empty", []),
            ("quad_only", [self.quad_instanced]),
            ("three_ribbon_draws", [self.first, self.restored, dict(self.restored)]),
        ):
            with self.subTest(case=label), self.assertRaises(RuntimeError):
                verify_indexed_draws(draws)

    def test_non_boolean_truthy_flags_rejected(self):
        for label, pair in (
            ("int_indexBound", [{**self.first, "indexBound": 1}, self.restored]),
            ("int_restored_false", [{**self.first, "restored": 0}, self.restored]),
            ("int_restored_true", [self.first, {**self.restored, "restored": 1}]),
            ("uint8_index_type", [{**self.first, "indexType": 0x1401}, self.restored]),
        ):
            with self.subTest(case=label), self.assertRaises(RuntimeError):
                verify_indexed_draws(pair)


class Render2DBatchingContractTest(unittest.TestCase):
    @staticmethod
    def _valid_special_a_records() -> list[dict]:
        records = []
        for name in (
            "same_tex_1k_4m", "same_tex_10k_4m", "same_tex_20k_4m", "same_tex_50k_4m",
            "atlas4_k4_20k_4m", "atlas4_k4_50k_4m",
        ):
            records.append(dict(name=name, draws=1, first=1, texSlotsFull=0, uploadChunk=0))
        for name in ("same_tex_50k_2m", "atlas4_k4_50k_2m"):
            records.append(dict(name=name, draws=2, first=1, texSlotsFull=0, uploadChunk=1))
        for name in ("atlas12_k4_1k_bench", "atlas12_k4_20k_bench", "atlas12_k4_50k_bench"):
            records.append(dict(name=name, draws=4, first=1, texSlotsFull=3, uploadChunk=0, clip=0, blend=0))
        records.append(dict(
            name="break_matrix_same_tex",
            draws=10, first=1, pipe=1, mat=1, samp=1, blend=1, clip=1, layout=1,
            group=1, texSlotsFull=1, canvas=1,
        ))
        return records

    def test_parse_kv_lines_parses_ints_strings_and_ignores_unrelated_lines(self):
        lines = [
            "unrelated key=1",
            "batch_case name=same_tex_1k_4m draws=1 delta=-2 tag=a=b bare_token",
            "batch_case_other name=ignored draws=9",
            "gpu_capture slot=0 mode=mixed indexedDraws=1 uploadedVerts=24 indices=66",
        ]
        parsed = parse_kv_lines(lines, "batch_case")
        self.assertEqual(parsed, [{"name": "same_tex_1k_4m", "draws": 1, "delta": -2, "tag": "a=b"}])
        captures = parse_kv_lines(lines, "gpu_capture")
        self.assertEqual(captures, [{"slot": 0, "mode": "mixed", "indexedDraws": 1, "uploadedVerts": 24, "indices": 66}])

    def test_verify_special_a_accepts_complete_valid_batch_suite(self):
        records = self._valid_special_a_records()
        by_name = verify_special_a(records, "unit")
        self.assertEqual(len(by_name), 12)
        self.assertEqual(by_name["same_tex_50k_4m"]["draws"], 1)
        self.assertEqual(by_name["break_matrix_same_tex"]["draws"], 10)

    def test_verify_special_a_rejects_missing_or_extra_cases(self):
        base = self._valid_special_a_records()
        with self.assertRaises(RuntimeError):
            verify_special_a(base[:-1], "unit-missing")
        with self.assertRaises(RuntimeError):
            verify_special_a([*base, dict(name="unexpected_case", draws=1, first=1)], "unit-extra")

    def test_verify_special_a_rejects_batch_regressions(self):
        mutations = (
            ("same_tex_multi_draw", "same_tex_50k_4m", {"draws": 2}),
            ("same_tex_slot_overflow", "same_tex_1k_4m", {"texSlotsFull": 1}),
            ("same_tex_unexpected_chunk", "atlas4_k4_50k_4m", {"uploadChunk": 1}),
            ("chunked_missing_split", "same_tex_50k_2m", {"draws": 1, "uploadChunk": 0}),
            ("chunked_slot_overflow", "atlas4_k4_50k_2m", {"texSlotsFull": 1}),
            ("atlas12_zero_slot_breaks", "atlas12_k4_50k_bench", {"draws": 1, "texSlotsFull": 0}),
            ("atlas12_clip_break", "atlas12_k4_20k_bench", {"clip": 1}),
            ("atlas12_blend_break", "atlas12_k4_1k_bench", {"blend": 1}),
            ("atlas12_draw_accounting_mismatch", "atlas12_k4_50k_bench", {"draws": 5}),
            ("break_matrix_wrong_total", "break_matrix_same_tex", {"draws": 9}),
            ("break_matrix_zero_pipe", "break_matrix_same_tex", {"pipe": 0}),
            ("break_matrix_zero_canvas", "break_matrix_same_tex", {"canvas": 0}),
        )
        for label, target_name, patch in mutations:
            records = self._valid_special_a_records()
            for r in records:
                if r["name"] == target_name:
                    r.update(patch)
            with self.subTest(regression=label), self.assertRaises(RuntimeError):
                verify_special_a(records, "unit-reg")


if __name__ == "__main__":
    unittest.main()
