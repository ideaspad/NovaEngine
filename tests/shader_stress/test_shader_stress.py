"""P0-4 offline stage interface checks without an installed shader toolchain."""

import importlib.util
from pathlib import Path
import unittest


spec = importlib.util.spec_from_file_location("nova_shader_stress", Path(__file__).with_name("verify.py"))
verify = importlib.util.module_from_spec(spec)
spec.loader.exec_module(verify)


class StageInterfaceTests(unittest.TestCase):
    def setUp(self):
        self.raw = {
            "inputs": [
                {"location": 1, "type": "vec4", "name": "color"},
                {"name": "gl_FragCoord", "type": "vec4"},
                {"location": 0, "type": "vec2", "name": "uv"},
            ],
            "outputs": [{"location": 0, "type": "vec4"}],
        }
        self.refl = {
            "request": {"shaderId": "parity_slang"},
            "stage": "fragment",
            "stageInterface": {
                "inputs": [{"location": 0, "type": "vec2"}, {"location": 1, "type": "vec4"}],
                "outputs": [{"location": 0, "type": "vec4"}],
            },
        }

    def test_location_order_and_builtins(self):
        verify.check_stage_interface(self.refl, self.raw)

    def test_fragment_varying_type_drift(self):
        self.refl["stageInterface"]["inputs"][0]["type"] = "ivec3"
        with self.assertRaisesRegex(RuntimeError, r"parity_slang fragment: stageInterface\.inputs"):
            verify.check_stage_interface(self.refl, self.raw)

    def test_output_location_drift(self):
        for location in (1, False):
            with self.subTest(location=location):
                self.refl["stageInterface"]["outputs"][0]["location"] = location
                with self.assertRaisesRegex(RuntimeError, r"stageInterface\.outputs"):
                    verify.check_stage_interface(self.refl, self.raw)

    def test_duplicate_location_in_spirv(self):
        self.raw["inputs"].append({"location": 0, "type": "vec2"})
        with self.assertRaisesRegex(RuntimeError, "duplicate SPIR-V inputs location=0"):
            verify.check_stage_interface(self.refl, self.raw)

    def test_missing_interface(self):
        del self.refl["stageInterface"]
        with self.assertRaisesRegex(RuntimeError, "missing stageInterface"):
            verify.check_stage_interface(self.refl, self.raw)

    def test_duplicate_output_location_in_spirv(self):
        self.raw["outputs"].append({"location": 0, "type": "vec4"})
        with self.assertRaisesRegex(RuntimeError, "duplicate SPIR-V outputs location=0"):
            verify.check_stage_interface(self.refl, self.raw)

    def test_non_dict_stage_interface_rejected(self):
        for bad in (None, [], "invalid", 0):
            with self.subTest(bad=bad):
                self.refl["stageInterface"] = bad
                with self.assertRaisesRegex(RuntimeError, "missing stageInterface"):
                    verify.check_stage_interface(self.refl, self.raw)

    def test_builtin_only_stage_interface(self):
        raw = {"inputs": [{"name": "gl_VertexIndex", "type": "int"}], "outputs": [{"name": "gl_Position", "type": "vec4"}]}
        refl = {
            "request": {"shaderId": "fullscreen_tri"},
            "stage": "vertex",
            "stageInterface": {"inputs": [], "outputs": []},
        }
        verify.check_stage_interface(refl, raw)

    def test_extra_or_missing_stage_interface_slots_rejected(self):
        self.refl["stageInterface"]["inputs"].append({"location": 2, "type": "float"})
        with self.assertRaisesRegex(RuntimeError, r"stageInterface\.inputs differs"):
            verify.check_stage_interface(self.refl, self.raw)
        self.refl["stageInterface"]["inputs"] = [{"location": 0, "type": "vec2"}]
        with self.assertRaisesRegex(RuntimeError, r"stageInterface\.inputs differs"):
            verify.check_stage_interface(self.refl, self.raw)

    def test_validate_stage_varying_interface_mismatches(self):
        vs = {
            "stageInterface": {
                "inputs": [{"location": 0, "type": "vec2"}],
                "outputs": [{"location": 0, "type": "vec2"}, {"location": 1, "type": "vec4"}],
            }
        }
        fs = {
            "stageInterface": {
                "inputs": [{"location": 0, "type": "vec2"}, {"location": 1, "type": "vec4"}],
                "outputs": [{"location": 0, "type": "vec4"}],
            }
        }
        verify.validate_stage_varying_interface(vs, fs)

        fs_missing = {
            "stageInterface": {"inputs": [{"location": 2, "type": "vec2"}], "outputs": [{"location": 0, "type": "vec4"}]}
        }
        with self.assertRaises(verify.ShaderError) as ctx_missing:
            verify.validate_stage_varying_interface(vs, fs_missing)
        self.assertEqual(ctx_missing.exception.code, "shader_program")

        fs_type = {
            "stageInterface": {"inputs": [{"location": 1, "type": "ivec4"}], "outputs": [{"location": 0, "type": "vec4"}]}
        }
        with self.assertRaises(verify.ShaderError) as ctx_type:
            verify.validate_stage_varying_interface(vs, fs_type)
        self.assertEqual(ctx_type.exception.code, "shader_program")


def _make_offline_imports():
    from nova_shader.compiler import MAX_INDEX_BYTES, POLICY, SCHEMA, _key, _variant_identities
    from nova_shader.request import (
        MAX_JSON_DEPTH,
        canonical_v2,
        hash_v2,
        parse_strict_json,
        validate_hex64,
        validate_rel_path,
        validate_u32,
        validate_utf8_name,
    )
    return {
        "MAX_INDEX_BYTES": MAX_INDEX_BYTES,
        "MAX_JSON_DEPTH": MAX_JSON_DEPTH,
        "POLICY": POLICY,
        "SCHEMA": SCHEMA,
        "_key": _key,
        "_variant_identities": _variant_identities,
        "canonical_v2": canonical_v2,
        "hash_v2": hash_v2,
        "parse_strict_json": parse_strict_json,
        "validate_hex64": validate_hex64,
        "validate_rel_path": validate_rel_path,
        "validate_u32": validate_u32,
        "validate_utf8_name": validate_utf8_name,
    }


def _write_shader_tree(root: Path, files: dict[str, bytes | str]) -> None:
    for rel, content in files.items():
        target = root / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        if isinstance(content, bytes):
            target.write_bytes(content)
        else:
            target.write_text(content, encoding="utf-8")


def _build_synthetic_package(pkg_dir: Path, root_dir: Path, rel_src: str, *, include_es: bool = True):
    mod = _make_offline_imports()
    profiles = ("spirv13", "glsl_es300") if include_es else ("spirv13",)
    req = verify.Request("syn_shader", rel_src, "fragmentMain", "fragment", ("MODE=1",), profiles=profiles)
    norm = verify.normalize(req, root_dir)
    toolchain_id = {"versions": {"slangc": "offline-test", "spirv-cross": "offline-test"}}
    input_digest = verify.digest(verify.canonical([norm.spec, mod["POLICY"], toolchain_id]))
    groups = [{"group": g, "entries": []} for g in range(4)]
    vertex_layout = []
    push_constants = []
    layout_sha = verify.digest(verify.canonical([groups, vertex_layout, push_constants]))
    manifest = {
        "schema": mod["SCHEMA"],
        "stage": "fragment",
        "groups": groups,
        "vertexLayout": vertex_layout,
        "pushConstants": push_constants,
        "layoutSha256": layout_sha,
        "request": norm.spec,
        "inputDigest": input_digest,
        "toolchain": toolchain_id,
        "policy": mod["POLICY"],
    }
    if include_es:
        manifest["backendBindingRemap"] = {
            "fixupClipspace": False,
            "flipVertY": False,
            "uniformBlocks": [],
            "combinedSamplers": [],
        }
    spirv = bytes.fromhex("0302230700030100") + b"\x00\x00\x00\x00"
    es = b"#version 300 es\nprecision highp float;\nprecision highp int;\nvoid main(){}\n" if include_es else None
    refl_bytes = verify.canonical(manifest)
    record = {
        "shaderId": norm.shader_id,
        "variantKey": norm.variant,
        "inputDigest": input_digest,
        "variantIdentities": mod["_variant_identities"](manifest),
        "depDigests": norm.spec["depDigests"],
        "layoutSha256": layout_sha,
        "spirvSha256": verify.digest(spirv),
        "glslEs300Sha256": verify.digest(es) if es is not None else None,
        "reflectionSha256": verify.digest(refl_bytes),
    }
    record["cacheKey"] = mod["_key"](record)
    obj_dir = pkg_dir / "objects" / record["cacheKey"]
    obj_dir.mkdir(parents=True, exist_ok=True)
    (obj_dir / "module.spv").write_bytes(spirv)
    (obj_dir / "reflection.json").write_bytes(refl_bytes)
    if es is not None:
        (obj_dir / "module.es").write_bytes(es)
    index = {
        "schema": mod["SCHEMA"],
        "variants": {norm.shader_id: {norm.variant: record}},
        "reverseDependencies": {dep: [[norm.shader_id, norm.variant]] for dep in sorted(norm.spec["depDigests"])},
    }
    (pkg_dir / verify.INDEX).write_bytes(verify.canonical(index))
    return norm, record, manifest


class MalformedShaderInputTests(unittest.TestCase):
    def setUp(self):
        import tempfile

        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name)
        self.root = self.tmp / "repo"
        self.root.mkdir()
        self.mod = _make_offline_imports()

    def _assert_shader_error(self, expected_code, fn, needle=""):
        with self.assertRaises(verify.ShaderError) as ctx:
            fn()
        self.assertEqual(ctx.exception.code, expected_code, f"unexpected error: {ctx.exception}")
        if needle:
            self.assertIn(needle, str(ctx.exception))
        return ctx.exception

    def test_invalid_utf8_in_source_and_header_rejected(self):
        _write_shader_tree(
            self.root,
            {
                "bad.slang": b"\xff\xfe\xfd invalid utf8\n",
                "main.slang": '#include "bad_hdr.slang"\nvoid fragmentMain() {}\n',
                "bad_hdr.slang": b"// header\n\x80\x81\x82\n",
            },
        )
        self._assert_shader_error(
            "include",
            lambda: verify.normalize(verify.Request("utf8_main", "bad.slang", "fragmentMain", "fragment"), self.root),
            "missing or unreadable",
        )
        self._assert_shader_error(
            "include",
            lambda: verify.normalize(verify.Request("utf8_hdr", "main.slang", "fragmentMain", "fragment"), self.root),
            "missing or unreadable",
        )

    def test_malformed_includes_and_path_escapes_rejected(self):
        outside = self.tmp / "outside.slang"
        outside.write_text("float secret = 1.0;\n", encoding="utf-8")
        cases = [
            ("angle", '#include <std.slang>\nvoid fragmentMain() {}\n', "include", "quoted relative include"),
            ("backslash", '#include "sub\\a.slang"\nvoid fragmentMain() {}\n', "include", "quoted relative include"),
            ("leading_slash", '#include "/etc/passwd"\nvoid fragmentMain() {}\n', "include", "quoted relative include"),
            ("drive_colon", '#include "C:/temp/a.slang"\nvoid fragmentMain() {}\n', "include", "quoted relative include"),
            ("escape_root", '#include "../outside.slang"\nvoid fragmentMain() {}\n', "path", "escapes repository"),
            ("missing_file", '#include "does_not_exist.slang"\nvoid fragmentMain() {}\n', "include", "missing or unreadable"),
            ("hash_import", '#import "foo.slang"\nvoid fragmentMain() {}\n', "include", "only local #include"),
            ("include_next", '#include_next "foo.slang"\nvoid fragmentMain() {}\n', "include", "only local #include"),
            ("slang_import", 'import foo;\nvoid fragmentMain() {}\n', "include", "only local #include"),
            ("public_import", 'public import foo;\nvoid fragmentMain() {}\n', "include", "only local #include"),
        ]
        for name, src, code, needle in cases:
            with self.subTest(case=name):
                rel = f"inc_{name}.slang"
                _write_shader_tree(self.root, {rel: src})
                self._assert_shader_error(
                    code,
                    lambda r=rel: verify.normalize(verify.Request("inc_test", r, "fragmentMain", "fragment"), self.root),
                    needle,
                )

    def test_cyclic_includes_report_exact_chain(self):
        _write_shader_tree(
            self.root,
            {
                "self.slang": '\n#include "self.slang"\nvoid fragmentMain() {}\n',
                "a.slang": '#include "b.slang"\nvoid fragmentMain() {}\n',
                "b.slang": '#include "c.slang"\n',
                "c.slang": '\n#include "a.slang"\n',
            },
        )
        err_self = self._assert_shader_error(
            "cycle",
            lambda: verify.normalize(verify.Request("cyc_self", "self.slang", "fragmentMain", "fragment"), self.root),
            "self.slang -> self.slang",
        )
        self.assertEqual((err_self.source, err_self.line), ("self.slang", 2))

        err_tri = self._assert_shader_error(
            "cycle",
            lambda: verify.normalize(verify.Request("cyc_tri", "a.slang", "fragmentMain", "fragment"), self.root),
            "a.slang -> b.slang -> c.slang -> a.slang",
        )
        self.assertEqual((err_tri.source, err_tri.line), ("c.slang", 2))

    def test_volatile_builtins_rejected_but_comment_decoys_allowed(self):
        for macro in ("__FILE__", "__DATE__", "__TIME__", "__TIMESTAMP__"):
            with self.subTest(macro=macro):
                rel = f"vol_{macro}.slang"
                _write_shader_tree(self.root, {rel: f"void fragmentMain() {{ int x = {macro}; }}\n"})
                self._assert_shader_error(
                    "volatile",
                    lambda r=rel: verify.normalize(verify.Request("vol", r, "fragmentMain", "fragment"), self.root),
                    "non-deterministic builtin",
                )
        _write_shader_tree(
            self.root,
            {
                "safe_comments.slang": (
                    "// __DATE__ __TIME__ #include <bad.h>\n"
                    "/* __FILE__ __TIMESTAMP__ import forbidden; */\n"
                    "void fragmentMain() {}\n"
                ),
            },
        )
        norm = verify.normalize(verify.Request("safe", "safe_comments.slang", "fragmentMain", "fragment"), self.root)
        self.assertEqual(list(norm.files.keys()), ["safe_comments.slang"])

        self._assert_shader_error(
            "volatile",
            lambda: verify.normalize(
                verify.Request("vol_def", "safe_comments.slang", "fragmentMain", "fragment", ("STAMP=__TIMESTAMP__",)),
                self.root,
            ),
            "non-deterministic definition",
        )

    def test_malformed_request_metadata_rejected(self):
        _write_shader_tree(
            self.root,
            {
                "ok.slang": "void fragmentMain() {}\n",
                "ok.vert": "#version 450\nvoid main() {}\n",
                "no_ver.frag": "void main() {}\n",
                "bad.hlsl": "void main() {}\n",
            },
        )
        bad_requests = [
            ("empty_id", verify.Request("", "ok.slang", "fragmentMain", "fragment"), "id"),
            ("dotdot_id", verify.Request("a/../b", "ok.slang", "fragmentMain", "fragment"), "id"),
            ("leading_slash_id", verify.Request("/abs", "ok.slang", "fragmentMain", "fragment"), "id"),
            ("space_id", verify.Request("bad id", "ok.slang", "fragmentMain", "fragment"), "id"),
            ("empty_entry", verify.Request("s", "ok.slang", "", "fragment"), "entry"),
            ("digit_entry", verify.Request("s", "ok.slang", "1main", "fragment"), "entry"),
            ("bad_stage", verify.Request("s", "ok.slang", "fragmentMain", "geometry"), "stage"),
            ("bad_ext", verify.Request("s", "bad.hlsl", "main", "fragment"), "frontend"),
            ("glsl_non_main", verify.Request("s", "ok.vert", "vertexMain", "vertex"), "entry"),
            ("glsl_stage_mismatch", verify.Request("s", "ok.vert", "main", "fragment"), "stage"),
            ("glsl_no_version", verify.Request("s", "no_ver.frag", "main", "fragment"), "frontend"),
            ("bad_define_key", verify.Request("s", "ok.slang", "fragmentMain", "fragment", ("1BAD=1",)), "define"),
            ("bad_define_val", verify.Request("s", "ok.slang", "fragmentMain", "fragment", ("A=1;2",)), "define"),
            ("empty_profiles", verify.Request("s", "ok.slang", "fragmentMain", "fragment", profiles=()), "profile"),
            ("unknown_profile", verify.Request("s", "ok.slang", "fragmentMain", "fragment", profiles=("wgsl",)), "profile"),
            ("bad_surface", verify.Request("s", "ok.slang", "fragmentMain", "fragment", surface="metal"), "profile"),
        ]
        for label, req, code in bad_requests:
            with self.subTest(case=label):
                self._assert_shader_error(code, lambda r=req: verify.normalize(r, self.root))

    def test_strict_json_rejects_bom_constants_malformed_and_non_canonical(self):
        parse_strict = self.mod["parse_strict_json"]
        for label, payload in (
            ("bom", b'\xef\xbb\xbf{"a":1}'),
            ("invalid_utf8", b'{"a":"\xff"}'),
            ("nan", b'{"a":NaN}'),
            ("inf", b'{"a":Infinity}'),
            ("neg_inf", b'{"a":-Infinity}'),
            ("overflow_float", b'{"a":1e9999}'),
            ("truncated", b'{"a":1'),
            ("trailing", b'{"a":1} trailing'),
        ):
            with self.subTest(case=label):
                self._assert_shader_error("shader_schema", lambda p=payload: parse_strict(p))

        self._assert_shader_error(
            "shader_schema",
            lambda: parse_strict(b'{"b": 2, "a": 1}', require_canonical=True),
            "canonical",
        )
        self.assertEqual(parse_strict(b'{"a":1,"b":2}', require_canonical=True), {"a": 1, "b": 2})

    def test_scalar_and_path_validators_reject_malformed_values(self):
        for bad_u32 in (-1, 0x1_0000_0000, True, False, 1.5, "1", None):
            with self.subTest(u32=bad_u32):
                self._assert_shader_error("shader_schema", lambda v=bad_u32: self.mod["validate_u32"](v, "slot"))
        self.assertEqual(self.mod["validate_u32"](0, "slot"), 0)
        self.assertEqual(self.mod["validate_u32"](0xFFFFFFFF, "slot"), 0xFFFFFFFF)

        for bad_hex in ("", "0" * 64, "A" * 64, "g" * 64, "a" * 63, "a" * 65, 123):
            with self.subTest(hex64=bad_hex):
                self._assert_shader_error("shader_schema", lambda v=bad_hex: self.mod["validate_hex64"](v, "sha"))

        for bad_path in ("", "/abs", "a/", "a\\b", "a:b", "a%20b", "./a", "a/../b", "a//b", "a\x00b"):
            with self.subTest(rel_path=bad_path):
                self._assert_shader_error("shader_artifact", lambda v=bad_path: self.mod["validate_rel_path"](v, "p"))

        for bad_name in ("", "\x00", "ok\n", "ok\x7f", "\ud800", 42):
            with self.subTest(utf8_name=bad_name):
                self._assert_shader_error("shader_schema", lambda v=bad_name: self.mod["validate_utf8_name"](v, "name"))

    def test_load_variant_and_bind_variant_reject_tampered_package(self):
        _write_shader_tree(self.root, {"s.slang": "void fragmentMain() {}\n"})
        pkg = self.tmp / "pkg"
        norm, record, _ = _build_synthetic_package(pkg, self.root, "s.slang", include_es=True)

        loaded = verify.load_variant(pkg, norm.shader_id, norm.variant, root=self.root)
        self.assertEqual(loaded.record["cacheKey"], record["cacheKey"])
        bound = verify.bind_variant(pkg, norm.shader_id, norm.variant, record["reflectionSha256"], root=self.root)
        self.assertEqual(bound.spirv, loaded.spirv)

        # Empty reflection digest rejected by bind_variant.
        self._assert_shader_error("stale", lambda: verify.bind_variant(pkg, norm.shader_id, norm.variant, ""))

        # Corrupt artifact bytes rejected.
        obj = pkg / "objects" / record["cacheKey"]
        for fname in ("module.spv", "module.es", "reflection.json"):
            target = obj / fname
            orig = target.read_bytes()
            target.write_bytes(orig + b"\x01")
            self._assert_shader_error("stale", lambda: verify.load_variant(pkg, norm.shader_id, norm.variant))
            target.write_bytes(orig)

        # Live dependency mutation rejected when root is provided.
        src_path = self.root / "s.slang"
        orig_src = src_path.read_bytes()
        src_path.write_bytes(orig_src + b"// mutated\n")
        self._assert_shader_error(
            "stale",
            lambda: verify.load_variant(pkg, norm.shader_id, norm.variant, root=self.root),
            "dependency digest changed",
        )
        src_path.write_bytes(orig_src)

        # Malformed index: schema bool, bad cacheKey traversal, ES presence mismatch.
        idx_path = pkg / verify.INDEX
        orig_idx = idx_path.read_bytes()
        for label, mutator, code in (
            ("schema_bool", lambda d: d.__setitem__("schema", True), "index"),
            ("schema_v2", lambda d: d.__setitem__("schema", 2), "index"),
            ("bad_cache_key", lambda d: d["variants"][norm.shader_id][norm.variant].__setitem__("cacheKey", "../escape"), "index"),
            ("mismatched_cache_key", lambda d: d["variants"][norm.shader_id][norm.variant].__setitem__("cacheKey", "a" * 64), "stale"),
            ("missing_es_field", lambda d: d["variants"][norm.shader_id][norm.variant].pop("glslEs300Sha256"), "stale"),
        ):
            with self.subTest(case=label):
                data = verify.json.loads(orig_idx)
                mutator(data)
                idx_path.write_bytes(verify.canonical(data))
                self._assert_shader_error(code, lambda: verify.load_variant(pkg, norm.shader_id, norm.variant))
        idx_path.write_bytes(orig_idx)


class OversizedShaderInputTests(unittest.TestCase):
    def setUp(self):
        import tempfile

        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name)
        self.root = self.tmp / "repo"
        self.root.mkdir()
        self.mod = _make_offline_imports()

    def test_oversized_variant_index_rejected(self):
        pkg = self.tmp / "oversized_pkg"
        pkg.mkdir()
        idx = pkg / verify.INDEX
        with idx.open("wb") as handle:
            handle.seek(self.mod["MAX_INDEX_BYTES"])
            handle.write(b" ")
        with self.assertRaises(verify.ShaderError) as ctx:
            verify.load_variant(pkg, "any", "0" * 64)
        self.assertEqual(ctx.exception.code, "index")
        self.assertIn("exceeds", str(ctx.exception))

    def test_excessive_json_nesting_depth_rejected_without_recursion_error(self):
        parse_strict = self.mod["parse_strict_json"]
        limit = self.mod["MAX_JSON_DEPTH"]
        ok_nested = (b"[" * limit) + b"0" + (b"]" * limit)
        self.assertIsInstance(parse_strict(ok_nested), list)

        for depth in (limit + 1, 1500):
            with self.subTest(depth=depth):
                too_deep_arr = (b"[" * depth) + b"0" + (b"]" * depth)
                with self.assertRaises(verify.ShaderError) as ctx_arr:
                    parse_strict(too_deep_arr)
                self.assertEqual(ctx_arr.exception.code, "shader_schema")
                self.assertIn("nesting depth", str(ctx_arr.exception))

                too_deep_obj = (b'{"a":' * depth) + b"1" + (b"}" * depth)
                with self.assertRaises(verify.ShaderError) as ctx_obj:
                    parse_strict(too_deep_obj)
                self.assertEqual(ctx_obj.exception.code, "shader_schema")
                self.assertIn("nesting depth", str(ctx_obj.exception))

    def test_large_shader_and_deep_include_graph(self):
        # >1 MiB shader payload normalizes cleanly and deterministically.
        filler = ("// " + ("x" * 1020) + "\n") * 1050
        big_src = filler + "void fragmentMain() {}\n"
        _write_shader_tree(self.root, {"big.slang": big_src})
        n1 = verify.normalize(verify.Request("big", "big.slang", "fragmentMain", "fragment"), self.root)
        n2 = verify.normalize(verify.Request("big", "big.slang", "fragmentMain", "fragment"), self.root)
        self.assertGreater(len(n1.files["big.slang"]), 1024 * 1024)
        self.assertEqual(n1, n2)

        # 64-level acyclic include chain + diamond leaf.
        chain = {"chain/leaf.slang": "static const float kLeaf = 1.0;\n"}
        for i in range(63, 0, -1):
            nxt = "leaf.slang" if i == 63 else f"h{i + 1:02d}.slang"
            extra = '#include "leaf.slang"\n' if i % 16 == 0 else ""
            chain[f"chain/h{i:02d}.slang"] = f'#include "{nxt}"\n{extra}'
        chain["chain/entry.slang"] = '#include "h01.slang"\nvoid fragmentMain() {}\n'
        _write_shader_tree(self.root, chain)
        deep_norm = verify.normalize(verify.Request("deep64", "chain/entry.slang", "fragmentMain", "fragment"), self.root)
        self.assertEqual(len(deep_norm.files), 65)
        self.assertEqual(list(deep_norm.files.keys()), sorted(deep_norm.files.keys()))

        # Deep 50-hop cycle caught cleanly without RecursionError.
        cyc = {}
        for i in range(50):
            nxt = f"c{(i + 1) % 50:02d}.slang"
            cyc[f"cyc/c{i:02d}.slang"] = f'#include "{nxt}"\n'
        _write_shader_tree(self.root, cyc)
        with self.assertRaises(verify.ShaderError) as ctx:
            verify.normalize(verify.Request("deep_cyc", "cyc/c00.slang", "fragmentMain", "fragment"), self.root)
        self.assertEqual(ctx.exception.code, "cycle")
        self.assertIn("cyc/c49.slang -> cyc/c00.slang", str(ctx.exception))


class DuplicateShaderInputTests(unittest.TestCase):
    def setUp(self):
        import tempfile

        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name)
        self.root = self.tmp / "repo"
        self.root.mkdir()
        _write_shader_tree(self.root, {"dup.slang": "void fragmentMain() {}\n"})
        self.mod = _make_offline_imports()

    def test_duplicate_defines_rejected(self):
        for defines in (("FOO=1", "FOO=2"), ("FOO", "FOO=1"), ("FOO=1", "FOO=1"), ("A=1", "B=2", "A=3")):
            with self.subTest(defines=defines):
                with self.assertRaises(verify.ShaderError) as ctx:
                    verify.normalize(verify.Request("dup", "dup.slang", "fragmentMain", "fragment", defines), self.root)
                self.assertEqual(ctx.exception.code, "define")

    def test_duplicate_json_keys_rejected(self):
        parse_strict = self.mod["parse_strict_json"]
        for payload in (b'{"a":1,"a":2}', b'{"outer":{"k":1,"k":1}}'):
            with self.subTest(payload=payload):
                with self.assertRaises(verify.ShaderError) as ctx:
                    parse_strict(payload)
                self.assertEqual(ctx.exception.code, "shader_schema")
                self.assertIn("duplicate JSON key", str(ctx.exception))

    def test_duplicate_variants_in_compiler_build_rejected_without_pollution(self):
        from unittest.mock import patch

        out = self.tmp / "out_dup"
        out.mkdir()
        fake_tools = type("FakeTools", (), {"identity": {"versions": {"fake": "1"}}})()
        comp = verify.Compiler(out, self.root, fake_tools)

        req_a = verify.Request("dup_id", "dup.slang", "fragmentMain", "fragment", ("A=1", "B"))
        req_b = verify.Request("dup_id", "dup.slang", "fragmentMain", "fragment", ("B=1", "A=1"))

        with patch("nova_shader.compiler._compile") as mock_compile:
            for batch in ([req_a, req_a], [req_a, req_b]):
                with self.subTest(batch=batch):
                    with self.assertRaises(verify.ShaderError) as ctx:
                        comp.build(batch)
                    self.assertEqual(ctx.exception.code, "duplicate")
                    self.assertFalse((out / verify.INDEX).exists())
                    self.assertEqual(list((out / "objects").iterdir()), [])
                    self.assertEqual(list(out.glob(".stage-*")), [])
            self.assertEqual(mock_compile.call_count, 2)

    def test_pipeline_layout_rejects_same_stage_and_type_collisions(self):
        from nova_shader.compiler import Product

        def make_prod(stage, vis, entries):
            groups = [{"group": g, "entries": entries if g == 0 else []} for g in range(4)]
            return Product({}, {"stage": stage, "groups": groups}, b"", None, False)

        ubo_v = [{"binding": 0, "type": "UniformBuffer", "blockSize": 64, "count": 1, "visibility": 1, "flattenedSlot": 0, "name": "a"}]
        ubo_f = [{"binding": 0, "type": "UniformBuffer", "blockSize": 64, "count": 1, "visibility": 2, "flattenedSlot": 0, "name": "b"}]
        ubo_f_bad = [{"binding": 0, "type": "UniformBuffer", "blockSize": 32, "count": 1, "visibility": 2, "flattenedSlot": 0, "name": "b"}]
        tex_f = [{"binding": 0, "type": "SampledTexture", "count": 1, "visibility": 2, "flattenedSlot": 0, "name": "t"}]

        merged = verify.pipeline_layout(make_prod("vertex", 1, ubo_v), make_prod("fragment", 2, ubo_f))
        self.assertEqual(len(merged), 1)
        self.assertEqual(merged[0]["visibility"], 3)

        for label, pair in (
            ("same_stage_dup", (make_prod("vertex", 1, ubo_v), make_prod("vertex", 1, ubo_v))),
            ("block_size_conflict", (make_prod("vertex", 1, ubo_v), make_prod("fragment", 2, ubo_f_bad))),
            ("type_conflict", (make_prod("vertex", 1, ubo_v), make_prod("fragment", 2, tex_f))),
        ):
            with self.subTest(case=label):
                with self.assertRaises(verify.ShaderError) as ctx:
                    verify.pipeline_layout(*pair)
                self.assertEqual(ctx.exception.code, "collision")


class DeterministicOutputTests(unittest.TestCase):
    def setUp(self):
        import tempfile

        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name)
        self.mod = _make_offline_imports()

    def test_normalize_deterministic_across_permutations_and_checkout_roots(self):
        files_a = {
            "common/leaf.slang": "static const float kScale = 1.0;\n",
            "common/left.slang": '#include "leaf.slang"\n',
            "common/right.slang": '#include "leaf.slang"\n',
            "main.slang": '#include "common/left.slang"\n#include "common/right.slang"\nvoid fragmentMain() {}\n',
        }
        # Same transitive closure, reversed include declaration order in another checkout root.
        files_b = dict(files_a)
        files_b["main.slang"] = '#include "common/right.slang"\n#include "common/left.slang"\nvoid fragmentMain() {}\n'

        root_a = self.tmp / "checkout_alpha"
        root_b = self.tmp / "nested/checkout_beta"
        _write_shader_tree(root_a, files_a)
        _write_shader_tree(root_b, files_a)
        root_c = self.tmp / "checkout_gamma"
        _write_shader_tree(root_c, files_b)

        n_a = verify.normalize(
            verify.Request("det", "main.slang", "fragmentMain", "fragment", ("B=2", "A", "C=0"), profiles=("glsl_es300", "spirv13")),
            root_a,
        )
        n_b = verify.normalize(
            verify.Request("det", "main.slang", "fragmentMain", "fragment", ("C=0", "A=1", "B=2"), profiles=("glsl_es300",)),
            root_b,
        )
        self.assertEqual(n_a.variant, n_b.variant)
        self.assertEqual(verify.canonical(n_a.spec), verify.canonical(n_b.spec))
        self.assertEqual(n_a.spec["depDigests"], n_b.spec["depDigests"])
        spec_bytes = verify.canonical(n_a.spec)
        self.assertNotIn(str(root_a).encode(), spec_bytes)
        self.assertNotIn(root_a.as_posix().encode(), spec_bytes)

        n_c = verify.normalize(
            verify.Request("det", "main.slang", "fragmentMain", "fragment", ("A=1", "B=2", "C=0")),
            root_c,
        )
        self.assertEqual(list(n_c.spec["depDigests"].keys()), list(n_a.spec["depDigests"].keys()))

    def test_compiler_build_deterministic_across_order_and_roots_offline(self):
        from unittest.mock import patch
        from nova_shader.compiler import Product

        files = {
            "common.slang": "static const float kOne = 1.0;\n",
            "a.slang": '#include "common.slang"\nvoid vertexMain() {}\nvoid fragmentMain() {}\n',
            "b.slang": '#include "common.slang"\nvoid computeMain() {}\n',
        }
        root_a = self.tmp / "src_a"
        root_b = self.tmp / "deep/src_b"
        _write_shader_tree(root_a, files)
        _write_shader_tree(root_b, files)

        fake_tools = type("FakeTools", (), {"identity": {"versions": {"slangc": "1.0-det", "spirv-cross": "1.0-det"}}})()

        def fake_compile(req, tools, folder, input_digest):
            groups = [{"group": g, "entries": []} for g in range(4)]
            layout_sha = verify.digest(verify.canonical([groups, [], []]))
            manifest = {
                "schema": self.mod["SCHEMA"],
                "stage": req.stage,
                "groups": groups,
                "vertexLayout": [],
                "pushConstants": [],
                "layoutSha256": layout_sha,
                "request": req.spec,
                "inputDigest": input_digest,
                "toolchain": tools.identity,
                "policy": self.mod["POLICY"],
            }
            if "glsl_es300" in req.spec["profiles"]:
                manifest["backendBindingRemap"] = {
                    "fixupClipspace": req.stage == "vertex",
                    "flipVertY": req.stage == "vertex" and req.spec["surface"] == "fbo",
                    "uniformBlocks": [],
                    "combinedSamplers": [],
                }
            spirv = bytes.fromhex("0302230700030100") + verify.digest(verify.canonical(req.spec)).encode("ascii")
            es = (
                f"#version 300 es\nprecision highp float;\n// {req.variant}\nvoid main(){{}}\n".encode("utf-8")
                if "glsl_es300" in req.spec["profiles"]
                else None
            )
            refl = verify.canonical(manifest)
            record = {
                "shaderId": req.shader_id,
                "variantKey": req.variant,
                "inputDigest": input_digest,
                "variantIdentities": self.mod["_variant_identities"](manifest),
                "depDigests": req.spec["depDigests"],
                "layoutSha256": layout_sha,
                "spirvSha256": verify.digest(spirv),
                "glslEs300Sha256": verify.digest(es) if es is not None else None,
                "reflectionSha256": verify.digest(refl),
            }
            record["cacheKey"] = self.mod["_key"](record)
            obj = folder / "object"
            obj.mkdir()
            (obj / "module.spv").write_bytes(spirv)
            (obj / "reflection.json").write_bytes(refl)
            if es is not None:
                (obj / "module.es").write_bytes(es)
            return Product(record, manifest, spirv, es, False)

        reqs_a = [
            verify.Request("p_gfx", "a.slang", "vertexMain", "vertex", ("FLAG_A=1", "FLAG_B=0")),
            verify.Request("p_gfx", "a.slang", "fragmentMain", "fragment", ("FLAG_A=1", "FLAG_B=0")),
            verify.Request("p_comp", "b.slang", "computeMain", "compute", ("WG_X=16",), profiles=("spirv13",)),
        ]
        reqs_b = [
            verify.Request("p_comp", "b.slang", "computeMain", "compute", ("WG_X=16",), profiles=("spirv13",)),
            verify.Request("p_gfx", "a.slang", "fragmentMain", "fragment", ("FLAG_B=0", "FLAG_A")),
            verify.Request("p_gfx", "a.slang", "vertexMain", "vertex", ("FLAG_B=0", "FLAG_A")),
        ]

        out_a = self.tmp / "pkg_a"
        out_b = self.tmp / "pkg_b"
        with patch("nova_shader.compiler._compile", side_effect=fake_compile), patch("nova_shader.compiler._link"):
            comp_a = verify.Compiler(out_a, root_a, fake_tools)
            comp_b = verify.Compiler(out_b, root_b, fake_tools)
            prod_a = comp_a.build(reqs_a, replace=True)
            prod_b = comp_b.build(reqs_b, replace=True)
            self.assertEqual(len(prod_a), 3)
            self.assertEqual(len(prod_b), 3)
            self.assertEqual(verify.tree(out_a), verify.tree(out_b))
            self.assertEqual(
                verify.digest((out_a / verify.INDEX).read_bytes()),
                verify.digest((out_b / verify.INDEX).read_bytes()),
            )
            # Zero absolute path leakage.
            for artifact in out_a.rglob("*"):
                if artifact.is_file():
                    raw = artifact.read_bytes()
                    self.assertNotIn(str(root_a).encode(), raw)
                    self.assertNotIn(root_a.as_posix().encode(), raw)
            # Warm cache hit on reversed build leaves tree byte-identical.
            warm = comp_a.build(list(reversed(reqs_a)))
            self.assertTrue(all(p.cache_hit for p in warm))
            self.assertEqual(verify.tree(out_a), verify.tree(out_b))

    def test_stress_catalog_determinism_and_uniqueness(self):
        reqs_1 = verify.build_stress_requests()
        reqs_2 = verify.build_stress_requests()
        self.assertEqual(reqs_1, reqs_2)
        self.assertEqual(len(reqs_1), 36)
        seen = set()
        pairs = {}
        for req in reqs_1:
            self.assertTrue((verify.ROOT / req.source).is_file(), f"missing catalog source: {req.source}")
            norm = verify.normalize(req, verify.ROOT)
            ident = (norm.shader_id, norm.variant)
            self.assertNotIn(ident, seen, f"duplicate catalog variant: {ident}")
            seen.add(ident)
            if norm.stage != "compute":
                key = verify.canonical([norm.spec["shaderId"], norm.spec["frontend"], norm.spec["defines"], norm.spec["profiles"], norm.spec["surface"]])
                pairs.setdefault(key, set()).add(norm.stage)
        for stages in pairs.values():
            self.assertEqual(stages, {"vertex", "fragment"})

    def test_canonical_v2_and_hash_v2_key_order_invariance(self):
        a = {"z": 1, "a": [3, 2, {"y": True, "x": False}]}
        b = {"a": [3, 2, {"x": False, "y": True}], "z": 1}
        self.assertEqual(self.mod["canonical_v2"](a), self.mod["canonical_v2"](b))
        self.assertEqual(self.mod["hash_v2"](a), self.mod["hash_v2"](b))
        with self.assertRaises(ValueError):
            self.mod["canonical_v2"]({"bad": float("nan")})


if __name__ == "__main__":
    unittest.main()
