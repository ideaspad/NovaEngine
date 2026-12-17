"""GPU-free unit tests for M5 CHECK-01 verification gates (bypass, index expansion, bad bindings, recovery)."""

import runpy
import unittest
from pathlib import Path

MOD = runpy.run_path(str(Path(__file__).with_name("verify.py")))
audit_no_manual_bypass = MOD["audit_no_manual_bypass"]
verify_capture_records = MOD["verify_capture_records"]
verify_graph_records = MOD["verify_graph_records"]
verify_negative_records = MOD["verify_negative_records"]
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


class Check01GateTest(unittest.TestCase):
    def test_valid_passes(self):
        audit_no_manual_bypass("batcher.SubmitToDevice(graphics, cfg);")
        verify_capture_records([_valid_capture("initial", 1), _valid_capture("restored", 2)], "test")
        verify_negative_records([dict(name=n, rejected=1, submits=0, ringUsed=0) for n in EXPECTED_NEGATIVES], "test")
        draws = verify_webgl2_draws(_valid_webgl2_draws(), _valid_shaders())
        self.assertEqual(draws, dict(totalDraws=32, indexedDraws=24, instancedDraws=8))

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
        with self.assertRaises(RuntimeError):
            audit_no_manual_bypass("batcher.SubmitToDevice(g, c); enc.DrawIndexed(6, 1, 0, 0, 0);")
        with self.assertRaises(RuntimeError):
            bad = _valid_capture("initial", 1)
            bad["submitCalls"] = 0
            verify_capture_records([bad, _valid_capture("restored", 2)], "test")

    def test_cpu_index_expansion_rejected(self):
        draws = _valid_webgl2_draws()
        draws[0]["kind"] = "instanced"
        draws[0]["indexBound"] = False
        with self.assertRaises(RuntimeError):
            verify_webgl2_draws(draws, _valid_shaders())

        cap = _valid_capture("initial", 1)
        cap["proxyDrawIndexed"] = 0
        with self.assertRaises(RuntimeError):
            verify_capture_records([cap, _valid_capture("restored", 2)], "test")

    def test_same_epoch_after_recovery_rejected(self):
        with self.assertRaises(RuntimeError):
            verify_capture_records([_valid_capture("initial", 1), _valid_capture("restored", 1)], "test")

    def test_unrejected_negative_or_ring_leak_rejected(self):
        base = [dict(name=n, rejected=1, submits=0, ringUsed=0) for n in EXPECTED_NEGATIVES]
        for field, value in (("rejected", 0), ("submits", 1), ("ringUsed", 48)):
            bad = [dict(x) for x in base]
            bad[0][field] = value
            with self.subTest(field=field), self.assertRaises(RuntimeError):
                verify_negative_records(bad, "test")

    def test_wrong_scissor_rejected(self):
        draws = _valid_webgl2_draws()
        draws[3]["scissorBox"] = [0, 0, 256, 256]
        with self.assertRaises(RuntimeError):
            verify_webgl2_draws(draws, _valid_shaders())


if __name__ == "__main__":
    unittest.main()
