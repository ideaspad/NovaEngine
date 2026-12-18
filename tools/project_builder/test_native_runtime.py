"""Contract and negative tests for the private Native Runtime2D input generator."""
import hashlib
import json
from pathlib import Path
import tempfile
import unittest

from nova_builder.native_runtime import _content, _read_checked, _shader_inputs, _stable_namespace


class NativeStaticTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.assets = {}
        self.meta = dict(initialLevelId=2, initialLocale="ja-JP", initialSceneName='x"\n#error',
                         atlasManifestJson="atlas.json")
        self.add("uiRml", b"<rml/>")
        self.add("uiRcss", b"body {}")
        self.add("rml:inventory.rml", b"<rml/>")
        self.add("locale:ja-JP", b"id,text")
        self.add("png:hero.png", bytes(16) + b"\0\0\0\2\0\0\0\1")
        self.tex = dict(textureAssetId=1001, width=2, height=1, path="hero.png", premultiplied=True)
        self.atlas([self.tex])

    def add(self, key, data):
        name = "data_" + str(len(self.assets))
        (self.root / name).write_bytes(data)
        self.assets[key] = dict(path=name, sizeBytes=len(data), sha256=hashlib.sha256(data).hexdigest())

    def atlas(self, textures):
        self.add("json:atlas.json", json.dumps(dict(schemaVersion=1, textures=textures)).encode())

    def generate(self):
        return _content(self.root, self.assets, self.meta, b"manifest", b"bundle")

    def test_static_payload_and_registration_order(self):
        generated = self.generate()
        self.assertNotIn("#error", str(generated))
        prepare = generated["PREPARE_CONTENT"]
        self.assertIn("config.initialLevelId = 2u", prepare)
        self.assertIn("config.builtinNvsh", prepare)
        register = generated["REGISTER_CONTENT"]
        self.assertIn("RegisterImage(app, 1001ULL, 2u, 1u, true", register)
        self.assertIn("RegisterProjectUiFile", register)
        self.assertIn("config.initialLocaleTables = {localeTables, 1u}", prepare)
        self.assertIn("config.initialLocale = Text(", prepare)
        self.assertNotIn("RegisterLocaleCsv", register)
        self.assertNotIn("SetLocale", register)
        self.assertEqual(self.generate(), generated)

    def test_alias_or_untrusted_texture(self):
        for case in ([self.tex, self.tex], [dict(self.tex, width=3)], [dict(self.tex, textureAssetId=True)],
                     [dict(self.tex, premultiplied="false")], [dict(self.tex, height=-1)]):
            self.atlas(case)
            with self.assertRaises(ValueError):
                self.generate()

    def test_standalone_namespace_is_reproducible_and_strict(self):
        unit = b"namespace _anon_7 {\n} // namespace _anon_7\nusing namespace _anon_7;\n"
        key = "a" * 64
        self.assertEqual(_stable_namespace(unit, key), _stable_namespace(unit.replace(b"7", b"98765"), key))
        for changed in (b"", unit + unit, unit + b'const char* s = "_anon_7";', unit[:-3]):
            with self.assertRaises(ValueError):
                _stable_namespace(changed, key)

    def test_no_traversal_or_substitution(self):
        with self.assertRaises(ValueError):
            _read_checked(self.root, "../untrusted", "0" * 64)
        entry = self.assets["uiRml"]
        (self.root / entry["path"]).write_bytes(b"<xml/>")
        with self.assertRaisesRegex(ValueError, "changed"):
            self.generate()

    def test_backend_must_match_before_open(self):
        for target, backend in (("windows", "Vulkan"), ("ios", "GLES3"), ("android", "D3D12"), ("web", "WebGL2")):
            with self.assertRaisesRegex(ValueError, "target/backend"):
                _shader_inputs(self.root, {"TARGET": target, "GPU_BACKEND": backend})
        with self.assertRaisesRegex(ValueError, "manifest target"):
            _shader_inputs(self.root, {"TARGET": "android", "GPU_BACKEND": "GLES3",
                                       "PREWARM_V2_PATH": "shaders/web/WebGL2/pso_prewarm.json"})


if __name__ == "__main__":
    unittest.main()
