"""Contract and negative tests for the private Native Runtime2D input generator."""
import hashlib
import json
import re
from pathlib import Path
import tempfile
import unittest
import zlib

from nova_builder.native_runtime import _content, _read_checked, _shader_inputs, _stable_namespace


class NativeStaticTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.assets = {}
        self.next_asset = 0
        self.meta = dict(initialLevelId=2, initialLocale="ja-JP", initialSceneName='x"\n#error',
                         atlasManifestJson="atlas.json")
        self.add("uiRml", b"<rml/>")
        self.add("uiRcss", b"body {}")
        self.add("rml:inventory.rml", b"<rml/>")
        self.add("locale:ja-JP", b"id,text")
        def chunk(kind, raw):
            return len(raw).to_bytes(4, "big") + kind + raw + zlib.crc32(kind + raw).to_bytes(4, "big")
        self.png = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", b"\0\0\0\2\0\0\0\1\x08\x06\0\0\0")
                    + chunk(b"IDAT", zlib.compress(bytes(9))) + chunk(b"IEND", b""))
        self.add("png:hero.png", self.png)
        self.tex = dict(textureAssetId=1001, width=2, height=1, path="hero.png", premultiplied=True)
        self.atlas([self.tex])

    def add(self, key, data):
        name = f"data_{self.next_asset}"
        self.next_asset += 1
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
        self.assertIn("const InitialProjectTexturePng projectTextures[]", generated["STATIC_CONTENT"])
        self.assertIn("{1001ULL, 2u, 1u, true, Span<const uint8_t>", generated["STATIC_CONTENT"])
        self.assertIn("config.initialProjectTextures = {projectTextures, 1u};", prepare)
        self.assertNotIn("RegisterImage", register)
        self.assertNotIn("RegisterProjectTexture", register)
        self.assertIn("const InitialProjectUiFile projectUiFiles[]", generated["STATIC_CONTENT"])
        self.assertIn("config.initialProjectUiFiles = {projectUiFiles, 1u};", prepare)
        self.assertNotIn("RegisterProjectUiFile", register)
        self.assertIn("config.initialLocaleTables = {localeTables, 1u}", prepare)
        self.assertIn("config.initialLocale = Text(", prepare)
        self.assertNotIn("RegisterLocaleCsv", register)
        self.assertNotIn("SetLocale", register)
        self.assertEqual(self.generate(), generated)

    def test_initial_texture_paths_preserve_project_utf8_and_shared_png(self):
        path = "图集/hero.png"
        self.add("png:" + path, self.png)
        self.atlas([self.tex, dict(self.tex, textureAssetId=1002, path=path)])
        source = self.generate()["STATIC_CONTENT"]
        for uid, key in ((1001, self.tex["path"]), (1002, path)):
            match = re.search(rf"\{{{uid}ULL,[^\n]*, Text\((blob\d+)\)\}}", source)
            self.assertIsNotNone(match)
            values = ",".join(map(str, key.encode("utf-8")))
            self.assertIn(f"uint8_t {match[1]}[] = {{\n{values}\n}};", source)

    def test_initial_ui_path_and_utf8_content(self):
        self.add("rcss:ui/标题.rcss", b"body {}")
        result = self.generate()
        self.assertIn("config.initialProjectUiFiles = {projectUiFiles, 2u};", result["PREPARE_CONTENT"])
        self.assertNotIn("RegisterProjectUiFile", result["REGISTER_CONTENT"])
        del self.assets["rcss:ui/标题.rcss"], self.assets["rml:inventory.rml"]
        self.assertIn("config.initialProjectUiFiles = {};", self.generate()["PREPARE_CONTENT"])
        for name in ("../x.rml", "/x.rml", "a\\b.rml", "a:b.rml", "x.rcss", "界" * 42 + ".rml"):
            with self.subTest(name=name):
                self.add("rml:" + name, b"<rml/>")
                with self.assertRaisesRegex(ValueError, "UI path"):
                    self.generate()
                del self.assets["rml:" + name]
        for raw in (b"\xff", b"<rml/>\0", b""):
            self.add("rml:title.rml", raw)
            with self.assertRaises(ValueError):
                self.generate()

    def test_static_atlas_tiles_are_sorted_per_texture_and_borrowed(self):
        left = dict(index=0, x=0, y=0, w=1, h=1)
        right = dict(index=4294967295, x=1, y=0, w=1, h=1, u0=0.500001, v0=0, u1=1, v1=1)
        self.atlas([dict(self.tex, tiles=[right, left]),
                    dict(self.tex, textureAssetId=1002, tiles=[dict(left, x=1)])])
        content = self.generate()["STATIC_CONTENT"]
        self.assertIn("const ProjectAtlasTile projectAtlasTiles1001[] = {\n"
                      "    {0u, 0u, 0u, 1u, 1u},\n    {4294967295u, 1u, 0u, 1u, 1u}\n};", content)
        self.assertIn("const ProjectAtlasTile projectAtlasTiles1002[] = {\n    {0u, 1u, 0u, 1u, 1u}\n};", content)
        self.assertIn("Span<const ProjectAtlasTile>(projectAtlasTiles1001, 2u)", content)
        self.assertIn("Span<const ProjectAtlasTile>(projectAtlasTiles1002, 1u)", content)
        self.atlas([dict(self.tex, tiles=[])])
        self.assertNotIn("ProjectAtlasTile", self.generate()["STATIC_CONTENT"])
        full = [dict(left, index=i) for i in range(4096)]
        self.atlas([dict(self.tex, tiles=full)])
        self.assertIn("Span<const ProjectAtlasTile>(projectAtlasTiles1001, 4096u)", self.generate()["STATIC_CONTENT"])
        self.atlas([dict(self.tex, tiles=full + [dict(left, index=4096)])])
        with self.assertRaisesRegex(ValueError, "4096"):
            self.generate()

    def test_native_atlas_rejects_malformed_tiles(self):
        tile = dict(index=17, x=1, y=0, w=1, h=1, u0=0.5, v0=0, u1=1, v1=1)
        for tiles in (None, {}, [None], [tile, tile], [dict(tile, index=True)],
                      [dict(tile, index=-1)], [dict(tile, index=1 << 32)], [dict(tile, index=1.0)],
                      [dict(tile, x=2)], [dict(tile, x=-1)], [dict(tile, y=1)], [dict(tile, y=False)],
                      [dict(tile, w=1.0)], [dict(tile, h=0)], [dict(tile, u0=0.500002)],
                      [dict(tile, u1=1.0000001)], [dict(tile, v0=-1e-9)], [dict(tile, v0=None)],
                      [dict(tile, v1=True)], [dict(tile, u1=float("nan"))], [dict(tile, u1=float("inf"))],
                      [{k: v for k, v in tile.items() if k != "v1"}]):
            with self.subTest(tiles=tiles):
                self.atlas([dict(self.tex, tiles=tiles)])
                with self.assertRaisesRegex(ValueError, "tiles"):
                    self.generate()

    def test_borrowed_project_textures_share_payload_and_clear_when_absent(self):
        self.add("spritePng", self.png)
        self.atlas([dict(self.tex, textureAssetId=i + 1, premultiplied=False) for i in range(64)])
        result = self.generate()
        self.assertIn("config.initialProjectTextures = {projectTextures, 64u};", result["PREPARE_CONTENT"])
        self.assertIn("{64ULL, 2u, 1u, false,", result["STATIC_CONTENT"])
        self.assertEqual(result["STATIC_CONTENT"].count("137,80,78,71,13,10,26,10"), 1)
        del self.meta["atlasManifestJson"]
        result = self.generate()
        self.assertIn("config.initialProjectTextures = {};", result["PREPARE_CONTENT"])
        self.assertNotIn("InitialProjectTexturePng", result["STATIC_CONTENT"])

    def test_alias_or_untrusted_texture(self):
        for case in ([self.tex, self.tex], [dict(self.tex, width=3)], [dict(self.tex, textureAssetId=True)],
                     [dict(self.tex, premultiplied="false")], [dict(self.tex, height=-1)],
                     [dict(self.tex, textureAssetId=0)], [dict(self.tex, width=4097)], [],
                     [dict(self.tex, textureAssetId=i + 1) for i in range(65)]):
            self.atlas(case)
            with self.assertRaises(ValueError):
                self.generate()
        self.atlas([self.tex])
        self.add("png:hero.png", b"X" + self.png[1:])
        with self.assertRaisesRegex(ValueError, "PNG"):
            self.generate()

    def test_embedded_mount_profiles_and_checked_payload(self):
        def sha(data):
            return hashlib.sha256(data).hexdigest()
        v = dict(TARGET="android", GPU_BACKEND="Vulkan", PRESENTATION_ACTIVE="1",
                 PRESENTATION_EFFECT_MODE="ForceGpu", PRESENTATION_SPINE_ENABLED="0",
                 PRESENTATION_COMPUTE_ENABLED="1", PRESENTATION_EXPLICIT_EMPTY="0",
                 PRESENTATION_CATALOG_PATH="c", PRESENTATION_PAYLOAD_PATH="p",
                 PRESENTATION_CATALOG_SHA256=sha(b"NPAC"), PRESENTATION_PAYLOAD_SHA256=sha(b"data"),
                 PRESENTATION_PROJECT_MATERIALS="1", API_SCHEMA_SHA256="1" * 64)
        def ready():
            return _content(self.root, self.assets, self.meta, b"manifest", b"bundle",
                            presentation=v)["REGISTER_CONTENT"]
        (self.root / "c").write_bytes(b"NPAC")
        (self.root / "p").write_bytes(b"data")
        for target, backend in (("android", "Vulkan"), ("ios", "Metal")):
            for mode in ("ForceGpu", "CpuOnly", "Auto"):
                v.update(TARGET=target, GPU_BACKEND=backend, PRESENTATION_EFFECT_MODE=mode)
                code = ready()
                self.assertEqual(code.count("app.AutoMountPresentationPackage(request)"), 1)
                self.assertIn("request.enableCompute = true;", code)
                self.assertIn("request.requireOfficialSpineVendor = false;", code)
                self.assertIn("request.defaultEffectMode = PresentationEffectMode::" + mode, code)
                for field in ("catalogBytes", "payloadBytes", "shaderManifestV2Bytes", "singleShaderBundleBytes"):
                    self.assertIn("request." + field + " = Span", code)
        for flag in ("PRESENTATION_SPINE_REQUIRED", "PRESENTATION_SPINE_OFFICIAL"):
            v[flag] = "1"
            with self.assertRaisesRegex(ValueError, "Official Spine"):
                ready()
            v["PRESENTATION_SPINE_ENABLED"] = "1"
            for target, backend in (("android", "Vulkan"), ("ios", "Metal"), ("windows", "D3D12")):
                v.update(TARGET=target, GPU_BACKEND=backend, PRESENTATION_CATALOG_PATH="")
                with self.assertRaisesRegex(ValueError, "Official Spine"):
                    ready()
                v.update(PRESENTATION_CATALOG_PATH="c", PRESENTATION_EXPLICIT_EMPTY="1")
                with self.assertRaisesRegex(ValueError, "Official Spine"):
                    ready()
                v.update(PRESENTATION_EXPLICIT_EMPTY="0")
                if target != "windows":
                    self.assertIn("request.requireOfficialSpineVendor = true;", ready())
            v[flag] = "0"
            v["PRESENTATION_SPINE_ENABLED"] = "0"
        v.update(TARGET="android", GPU_BACKEND="GLES3")
        with self.assertRaisesRegex(ValueError, "Compute"):
            ready()
        v.update(PRESENTATION_COMPUTE_ENABLED="0")
        (self.root / "p").write_bytes(b"drift")
        with self.assertRaisesRegex(ValueError, "changed"):
            ready()
        v.update(PRESENTATION_EXPLICIT_EMPTY="1", PRESENTATION_PAYLOAD_SHA256=sha(b""))
        with self.assertRaisesRegex(ValueError, "nonempty"):
            ready()
        (self.root / "p").write_bytes(b"")
        self.assertIn("request.explicitEmptyCatalog = true;", ready())
        self.assertNotIn("request.payloadBytes", ready())
        v.update(TARGET="windows", GPU_BACKEND="D3D12")
        self.assertNotIn("AutoMountPresentationPackage", ready())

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
