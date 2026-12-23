"""Project-level Compute admission must also govern P12 cache hits."""
import hashlib
import json
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent / "asset_baker"))

from nova_baker.effect_hook import EffectCompilerTool, PROTOCOL_P12_CLI, effect_cli_mode
from nova_builder.baker_bridge import cook_presentation_catalog_with_nova_baker
from test_presentation_export import CONTRACTS_DIR, _make_solid_png


class EffectComputeGate(unittest.TestCase):
    def test_backend_default_and_explicit_gate(self):
        tool = EffectCompilerTool.for_p12_cli(sys.executable)
        self.assertEqual(tool.protocol, PROTOCOL_P12_CLI)
        for profile in ("android_vulkan", "windows_d3d12", "ios_metal"):
            self.assertEqual(effect_cli_mode(tool, profile), "--live-timed")
            self.assertEqual(effect_cli_mode(tool, profile, {"computeEnabled": True}), "--live-timed")
            self.assertEqual(effect_cli_mode(tool, profile, {"computeEnabled": False}), "")
        for profile in ("web_webgl2", "android_gles3"):
            self.assertEqual(effect_cli_mode(tool, profile, {"computeEnabled": True}), "")

    @unittest.skipUnless(os.environ.get("NOVA_VFX_COOK_CLI"), "requires native P12 tool")
    def test_same_cache_switchable_and_explicitly_disabled(self):
        with tempfile.TemporaryDirectory() as t:
            root = Path(t)
            effect = json.loads((CONTRACTS_DIR / "effect_single_node_v2.json").read_bytes())
            effect["emitters"][0].pop("alpha")
            material = {"schema": 1, "asset": "ab00000000000101", "materialId": "vfx.add",
                        "passId": "add.quad", "blend": "Additive", "fields": []}
            files = {"p.effect.json": json.dumps(effect).encode(), "p.mat.json": json.dumps(material).encode(),
                     "p.png": _make_solid_png(4, 4, (255, 255, 255, 255))}
            for name, raw in files.items():
                (root / name).write_bytes(raw)
            assets = [{"path": "p.effect.json", "guid": effect["assetGuid"], "kind": "Effect"},
                      {"path": "p.mat.json", "guid": material["asset"], "kind": "Material"},
                      {"path": "p.png", "guid": "ab00000000000201", "kind": "Texture"}]

            def cook(flag=None, catalog=None, switch=None):
                cfg = {"presentationCatalog": {"enabled": True, "assets": assets, "roots": [effect["assetGuid"]]}}
                if flag is not None:
                    cfg["presentationProfile"] = {"compute": {"enabled": flag, "requestedMode": "CpuOnly"}}
                if catalog is not None:
                    cfg["presentationCatalog"]["allowCompute"] = catalog
                if switch is not None:
                    cfg["featureSwitches"] = {"compute": switch}
                result = cook_presentation_catalog_with_nova_baker(
                    project_cfg=cfg, presentation_profile_meta=cfg.get("presentationProfile"),
                    validated_dep_paths={k: root / k for k in files},
                    source_fingerprints={k: hashlib.sha256(v).hexdigest() for k, v in files.items()},
                    staging_parent=root / "stage", package_stage=root / "package",
                    baker_profile="android_vulkan", cache_dir=root / "cache", gpu_backend="Vulkan", target="android",
                )
                records = json.loads((root / "package" / result["manifestPath"]).read_bytes())["records"]
                row, = (r for r in records if r["guid"] == effect["assetGuid"])
                payload = (root / "package" / result["payloadPath"]).read_bytes()
                start = row["payloadOffset"]
                data = payload[start:start + row["payloadBytes"]]
                self.assertEqual(data[:8], b"NBL1NEF1")
                group_offset, count = struct.unpack_from("<II", data, 4 + 64)
                self.assertEqual(count, 1)
                return data[4 + group_offset + 7], data

            default = cook()
            self.assertEqual(default[0], 5)
            self.assertEqual(cook(True), default)
            disabled = cook(False)
            self.assertEqual(disabled[0], 1)
            self.assertEqual(cook(catalog=False), disabled)
            self.assertEqual(cook(switch=False), disabled)
            self.assertEqual(cook(True), default)
            self.assertEqual(cook(False), disabled)
            self.assertEqual(cook(), default)


if __name__ == "__main__":
    unittest.main()
