"""G06 / SL-01..05 request, NVSH v1, SHADER_PACKAGE v2, samples, and optional SDK regression tests."""
from dataclasses import replace
from copy import deepcopy
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

from nova_shader.catalog import BASE, catalog
from nova_shader.compiler import (Compiler, INDEX, _key, _variant_identities, bind_variant, load_variant,
                                  pipeline_layout, pipeline_remap)
from nova_shader.container import (
    assemble_unified_v3,
    build_pipeline_record_v3,
    build_program_record_v3,
    build_stage_record_v3,
    emit_unified_v3_container,
    validate_unified_v3,
)
from nova_shader.metal_bundle import (
    MIN_IOS_BASELINE,
    MIN_MSL_BASELINE,
    metal_bindings,
    parse_nvsh_v2,
    serialize_nvsh_v2,
    validate_device_library,
)
from nova_shader.nvsh import (
    BACKEND_ENUM,
    NvshSamplerRemap,
    NvshStageEntry,
    NvshUniformRemap,
    compute_canonical_variant_hash64,
    parse_nvsh_v1,
    serialize_nvsh_v1,
    validate_payload_for_target,
)
from nova_shader.package_v2 import (
    PackageError,
    _publish_pair,
    _stage_sources,
    assemble_prewarm_v2,
    build_pipeline_record,
    build_program_record,
    build_stage_record,
    compile_unified_v2_package,
    merge_program_reflection,
    validate_fixed_state,
    validate_pass_spec,
    validate_prewarm_v2,
    validate_project_config_no_legacy,
    validate_reflection_v2,
)
from nova_shader.reflection import attributes, reflect_to_v2, validate_stage_varying_interface
from nova_shader.request import (
    Request,
    ROOT,
    ShaderError,
    canonical,
    canonical_v2,
    digest,
    hash_v2,
    normalize,
    parse_strict_json,
    validate_rel_path,
)
from nova_shader.samples import (
    EXPECTED_DUAL_SAMPLER_MAPPING_SHA256,
    EXPECTED_EMPTY_MAPPING_SHA256,
    SAMPLE_BUILTIN_PASSES,
    SAMPLE_PROJECT_PASSES,
    build_negative_samples,
    build_positive_sample_package,
    export_handoff_samples,
    verify_negative_samples,
)
from nova_shader.toolchain import Toolchain
from verify import DEFAULT, tree

_SDK_PROBE = Toolchain.probe()


def setUpModule():
    DEFAULT.mkdir(parents=True, exist_ok=True)
    for key in ("TEMP", "TMP", "TMPDIR"):
        previous = os.environ.get(key)
        if previous is None:
            unittest.addModuleCleanup(os.environ.pop, key)
        else:
            unittest.addModuleCleanup(os.environ.__setitem__, key, previous)
        os.environ[key] = str(DEFAULT)


class Sandbox(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(TemporaryDirectory(dir=DEFAULT)))
        self.output = self.root / "package"
        self.vs, self.fs, self.vert, self.frag = catalog()[:4]

    def write(self, name, body):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(body.encode())

    def expect(self, code, function, *args, **kwargs):
        with self.assertRaises(ShaderError) as caught:
            function(*args, **kwargs)
        self.assertEqual(caught.exception.code, code, str(caught.exception))
        return caught.exception


class RequestTests(Sandbox):
    def test_v2_identity_covers_code_generator_and_loaded_libraries(self):
        tools = Toolchain.__new__(Toolchain)
        names = ("slangc", "spirv-val", "spirv-cross", "glslangValidator")
        tools.paths = {n: self.root / (n + ".exe") for n in names}
        tools.dll = self.root / "spirv-cross-c-shared.dll"
        tools.generator_sha256 = "1" * 64
        tools.identity = {
            "versions": {n: "test-version" for n in names},
            "sha256": {p.name: digest(p.name.encode()) for p in
                       (*tools.paths.values(), tools.dll, self.root / "slang-compiler.dll")},
        }
        rows = tools.v2_tools("slang", include_es=True)
        self.assertEqual(rows, sorted(rows))
        self.assertEqual({row[0] for row in rows}, {*names, "nova-shader", "spirv-cross-c-shared", "slang-compiler"})
        self.assertNotIn("slang-compiler", {row[0] for row in tools.v2_tools("glsl450")})
        tools.identity["sha256"][tools.dll.name] = "2" * 64
        self.assertNotEqual(rows, tools.v2_tools("slang", include_es=True))
        opts = tools.v2_options("slang", "vertex", "OffscreenFbo", is_essl=True)
        self.assertIn(["spirv-cross", ["--reflect"]], opts)
        self.assertIn("--flip-vert-y", opts[-2][1])

    def test_repo_relative_canonical_request(self):
        a = normalize(replace(self.vs, defines=("Z", "A=-3"), profiles=("glsl_es300",)))
        for path in (str(ROOT / self.vs.source), self.vs.source.replace("/", "\\"), "./" + self.vs.source):
            b = normalize(replace(self.vs, source=path, defines=("A=-3", "Z=1")))
            self.assertEqual(a, b)
        self.assertNotIn(str(ROOT).encode(), canonical(a.spec))
        self.assertEqual(list(a.files), sorted([self.vs.source,
                         BASE + "shared/draw.slang", BASE + "shared/frame.slang", BASE + "shared/sprite_effect.slang"]))
        self.assertEqual(a.spec["depDigests"], {name: digest(data) for name, data in a.files.items()})

    def test_variant_separates_options_from_content(self):
        requests = [self.vs, replace(self.vs, entry="other"), replace(self.vs, stage="fragment"),
                    replace(self.vs, defines=("Z",)), replace(self.vs, profiles=("spirv13",)),
                    replace(self.vs, surface="fbo")]
        self.assertEqual(len({normalize(r).variant for r in requests}), len(requests))
        self.assertEqual(normalize(self.vs).variant, normalize(catalog()[4]).variant)

    def test_bad_requests(self):
        for req, code in [(replace(self.vs, entry="!"), "entry"), (replace(self.vs, stage=""), "stage"),
                          (replace(self.vs, shader_id="../oops"), "id"), (replace(self.vs, profiles=()), "profile"),
                          (replace(self.vs, profiles=("es310",)), "profile"), (replace(self.vert, entry="x"), "entry"),
                          (replace(self.vert, stage="compute"), "stage"),
                          (replace(self.vs, defines=("T=__DATE__",)), "volatile"),
                          (replace(self.vs, defines=("X", "X")), "define"),
                          (replace(self.vs, defines=("X=a\nb",)), "define")]:
            with self.subTest(req=req):
                self.expect(code, normalize, req)

    def test_recursive_relative_include_and_comments(self):
        self.write("main.slang", '// #include "missing"\n#include "sub/a"\n/*\n#include "alsoMissing"\n*/')
        self.write("sub/a", '# include "../b" // note')
        self.write("b", "void test() {}")
        req = Request("main", "main.slang", "test", "vertex")
        self.assertEqual(list(normalize(req, self.root).files), ["b", "main.slang", "sub/a"])
        self.write("b", '#include "sub/a"')
        self.expect("cycle", normalize, req, self.root)

    def test_bad_includes_and_host_noise(self):
        for line, code in [('#include "missing"', "include"), ('#include "../other"', "path"),
                           ("#include FILE", "include"), ("import example;", "include"),
                           ("int x = __TIME__;", "volatile")]:
            self.write("a.slang", "\n" + line)
            err = self.expect(code, normalize, replace(self.vs, source="a.slang"), self.root)
            if code != "path":
                self.assertEqual((err.source, err.line), ("a.slang", 2))

    def test_vertex_layout_sorted_and_validated(self):
        inputs = [{"location": 3, "type": "vec2"}, {"location": 0, "type": "float"}]
        result = attributes(inputs, "a")
        self.assertEqual(result["buffers"][0]["stride"], 12)
        self.assertEqual(result["attributes"][1]["offset"], 4)
        self.expect("vertex", attributes, inputs + inputs, "a")
        self.expect("vertex", attributes, [{"type": "vec2", "location": 16}], "a")
        self.expect("vertex", attributes, [{"type": "mat4", "location": 0}], "a")

    def test_toolchain_fails_closed_without_hardcoded_paths(self):
        missing_dir = self.root / "no_sdk_here"
        missing_dir.mkdir()
        probe = Toolchain.probe(sdk=missing_dir, slang=missing_dir / "slangc.exe", toolchain_root=missing_dir)
        # Ensure discovery does not silently invent a hardcoded C:/AA path
        src = (ROOT / "tools/shader_compiler/nova_shader/toolchain.py").read_text(encoding="utf-8")
        self.assertNotIn("C:/AA", src)
        if not _SDK_PROBE["available"]:
            self.assertFalse(probe["available"])
            self.expect("toolchain", Toolchain, missing_dir, missing_dir / "slangc.exe", missing_dir)


class PackageV2AndNvshTests(Sandbox):
    def test_vulkan11_spirv_header_versions(self):
        def validate(version):
            validate_payload_for_target(
                target_backend="Vulkan", payload_format="Spirv13", stage="vertex",
                payload=struct.pack("<5I", 0x07230203, version, 0, 1, 0), entry_point="main")

        for minor in range(4):
            validate(0x00010000 | minor << 8)
        for version in (0x00010201, 0x00010400, 0x00010500, 0x00010600):
            with self.subTest(version=hex(version)):
                self.expect("shader_stage", validate, version)

    def test_manifest_replace_failure_preserves_previous_bundle(self):
        dest = self.output / "shaders" / "web" / "WebGL2"
        args = (self.output.resolve(), dest, "shaders.nvsh")
        real_replace = Path.replace

        def deny_manifest(source, target):
            if target.name == "pso_prewarm.json":
                raise PermissionError("manifest locked")
            return real_replace(source, target)

        for previous in (False, True):
            if previous:
                _publish_pair(*args, b"original", b"old-index")
            before = tree(self.output)
            with patch.object(Path, "replace", deny_manifest), self.assertRaises(PermissionError):
                _publish_pair(*args, b"candidate", b"new-index")
            self.assertEqual(tree(self.output), before)
        self.expect("shader_artifact", _publish_pair, self.output.resolve(), self.root, "test.nvsh", b"a", b"b")
        _publish_pair(*args, b"candidate", b"new-index")
        self.assertEqual((dest / "shaders.nvsh").read_bytes(), b"candidate")
        self.assertEqual((dest / "pso_prewarm.json").read_bytes(), b"new-index")

    def test_source_identity_uses_one_snapshot_across_stages(self):
        self.write("main.slang", '#include "shared.slang"\n')
        self.write("shared.slang", "original")
        inputs = normalize(Request("main", "main.slang", "vs", "vertex"), self.root).spec
        self.write("shared.slang", "changed")
        frozen = {}
        _, deps = _stage_sources(inputs, frozen)
        self.assertEqual(deps, [["shared.slang", digest(b"original")]])
        next_stage = normalize(Request("main", "main.slang", "fs", "fragment"), self.root).spec
        self.expect("shader_artifact", _stage_sources, next_stage, frozen)
        self.assertEqual(frozen["shared.slang"], digest(b"original"))

    def test_slot_count_must_match_compiled_fragment_variant(self):
        root = build_positive_sample_package(target="web", backend_type="WebGL2")["manifest"]
        for material, original, invalid in (("Runtime2D.QuadAlpha", 4, 0),
                                             ("Runtime2D.QuadAlpha", 4, 8),
                                             ("fx.tint", 0, 1)):
            with self.subTest(material=material, k=invalid):
                bad = deepcopy(root)
                for use in bad["uses"]:
                    if use[1] == material and use[5] == original:
                        use[5] = invalid
                self.assertNotEqual(root, bad)
                bad["uses"].sort()
                self.expect("shader_coverage", validate_prewarm_v2, canonical_v2(bad))

    def test_reject_implicit_bool_number_conversion_in_derived_tables(self):
        root = build_positive_sample_package(target="web", backend_type="WebGL2")["manifest"]
        for table in ("inputs", "materialLayout", "mapping"):
            with self.subTest(table=table):
                # Wire decoding breaks aliases between reflected and derived fields.
                bad = json.loads(canonical_v2(root))
                if table == "mapping":
                    entry = next(p[table]["pairs"][0] for p in bad["programs"] if p[table]["pairs"])
                    entry[4] = False
                else:
                    entry = next(p[table][0] for p in bad["programs"] if p[table])
                    entry[0] = float(entry[0])
                self.expect("shader_program", validate_prewarm_v2, canonical_v2(bad))

    def test_invalid_enum_containers_are_diagnosed(self):
        for field in ("primitive", "depthStencil", "colorTargets", "orientations"):
            with self.subTest(field=field):
                spec = deepcopy(SAMPLE_PROJECT_PASSES[0])
                if field == "orientations":
                    spec[field][0] = []
                elif field == "colorTargets":
                    spec["state"][field][0][0] = {}
                else:
                    spec["state"][field][0] = []
                self.expect("shader_schema", validate_pass_spec, spec, source="project")

    def test_cross_impl_sha256_vectors_exact(self):
        # SHADER_PACKAGE.md §6 exact vectors
        vs_empty = {"layout": {"inputs": [], "resources": []}, "blocks": [], "pairs": [], "metalBindings": []}
        fs_dual = {
            "layout": {
                "inputs": [],
                "resources": [[2, 0, "texture", 0, []], [2, 1, "sampler", 0, []], [2, 2, "sampler", 0, []]],
            },
            "blocks": [],
            "pairs": [[2, 0, 2, 1, "zNearest", False], [2, 0, 2, 2, "aLinear", False]],
            "metalBindings": [],
        }
        _, _, mapping_dual, sha_dual = merge_program_reflection(vs_empty, fs_dual, target="web", backend_type="WebGL2")
        self.assertEqual(
            canonical_v2(mapping_dual),
            b'{"blocks":[],"metalBindings":[],"pairs":[[2,0,2,1,0,[[2,"zNearest",false]]],[2,0,2,2,1,[[2,"aLinear",false]]]]}',
        )
        self.assertEqual(sha_dual, EXPECTED_DUAL_SAMPLER_MAPPING_SHA256)

        _, _, mapping_empty, sha_empty = merge_program_reflection(vs_empty, vs_empty, target="web", backend_type="WebGL2")
        self.assertEqual(canonical_v2(mapping_empty), b'{"blocks":[],"metalBindings":[],"pairs":[]}')
        self.assertEqual(sha_empty, EXPECTED_EMPTY_MAPPING_SHA256)

    def test_path_validation_rules(self):
        self.assertEqual(validate_rel_path("shaders/web/WebGL2/shaders.nvsh", "p"), "shaders/web/WebGL2/shaders.nvsh")
        for bad in ("", "/abs", "a//b", "a/./b", "a/../b", "a\\b", "c:a", "a%20b", "a\nb"):
            with self.subTest(bad=bad):
                self.expect("shader_artifact", validate_rel_path, bad, "p")

    def test_unified_pass_spec_validation_and_legacy_rejection(self):
        for spec in SAMPLE_BUILTIN_PASSES:
            validate_pass_spec(spec, source="builtin")
        for spec in SAMPLE_PROJECT_PASSES:
            validate_pass_spec(spec, source="project")
        # Project cannot use reserved Runtime2D. prefix
        bad_prefix = dict(SAMPLE_PROJECT_PASSES[0], materialId="Runtime2D.Hijack")
        self.expect("shader_schema", validate_pass_spec, bad_prefix, source="project")
        # Project cannot self-define NOVA_TEXTURE_SLOTS
        bad_slots_def = dict(SAMPLE_PROJECT_PASSES[0], defines=[["NOVA_TEXTURE_SLOTS", "4"]])
        self.expect("shader_schema", validate_pass_spec, bad_slots_def, source="project")
        # Legacy fields rejected on v2 export
        self.expect("shader_schema", validate_project_config_no_legacy, {"shaderVariants": [{"variantKey": "x"}]})
        self.expect("shader_schema", validate_project_config_no_legacy, {"requiredShaderVariants": ["x"]})
        self.expect("shader_schema", validate_project_config_no_legacy, {"shaderVariants": 1})
        self.expect("shader_schema", parse_strict_json, b'{"value":1e999}', require_canonical=True)

    def test_reflect_to_v2_preserves_dual_sampler_and_integer_inputs(self):
        legacy = {
            "stage": "fragment",
            "request": {"source": "shaders/dual.frag"},
            "pushConstants": [],
            "vertexLayout": {"attributes": [], "buffers": []},
            "groups": [
                {"group": 0, "entries": []},
                {"group": 1, "entries": []},
                {"group": 2, "entries": [
                    {"binding": 0, "name": "imageA", "type": "SampledTexture", "count": 1, "visibility": 2},
                    {"binding": 1, "name": "first", "type": "Sampler", "count": 1, "visibility": 2},
                    {"binding": 2, "name": "second", "type": "Sampler", "count": 1, "visibility": 2},
                ]},
                {"group": 3, "entries": []},
            ],
            "backendBindingRemap": {
                "uniformBlocks": [],
                "combinedSamplers": [
                    {"image": [2, 0], "sampler": [2, 1], "uniform": "zNearest", "textureUnit": 0},
                    {"image": [2, 0], "sampler": [2, 2], "uniform": "aLinear", "textureUnit": 1},
                ],
            },
        }
        refl_v2 = reflect_to_v2(legacy, target="web", backend_type="WebGL2")
        self.assertEqual(len(refl_v2["pairs"]), 2)
        vs_empty = {"layout": {"inputs": [], "resources": []}, "blocks": [], "pairs": [], "metalBindings": []}
        _, _, _, msha = merge_program_reflection(vs_empty, refl_v2, target="web", backend_type="WebGL2")
        self.assertEqual(msha, EXPECTED_DUAL_SAMPLER_MAPPING_SHA256)
        metal = reflect_to_v2(legacy, target="ios", backend_type="Metal")
        self.assertEqual(metal["metalBindings"], [
            [2, 0, 0, "texture", 0], [2, 1, 0, "sampler", 0], [2, 2, 0, "sampler", 1],
        ])

        # Vulkan SPIR-V-only builds (no backendBindingRemap) preserve pairs via combinedSamplerPairs
        legacy_vk = dict(legacy)
        del legacy_vk["backendBindingRemap"]
        legacy_vk["combinedSamplerPairs"] = [
            {"image": [2, 0], "sampler": [2, 1]},
            {"image": [2, 0], "sampler": [2, 2]},
        ]
        vk_refl = reflect_to_v2(legacy_vk, target="android", backend_type="Vulkan")
        self.assertEqual(vk_refl["pairs"], [[2, 0, 2, 1, "", False], [2, 0, 2, 2, "", False]])

    def test_ubo_single_element_and_multidim_arrays_and_empty_defines_and_varyings(self):
        # 1-element array -> arrayStride forced to 0; 2x3 float4 array -> flattened count=6, stride=16
        legacy = {
            "stage": "vertex",
            "request": {"source": "shaders/ubo.slang"},
            "pushConstants": [],
            "vertexLayout": {"attributes": [], "buffers": []},
            "groups": [
                {"group": 0, "entries": [
                    {
                        "binding": 0,
                        "name": "Params",
                        "type": "UniformBuffer",
                        "count": 1,
                        "visibility": 1,
                        "blockSize": 112,
                        "members": [
                            {"name": "single", "type": "vec4", "offset": 0, "size": 16,
                             "array": [1], "arrayStride": 16, "matrixStride": 0, "rowMajor": False},
                            {"name": "grid", "type": "vec4", "offset": 16, "size": 96,
                             "array": [2, 3], "arrayStride": 48, "matrixStride": 0, "rowMajor": False},
                        ],
                    }
                ]},
                {"group": 1, "entries": []},
                {"group": 2, "entries": []},
                {"group": 3, "entries": []},
            ],
            "combinedSamplerPairs": [],
        }
        v2 = reflect_to_v2(legacy, target="android", backend_type="Vulkan")
        members = v2["layout"]["resources"][0][4]
        self.assertEqual(members[0], ["single", "f32", 4, 1, 0, 16, 1, 0, 0, False])
        self.assertEqual(members[1], ["grid", "f32", 4, 1, 16, 96, 6, 16, 0, False])

        # Empty-value macro accepted cleanly by normalize()
        norm_empty = normalize(replace(self.vs, defines=("EMPTY_FLAG=", "A=1")))
        self.assertEqual(norm_empty.spec["defines"], {"A": "1", "EMPTY_FLAG": ""})

        # Leading slash and backslash includes rejected even on Windows
        for bad_inc in ('#include "/etc/passwd"', '#include "sub\\\\file.slang"'):
            self.write("inc_bad.slang", "\n" + bad_inc)
            self.expect("include", normalize, replace(self.vs, source="inc_bad.slang"), self.root)

        # Offline VS/FS varying mismatch rejected cleanly
        vs_if = {"stageInterface": {"inputs": [], "outputs": [{"location": 0, "type": "vec4"}]}}
        fs_ok = {"stageInterface": {"inputs": [{"location": 0, "type": "vec4"}], "outputs": []}}
        fs_bad_loc = {"stageInterface": {"inputs": [{"location": 1, "type": "vec4"}], "outputs": []}}
        fs_bad_type = {"stageInterface": {"inputs": [{"location": 0, "type": "vec2"}], "outputs": []}}
        validate_stage_varying_interface(vs_if, fs_ok)
        self.expect("shader_program", validate_stage_varying_interface, vs_if, fs_bad_loc)
        self.expect("shader_program", validate_stage_varying_interface, vs_if, fs_bad_type)

    def test_security_bounds_and_mandatory_offline_negatives(self):
        # 1. Deeply nested JSON -> ShaderError("shader_schema"), never RecursionError (#236)
        deep_json = (b"[" * 2000) + (b"]" * 2000)
        self.expect("shader_schema", parse_strict_json, deep_json)
        self.expect("shader_schema", validate_prewarm_v2, deep_json)

        # 2. Duplicate same-value defines accepted; conflicting macro values rejected (#360)
        dup_ok = dict(SAMPLE_PROJECT_PASSES[0], defines=[["MODE", "A"], ["MODE", "A"]])
        validate_pass_spec(dup_ok, source="project")
        dup_conflict = dict(SAMPLE_PROJECT_PASSES[0], defines=[["MODE", "A"], ["MODE", "B"]])
        self.expect("shader_schema", validate_pass_spec, dup_conflict, source="project")

        # 3. Conflicting payload/reflection for identical variantKey rejected (#360)
        web = build_positive_sample_package(target="web", backend_type="WebGL2")
        st0 = dict(web["manifest"]["stages"][0])
        st0_conflict = dict(st0, payloadSha256="cd" * 32)
        self.expect(
            "shader_stage",
            assemble_prewarm_v2,
            target="web",
            backend_type="WebGL2",
            build_id=web["buildId"],
            stages=[st0, st0_conflict, *web["manifest"]["stages"][1:]],
            programs=web["manifest"]["programs"],
            pipelines=web["manifest"]["pipelines"],
            uses=web["manifest"]["uses"],
        )

        # 4. Malformed UBO layouts (overlap, OOB, small matrixStride) & unexpanded resource array (#360)
        def _ubo_refl(block_size, members):
            return {
                "layout": {"inputs": [], "resources": [[0, 0, "buffer", block_size, members]]},
                "blocks": [[0, 0, "U", False]],
                "pairs": [],
                "metalBindings": [],
            }

        self.expect(
            "shader_stage",
            validate_reflection_v2,
            _ubo_refl(32, [["a", "f32", 4, 1, 0, 16, 1, 0, 0, False], ["b", "f32", 4, 1, 8, 16, 1, 0, 0, False]]),
            stage="vertex",
            target="web",
            backend_type="WebGL2",
        )
        self.expect(
            "shader_stage",
            validate_reflection_v2,
            _ubo_refl(16, [["a", "f32", 4, 1, 8, 16, 1, 0, 0, False]]),
            stage="vertex",
            target="web",
            backend_type="WebGL2",
        )
        self.expect(
            "shader_stage",
            validate_reflection_v2,
            _ubo_refl(64, [["m", "f32", 4, 4, 0, 64, 1, 0, 8, False]]),
            stage="vertex",
            target="web",
            backend_type="WebGL2",
        )
        legacy_arr = {
            "stage": "fragment",
            "request": {"source": "shaders/arr.slang"},
            "pushConstants": [],
            "vertexLayout": {"attributes": [], "buffers": []},
            "groups": [
                {"group": 0, "entries": [{"binding": 0, "name": "texArr", "type": "SampledTexture", "count": 4, "visibility": 2}]},
                {"group": 1, "entries": []},
                {"group": 2, "entries": []},
                {"group": 3, "entries": []},
            ],
        }
        self.expect("shader_stage", reflect_to_v2, legacy_arr, target="web", backend_type="WebGL2")

        # Huge crafted struct array count fails closed without OOM (#236)
        legacy_huge = {
            "stage": "vertex",
            "request": {"source": "shaders/huge.slang"},
            "pushConstants": [],
            "vertexLayout": {"attributes": [], "buffers": []},
            "groups": [
                {"group": 0, "entries": [{
                    "binding": 0, "name": "Big", "type": "UniformBuffer", "count": 1, "visibility": 1, "blockSize": 16,
                    "members": [{
                        "name": "arr", "type": "Inner", "offset": 0, "size": 16,
                        "array": [10000000], "arrayStride": 16, "matrixStride": 0, "rowMajor": False,
                        "members": [{"name": "x", "type": "vec4", "offset": 0, "size": 16, "array": [], "arrayStride": 0, "matrixStride": 0, "rowMajor": False}],
                    }],
                }]},
                {"group": 1, "entries": []},
                {"group": 2, "entries": []},
                {"group": 3, "entries": []},
            ],
        }
        self.expect("shader_stage", reflect_to_v2, legacy_huge, target="web", backend_type="WebGL2")

        # 5. Compressed formats rejected in colorTargets (#236/#360)
        for bad_fmt in ("BC7RGBAUnorm", "ETC2RGBA8Unorm", "ASTC4x4Unorm", "R32Uint"):
            bad_state = dict(SAMPLE_PROJECT_PASSES[0]["state"])
            bad_state["colorTargets"] = [[bad_fmt, 15, False, ["One", "Zero", "Add"], ["One", "Zero", "Add"]]]
            self.expect("shader_pipeline", validate_fixed_state, bad_state)

        # 6. DXBC part_count overflow check (#378) and real non-4B-multiple DXC/Slang DXIL acceptance (#472/#503)
        bad_dxbc = bytearray(32)
        struct.pack_into("<I", bad_dxbc, 0, 0x43425844)
        struct.pack_into("<III", bad_dxbc, 20, 1, 32, 0xFFFFFFFF)
        self.expect(
            "shader_stage",
            validate_payload_for_target,
            target_backend="D3D12",
            payload_format="Dxil",
            stage="vertex",
            payload=bytes(bad_dxbc),
            entry_point="vertexMain",
        )
        dx_entries = []
        for unaligned_len in (37, 38, 4717, 4394):
            ok_dxbc = bytearray(unaligned_len)
            struct.pack_into("<I", ok_dxbc, 0, 0x43425844)
            struct.pack_into("<III", ok_dxbc, 20, 1, unaligned_len, 1)
            struct.pack_into("<I", ok_dxbc, 32, 36)
            # Retain the old zero-filled fixtures, which lack a signature and DXIL program.
            self.expect("shader_stage", validate_payload_for_target,
                target_backend="D3D12",
                payload_format="Dxil",
                stage="vertex",
                payload=bytes(ok_dxbc),
                entry_point="vertexMain",
            )
            if unaligned_len < 84:
                continue
            # A valid program part followed by a variable-length opaque signature table.
            struct.pack_into("<16sIIII", ok_dxbc, 4, b"1" * 16, 1, unaligned_len, 2, 40)
            struct.pack_into("<I", ok_dxbc, 36, 76)
            struct.pack_into("<4sIII4sIII4s4sI", ok_dxbc, 40, b"DXIL", 28, 0x10060, 7,
                             b"DXIL", 0x100, 16, 4, b"BC\xc0\xde", b"ISG1", unaligned_len - 84)
            dx_entries.append(NvshStageEntry(
                shader_id="dx.unaligned",
                variant_key=f"vk_{unaligned_len}",
                entry_point="vertexMain",
                stage="vertex",
                target_backend="D3D12",
                payload_format="Dxil",
                surface_kind="Direct",
                compiled=True,
                fixup_clipspace=False,
                flip_vert_y=False,
                sampler_slot_count=0,
                uniform_block_count=0,
                vertex_attribute_count=0,
                payload=bytes(ok_dxbc),
                payload_sha256=digest(bytes(ok_dxbc)),
                reflection_sha256="11" * 32,
                layout_sha256="22" * 32,
            ))
        dx_bytes = serialize_nvsh_v1("D3D12", dx_entries)
        self.assertEqual(dx_bytes, serialize_nvsh_v1("D3D12", list(reversed(dx_entries))))
        rt = parse_nvsh_v1(dx_bytes)
        expected_dx = sorted(dx_entries, key=lambda e: e.variant_key.encode("utf-8"))
        self.assertEqual([len(e.payload) for e in rt.entries], [4394, 4717])
        for src, dst in zip(expected_dx, rt.entries, strict=True):
            self.assertEqual(dst.payload, src.payload)

        # 7. GLSL ES 300 #extension\t and multi-line layout(\nbinding=0) rejected (#236)
        for bad_glsl in (
            b"#version 300 es\n#extension\tGL_EXT_shader : enable\nvoid main(){}\n",
            b"#version 300 es\nlayout(\nbinding = 0) uniform U { vec4 a; };\nvoid main(){}\n",
        ):
            self.expect(
                "shader_stage",
                validate_payload_for_target,
                target_backend="WebGL2",
                payload_format="GlslEs300",
                stage="fragment",
                payload=bad_glsl,
                entry_point="main",
            )

        # 8. NVSH v1 non-zero header reserved bytes, overlapping sections, unknown flags rejected (#236)
        from hashlib import sha256 as _sha256

        def _rehash_nvsh(buf: bytearray) -> bytes:
            buf[56:88] = b"\x00" * 32
            buf[56:88] = _sha256(buf).digest()
            return bytes(buf)

        bad_rsv = bytearray(web["bundleBytes"])
        bad_rsv[6] = 1
        self.expect("shader_stage", parse_nvsh_v1, _rehash_nvsh(bad_rsv))

        bad_overlap = bytearray(web["bundleBytes"])
        struct.pack_into("<I", bad_overlap, 32, 0)  # uniform_offset overlaps header
        self.expect("shader_stage", parse_nvsh_v1, _rehash_nvsh(bad_overlap))

        bad_flags = bytearray(web["bundleBytes"])
        struct.pack_into("<I", bad_flags, 88 + 32, 0x81)  # unknown flag bit 0x80
        self.expect("shader_stage", parse_nvsh_v1, _rehash_nvsh(bad_flags))

        # 9. Unreferenced extra NVSH bundle rejected (#236)
        self.expect(
            "shader_coverage",
            validate_prewarm_v2,
            web["manifestBytes"],
            expected_target="web",
            expected_backend="WebGL2",
            bundle_bytes_by_path={
                web["bundleRelPath"]: web["bundleBytes"],
                "shaders/web/WebGL2/extra.nvsh": web["bundleBytes"],
            },
        )

    def test_positive_samples_cross_target_isolation_and_nvsh_roundtrip(self):
        web = build_positive_sample_package(target="web", backend_type="WebGL2")
        gles3 = build_positive_sample_package(target="android", backend_type="GLES3")
        and_vk = build_positive_sample_package(target="android", backend_type="Vulkan")
        win_dx = build_positive_sample_package(target="windows", backend_type="D3D12")

        # Cross-profile keys are strictly disjoint even when payload format matches
        web_vks = {s["variantKey"] for s in web["manifest"]["stages"]}
        gles3_vks = {s["variantKey"] for s in gles3["manifest"]["stages"]}
        self.assertEqual(web_vks & gles3_vks, set())
        and_vk_vks = {s["variantKey"] for s in and_vk["manifest"]["stages"]}
        win_dx_vks = {s["variantKey"] for s in win_dx["manifest"]["stages"]}
        self.assertEqual(and_vk_vks & win_dx_vks, set())

        # Builtin QuadAlpha & QuadPremul share one program per orientation (2 orientations -> 2 programs, 4 pipelines)
        quad_pipes = [
            u[6] for u in web["manifest"]["uses"]
            if u[0] == "builtin" and u[1] in ("Runtime2D.QuadAlpha", "Runtime2D.QuadPremul")
        ]
        self.assertEqual(len(set(quad_pipes)), 4)
        pipes_by_key = {p["pipelineKey"]: p for p in web["manifest"]["pipelines"]}
        quad_progs = {pipes_by_key[pk]["programKey"] for pk in quad_pipes}
        self.assertEqual(len(quad_progs), 2)

        # §1.1 fx.tint handoff vector: 2 orientations VS + 1 shared FS -> 2 project uses
        tint_uses = [u for u in web["manifest"]["uses"] if u[0] == "project" and u[1] == "fx.tint"]
        self.assertEqual(len(tint_uses), 2)
        self.assertNotEqual(tint_uses[0][6], tint_uses[1][6])

        # NVSH v1 roundtrip & Vulkan/D3D12 empty remap table check
        vk_bundle = parse_nvsh_v1(and_vk["bundleBytes"])
        self.assertEqual(vk_bundle.bundle_backend, "Vulkan")
        for entry in vk_bundle.entries:
            self.assertEqual(entry.uniform_blocks, ())
            self.assertEqual(entry.combined_samplers, ())

        dx_bundle = parse_nvsh_v1(win_dx["bundleBytes"])
        self.assertEqual(dx_bundle.bundle_backend, "D3D12")
        for entry in dx_bundle.entries:
            self.assertEqual(entry.payload_format, "Dxil")
            self.assertEqual(entry.payload[:4], b"DXBC")
            self.assertEqual(entry.uniform_blocks, ())
            self.assertEqual(entry.combined_samplers, ())

        # Retired windows/Vulkan and iOS Metal v2 rejected fail-closed by NVSH v1
        self.expect("shader_target", build_positive_sample_package, target="windows", backend_type="Vulkan")
        self.expect("shader_target", build_positive_sample_package, target="ios", backend_type="Metal")

    def test_negative_samples_all_rejected_with_exact_codes(self):
        web = build_positive_sample_package(target="web", backend_type="WebGL2")
        gles3 = build_positive_sample_package(target="android", backend_type="GLES3")
        neg_cases = build_negative_samples(web, gles3)
        results = verify_negative_samples(neg_cases)
        self.assertEqual(len(results), len(neg_cases) + 2)
        codes = {r["actualCode"] for r in results}
        for required_code in ("shader_artifact", "shader_schema", "shader_target", "shader_stage",
                              "shader_program", "shader_pipeline", "shader_coverage"):
            self.assertIn(required_code, codes)

    def test_export_samples_deterministic_and_cli_validate(self):
        dir_a = self.root / "exp_a"
        dir_b = self.root / "exp_b"
        sum_a = export_handoff_samples(dir_a)
        sum_b = export_handoff_samples(dir_b)
        self.assertEqual(tree(dir_a), tree(dir_b))
        self.assertEqual(sum_a["samplesManifestSha256"], sum_b["samplesManifestSha256"])

        base_cmd = [sys.executable, "-B", str(ROOT / "tools/shader_compiler/compile.py")]
        probe_res = subprocess.run([*base_cmd, "probe"], capture_output=True, text=True, timeout=30)
        self.assertEqual(probe_res.returncode, 0, probe_res.stderr)
        self.assertIn("available", json.loads(probe_res.stdout))

        val_res = subprocess.run([
            *base_cmd, "validate-v2",
            "--manifest", str(dir_a / "positive/shaders/web/WebGL2/pso_prewarm.json"),
            "--package-root", str(dir_a / "positive"),
            "--expected-target", "web",
            "--expected-backend", "WebGL2",
        ], capture_output=True, text=True, timeout=30)
        self.assertEqual(val_res.returncode, 0, val_res.stderr)
        self.assertTrue(json.loads(val_res.stdout)["ok"])

        bad_res = subprocess.run([
            *base_cmd, "validate-v2",
            "--manifest", str(dir_a / "negative/neg_shader_program_swapped_dual_sampler_units/pso_prewarm.json"),
            "--expected-target", "web",
            "--expected-backend", "WebGL2",
        ], capture_output=True, text=True, timeout=30)
        self.assertEqual(bad_res.returncode, 1)
        self.assertIn("[shader_program]", bad_res.stderr)

        # #365 CLI regressions: malformed JSON / list root, traversal bundlePath, and build-v2 legacy rejection
        list_manifest = self.root / "list_manifest.json"
        list_manifest.write_bytes(b"[1,2,3]")
        list_res = subprocess.run([
            *base_cmd, "validate-v2", "--manifest", str(list_manifest), "--package-root", str(dir_a / "positive"),
        ], capture_output=True, text=True, timeout=30)
        self.assertEqual(list_res.returncode, 1)
        self.assertIn("[shader_schema]", list_res.stderr)
        self.assertNotIn("Traceback", list_res.stderr)

        non_utf8 = self.root / "bad_utf8.json"
        non_utf8.write_bytes(b"\xff\xfe")
        utf8_res = subprocess.run([
            *base_cmd, "validate-v2", "--manifest", str(non_utf8), "--package-root", str(dir_a / "positive"),
        ], capture_output=True, text=True, timeout=30)
        self.assertEqual(utf8_res.returncode, 1)
        self.assertIn("[shader_schema]", utf8_res.stderr)
        self.assertNotIn("Traceback", utf8_res.stderr)

        # Check the byte limit before parsing, including when mounting from disk.
        oversized = self.root / "oversized.json"
        oversized.write_bytes(b"[" * (4 * 1024 * 1024 + 1))
        size_res = subprocess.run([
            *base_cmd, "validate-v2", "--manifest", str(oversized), "--package-root", str(dir_a / "positive"),
        ], capture_output=True, text=True, timeout=30)
        self.assertEqual(size_res.returncode, 1)
        self.assertIn("[shader_artifact]", size_res.stderr)

        trav_manifest = self.root / "trav_manifest.json"
        trav_manifest.write_bytes(canonical_v2({"stages": [{"bundlePath": "../secret.nvsh"}]}))
        trav_res = subprocess.run([
            *base_cmd, "validate-v2", "--manifest", str(trav_manifest), "--package-root", str(dir_a / "positive"),
        ], capture_output=True, text=True, timeout=30)
        self.assertEqual(trav_res.returncode, 1)
        self.assertIn("[shader_artifact]", trav_res.stderr)
        self.assertNotIn("Traceback", trav_res.stderr)

        legacy_proj = self.root / "legacy_proj.json"
        legacy_proj.write_bytes(canonical_v2({"shaderVariants": [{"variantKey": "legacy"}], "shaderPasses": []}))
        legacy_res = subprocess.run([
            *base_cmd, "--output", str(self.root / "out_v2"), "build-v2",
            "--target", "web", "--backend", "WebGL2", "--build-id", "test-legacy",
            "--builtin-passes", str(dir_a / "schemas/builtin_shader_passes.json"),
            "--builtin-root", str(self.root),
            "--project-passes", str(legacy_proj),
            "--project-root", str(self.root),
        ], capture_output=True, text=True, timeout=30)
        self.assertEqual(legacy_res.returncode, 1)
        self.assertIn("[shader_schema]", legacy_res.stderr)
        self.assertNotIn("[toolchain]", legacy_res.stderr)


@unittest.skipUnless(_SDK_PROBE["available"], f"External shader SDK missing on host: {_SDK_PROBE['missing']}")
class SDKTests(Sandbox):
    @classmethod
    def setUpClass(cls):
        cls.tools = Toolchain()

    def setUp(self):
        super().setUp()
        shutil.copytree(ROOT / BASE, self.root / BASE)
        self.compiler = Compiler(self.output, self.root, self.tools)

    def test_unified_builtin_and_project_reuse_explicit_stage_pair(self):
        spec = deepcopy(SAMPLE_BUILTIN_PASSES[0])
        spec.update(vertex=["v", "reference.vert", "main"], fragment=["f", "sprite.frag", "main"],
                    slotCounts=[0], defines=[], orientations=["Direct", "OffscreenFbo"])
        spec["state"]["vertexLayout"] = {
            "buffers": [[0, 36, False]],
            "attributes": [[0, 0, "Float32x3", 0], [1, 0, "Float32x2", 12], [2, 0, "Float32x4", 20]],
        }
        project = dict(spec, materialId="fx.project", usage=[["scene", "battle"]])
        root = self.root / BASE
        opts = dict(target="web", backend_type="WebGL2", build_id="sdk-test",
                    builtin_specs=[spec], builtin_root=root, project_specs=[project],
                    project_root=root, tools=self.tools)
        first = compile_unified_v2_package(output_dir=self.output, **opts)
        self.assertEqual([first[key] for key in ("stageCount", "programCount", "pipelineCount", "useCount")],
                         [3, 2, 2, 4])
        project["orientations"] = list(reversed(project["orientations"]))
        other = self.root / "elsewhere"
        compile_unified_v2_package(output_dir=other, **opts)
        self.assertEqual(tree(self.output), tree(other))
        project["slotCounts"] = [4]
        self.expect("shader_coverage", compile_unified_v2_package, output_dir=self.output, **opts)
        self.assertEqual(tree(self.output), tree(other))

    def test_reversed_clean_build_and_cache(self):
        original = self.compiler.build([self.vs, self.fs])
        other = Compiler(self.root / "elsewhere", self.root, self.tools)
        other.build([self.fs, self.vs])
        self.assertEqual(tree(self.output), tree(other.output))
        self.assertTrue(all(p.cache_hit for p in other.build([self.vs, self.fs])))
        for p in original:
            self.assertTrue(p.es.startswith(b"#version 300 es\nprecision highp float;\nprecision highp int;\n"))
            self.assertNotIn(b"binding =", p.es)
            self.assertEqual(p.record["reflectionSha256"], digest(canonical(p.reflection)))

    def test_glsl_syntax_or_late_collision_does_not_publish_batch(self):
        self.compiler.build([self.fs])
        old = tree(self.output)
        self.write("fail.frag", "#version 450\nvoid main() { nonsense; }\n")
        error = self.expect("compile", self.compiler.build, [self.vert, replace(self.frag, source="fail.frag")])
        self.assertEqual((error.source, error.line), ("fail.frag", 2))
        self.assertEqual(tree(self.output), old)
        self.expect("collision", self.compiler.build,
                    [self.vert, replace(self.fs, source=BASE + "negative/conflict.slang")])
        self.assertEqual(tree(self.output), old)
        self.expect("duplicate", self.compiler.build, [self.vert, self.vert])
        self.assertEqual(tree(self.output), old)

    def test_single_stage_update_checks_retained_peer(self):
        vertex, = self.compiler.build([self.vert])
        old = tree(self.output)
        self.write("other.frag", """#version 450
layout(set=0, binding=0, std140) uniform Other { vec4 value; } u;
layout(location=0) out vec4 color;
void main() { color = u.value; }
""")
        err = self.expect("collision", self.compiler.build, [replace(self.frag, source="other.frag")])
        self.assertIn("set=0 binding=0", str(err))
        self.assertEqual(tree(self.output), old)
        self.write("other.frag", """#version 450
layout(set=0, binding=0, std140) uniform Frame { mat4 projection; vec4 tint[2]; } frame;
layout(location=0) out vec4 color;
void main() { color = frame.tint[1]; }
""")
        fragment, = self.compiler.build([replace(self.frag, source="other.frag")])
        self.assertEqual(pipeline_layout(vertex, fragment)[0]["visibility"], 3)

    def test_spirv_only_never_substitutes_es(self):
        req = replace(self.fs, source=BASE + "negative/gather.slang")
        product, = self.compiler.build([replace(req, profiles=("spirv13",))])
        self.assertIsNone(product.es)
        self.assertIsNone(product.record["glslEs300Sha256"])
        self.expect("webgl2", pipeline_remap, product)
        old = tree(self.output)
        self.assertIn("ESSL 310", str(self.expect("webgl2", self.compiler.build, [req])))
        self.assertEqual(tree(self.output), old)

    def test_only_dependent_variants_change(self):
        requests = [self.fs, catalog()[5], self.frag]
        first = self.compiler.build(requests)
        record = first[0].record
        args = (self.output, "sprite", record["variantKey"], record["reflectionSha256"])
        header = self.root / BASE / "shared/sprite_effect.slang"
        header.write_bytes(header.read_bytes().replace(b"texel * tint", b"texel.bgra * tint"))
        self.expect("stale", bind_variant, *args, root=self.root)
        second = self.compiler.build(requests)
        self.assertEqual([p.cache_hit for p in second], [False, True, True])
        self.assertNotEqual(first[0].spirv, second[0].spirv)
        self.expect("stale", bind_variant, *args)
        self.assertEqual(bind_variant(*args[:3], second[0].record["reflectionSha256"]).es, second[0].es)

    def test_target_identity_and_reverse_closure(self):
        products = self.compiler.build([self.vs, self.fs, self.frag, replace(self.vs, surface="fbo")])
        ids = [p.record["variantIdentities"] for p in products]
        self.assertEqual(len({v for pair in ids for v in pair.values()}), 8)
        self.expect("define", normalize, replace(self.vs, defines=("X=1", "X=2")))
        header = self.root / BASE / "shared/sprite_effect.slang"
        header.write_bytes(header.read_bytes() + b"\n// revised\n")
        changed = self.compiler.rebuild_changed([header, header])
        self.assertEqual(len(changed), 3)
        self.assertFalse(any(p.cache_hit for p in changed))
        self.assertTrue(all(p.record["variantIdentities"] not in ids for p in changed))
        self.assertEqual(self.compiler.rebuild_changed(["unrelated.slang"]), [])
        self.assertTrue(all(p.cache_hit for p in self.compiler.rebuild_changed([header])))
        self.assertEqual(self.compiler.build([self.frag])[0].record, products[2].record)

    def test_identity_covers_binding_and_tool_inputs(self):
        product, = self.compiler.build([self.fs])
        manifest = product.reflection
        original = product.record["variantIdentities"]
        self.assertEqual(_variant_identities(manifest), original)
        for change in ({"layoutSha256": "0" * 64}, {"toolchain": {"versions": {"slangc": "next"}}},
                       {"policy": dict(manifest["policy"], slang=["O0"])},
                       {"request": dict(manifest["request"], entry="other")},
                       {"request": dict(manifest["request"], defines={"A": "3"})}):
            updated = _variant_identities(dict(manifest, **change))
            self.assertTrue(all(updated[key] != value for key, value in original.items()))
        remapped = _variant_identities(dict(manifest, backendBindingRemap={"combinedSamplers": []}))
        self.assertEqual(remapped["Vulkan"], original["Vulkan"])
        self.assertNotEqual(remapped["WebGL2"], original["WebGL2"])

    def test_reverse_index_failure_preserves_published_batch(self):
        self.compiler.build([self.fs, self.vs, self.frag])
        saved = tree(self.output)
        path = self.root / BASE / "shared/frame.slang"
        previous = path.read_bytes()
        path.write_bytes(b'#include "missing.slang"')
        self.expect("include", self.compiler.rebuild_changed, [path])
        self.assertEqual(tree(self.output), saved)
        path.write_bytes(previous)
        hits = self.compiler.rebuild_changed([path])
        self.assertEqual(len(hits), 2)
        self.assertTrue(all(p.cache_hit for p in hits))

    def test_corrupt_artifacts_rejected_even_on_cache_hit(self):
        product, = self.compiler.build([self.fs])
        record = product.record
        args = (self.output, "sprite", record["variantKey"])
        self.expect("stale", bind_variant, *args, "")
        for name in ("reflection.json", "module.spv", "module.es"):
            path = self.output / "objects" / record["cacheKey"] / name
            valid = path.read_bytes()
            path.write_bytes(valid + b"\n")
            self.expect("stale", load_variant, *args)
            self.expect("stale", self.compiler.build, [self.fs])
            path.write_bytes(valid)
        path = self.output / INDEX
        index = json.loads(path.read_bytes())
        index["variants"]["sprite"][args[2]]["reflectionSha256"] = "0" * 64
        path.write_bytes(canonical(index))
        self.expect("stale", load_variant, *args)
        path.write_bytes(b"{")
        self.expect("index", load_variant, *args)

    def test_cli_build_and_bind(self):
        base = [sys.executable, "-B", str(ROOT / "tools/shader_compiler/compile.py"),
                "--root", str(self.root), "--output", str(self.output)]

        def invoke(*args):
            return subprocess.run([*base, *args], capture_output=True, text=True, timeout=45)

        build = ["build", "--source", self.fs.source, "--shader-id", "sprite", "--stage", "fragment"]
        missing = invoke(*build)
        self.assertEqual(missing.returncode, 1)
        self.assertIn(self.fs.source + ":1:1: [entry]", missing.stderr)
        result = invoke(*build, "--entry", "fragmentMain", "-D", "BRIGHT=2")
        self.assertEqual(result.returncode, 0, result.stderr)
        record, = json.loads(result.stdout)
        bound = invoke("bind", "sprite", record["variantKey"], record["reflectionSha256"])
        self.assertEqual(bound.returncode, 0, bound.stderr)
        self.assertTrue(json.loads(bound.stdout)[0]["cacheHit"])


def _rehash_nvsh_buf(buf: bytearray) -> bytes:
    from hashlib import sha256 as _sha256

    buf[56:88] = b"\x00" * 32
    buf[56:88] = _sha256(buf).digest()
    return bytes(buf)


def _minimal_mtlb(*, min_ios: int = MIN_IOS_BASELINE, msl_version: int = MIN_MSL_BASELINE,
                  functions: list[tuple[str, int]] | None = None) -> bytes:
    ios_maj, ios_min, ios_pat = min_ios >> 16, (min_ios >> 8) & 0xFF, min_ios & 0xFF
    msl_maj, msl_min = msl_version >> 16, (msl_version >> 8) & 0xFF
    if functions is None:
        functions = [("vertexMain", 0), ("fragmentMain", 1)]
    records = bytearray()
    for fname, ftype in functions:
        raw_name = fname.encode("utf-8") + b"\x00"
        body = bytearray()
        body.extend(struct.pack("<4sH", b"NAME", len(raw_name)))
        body.extend(raw_name)
        body.extend(struct.pack("<4sHB", b"TYPE", 1, ftype))
        body.extend(struct.pack("<4s5H", b"VERS", 8, 2, 4, msl_maj, msl_min))
        body.extend(b"ENDT")
        records.extend(struct.pack("<I", 4 + len(body)))
        records.extend(body)
    func_list_offset = 88
    func_list_bytes = len(records)
    module_offset = func_list_offset + 4 + func_list_bytes
    module_bytes = b"\x00\x00\x00\x00"
    total_size = module_offset + len(module_bytes)
    data = bytearray(total_size)
    struct.pack_into("<4s3HBBHBBQQQ", data, 0, b"MTLB", 1, 2, 6, 0, 0x82,
                     ios_maj, ios_min, ios_pat, total_size, func_list_offset, func_list_bytes)
    struct.pack_into("<QQ", data, 72, module_offset, len(module_bytes))
    struct.pack_into("<I", data, func_list_offset, len(functions))
    data[func_list_offset + 4 : func_list_offset + 4 + func_list_bytes] = records
    data[module_offset:total_size] = module_bytes
    return bytes(data)


class HardeningAndParityTests(Sandbox):
    @classmethod
    def setUpClass(cls):
        pb_dir = str(ROOT / "tools/project_builder")
        if pb_dir not in sys.path:
            sys.path.insert(0, pb_dir)
        from nova_builder.shader_inspect import inspect_shader_package_bytes
        cls.inspect_bytes = staticmethod(inspect_shader_package_bytes)

    def _make_glsl_entry(self, variant_key: str, *, stage: str = "fragment",
                         surface_kind: str = "Direct", fixup: bool = False, flip_y: bool = False,
                         uniforms: tuple[NvshUniformRemap, ...] = (),
                         samplers: tuple[NvshSamplerRemap, ...] = (),
                         ubo_count: int | None = None, sampler_count: int | None = None) -> NvshStageEntry:
        payload = f"#version 300 es\n// {variant_key}\nvoid main(){{}}\n".encode("utf-8")
        return NvshStageEntry(
            shader_id="hardening.test",
            variant_key=variant_key,
            entry_point="main",
            stage=stage,
            target_backend="WebGL2",
            payload_format="GlslEs300",
            surface_kind=surface_kind,
            compiled=True,
            fixup_clipspace=fixup,
            flip_vert_y=flip_y,
            sampler_slot_count=len(samplers) if sampler_count is None else sampler_count,
            uniform_block_count=len(uniforms) if ubo_count is None else ubo_count,
            vertex_attribute_count=0,
            payload=payload,
            payload_sha256=digest(payload),
            reflection_sha256="11" * 32,
            layout_sha256="22" * 32,
            uniform_blocks=uniforms,
            combined_samplers=samplers,
        )

    def _make_spirv_entry(self, variant_key: str, *, stage: str = "vertex",
                          surface_kind: str = "Direct", fixup: bool = False, flip_y: bool = False,
                          uniforms: tuple[NvshUniformRemap, ...] = (),
                          samplers: tuple[NvshSamplerRemap, ...] = ()) -> NvshStageEntry:
        # Valid minimal SPIR-V 1.3 header + unique OpNop-like word for distinct payload digests.
        tag = int.from_bytes(digest(variant_key.encode()).encode()[:4], "little")
        payload = struct.pack("<6I", 0x07230203, 0x00010300, tag, 1, 0, 0x00010000)
        return NvshStageEntry(
            shader_id="hardening.vk",
            variant_key=variant_key,
            entry_point="main",
            stage=stage,
            target_backend="Vulkan",
            payload_format="Spirv13",
            surface_kind=surface_kind,
            compiled=True,
            fixup_clipspace=fixup,
            flip_vert_y=flip_y,
            sampler_slot_count=0,
            uniform_block_count=0,
            vertex_attribute_count=0,
            payload=payload,
            payload_sha256=digest(payload),
            reflection_sha256="33" * 32,
            layout_sha256="44" * 32,
            uniform_blocks=uniforms,
            combined_samplers=samplers,
        )

    def test_nvsh_v1_deterministic_sorted_emission_and_inspector_parity(self):
        u0 = NvshUniformRemap(0, 0, 0, "Frame")
        u1 = NvshUniformRemap(1, 2, 1, "Material")
        s0 = NvshSamplerRemap(2, 0, 2, 1, 0, "texA")
        s1 = NvshSamplerRemap(2, 0, 2, 2, 1, "texB")
        e_a = self._make_glsl_entry("aa" * 32, stage="vertex", fixup=True, uniforms=(u0, u1), samplers=(s0, s1))
        e_b = self._make_glsl_entry("bb" * 32, stage="fragment", uniforms=(u1, u0), samplers=(s1, s0))
        e_b_sorted = self._make_glsl_entry("bb" * 32, stage="fragment", uniforms=(u0, u1), samplers=(s0, s1))

        raw_1 = serialize_nvsh_v1("WebGL2", [e_b, e_a])
        raw_2 = serialize_nvsh_v1("WebGL2", [e_a, e_b_sorted])
        self.assertEqual(raw_1, raw_2)
        self.assertNotIn(str(self.root).encode("utf-8"), raw_1)

        parsed = parse_nvsh_v1(memoryview(raw_1))
        self.assertEqual([e.variant_key for e in parsed.entries], ["aa" * 32, "bb" * 32])
        inspected = self.inspect_bytes(raw_1)
        self.assertTrue(inspected["ok"], inspected)
        self.assertEqual(inspected["bundleSha256"], parsed.bundle_sha256)
        self.assertEqual(inspected["variantCount"], 2)
        self.assertEqual(inspected["uniformBlockCount"], 4)
        self.assertEqual(inspected["samplerBindingCount"], 4)
        self.assertEqual(inspected["stageMask"], ["VS", "PS"])

        # Vulkan compute + vertex determinism and inspector parity
        vk_v = self._make_spirv_entry("cc" * 32, stage="vertex")
        vk_c = self._make_spirv_entry("11" * 32, stage="compute")
        vk_1 = serialize_nvsh_v1("Vulkan", [vk_v, vk_c])
        vk_2 = serialize_nvsh_v1("Vulkan", [vk_c, vk_v])
        self.assertEqual(vk_1, vk_2)
        vk_insp = self.inspect_bytes(vk_1)
        self.assertTrue(vk_insp["ok"], vk_insp)
        self.assertEqual(vk_insp["stageMask"], ["VS", "CS"])

    def test_nvsh_v1_fail_closed_alignment_with_inspector_and_cpp(self):
        # 1. Empty D3D12 bundle rejected on both serialize and parse
        self.expect("shader_stage", serialize_nvsh_v1, "D3D12", [])
        empty_vk = serialize_nvsh_v1("Vulkan", [])
        empty_d3d = bytearray(empty_vk)
        empty_d3d[12] = BACKEND_ENUM["D3D12"]
        empty_d3d_bytes = _rehash_nvsh_buf(empty_d3d)
        self.expect("shader_stage", parse_nvsh_v1, empty_d3d_bytes)
        self.assertFalse(self.inspect_bytes(empty_d3d_bytes)["ok"])

        # 2. Truncated, bad magic, unsupported version, checksum mismatch, non-bytes, count overflow
        self.expect("shader_artifact", parse_nvsh_v1, "not-bytes")
        self.expect("shader_stage", parse_nvsh_v1, b"NVSH")
        valid_gl = serialize_nvsh_v1("WebGL2", [self._make_glsl_entry("aa" * 32)])
        bad_magic = bytearray(valid_gl)
        bad_magic[0] = 0x58
        self.expect("shader_stage", parse_nvsh_v1, bytes(bad_magic))
        bad_ver = bytearray(valid_gl)
        struct.pack_into("<H", bad_ver, 4, 99)
        self.expect("shader_target", parse_nvsh_v1, _rehash_nvsh_buf(bad_ver))
        bad_sha = bytearray(valid_gl)
        bad_sha[-1] ^= 0x01
        self.expect("shader_stage", parse_nvsh_v1, bytes(bad_sha))
        bad_cnt = bytearray(valid_gl)
        struct.pack_into("<I", bad_cnt, 20, 0xFFFFFFFF)
        self.expect("shader_stage", parse_nvsh_v1, _rehash_nvsh_buf(bad_cnt))

        # 3. Compute stage with OffscreenFbo or fixup/flip flags rejected
        self.expect("shader_stage", serialize_nvsh_v1, "Vulkan",
                    [self._make_spirv_entry("aa" * 32, stage="compute", surface_kind="OffscreenFbo")])
        self.expect("shader_stage", serialize_nvsh_v1, "Vulkan",
                    [self._make_spirv_entry("aa" * 32, stage="compute", fixup=True)])
        # Wire-level compute flag tamper rejected by both parse_nvsh_v1 and inspector
        valid_cs = bytearray(serialize_nvsh_v1("Vulkan", [self._make_spirv_entry("aa" * 32, stage="compute")]))
        struct.pack_into("<I", valid_cs, 88 + 32, 0x03)  # FLAG_COMPILED | FLAG_FIXUP_CLIPSPACE
        tampered_cs = _rehash_nvsh_buf(valid_cs)
        self.expect("shader_stage", parse_nvsh_v1, tampered_cs)
        self.assertFalse(self.inspect_bytes(tampered_cs)["ok"])

        # 4. WebGL2 remap invariant enforcement (counts, bounds, duplicates, name collisions)
        u_ok = NvshUniformRemap(0, 0, 0, "Frame")
        s_ok = NvshSamplerRemap(2, 0, 2, 1, 0, "tex0")
        bad_gl_entries = [
            self._make_glsl_entry("11" * 32, uniforms=(u_ok,), ubo_count=0),  # count mismatch
            self._make_glsl_entry("12" * 32, samplers=(s_ok,), sampler_count=2),  # count mismatch
            self._make_glsl_entry("13" * 32, uniforms=(NvshUniformRemap(4, 0, 0, "BadGrp"),)),  # group >= 4
            self._make_glsl_entry("14" * 32, uniforms=(NvshUniformRemap(0, 16, 0, "BadBnd"),)),  # binding >= 16
            self._make_glsl_entry("15" * 32, uniforms=(u_ok, NvshUniformRemap(0, 0, 1, "DupSlot"))),
            self._make_glsl_entry("16" * 32, uniforms=(u_ok, NvshUniformRemap(0, 1, 0, "DupIdx"))),
            self._make_glsl_entry("17" * 32, uniforms=(u_ok, NvshUniformRemap(0, 1, 1, "Frame"))),  # dup name
            self._make_glsl_entry("18" * 32, samplers=(NvshSamplerRemap(4, 0, 0, 1, 0, "BadImgGrp"),)),
            self._make_glsl_entry("19" * 32, samplers=(s_ok, NvshSamplerRemap(2, 1, 2, 2, 0, "DupUnit"))),
            self._make_glsl_entry("1a" * 32, samplers=(s_ok, NvshSamplerRemap(2, 0, 2, 1, 1, "DupPair"))),
            self._make_glsl_entry("1b" * 32, samplers=(s_ok, NvshSamplerRemap(2, 1, 2, 2, 1, "tex0"))),  # dup name
            self._make_glsl_entry("1c" * 32, uniforms=(u_ok,), samplers=(NvshSamplerRemap(2, 0, 2, 1, 0, "Frame"),)),
        ]
        for entry in bad_gl_entries:
            with self.subTest(vk=entry.variant_key):
                self.expect("shader_stage", serialize_nvsh_v1, "WebGL2", [entry])

        # Wire-level tamper: WebGL2 uniform remap group mutated to 4 -> both parser & inspector reject
        raw_u = bytearray(serialize_nvsh_v1("WebGL2", [self._make_glsl_entry("20" * 32, uniforms=(u_ok,))]))
        u_off = struct.unpack_from("<I", raw_u, 32)[0]
        struct.pack_into("<I", raw_u, u_off, 4)
        bad_u_wire = _rehash_nvsh_buf(raw_u)
        self.expect("shader_stage", parse_nvsh_v1, bad_u_wire)
        self.assertFalse(self.inspect_bytes(bad_u_wire)["ok"])

        # Wire-level tamper: Vulkan entry claiming non-zero uniform_count -> rejected
        raw_vk = bytearray(serialize_nvsh_v1("Vulkan", [self._make_spirv_entry("21" * 32)]))
        struct.pack_into("<I", raw_vk, 28, 1)  # uniform_count = 1
        self.expect("shader_stage", parse_nvsh_v1, _rehash_nvsh_buf(raw_vk))

        # Wire-level tamper: format mismatch rejected even with validate_payloads=False
        raw_vk2 = bytearray(serialize_nvsh_v1("Vulkan", [self._make_spirv_entry("22" * 32)]))
        raw_vk2[88 + 29] = 2  # payloadFormat = GlslEs300 on Vulkan entry
        bad_fmt = _rehash_nvsh_buf(raw_vk2)
        self.expect("shader_target", parse_nvsh_v1, bad_fmt, validate_payloads=False)
        self.assertFalse(self.inspect_bytes(bad_fmt, validate_payloads=False)["ok"])

    def test_nvsh_v2_zero_digest_memoryview_and_inspector_parity(self):
        lock = dict(min_ios=MIN_IOS_BASELINE, msl_version=MIN_MSL_BASELINE)
        blob = _minimal_mtlb(**lock)
        blob_sha = digest(blob)
        stages = [
            dict(
                variantKey="bb" * 32, nvshVersion=2, stage="fragment", outputOrientation="Direct",
                layoutSha256="22" * 32, reflectionSha256="33" * 32, payloadSha256=blob_sha,
                entryPoint="fragmentMain",
                reflection=dict(layout=dict(resources=[[1, 0, "buffer", 32, []]]),
                                metalBindings=[[1, 0, 0, "buffer", 0]]),
            ),
            dict(
                variantKey="aa" * 32, nvshVersion=2, stage="vertex", outputOrientation="Direct",
                layoutSha256="44" * 32, reflectionSha256="55" * 32, payloadSha256=blob_sha,
                entryPoint="vertexMain",
                reflection=dict(layout=dict(resources=[[1, 0, "buffer", 32, []]]),
                                metalBindings=[[1, 0, 0, "buffer", 2]]),
            ),
        ]
        payloads = {st["variantKey"]: blob for st in stages}
        raw_a = serialize_nvsh_v2(stages, payloads, **lock)
        raw_b = serialize_nvsh_v2(list(reversed(stages)), payloads, **lock)
        self.assertEqual(raw_a, raw_b)

        # memoryview input works cleanly for both parse_nvsh_v2 and validate_device_library
        validate_device_library(memoryview(blob), **lock)
        parsed = parse_nvsh_v2(memoryview(raw_a), **lock)
        self.assertEqual(list(parsed.keys()), ["aa" * 32, "bb" * 32])
        inspected = self.inspect_bytes(raw_a)
        self.assertTrue(inspected["ok"], inspected)
        self.assertEqual(inspected["formatVersion"], 2)
        self.assertEqual(inspected["variantCount"], 2)
        self.assertEqual(inspected["metalLibraryCount"], 1)

        # Non-bytes rejected cleanly
        self.expect("shader_artifact", parse_nvsh_v2, "not-bytes", **lock)
        self.expect("shader_artifact", validate_device_library, "not-bytes", **lock)
        # Malformed stage dict fails closed with ShaderError (no KeyError/TypeError)
        self.expect("shader_target", serialize_nvsh_v2, [{"variantKey": "aa" * 32}], payloads, **lock)
        self.expect("shader_stage", serialize_nvsh_v2, [{"variantKey": "aa" * 32, "nvshVersion": 2}], payloads, **lock)
        self.expect("shader_stage", serialize_nvsh_v2, ["not-a-dict"], payloads, **lock)

        # Zero digests rejected by serialize_nvsh_v2 AND wire-tampered parse_nvsh_v2 AND inspector
        for field in ("variantKey", "layoutSha256", "reflectionSha256"):
            bad_stages = deepcopy(stages)
            bad_stages[0][field] = "0" * 64
            bad_payloads = {st["variantKey"]: blob for st in bad_stages}
            with self.subTest(serialize_zero=field):
                self.expect("shader_stage", serialize_nvsh_v2, bad_stages, bad_payloads, **lock)

        for label, byte_off in (("zero_variantKey", 88), ("zero_layoutSha", 88 + 32), ("zero_reflectionSha", 88 + 64)):
            with self.subTest(wire_zero=label):
                tampered = bytearray(raw_a)
                tampered[byte_off : byte_off + 32] = bytes(32)
                sealed = _rehash_nvsh_buf(tampered)
                self.expect("shader_stage", parse_nvsh_v2, sealed, **lock)
                self.assertFalse(self.inspect_bytes(sealed)["ok"])

    def test_container_v3_hardening_determinism_and_symlink_rejection(self):
        base_req = {
            "shaderId": "v3.quad",
            "source": ["shaders/quad.slang", "11" * 32],
            "sourceEntry": "main",
            "dependencies": [],
            "defines": [],
            "tools": [["slangc", "2025", "22" * 32]],
            "options": [],
        }
        empty_refl = {"layout": {"inputs": [], "resources": []}, "blocks": [], "pairs": [], "metalBindings": []}
        vs_payload = b"#version 300 es\nvoid main(){gl_Position=vec4(0.0);}\n"
        fs_payload = b"#version 300 es\nprecision highp float;out vec4 o;void main(){o=vec4(1.0);}\n"
        bpath = "shaders/web/WebGL2/shaders.nvsh"

        # Entry point > 127 bytes and non-bytes payload rejected
        self.expect(
            "shader_stage", build_stage_record_v3,
            target="android", backend_type="Vulkan", stage="vertex",
            entry_point="a" * 128, output_orientation="Direct",
            bundle_path="shaders/android/Vulkan/shaders.nvsh",
            payload=struct.pack("<5I", 0x07230203, 0x00010300, 0, 1, 0),
            request=base_req, reflection=empty_refl,
        )
        self.expect(
            "shader_stage", build_stage_record_v3,
            target="web", backend_type="WebGL2", stage="vertex",
            entry_point="main", output_orientation="Direct",
            bundle_path=bpath, payload="not-bytes", request=base_req, reflection=empty_refl,
        )
        self.expect(
            "shader_artifact", build_stage_record_v3,
            target="web", backend_type="WebGL2", stage="vertex",
            entry_point="main", output_orientation="Direct",
            bundle_path="../escape.nvsh", payload=vs_payload, request=base_req, reflection=empty_refl,
        )

        vs = build_stage_record_v3(
            target="web", backend_type="WebGL2", stage="vertex", entry_point="main",
            output_orientation="Direct", bundle_path=bpath, payload=vs_payload,
            request=base_req, reflection=empty_refl,
        )
        fs = build_stage_record_v3(
            target="web", backend_type="WebGL2", stage="fragment", entry_point="main",
            output_orientation="Direct", bundle_path=bpath, payload=fs_payload,
            request=base_req, reflection=empty_refl,
        )
        prog = build_program_record_v3(vs, fs, target="web", backend_type="WebGL2")
        state = {
            "vertexLayout": {"buffers": [], "attributes": []},
            "primitive": ["TriangleList", "None", "CounterClockwise"],
            "depthStencil": ["Undefined", False, "Always", False],
            "colorTargets": [["RGBA8Unorm", 15, False, ["One", "Zero", "Add"], ["One", "Zero", "Add"]]],
            "sampleCount": 1,
        }
        pipe = build_pipeline_record_v3(prog, state)
        use = ["builtin", "Runtime2D.QuadAlpha", "alpha", "", "bootstrap", 0, pipe["pipelineKey"]]

        # Bool masquerading as int slot count rejected in assemble_unified_v3
        bad_use = ["builtin", "Runtime2D.QuadAlpha", "alpha", "", "bootstrap", False, pipe["pipelineKey"]]
        self.expect(
            "shader_schema", assemble_unified_v3,
            target="web", backend_type="WebGL2", build_id="v3-test",
            stages=[vs, fs], programs=[prog], pipelines=[pipe], uses=[bad_use],
        )

        # Deterministic emission across reversed dict orders + inspector parity
        out_a = self.root / "v3_a"
        out_b = self.root / "v3_b"
        res_a = emit_unified_v3_container(
            output_dir=out_a, target="web", backend_type="WebGL2", build_id="v3-det",
            stages_by_key={vs["variantKey"]: vs, fs["variantKey"]: fs},
            payloads_by_key={vs["variantKey"]: vs_payload, fs["variantKey"]: fs_payload},
            programs_by_key={prog["programKey"]: prog},
            pipelines_by_key={pipe["pipelineKey"]: pipe},
            uses=[use],
        )
        res_b = emit_unified_v3_container(
            output_dir=out_b, target="web", backend_type="WebGL2", build_id="v3-det",
            stages_by_key={fs["variantKey"]: fs, vs["variantKey"]: vs},
            payloads_by_key={fs["variantKey"]: fs_payload, vs["variantKey"]: vs_payload},
            programs_by_key={prog["programKey"]: prog},
            pipelines_by_key={pipe["pipelineKey"]: pipe},
            uses=[use],
        )
        self.assertEqual(res_a["manifestRaw"], res_b["manifestRaw"])
        self.assertEqual(res_a["bundleRaw"], res_b["bundleRaw"])
        self.assertEqual(tree(out_a), tree(out_b))
        self.assertTrue(self.inspect_bytes(res_a["bundleRaw"])["ok"])

        # Missing payload and mismatched map keys fail closed with PackageError (no KeyError)
        self.expect(
            "shader_stage", emit_unified_v3_container,
            output_dir=None, target="web", backend_type="WebGL2", build_id="v3-miss",
            stages_by_key={vs["variantKey"]: vs, fs["variantKey"]: fs},
            payloads_by_key={vs["variantKey"]: vs_payload},
            programs_by_key={prog["programKey"]: prog},
            pipelines_by_key={pipe["pipelineKey"]: pipe},
            uses=[use],
        )
        self.expect(
            "shader_stage", emit_unified_v3_container,
            output_dir=None, target="web", backend_type="WebGL2", build_id="v3-mismatch",
            stages_by_key={"ff" * 32: vs, fs["variantKey"]: fs},
            payloads_by_key={"ff" * 32: vs_payload, fs["variantKey"]: fs_payload},
            programs_by_key={prog["programKey"]: prog},
            pipelines_by_key={pipe["pipelineKey"]: pipe},
            uses=[use],
        )
        # Path traversal bundle_name rejected
        self.expect(
            "shader_artifact", emit_unified_v3_container,
            output_dir=None, target="web", backend_type="WebGL2", build_id="v3-trav",
            stages_by_key={vs["variantKey"]: vs, fs["variantKey"]: fs},
            payloads_by_key={vs["variantKey"]: vs_payload, fs["variantKey"]: fs_payload},
            programs_by_key={prog["programKey"]: prog},
            pipelines_by_key={pipe["pipelineKey"]: pipe},
            uses=[use], bundle_name="../evil.nvsh",
        )
        # Symlinked output_dir rejected fail-closed
        with patch.object(Path, "is_symlink", lambda p: p == out_a):
            self.expect(
                "shader_artifact", emit_unified_v3_container,
                output_dir=out_a, target="web", backend_type="WebGL2", build_id="v3-sym",
                stages_by_key={vs["variantKey"]: vs, fs["variantKey"]: fs},
                payloads_by_key={vs["variantKey"]: vs_payload, fs["variantKey"]: fs_payload},
                programs_by_key={prog["programKey"]: prog},
                pipelines_by_key={pipe["pipelineKey"]: pipe},
                uses=[use],
            )
        # validate_unified_v3 rejects non-dict bundle_bytes_by_path
        self.expect("shader_artifact", validate_unified_v3, res_a["manifestRaw"], bundle_bytes_by_path=[])

    def test_compiler_cache_fail_closed_on_tampered_index_forged_null_es_and_symlinks(self):
        cache_dir = self.root / "cache_pkg"
        cache_dir.mkdir()
        src_root = self.root / "src_root"
        src_root.mkdir()
        (src_root / "a.slang").write_bytes(b"void main() {}\n")
        dep_sha = digest(b"void main() {}\n")

        spv_bytes = struct.pack("<5I", 0x07230203, 0x00010300, 0, 1, 0)
        es_bytes = b"#version 300 es\nvoid main(){}\n"
        manifest = {
            "schema": 1,
            "inputDigest": "aa" * 32,
            "layoutSha256": "bb" * 32,
            "policy": {"schema": 1},
            "toolchain": {"versions": {}},
            "request": {
                "shaderId": "demo",
                "source": "a.slang",
                "entry": "main",
                "stage": "vertex",
                "frontend": "slang",
                "profiles": ["glsl_es300", "spirv13"],
                "defines": {},
                "surface": "direct",
                "depDigests": {"a.slang": dep_sha},
            },
            "backendBindingRemap": {"uniformBlocks": [], "combinedSamplers": []},
        }
        refl_bytes = canonical(manifest)
        record = {
            "shaderId": "demo",
            "variantKey": "cc" * 32,
            "inputDigest": "aa" * 32,
            "variantIdentities": _variant_identities(manifest),
            "depDigests": {"a.slang": dep_sha},
            "layoutSha256": "bb" * 32,
            "spirvSha256": digest(spv_bytes),
            "glslEs300Sha256": digest(es_bytes),
            "reflectionSha256": digest(refl_bytes),
        }
        record["cacheKey"] = _key(record)

        def write_cache(rec, *, schema_val=1, refl_data=refl_bytes):
            obj_dir = cache_dir / "objects" / rec["cacheKey"]
            obj_dir.mkdir(parents=True, exist_ok=True)
            (obj_dir / "module.spv").write_bytes(spv_bytes)
            (obj_dir / "module.es").write_bytes(es_bytes)
            (obj_dir / "reflection.json").write_bytes(refl_data)
            (cache_dir / INDEX).write_bytes(canonical({
                "schema": schema_val,
                "variants": {"demo": {"cc" * 32: rec}},
                "reverseDependencies": {"a.slang": [["demo", "cc" * 32]]},
            }))

        # Baseline valid cache loads cleanly
        write_cache(record)
        loaded = load_variant(cache_dir, "demo", "cc" * 32, root=src_root)
        self.assertEqual(loaded.spirv, spv_bytes)
        self.assertEqual(loaded.es, es_bytes)

        # 1. schema: true (bool == 1) rejected
        write_cache(record, schema_val=True)
        self.expect("index", load_variant, cache_dir, "demo", "cc" * 32)

        # 2. Traversal cacheKey and numeric cacheKey rejected before path lookup
        for bad_ck in ("../../escape", 10**63):
            bad_rec = dict(record, cacheKey=bad_ck)
            (cache_dir / INDEX).write_bytes(canonical({"schema": 1, "variants": {"demo": {"cc" * 32: bad_rec}}}))
            self.expect("index", load_variant, cache_dir, "demo", "cc" * 32)

        # 3. Forged glslEs300Sha256=None (with recomputed cacheKey!) rejected because profiles include glsl_es300
        forged_null_es = dict(record, glslEs300Sha256=None)
        forged_null_es["cacheKey"] = _key(forged_null_es)
        write_cache(forged_null_es)
        self.expect("stale", load_variant, cache_dir, "demo", "cc" * 32)

        # 4. Missing glslEs300Sha256 key (with recomputed cacheKey!) rejected cleanly (no KeyError)
        missing_es = {k: v for k, v in record.items() if k != "glslEs300Sha256"}
        missing_es["cacheKey"] = _key(missing_es)
        write_cache(missing_es)
        self.expect("stale", load_variant, cache_dir, "demo", "cc" * 32)

        # 5. Path traversal in depDigests rejected when root is verified
        trav_manifest = deepcopy(manifest)
        trav_manifest["request"]["depDigests"] = {"../escape.slang": dep_sha}
        trav_refl = canonical(trav_manifest)
        trav_rec = dict(
            record,
            depDigests={"../escape.slang": dep_sha},
            variantIdentities=_variant_identities(trav_manifest),
            reflectionSha256=digest(trav_refl),
        )
        trav_rec["cacheKey"] = _key(trav_rec)
        write_cache(trav_rec, refl_data=trav_refl)
        self.expect("stale", load_variant, cache_dir, "demo", "cc" * 32, root=src_root)

        # 6. Symlinked index, object dir, artifact file, and Compiler output rejected fail-closed
        write_cache(record)
        with patch.object(Path, "is_symlink", lambda p: p.name == INDEX):
            self.expect("index", load_variant, cache_dir, "demo", "cc" * 32)
        with patch.object(Path, "is_symlink", lambda p: p.name == "module.spv"):
            self.expect("stale", load_variant, cache_dir, "demo", "cc" * 32)
        with patch.object(Path, "is_symlink", lambda p: p == cache_dir):
            self.expect("output", Compiler, cache_dir, src_root, tools=object())
