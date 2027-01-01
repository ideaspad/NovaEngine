"""Offline checks of Windows managed symbol publication and receipt ownership."""
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest


ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / "tools/project_builder"), str(ROOT)]
from nova_builder import platform
from tests.library.platform.test_package import cook, digest, write


class DebugSymbols(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.assertFalse(self.root.is_relative_to(ROOT), "use an external temporary directory")

    def package(self, name, *, profile="development", language="managed", symbols="portable"):
        """Give the verifier the host identities, real content digests and a synthetic payload."""
        folder = self.root / name
        app = folder / "app"
        app.mkdir(parents=True)
        pin = cook(app / "p", b"one", profile)
        content = platform._pair(app / "p", pin, None, None, "windows", profile)
        sdk_id = "d" * 64
        variant = dict(target="windows", language=language, profile=profile, content=content, languageBuildId=sdk_id)
        inputs = dict(variant, abi=1 if profile == "development" else 3, project={}, sources={})
        if symbols is not None:
            inputs["debugSymbols"] = symbols
            (app / "Game.pdb").write_bytes(b"BSJB-symbols")
        build_id = digest(platform._canonical(inputs))
        payload = f"{build_id} {pin} {sdk_id}".encode("ascii")
        runtime = None
        if language == "managed":
            runtime = {"hostfxr": "dotnet/host/fxr/10.0.16/hostfxr.dll"}
            fxr = app / runtime["hostfxr"]
            fxr.parent.mkdir(parents=True)
            fxr.write_bytes(b"host")
            for filename in ("Game.dll", "Game.deps.json", "Game.runtimeconfig.json"):
                data = filename.encode("ascii")
                (app / filename).write_bytes(data)
                payload += bytes.fromhex(digest(data))
        (app / "NovaGame.exe").write_bytes(payload)
        receipt = dict(variant, schema="nova.platform.app.v1", linked=True, entry="NovaGame.exe",
                       backend="d3d12", sdkBuildId=sdk_id, buildId=build_id, inputs=inputs,
                       runtime=runtime, files=platform._files(app))
        return folder, write(folder / "receipt.json", receipt)

    def test_verify_binds_both_assembly_and_symbols_to_saved_receipt(self):
        folder, pin = self.package("开发 包")
        expected = platform.verify(package=folder, pin=pin)
        for name in ("Game.dll", "Game.pdb"):
            with self.subTest(name=name):
                file = folder / "app" / name
                original = file.read_bytes()
                file.write_bytes(b"other project")
                with self.assertRaisesRegex(ValueError, name):
                    platform.verify(package=folder, pin=pin)
                file.unlink()
                with self.assertRaisesRegex(ValueError, name):
                    platform.verify(package=folder, pin=pin)
                file.write_bytes(original)
                self.assertEqual(platform.verify(package=folder, pin=pin), expected)

    def test_portable_symbols_are_required_even_before_receipt_publication(self):
        folder, pin = self.package("managed")
        app = folder / "app"
        receipt = platform._read(folder / "receipt.json", pin)
        for data in (b"", None):
            with self.subTest(data=data):
                pdb = app / "Game.pdb"
                if data is None:
                    pdb.unlink()
                else:
                    pdb.write_bytes(data)
                with self.assertRaisesRegex(ValueError, "application layout"):
                    platform._deployment(app, receipt | {"files": platform._files(app)})

    def test_declaration_cannot_enable_symbols_for_another_profile_or_language(self):
        variants = {"shipping": dict(profile="shipping"), "native": dict(language="native"),
                    "wrong-format": dict(symbols="full")}
        for name, variant in variants.items():
            with self.subTest(variant=variant):
                folder, pin = self.package(name, **variant)
                with self.assertRaisesRegex(ValueError, "invalid Windows debug symbols"):
                    platform.verify(package=folder, pin=pin)

    def test_undeclared_symbols_stay_invalid_in_existing_packages(self):
        for profile in ("development", "shipping"):
            with self.subTest(profile=profile):
                folder, pin = self.package(profile, profile=profile, symbols=None)
                platform.verify(package=folder, pin=pin)
                app = folder / "app"
                (app / "Game.pdb").write_bytes(b"BSJB-unexpected")
                receipt = platform._read(folder / "receipt.json", pin)
                with self.assertRaisesRegex(ValueError, "application layout"):
                    platform._deployment(app, receipt | {"files": platform._files(app)})

    def test_isolated_exported_cli_verifies_development_package(self):
        sdk = self.root / "sdk"
        manifest = sdk / "language/share/NovaLanguage/manifest.json"
        manifest.parent.mkdir(parents=True)
        write(manifest, dict(platform="windows", callConvention="cdecl", abiVersion=1, buildId="d" * 64))
        sdk_pin = write(self.root / "sdk.json", platform._files(sdk))
        kit = self.root / "工具 包"
        platform.export(sdk=sdk, sdk_pin=sdk_pin, target="windows", out=kit)
        folder, pin = self.package("开发 副本")
        result = subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8", kit / "nova_platform.py",
                                 "verify", "--package", folder, "--pin", pin],
                                cwd=self.root, capture_output=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)["receipt"], pin)


if __name__ == "__main__":
    unittest.main()
