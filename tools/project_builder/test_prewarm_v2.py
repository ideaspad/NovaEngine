"""Check the Runtime2D Web bootstrap contract against the generated shader payloads."""
from __future__ import annotations

import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from nova_builder import prewarm_v2 as prewarm


MANIFEST = "shaders/web/WebGL2/pso_prewarm.json"


def build_web():
    return prewarm.build_default_builtin_prewarm_v2(target="web", backend_type="WebGL2", build_id="web-ten")


class Runtime2DPrewarmTests(unittest.TestCase):
    def test_web_runtime_pipelines_and_integer_input_payloads(self):
        package, bundles = build_web()
        self.assertEqual((package, bundles), build_web())
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            for rel, data in bundles.items():
                (root / rel).parent.mkdir(parents=True, exist_ok=True)
                (root / rel).write_bytes(data)
            loaded = prewarm.validate_pso_prewarm_v2(
                prewarm.canonical_json_v2_bytes(package), package_root=root, manifest_rel_path=MANIFEST,
                expected_target="web", expected_backend="WebGL2", expected_build_id="web-ten",
            )
        self.assertEqual(loaded["tiers"]["bootstrap"], loaded["builtinPipelines"])
        self.assertEqual(len(loaded["builtinPipelines"]), 10)
        self.assertEqual(len(loaded["requiredVariants"]), 4)
        self.assertEqual(len(loaded["programs"]), 2)
        self.assertEqual(len(loaded["stages"]), 4)
        self.assertEqual(len(bundles), 1)
        payload = next(iter(bundles.values()))
        self.assertEqual(payload.count(b"#version 300 es"), 4)
        self.assertEqual(payload.count(b"in uvec4 color255"), 2)
        self.assertIn(b"in uint packedFlagsRaw", payload)

        one, zero, inv = "One", "Zero", "OneMinusSrcAlpha"
        states = {
            "Alpha": (True, "SrcAlpha", inv, inv),
            "Premul": (True, one, inv, inv),
            "Opaque": (False, one, zero, zero),
            "Additive": (True, "SrcAlpha", one, one),
            "Multiply": (True, "DstColor", inv, inv),
        }
        uses = {use[1]: use for use in loaded["uses"]}
        pipes = {p["pipelineKey"]: p for p in loaded["pipelines"]}
        programs = {p["programKey"]: p for p in loaded["programs"]}
        stages = {s["variantKey"]: s for s in loaded["stages"]}
        for family, stride, slots in (("Quad", 48, 4), ("Mesh", 20, 1)):
            family_programs = set()
            for mode, (enabled, src, dst, dst_alpha) in states.items():
                name = f"Runtime2D.{family}{mode}"
                use = uses[name]
                self.assertEqual(use[:-1], ["builtin", name, "main", "", "bootstrap", slots])
                pipe = pipes[use[-1]]
                self.assertEqual(pipe["colorTargets"], [
                    ["RGBA8Unorm", 15, enabled, [src, dst, "Add"], [one, dst_alpha, "Add"]]
                ])
                self.assertEqual(pipe["vertexLayout"]["buffers"], [[0, stride, family == "Quad"]])
                family_programs.add(pipe["programKey"])
            self.assertEqual(len(family_programs), 1)
            program = programs[family_programs.pop()]
            vertex = stages[program["vs"]]["reflection"]["layout"]
            self.assertEqual(vertex["resources"][0][:4], [1, 0, "buffer", 32])
            self.assertEqual([attr for attr in vertex["inputs"] if attr[1] == "u32"],
                             [[2, "u32", 4], [3, "u32", 1]] if family == "Quad" else [[1, "u32", 4]])
            self.assertEqual([p[:4] for p in stages[program["fs"]]["reflection"]["pairs"]],
                             [[0, i, 0, slots + i] for i in range(slots)])

    def test_reject_missing_and_duplicate_engine_declarations(self):
        rows = prewarm.read_builtin_passes()
        with tempfile.TemporaryDirectory() as td, patch.object(prewarm, "_BUILTIN_SHADERS_ROOT", Path(td)):
            for invalid in (rows[:-1], rows[:-1] + [rows[0]]):
                (Path(td) / "builtin_shader_passes.json").write_text(
                    json.dumps({"shaderPasses": invalid}), encoding="utf-8")
                with self.assertRaises(prewarm.ShaderPackageError) as failure:
                    prewarm.read_builtin_passes()
                self.assertEqual(failure.exception.code, "shader_coverage")

    def test_reject_self_consistent_prior_or_misassigned_web_pipelines(self):
        old = [row for row in prewarm.read_builtin_passes() if row["materialId"].endswith(("Alpha", "Premul"))]
        rows = prewarm.read_builtin_passes()
        rows[0]["state"], rows[1]["state"] = rows[1]["state"], rows[0]["state"]
        for declarations, expected in ((old, "Missing Runtime2D builtin pipelines"), (rows, "pipeline mismatch")):
            with patch.object(prewarm, "read_builtin_passes", return_value=declarations):
                package, _ = build_web()
            with self.assertRaisesRegex(prewarm.ShaderPackageError, expected) as failure:
                prewarm.validate_pso_prewarm_v2(
                    prewarm.canonical_json_v2_bytes(package), manifest_rel_path=MANIFEST)
            self.assertEqual(failure.exception.code, "shader_coverage")
