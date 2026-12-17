"""SL-01..05 request, packaging and actual SDK regression tests."""
from dataclasses import replace
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest

from nova_shader.catalog import BASE, catalog
from nova_shader.compiler import (Compiler, INDEX, _variant_identities, bind_variant, load_variant,
                                  pipeline_layout, pipeline_remap)
from nova_shader.reflection import attributes
from nova_shader.request import Request, ROOT, ShaderError, canonical, digest, normalize
from nova_shader.toolchain import Toolchain
from verify import DEFAULT, tree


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
    def test_repo_relative_canonical_request(self):
        a = normalize(replace(self.vs, defines=("Z", "A=-3"), profiles=("glsl_es300",)))
        for path in (str(ROOT / self.vs.source), self.vs.source.replace("/", "\\"), "./" + self.vs.source):
            b = normalize(replace(self.vs, source=path, defines=("A=-3", "Z=1")))
            self.assertEqual(a, b)
        self.assertNotIn(str(ROOT).encode(), canonical(a.spec))
        self.assertEqual(list(a.files), sorted([self.vs.source,
                         BASE+"shared/draw.slang", BASE+"shared/frame.slang", BASE+"shared/sprite_effect.slang"]))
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


class SDKTests(Sandbox):
    @classmethod
    def setUpClass(cls):
        cls.tools = Toolchain()

    def setUp(self):
        super().setUp()
        shutil.copytree(ROOT / BASE, self.root / BASE)
        self.compiler = Compiler(self.output, self.root, self.tools)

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
                    [self.vert, replace(self.fs, source=BASE+"negative/conflict.slang")])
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
        req = replace(self.fs, source=BASE+"negative/gather.slang")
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
