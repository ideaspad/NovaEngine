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

    def test_td019_project_shader_passes_layout_digests_and_mismatch_rejection(self):
        """TD-019: Two distinct project materials sharing identical Alpha blend produce distinct pipelines & digests,
        while layout/state/overlapping-attribute mismatches are rejected fail-closed."""
        builtin_pkg, builtin_bundles = build_web()
        base_row = prewarm.read_builtin_passes()[0]
        assert base_row["materialId"] == "Runtime2D.QuadAlpha"
        alpha_state = json.loads(json.dumps(base_row["state"]))

        # Build two distinct project passes sharing identical Alpha colorTargets & vertexLayout.
        quad_vs_stage = next(s for s in builtin_pkg["stages"] if s["request"]["shaderId"] == "Runtime2D.quad.vertex")
        quad_fs_stage = next(s for s in builtin_pkg["stages"] if s["request"]["shaderId"] == "Runtime2D.quad.fragment")
        glsl_builtins = prewarm._load_compiled_runtime2d_glsl_builtins()
        builtin_payloads = {
            quad_vs_stage["variantKey"]: glsl_builtins[("quad", "vertex")],
            quad_fs_stage["variantKey"]: glsl_builtins[("quad", "fragment")],
        }

        def _clone_stage(template_stage, *, shader_id, src_path, extra_defines, payload_suffix):
            st = json.loads(json.dumps(template_stage))
            st["request"]["shaderId"] = shader_id
            st["request"]["source"] = [src_path, prewarm.canonical_sha256_v2({"src": src_path, "d": extra_defines})]
            defs = list(st["request"]["defines"]) + list(extra_defines)
            defs.sort(key=lambda kv: kv[0].encode("utf-8"))
            st["request"]["defines"] = defs
            payload = builtin_payloads[template_stage["variantKey"]] + payload_suffix
            st["payloadSha256"] = prewarm.hashlib.sha256(payload).hexdigest()
            st["layoutSha256"] = prewarm.canonical_sha256_v2(st["reflection"]["layout"])
            st["reflectionSha256"] = prewarm.canonical_sha256_v2(st["reflection"])
            st["variantKey"] = prewarm.compute_stage_variant_key(
                target="web", backend_type="WebGL2", nvsh_version=1,
                stage=st["stage"], entry_point=st["entryPoint"], output_orientation=st["outputOrientation"],
                request=st["request"], layout_sha256=st["layoutSha256"],
            )
            return st, payload

        stages = list(builtin_pkg["stages"])
        programs = [{"vs": p["vs"], "fs": p["fs"], "linkOptions": []} for p in builtin_pkg["programs"]]
        pipelines = [
            {k: pl[k] for k in ("programKey", "vertexLayout", "primitive", "depthStencil", "colorTargets", "sampleCount")}
            for pl in builtin_pkg["pipelines"]
        ]
        uses = [list(u) for u in builtin_pkg["uses"]]
        project_passes = []
        stage_payloads = dict(builtin_payloads)

        for mat_id, pass_id, shader_prefix, define_val in (
            ("project.tint_red", "main", "Project.TintRed", "1"),
            ("project.tint_blue", "main", "Project.TintBlue", "2"),
        ):
            vs_st, vs_pay = _clone_stage(
                quad_vs_stage, shader_id=f"{shader_prefix}.vertex", src_path="shaders/tint.slang",
                extra_defines=[["TINT_VARIANT", define_val]], payload_suffix=f"\n// {shader_prefix} vs\n".encode(),
            )
            fs_st, fs_pay = _clone_stage(
                quad_fs_stage, shader_id=f"{shader_prefix}.fragment", src_path="shaders/tint.slang",
                extra_defines=[["TINT_VARIANT", define_val]], payload_suffix=f"\n// {shader_prefix} fs\n".encode(),
            )
            stages.extend([vs_st, fs_st])
            stage_payloads[vs_st["variantKey"]] = vs_pay
            stage_payloads[fs_st["variantKey"]] = fs_pay
            inp, ml, _mp, msha = prewarm.merge_program_reflection(
                vs_st["reflection"], fs_st["reflection"], is_essl=True, is_metal=False
            )
            pkey = prewarm.compute_program_key(
                target="web", backend_type="WebGL2",
                vs_key=vs_st["variantKey"], fs_key=fs_st["variantKey"],
                vs_payload_sha256=vs_st["payloadSha256"], fs_payload_sha256=fs_st["payloadSha256"],
                vs_reflection_sha256=vs_st["reflectionSha256"], fs_reflection_sha256=fs_st["reflectionSha256"],
                inputs=inp, material_layout=ml, mapping_sha256=msha, link_options=[],
            )
            programs.append({"vs": vs_st["variantKey"], "fs": fs_st["variantKey"], "linkOptions": []})
            pl_key = prewarm.compute_pipeline_key(
                program_key=pkey,
                vertex_layout=alpha_state["vertexLayout"],
                primitive=alpha_state["primitive"],
                depth_stencil=alpha_state["depthStencil"],
                color_targets=alpha_state["colorTargets"],
                sample_count=alpha_state["sampleCount"],
            )
            pipelines.append({"programKey": pkey, **alpha_state})
            uses.append(["project", mat_id, pass_id, "arena", "scene", 4, pl_key])
            project_passes.append({
                "materialId": mat_id,
                "passId": pass_id,
                "vertex": [f"{shader_prefix}.vertex", "shaders/tint.slang", "vertexMain"],
                "fragment": [f"{shader_prefix}.fragment", "shaders/tint.slang", "fragmentMain"],
                "defines": [["TINT_VARIANT", define_val]],
                "slotCounts": [4],
                "orientations": ["Direct"],
                "usage": [["scene", "arena"]],
                "state": alpha_state,
            })

        pkg = prewarm.build_pso_prewarm_v2(
            target="web", backend_type="WebGL2", build_id="web-td019",
            stages=stages, programs=programs, pipelines=pipelines, uses=uses,
        )
        bindings = prewarm.validate_project_shader_passes_package(
            pkg, project_passes, target="web", backend_type="WebGL2", build_id="web-td019"
        )
        self.assertEqual(len(bindings), 2)
        self.assertEqual([b["materialId"] for b in bindings], ["project.tint_blue", "project.tint_red"])
        # Identical Alpha blend state, yet distinct per-material pipeline keys & stage digests!
        self.assertEqual(bindings[0]["colorTargetsSha256"], bindings[1]["colorTargetsSha256"])
        self.assertNotEqual(bindings[0]["pipelineKey"], bindings[1]["pipelineKey"])
        self.assertNotEqual(bindings[0]["programKey"], bindings[1]["programKey"])
        self.assertEqual(len(bindings[0]["vsLayoutSha256"]), 64)
        self.assertEqual(len(bindings[0]["fsLayoutSha256"]), 64)
        self.assertEqual(len(bindings[0]["materialLayoutSha256"]), 64)

        # Mismatch rejection 1: declared state disagrees with compiled pipeline -> shader_pipeline
        bad_passes = json.loads(json.dumps(project_passes))
        bad_passes[0]["state"]["colorTargets"][0][2] = False
        bad_passes[0]["state"]["colorTargets"][0][3] = ["One", "Zero", "Add"]
        bad_passes[0]["state"]["colorTargets"][0][4] = ["One", "Zero", "Add"]
        with self.assertRaises(prewarm.ShaderPackageError) as err_state:
            prewarm.validate_project_shader_passes_package(
                pkg, bad_passes, target="web", backend_type="WebGL2", build_id="web-td019"
            )
        self.assertEqual(err_state.exception.code, "shader_pipeline")

        # Mismatch rejection 2: declared shaderId disagrees -> shader_stage
        bad_id = json.loads(json.dumps(project_passes))
        bad_id[0]["fragment"][0] = "Project.Wrong.fragment"
        with self.assertRaises(prewarm.ShaderPackageError) as err_id:
            prewarm.validate_project_shader_passes_package(
                pkg, bad_id, target="web", backend_type="WebGL2", build_id="web-td019"
            )
        self.assertEqual(err_id.exception.code, "shader_stage")

        # Mismatch rejection 3: overlapping vertex attribute byte ranges in same buffer slot -> shader_pipeline
        overlap_state = json.loads(json.dumps(alpha_state))
        overlap_state["vertexLayout"]["attributes"].append([5, 0, "Uint32", 28])
        with self.assertRaises(prewarm.ShaderPackageError) as err_overlap:
            prewarm._validate_pipeline_fixed_state(
                vertex_layout=overlap_state["vertexLayout"],
                primitive=overlap_state["primitive"],
                depth_stencil=overlap_state["depthStencil"],
                color_targets=overlap_state["colorTargets"],
                sample_count=overlap_state["sampleCount"],
            )
        self.assertEqual(err_overlap.exception.code, "shader_pipeline")

        # Mismatch rejection 4: reserved Runtime2D. prefix in project use -> shader_schema
        bad_pkg = json.loads(json.dumps(pkg))
        for u in bad_pkg["uses"]:
            if u[0] == "project":
                u[1] = "Runtime2D.Hijack"
                break
        bad_pkg["uses"].sort(key=lambda u: (u[0].encode(), u[1].encode(), u[2].encode(), u[3].encode(), u[4].encode(), u[5], u[6].encode()))
        with self.assertRaises(prewarm.ShaderPackageError) as err_prefix:
            prewarm.validate_pso_prewarm_v2(
                prewarm.canonical_json_v2_bytes(bad_pkg), expected_target="web", expected_backend="WebGL2"
            )
        self.assertEqual(err_prefix.exception.code, "shader_schema")
