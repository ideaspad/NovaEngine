"""Mobile SDK production profiles and offline iOS package checks."""
import hashlib
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest


def _producer(target):
    path = Path(__file__).resolve().parent / target / "build_sdk.py"
    spec = importlib.util.spec_from_file_location(f"{target}_sdk", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class MobileSdkProfileTests(unittest.TestCase):
    def test_no_halo_changes_only_sample_and_language_dependencies(self):
        for target, key, args in (
            ("android", "extraArgs", dict(vma=Path("vma"), glslc=Path("glslc"))),
            ("ios", "cmakeArgs", dict(sysroot=Path("iPhoneOS27.0.sdk"))),
        ):
            producer = _producer(target)
            common = dict(repo_root=Path("repo"), sdk=Path("sdk"), **args)
            old = producer.plan_sdk_steps(**common)
            new = producer.plan_sdk_steps(**common, no_halo=True)
            with self.subTest(target=target):
                self.assertIn("halo", [step["name"] for step in old])
                self.assertEqual([step for step in old if step["name"] not in ("halo", "language")],
                                 [step for step in new if step["name"] != "language"])
                language, = [step for step in new if step["name"] == "language"]
                self.assertIn("-DNOVA_LANGUAGE_HALO=OFF", language[key])
                self.assertFalse(any("NovaHalo" in arg for step in new for arg in step[key]))

    def test_ios_verifies_generic_package_and_rejects_mixed_profiles(self):
        ios = _producer("ios")
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp).resolve()
            sdk = root / "sdk"
            for rel in ios.EXPECTED_SDK_ARCHIVES + ios.REQUIRED_SDK_METADATA:
                if not rel.startswith("ship/"):
                    path = sdk / rel
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_bytes(b"fixture")
            base = sdk / "language/share/NovaLanguage"
            for name in ("Nova.Game.cpp", "Nova.Game.cs", "Nova.UI.cs", "Nova.Vfx.cs", "Nova.Spatial.cs"):
                (base / name).write_bytes(b"fixture")
            manifest = dict(platform="ios", abiVersion=1, runtimeVersion=2, callConvention="cdecl",
                            buildId="d" * 64, functions={"Api": {"bind": []}})
            path = base / "manifest.json"
            path.write_text(json.dumps(manifest), encoding="utf-8")
            raw = json.dumps(ios.inventory_sdk(sdk)).encode()
            (root / "sdk.json").write_bytes(raw)
            pin = hashlib.sha256(raw).hexdigest()
            result = ios.verify_sdk_package(root, pin, no_halo=True)
            self.assertEqual(result["status"], "PASSED_OFFLINE_ONLY")
            self.assertTrue(result["resourcesShip"])
            with self.assertRaisesRegex(ValueError, "libnova_halo"):
                ios.verify_sdk_package(root, pin)
            for change in (dict(haloVersion=1), dict(functions={"Api": {"haloCreate": []}})):
                path.write_text(json.dumps(manifest | change), encoding="utf-8")
                with self.assertRaisesRegex(ValueError, "without Halo"):
                    ios.verify_installed_sdk(sdk, no_halo=True)
            path.write_text(json.dumps(manifest), encoding="utf-8")
            for missing in ("Nova.UI.cs", "Nova.Spatial.cs"):
                (base / missing).unlink()
                with self.assertRaisesRegex(ValueError, missing):
                    ios.verify_installed_sdk(sdk, no_halo=True)
                (base / missing).write_bytes(b"fixture")
            (sdk / "ship").mkdir()
            (sdk / "ship/halo").write_bytes(b"fixture")
            with self.assertRaisesRegex(ValueError, "unexpected Halo"):
                ios.verify_installed_sdk(sdk, no_halo=True)


if __name__ == "__main__":
    unittest.main()
