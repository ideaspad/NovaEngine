"""GPU-free unit tests for M5 CHECK-01 verification gates (bypass, index expansion, bad bindings, recovery)."""

import runpy
import tempfile
import unittest
from pathlib import Path

from PIL import Image

MOD = runpy.run_path(str(Path(__file__).with_name("verify.py")))
audit_no_manual_bypass = MOD["audit_no_manual_bypass"]
difference = MOD["difference"]
parse_kv_lines = MOD["parse_kv_lines"]
scan_own_cpp = MOD["scan_own_cpp"]
verify_capture_records = MOD["verify_capture_records"]
verify_graph_records = MOD["verify_graph_records"]
verify_negative_records = MOD["verify_negative_records"]
verify_pixel_probes = MOD["verify_pixel_probes"]
verify_webgl2_draws = MOD["verify_webgl2_draws"]
EXPECTED_NEGATIVES = MOD["EXPECTED_NEGATIVES"]


def _valid_capture(phase, epoch):
    return dict(
        phase=phase, slot=0 if phase == "initial" else 1, epoch=epoch, batches=8, chunks=1,
        submitCalls=1, drawCalls=8, instDraws=2, indexedDraws=6, proxyDrawIndexed=6,
        proxySetIdx=6, idx16Draws=4, idx32Draws=2, scissorSets=3, indexedElems=42,
        instElems=4, verts=28, indices=42, uploadBytes=860, orderHash="abcd1234abcd1234",
    )


def _valid_shaders():
    return {
        "quad2d.frag": {"glUnits": {"SPIRV_Cross_Combinedtex0samp0": 0, "SPIRV_Cross_Combinedtex1samp1": 1}},
        "mesh2d.frag": {"glUnits": {"SPIRV_Cross_Combinedtex0samp0": 0}},
    }


def _valid_webgl2_draws():
    quad_inputs = [[0, 0x8B52, 1], [1, 0x8B50, 1], [2, 0x8DC8, 1], [3, 0x1405, 1], [4, 0x8B52, 1]]
    quad_units = {"SPIRV_Cross_Combinedtex0samp0": [0x8B5E, 0], "SPIRV_Cross_Combinedtex1samp1": [0x8B5E, 1]}
    mesh_inputs = [[0, 0x8B50, 1], [1, 0x8DC8, 1], [2, 0x8B50, 1]]
    mesh_units = {"SPIRV_Cross_Combinedtex0samp0": [0x8B5E, 0]}

    out = []
    for restored in (False, False, True, True):
        out.extend([
            dict(kind="indexed", count=12, instances=1, restored=restored, indexType=0x1403, indexOffset=0,
                 indexBound=True, scissorEnabled=True, scissorBox=[0, 0, 256, 256], inputs=mesh_inputs, units=mesh_units),
            dict(kind="indexed", count=6, instances=1, restored=restored, indexType=0x1403, indexOffset=24,
                 indexBound=True, scissorEnabled=True, scissorBox=[0, 0, 256, 256], inputs=mesh_inputs, units=mesh_units),
            dict(kind="instanced", count=6, instances=3, restored=restored, indexType=0, indexOffset=0,
                 indexBound=False, scissorEnabled=True, scissorBox=[0, 0, 256, 256], inputs=quad_inputs, units=quad_units),
            dict(kind="indexed", count=6, instances=1, restored=restored, indexType=0x1403, indexOffset=36,
                 indexBound=True, scissorEnabled=True, scissorBox=[24, 36, 84, 72], inputs=mesh_inputs, units=mesh_units),
            dict(kind="indexed", count=6, instances=1, restored=restored, indexType=0x1403, indexOffset=48,
                 indexBound=True, scissorEnabled=True, scissorBox=[24, 36, 84, 72], inputs=mesh_inputs, units=mesh_units),
            dict(kind="instanced", count=6, instances=1, restored=restored, indexType=0, indexOffset=0,
                 indexBound=False, scissorEnabled=True, scissorBox=[24, 36, 84, 72], inputs=quad_inputs, units=quad_units),
            dict(kind="indexed", count=6, instances=1, restored=restored, indexType=0x1405, indexOffset=0,
                 indexBound=True, scissorEnabled=True, scissorBox=[0, 0, 256, 256], inputs=mesh_inputs, units=mesh_units),
            dict(kind="indexed", count=6, instances=1, restored=restored, indexType=0x1405, indexOffset=24,
                 indexBound=True, scissorEnabled=True, scissorBox=[0, 0, 256, 256], inputs=mesh_inputs, units=mesh_units),
        ])
    return out


def _valid_probe_image():
    bg = (20, 28, 41, 255)
    img = Image.new("RGBA", (256, 256), bg)
    # Batch 0: Atlas A Tile 0 + Tile 1
    img.putpixel((20, 20), (220, 48, 56, 255))
    img.putpixel((32, 20), (248, 200, 48, 255))
    img.putpixel((20, 76), (24, 156, 168, 255))
    img.putpixel((40, 96), (120, 248, 96, 255))
    # Batch 1: Atlas B border, cutout showing Atlas A gold, blended cross, blended violet
    img.putpixel((42, 34), (255, 176, 32, 255))
    img.putpixel((52, 44), (248, 200, 48, 255))
    img.putpixel((62, 56), (242, 115, 148, 255))
    img.putpixel((74, 44), (58, 34, 101, 255))
    # Batch 2: InstancedQuad48B slots 0 & 1 + semi-transparent alpha blend
    img.putpixel((124, 20), (48, 104, 240, 255))
    img.putpixel((150, 40), (255, 240, 96, 255))
    img.putpixel((196, 20), (145, 40, 50, 255))
    # Batch 3/4/5: Scissor interior
    img.putpixel((30, 206), (220, 48, 56, 255))
    img.putpixel((50, 174), (160, 80, 180, 255))
    img.putpixel((78, 196), (96, 248, 255, 255))
    # Batch 6/7: Unclipped Uint32 mesh after PopClipRect
    img.putpixel((156, 160), (48, 104, 240, 255))
    img.putpixel((174, 180), (120, 248, 96, 255))
    return img


class Check01GateTest(unittest.TestCase):
    def test_valid_passes(self):
        audit_no_manual_bypass("batcher.SubmitToDevice(graphics, cfg);")
        verify_capture_records([_valid_capture("initial", 1), _valid_capture("restored", 2)], "test")
        verify_negative_records([dict(name=n, rejected=1, submits=0, ringUsed=0) for n in EXPECTED_NEGATIVES], "test")
        draws = verify_webgl2_draws(_valid_webgl2_draws(), _valid_shaders())
        self.assertEqual(draws, dict(totalDraws=32, indexedDraws=24, instancedDraws=8))

    def test_parse_kv_lines(self):
        lines = [
            "ignored line",
            "check01_capture phase=initial epoch=1 delta=-5 hash=deadbeef flag=a=b baretoken",
            "check01_capture_extra phase=bad",
            "check01_capture phase=restored epoch=2",
        ]
        parsed = parse_kv_lines(lines, "check01_capture")
        self.assertEqual(len(parsed), 2)
        self.assertEqual(
            parsed[0],
            dict(phase="initial", epoch=1, delta=-5, hash="deadbeef", flag="a=b"),
        )
        self.assertEqual(parsed[1], dict(phase="restored", epoch=2))

    def test_scan_own_cpp_zero_stl_and_header_allowlist(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            good = root / "good.cpp"
            good.write_text('#include <stdint.h>\n#include "batcher2d.hpp"\nint f() { return 0; }\n', encoding="utf-8")
            scan_own_cpp([good])

            bad_std = root / "bad_std.cpp"
            bad_std.write_text("#include <stdint.h>\n// std::vector\n", encoding="utf-8")
            with self.assertRaises(RuntimeError):
                scan_own_cpp([bad_std])

            bad_gnu = root / "bad_gnu.cpp"
            bad_gnu.write_text("#include <stdint.h>\nint __gnu_cxx = 0;\n", encoding="utf-8")
            with self.assertRaises(RuntimeError):
                scan_own_cpp([bad_gnu])

            bad_inc = root / "bad_inc.cpp"
            bad_inc.write_text("#include <vector>\n", encoding="utf-8")
            with self.assertRaises(RuntimeError):
                scan_own_cpp([bad_inc])

            bad_local = root / "bad_local.cpp"
            bad_local.write_text('#include "unlisted_private_header.hpp"\n', encoding="utf-8")
            with self.assertRaises(RuntimeError):
                scan_own_cpp([bad_local])

    def test_graph_requires_both_epochs_one_submit_no_wait_and_exact_parity(self):
        records = [dict(phase=phase, writes=4, submits=1, waits=0, drawCalls=8, uploadBytes=860, pixelDiff=0)
                   for phase in ("initial", "restored")]
        verify_graph_records(records, "test")
        for field, value in (("phase", "initial"), ("writes", 0), ("submits", 2), ("waits", 1),
                             ("drawCalls", 7), ("uploadBytes", 859), ("pixelDiff", 1)):
            bad = [dict(r) for r in records]
            bad[1][field] = value
            with self.subTest(field=field), self.assertRaises(RuntimeError):
                verify_graph_records(bad, "test")

    def test_missing_graph_draw_or_reordered_graph_index_range_rejected(self):
        draws = _valid_webgl2_draws()
        with self.assertRaises(RuntimeError):
            verify_webgl2_draws(draws[:-1], _valid_shaders())
        draws[-1]["indexOffset"] = 0
        with self.assertRaises(RuntimeError):
            verify_webgl2_draws(draws, _valid_shaders())

    def test_manual_bypass_rejected(self):
        with self.assertRaises(RuntimeError):
            audit_no_manual_bypass("// no SubmitToDevice call")
        for forbidden in (
            "enc.Draw(6, 1, 0, 0);",
            "enc.DrawIndexed(6, 1, 0, 0, 0);",
            "enc.BeginRenderPass(rp);",
            "encoder.Draw(6, 1, 0, 0);",
            "encoder.DrawIndexed(6, 1, 0, 0, 0);",
            "encoder.BeginRenderPass(rp);",
        ):
            with self.subTest(forbidden=forbidden), self.assertRaises(RuntimeError):
                audit_no_manual_bypass("batcher.SubmitToDevice(g, c); " + forbidden)
        with self.assertRaises(RuntimeError):
            bad = _valid_capture("initial", 1)
            bad["submitCalls"] = 0
            verify_capture_records([bad, _valid_capture("restored", 2)], "test")

    def test_capture_record_invariants_enforced(self):
        with self.assertRaises(RuntimeError):
            verify_capture_records([_valid_capture("initial", 1)], "test")
        with self.assertRaises(RuntimeError):
            verify_capture_records(
                [_valid_capture("initial", 1), _valid_capture("initial", 2)], "test"
            )
        # Order hash drift across context rebuild must fail.
        restored = _valid_capture("restored", 2)
        restored["orderHash"] = "0000000000000000"
        with self.assertRaises(RuntimeError):
            verify_capture_records([_valid_capture("initial", 1), restored], "test")

        # Every geometry/batch/upload invariant field must be enforced.
        mutations = (
            ("chunks", 2),
            ("batches", 7),
            ("drawCalls", 9),
            ("instDraws", 1),
            ("indexedDraws", 5),
            ("proxySetIdx", 5),
            ("idx16Draws", 3),
            ("idx32Draws", 1),
            ("scissorSets", 2),
            ("indexedElems", 41),
            ("instElems", 3),
            ("verts", 27),
            ("indices", 41),
            ("uploadBytes", 859),
        )
        for field, value in mutations:
            cap = _valid_capture("initial", 1)
            cap[field] = value
            with self.subTest(field=field), self.assertRaises(RuntimeError):
                verify_capture_records([cap, _valid_capture("restored", 2)], "test")

    def test_cpu_index_expansion_and_draw_arrays_rejected(self):
        draws = _valid_webgl2_draws()
        draws[0]["kind"] = "instanced"
        draws[0]["indexBound"] = False
        with self.assertRaises(RuntimeError):
            verify_webgl2_draws(draws, _valid_shaders())

        draws_arrays = _valid_webgl2_draws()
        draws_arrays[2]["kind"] = "arrays"
        with self.assertRaises(RuntimeError):
            verify_webgl2_draws(draws_arrays, _valid_shaders())

        cap = _valid_capture("initial", 1)
        cap["proxyDrawIndexed"] = 0
        with self.assertRaises(RuntimeError):
            verify_capture_records([cap, _valid_capture("restored", 2)], "test")

    def test_webgl2_draw_reflection_and_state_mismatches_rejected(self):
        cases = (
            ("restored_flag", 16, "restored", False),
            ("scissor_disabled", 3, "scissorEnabled", False),
            ("index_unbound", 0, "indexBound", False),
            ("wrong_index_type", 6, "indexType", 0x1403),
            ("wrong_instances", 2, "instances", 2),
            ("mesh_inputs_mismatch", 0, "inputs", [[0, 0x8B50, 1]]),
            ("mesh_units_mismatch", 0, "units", {"wrong": [0x8B5E, 0]}),
            ("quad_inputs_mismatch", 2, "inputs", [[0, 0x8B52, 1]]),
            ("quad_units_mismatch", 2, "units", {"SPIRV_Cross_Combinedtex0samp0": [0x8B5E, 1]}),
        )
        for label, draw_idx, field, value in cases:
            draws = _valid_webgl2_draws()
            draws[draw_idx][field] = value
            with self.subTest(case=label), self.assertRaises(RuntimeError):
                verify_webgl2_draws(draws, _valid_shaders())

    def test_same_epoch_after_recovery_rejected(self):
        with self.assertRaises(RuntimeError):
            verify_capture_records([_valid_capture("initial", 1), _valid_capture("restored", 1)], "test")

    def test_unrejected_negative_or_ring_leak_or_missing_negative_rejected(self):
        base = [dict(name=n, rejected=1, submits=0, ringUsed=0) for n in EXPECTED_NEGATIVES]
        for field, value in (("rejected", 0), ("submits", 1), ("ringUsed", 48)):
            bad = [dict(x) for x in base]
            bad[0][field] = value
            with self.subTest(field=field), self.assertRaises(RuntimeError):
                verify_negative_records(bad, "test")
        # Missing a required negative or adding an unknown one must fail.
        with self.assertRaises(RuntimeError):
            verify_negative_records(base[:-1], "test")
        with self.assertRaises(RuntimeError):
            verify_negative_records(base + [dict(name="neg_unexpected", rejected=1, submits=0, ringUsed=0)], "test")

    def test_wrong_scissor_rejected(self):
        draws = _valid_webgl2_draws()
        draws[3]["scissorBox"] = [0, 0, 256, 256]
        with self.assertRaises(RuntimeError):
            verify_webgl2_draws(draws, _valid_shaders())

    def test_pixel_difference_and_probe_gates(self):
        img_a = _valid_probe_image()
        img_b = img_a.copy()
        self.assertEqual(difference(img_a, img_b), dict(maxChannel=0, pixels=0))
        probes = verify_pixel_probes(img_a, "synthetic")
        self.assertEqual(probes["bg_4_4"], [20, 28, 41, 255])
        self.assertEqual(probes["uint32_atlasB_glyph"], [120, 248, 96, 255])

        # Single-channel 1-LSB pixel difference must be caught.
        img_b.putpixel((10, 10), (21, 28, 41, 255))
        self.assertEqual(difference(img_a, img_b), dict(maxChannel=1, pixels=1))

        # Hardware scissor leak on each of the 4 exterior edges must fail.
        for edge, pt in (("left", (20, 180)), ("right", (110, 180)), ("top", (60, 144)), ("bottom", (60, 224))):
            leaked = img_a.copy()
            leaked.putpixel(pt, (255, 0, 0, 255))
            with self.subTest(edge=edge), self.assertRaises(RuntimeError):
                verify_pixel_probes(leaked, "leak-" + edge)

        # Cutout failure (alpha=0 hole clobbered) and Uint32 mesh failure must fail.
        bad_cutout = img_a.copy()
        bad_cutout.putpixel((52, 44), (20, 28, 41, 255))
        with self.assertRaises(RuntimeError):
            verify_pixel_probes(bad_cutout, "bad-cutout")

        bad_u32 = img_a.copy()
        bad_u32.putpixel((174, 180), (20, 28, 41, 255))
        with self.assertRaises(RuntimeError):
            verify_pixel_probes(bad_u32, "bad-u32")


if __name__ == "__main__":
    unittest.main()
