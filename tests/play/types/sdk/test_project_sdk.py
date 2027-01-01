"""PLTYPE-02/03 SDK installation boundaries. The compiler is exercised separately."""
from hashlib import sha256
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[4]
PYTHON = (sys.executable, "-I", "-B", "-S", "-X", "utf8")


def load(path):
    spec = importlib.util.spec_from_file_location(path.stem, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


sdk = load(ROOT / "tools/binding_generator/project_sdk.py")
s1 = load(ROOT / "tests/play/kit/test_sdk_manifest.py")


def seal(root):
    (root / "sdk.json").unlink(missing_ok=True)
    return s1.sdk_manifest.create(root, s1.export(root / "kit"))


class Installation(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.assertFalse(self.root.is_relative_to(ROOT))
        self.source = self.root / "原始 S1"
        self.out = self.root / "交接 S2"
        s1.fixture(self.source)
        self.language = self.source / "kit" / s1.LANGUAGE
        source = ROOT / "sdk/csharp"
        generated = self.root / "generated"
        subprocess.run([*PYTHON, source / "generate.py", "--no-halo", "--build-id", s1.BUILD,
                        "--platform", "windows", "--out", generated], check=True, cwd=self.root)
        for name in (*sdk.LANGUAGE, "abi.json", "manifest.json"):
            shutil.copyfile((source if name in sdk.TEMPLATES else generated) / name, self.language / name)
        self.pin = seal(self.source)
        self.compiler = self.enterContext(patch.object(sdk, "_compile", side_effect=self.compile))

    def compile(self, dotnet, work, stage, build):
        language = work / "Nova.Language"
        self.assertEqual(s1.inventory(language), {name: s1.digest(self.language / name) for name in sdk.LANGUAGE})
        self.assertEqual(len(s1.inventory(language)), 6)
        self.assertTrue((work / "scene/share/NovaScene/Nova.Scene.props").is_file())
        for name in ("Nova.Language.dll", "Nova.Scene.dll"):
            (stage / name).write_bytes(name.encode())

    def install(self, **options):
        return sdk.install(self.source, Path(sys.executable), self.out, pin=self.pin, **options)

    def test_relocate_verify_without_repository_or_game(self):
        before = s1.inventory(self.source)
        result = self.install()
        self.assertEqual(before, s1.inventory(self.source))
        self.assertEqual(result["sourcePin"], self.pin)
        moved = self.out.rename(self.root / "已搬迁 开发包")
        self.source.rename(self.root / "unused")
        code = """
import sys
from pathlib import Path
sys.path[:0] = ['tools/binding_generator', 'tools/asset_baker']
import project_sdk, project_types, project_build, factory_bindings, declared_types, nova_baker.incremental
print(project_sdk.verify(Path('.'), sys.argv[1])['installPin'])
"""
        proc = subprocess.run([*PYTHON, "-c", code, result["installPin"]], cwd=moved, capture_output=True, timeout=20)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(proc.stdout.decode().strip(), result["installPin"])
        self.assertEqual(s1.inventory(moved), {**result["files"], sdk.MANIFEST: result["installPin"]})
        self.assertEqual({p.name for p in moved.rglob("*.dll")}, {"Nova.Language.dll", "Nova.Scene.dll"})

    def test_wrong_source_pin_and_resealed_foreign_s1(self):
        self.pin = "0" * 64
        with self.assertRaisesRegex(ValueError, "pin mismatch"):
            self.install()
        for name in ("Nova.UI.cs", "Nova.Language.g.cs"):
            source = self.language / name
            original = source.read_bytes()
            source.write_bytes(original + b"// other SDK\n")
            self.pin = seal(self.source)
            with self.assertRaisesRegex(ValueError, name):
                self.install()
            self.assertFalse(self.out.exists())
            source.write_bytes(original)
        self.compiler.assert_not_called()
        self.pin = seal(self.source)
        self.assertFalse(self.install(tools=False)["tools"])

    def test_output_and_compiler_failure_leave_inputs_intact(self):
        before = s1.inventory(self.source)
        for target in (self.source / "child", ROOT / "new-sdk", self.root):
            with self.assertRaisesRegex(ValueError, "new directory"):
                sdk.install(self.source, Path(sys.executable), target)
        self.compiler.side_effect = ValueError("compiler error")
        with self.assertRaisesRegex(ValueError, "compiler error"):
            self.install()
        self.assertEqual(before, s1.inventory(self.source))
        self.assertFalse(self.out.exists())
        self.compiler.side_effect = self.compile
        installed = self.install()
        with self.assertRaisesRegex(ValueError, "new directory"):
            self.install()
        with self.assertRaisesRegex(ValueError, "overlaps"):
            sdk.install(self.source, Path(sys.executable), self.out / "another")
        self.assertEqual(installed, sdk.verify(self.out))

    def test_mid_build_change_is_not_published(self):
        def change(*args):
            self.compile(*args)
            (self.language / "Nova.Vfx.cs").write_bytes(b"changed")

        self.compiler.side_effect = change
        with self.assertRaisesRegex(ValueError, "Nova.Vfx.cs"):
            self.install()
        self.assertFalse(self.out.exists())

    def test_mixed_reader_sources_are_not_published(self):
        def change(dotnet, work, stage, build):
            self.compile(dotnet, work, stage, build)
            (stage / "share/NovaAssets/AssetReader.cs").write_bytes(b"previous checkout")

        self.compiler.side_effect = change
        with self.assertRaisesRegex(ValueError, "AssetReader.cs: source changed"):
            self.install()
        self.assertFalse(self.out.exists())

    def test_delivery_needs_a_pinned_build_and_the_installed_tools(self):
        self.install(tools=False)
        target = self.root / "bundle"
        command = [*PYTHON, self.out / sdk.CHECKER[0], "--delivery", self.root / "pack", "--out", target]
        for args, expected in (([], "use --delivery"), (["--pin", "0" * 64], "with tools")):
            proc = subprocess.run([*command, *args], cwd=self.root, capture_output=True, timeout=20)
            self.assertEqual(proc.returncode, 2, proc.stderr)
            self.assertIn(expected, proc.stderr.decode())
            self.assertFalse(target.exists())

    def test_tamper_then_recover(self):
        result = self.install()
        with self.assertRaisesRegex(ValueError, "pin mismatch"):
            sdk.verify(self.out, "0" * 64)
        for name in ("Nova.Scene.dll", "share/NovaAssets/Nova.Assets.props",
                     "tools/binding_generator/managed/ExportDeclarations.cs"):
            target = self.out / name
            before = target.read_bytes()
            target.unlink()
            with self.assertRaisesRegex(ValueError, "missing"):
                sdk.verify(self.out)
            target.write_bytes(before + b"!")
            with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
                sdk.verify(self.out)
            target.write_bytes(before)
        extra = self.out / "Game.Types.dll"
        extra.write_bytes(b"belongs to a project")
        with self.assertRaisesRegex(ValueError, "unexpected file"):
            sdk.verify(self.out)
        extra.unlink()
        self.assertEqual(sdk.verify(self.out, result["installPin"]), result)

    def test_resealed_inventory_does_not_change_required_inputs(self):
        self.install()
        path = self.out / sdk.MANIFEST
        doc = json.loads(path.read_bytes())
        path.write_text(json.dumps({**doc, "tools": "true"}))
        with self.assertRaisesRegex(ValueError, "unsupported"):
            sdk.verify(self.out)
        name = "engine/reflection/managed/Nova.Declarations.cs"
        (self.out / name).write_bytes(b"foreign")
        doc["files"][name] = sha256(b"foreign").hexdigest()
        path.write_text(json.dumps(doc))
        with self.assertRaisesRegex(ValueError, "inconsistent Nova.Declarations.cs"):
            sdk.verify(self.out)
        (self.out / name).unlink()
        del doc["files"][name]
        path.write_text(json.dumps(doc))
        with self.assertRaisesRegex(ValueError, "missing or unexpected SDK inputs"):
            sdk.verify(self.out)

    def test_reject_hardlinked_assembly(self):
        self.install(tools=False)
        source = self.out / "Nova.Language.dll"
        copy = self.root / "alias"
        try:
            os.link(source, copy)
        except OSError as error:
            self.skipTest(f"hard links unavailable: {error}")
        with self.assertRaisesRegex(ValueError, "hard-linked"):
            sdk.verify(self.out)
        copy.unlink()
        sdk.verify(self.out)


if __name__ == "__main__":
    unittest.main()
