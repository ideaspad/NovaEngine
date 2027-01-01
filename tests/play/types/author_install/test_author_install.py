"""Relocate and damage a fresh authoring installation.

Set NOVA_AUTHOR_PROJECT_SDK and NOVA_AUTHOR_PROJECT_PIN together to exercise
the exact release input. Otherwise use a fixture with inert framework binaries.
"""
from hashlib import sha256
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[4]
PACKAGE = ROOT / "sdk/packaging/authoring/package.py"
SHARED = "tools/binding_generator/type_catalog.py"


def load(path):
    spec = importlib.util.spec_from_file_location(path.stem, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


kit = load(PACKAGE)
project = load(ROOT / "tools/binding_generator/project_sdk.py")


def inventory(root):
    return {p.relative_to(root).as_posix(): sha256(p.read_bytes()).hexdigest()
            for p in root.rglob("*") if p.is_file()}


def seal(root, manifest, **fields):
    doc = json.loads((root / manifest).read_bytes()) if (root / manifest).exists() else {}
    doc.update(fields)
    doc["files"] = inventory(root)
    doc["files"].pop(manifest, None)
    raw = json.dumps(doc, sort_keys=True, separators=(",", ":")).encode() + b"\n"
    (root / manifest).write_bytes(raw)
    return sha256(raw).hexdigest()


def fixture(root, tools=True):
    # Real tool sources, inert framework binaries and package files. This
    # installer must never execute any code from the input project SDK.
    root.mkdir()
    for name in ("Nova.Language.dll", "Nova.Scene.dll"):
        (root / name).write_bytes(b"fixture")
    for name in (*project.CHECKER, *(project.TOOLS if tools else ())):
        target = root / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(ROOT / name, target)
    for package, names in project.PACKAGES.items():
        directory = root / "share" / package
        directory.mkdir(parents=True)
        for name in names:
            if name == "Nova.Declarations.cs":
                shutil.copyfile(ROOT / "engine/reflection/managed" / name, directory / name)
            else:
                (directory / name).write_bytes(name.encode())
    return seal(root, project.MANIFEST, schema=project.SCHEMA, dotnet=project.VERSION, tools=tools,
                sourcePin="1" * 64, languageBuildId="2" * 64)


class Installation(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.work = Path(cls.enterClassContext(tempfile.TemporaryDirectory())).resolve()
        if cls.work.is_relative_to(ROOT):
            raise ValueError("use a temporary directory outside the checkout")
        (cls.work / "project_sdk.py").write_text("raise SystemExit(99)\n", encoding="utf-8")
        cls.sdk = cls.work / "输入 SDK"
        sdk = os.environ.get("NOVA_AUTHOR_PROJECT_SDK")
        pin = os.environ.get("NOVA_AUTHOR_PROJECT_PIN")
        if sdk is None and pin is None:
            cls.pin = fixture(cls.sdk)
        else:
            if not sdk or not pin:
                raise ValueError("supply NOVA_AUTHOR_PROJECT_SDK and NOVA_AUTHOR_PROJECT_PIN together")
            cls.pin = project.verify(Path(sdk), pin)["installPin"]
            shutil.copytree(sdk, cls.sdk)
        cls.original = cls.work / "首份 安装"
        cls.receipt = cls.cli(PACKAGE, "--sdk", cls.sdk, "--sdk-pin", cls.pin, "--out", cls.original)

    @classmethod
    def cli(cls, *args, reject=False):
        proc = subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8", *args],
                              cwd=cls.work, env=dict(os.environ, PYTHONPATH=str(cls.work)),
                              capture_output=True, timeout=90)
        if proc.returncode != (2 if reject else 0):
            raise AssertionError((args, proc.returncode, proc.stdout, proc.stderr))
        doc = json.loads(proc.stdout)
        if doc["ok"] != (not reject):
            raise AssertionError(doc)
        return doc

    def setUp(self):
        self.home = self.work / self._testMethodName
        self.home.mkdir()
        self.out = self.home / "外部 制作工具"

    def test_relocate_and_reproduce(self):
        before = inventory(self.sdk)
        self.assertEqual(kit.package(self.sdk, self.pin, self.out), self.receipt)
        moved = self.out.rename(self.home / "新 位置")
        self.assertEqual(inventory(moved), inventory(self.original))
        self.assertEqual(inventory(self.sdk), before)
        self.assertEqual(inventory(moved / "ProjectSDK"), before)
        self.assertEqual((moved / "README.md").read_bytes(), (PACKAGE.parent / "GUIDE.md").read_bytes())
        self.assertEqual(self.receipt["projectPin"], self.pin)
        self.assertEqual(self.receipt["fileCount"], len(inventory(moved)))
        pin = self.receipt["installPin"]
        self.assertEqual(self.cli(moved / "package.py", "--verify", moved, "--pin", pin), self.receipt)
        self.assertEqual(self.cli(moved / "nova.py", "--install-pin", pin, "doctor"), self.receipt)
        self.assertEqual(kit.verify(moved), self.receipt)
        self.assertEqual(inventory(moved), inventory(self.original))

    def test_remove_every_file_and_recover(self):
        shutil.copytree(self.original, self.out)
        for name in sorted(inventory(self.out)):
            with self.subTest(name=name):
                path = self.out / name
                original = path.read_bytes()
                path.unlink()
                try:
                    with self.assertRaises((ValueError, OSError)) as error:
                        kit.verify(self.out)
                    self.assertIn(path.name, str(error.exception))
                finally:
                    path.write_bytes(original)
                self.assertEqual(kit.verify(self.out, self.receipt["installPin"]), self.receipt)

    def test_cli_usage_and_input_pin(self):
        args = ("--sdk", self.sdk, "--out", self.out)
        for options in [(), ("--sdk-pin", "0" * 64), ("--sdk-pin", self.pin, "--out", self.out),
                        ("--sdk-pin", self.pin, "--pin", self.pin), ("--sdk-pin", self.pin, "--verify", self.out)]:
            with self.subTest(options=options):
                error = self.cli(PACKAGE, *args, *options, reject=True)["error"]
                self.assertEqual(error["code"], "invalid_authoring_sdk")
                self.assertFalse(self.out.exists())
        libraries = self.home / "libraries"
        pin = fixture(libraries, tools=False)
        with self.assertRaisesRegex(ValueError, "tools"):
            kit.package(libraries, pin, self.out)
        self.assertFalse(self.out.exists())
        self.assertEqual(self.cli(PACKAGE, *args, "--sdk-pin", self.pin), self.receipt)

    def test_unexpected_inputs_and_noncanonical_manifest(self):
        shutil.copytree(self.original, self.out)
        for name in ("SceneClient/extra.cs", "ProjectSDK/foreign.dll", "EditSDK/nova.project.json"):
            target = self.out / name
            target.write_bytes(b"unlisted")
            with self.assertRaisesRegex(ValueError, target.name):
                kit.verify(self.out)
            target.unlink()
        extra = self.out / "ProjectSDK/unlisted"
        extra.mkdir()
        with self.assertRaisesRegex(ValueError, "unlisted"):
            kit.verify(self.out)
        extra.rmdir()
        path = self.out / kit.MANIFEST
        original = path.read_bytes()
        path.write_bytes(original.rstrip())
        with self.assertRaisesRegex(ValueError, "canonical"):
            kit.verify(self.out)
        path.write_bytes(original)
        with self.assertRaisesRegex(ValueError, "pin mismatch"):
            kit.verify(self.out, "0" * 64)
        self.assertEqual(kit.verify(self.out), self.receipt)

    def test_resealed_foreign_dependency(self):
        foreign = shutil.copytree(self.sdk, self.home / "foreign")
        (foreign / SHARED).write_bytes(b"raise SystemExit(99)\n")
        pin = seal(foreign, project.MANIFEST)
        with self.assertRaisesRegex(ValueError, "type_catalog.py"):
            kit.package(foreign, pin, self.out)
        self.assertFalse(self.out.exists())
        shutil.copytree(self.original, self.out)
        dep = self.out / "EditSDK" / SHARED
        original = dep.read_bytes()
        dep.write_bytes(b"raise SystemExit(99)\n")
        with self.assertRaisesRegex(ValueError, "EditSDK/.*type_catalog.py"):
            kit.verify(self.out)
        edited = seal(self.out / "EditSDK", "edit-sdk.json")
        seal(self.out, kit.MANIFEST, editPin=edited)
        with self.assertRaisesRegex(ValueError, "type_catalog.py"):
            kit.verify(self.out)
        dep.write_bytes(original)
        fixed = seal(self.out / "EditSDK", "edit-sdk.json")
        seal(self.out, kit.MANIFEST, editPin=fixed)
        self.assertEqual(kit.verify(self.out), self.receipt)

    def test_old_project_factory_fails_before_publication(self):
        old = shutil.copytree(self.sdk, self.home / "old")
        path = old / "tools/binding_generator/factory_bindings.py"
        path.write_text("def generate(catalog, digest): return 'no reader'\n", encoding="utf-8")
        pin = seal(old, project.MANIFEST)
        self.assertEqual(project.verify(old, pin)["installPin"], pin)
        result = self.cli(PACKAGE, "--sdk", old, "--sdk-pin", pin, "--out", self.out, reject=True)
        self.assertIn("factory_bindings.py", result["error"]["reason"])
        self.assertFalse(self.out.exists())
        self.assertEqual(kit.package(self.sdk, self.pin, self.out), self.receipt)
        # A foreign SDK can come with a valid pin. Substituting it in an
        # existing kit must still disagree with the client's generator.
        shutil.copytree(old, self.out / "ProjectSDK", dirs_exist_ok=True)
        seal(self.out, kit.MANIFEST, projectPin=pin)
        with self.assertRaisesRegex(ValueError, "factory_bindings.py"):
            kit.verify(self.out)
        shutil.copytree(self.sdk, self.out / "ProjectSDK", dirs_exist_ok=True)
        seal(self.out, kit.MANIFEST, projectPin=self.pin)
        self.assertEqual(kit.verify(self.out), self.receipt)

    def test_each_project_tool_revision_is_checked_only_on_issue(self):
        old = shutil.copytree(self.sdk, self.home / "old")
        for name in ("project_types.py", "project_build.py", "managed/ExportDeclarations.cs"):
            with self.subTest(tool=name):
                target = old / "tools/binding_generator" / name
                original = target.read_bytes()
                target.write_bytes(original + b"\n")
                pin = seal(old, project.MANIFEST)
                self.assertEqual(project.verify(old, pin)["installPin"], pin)
                error = self.cli(PACKAGE, "--sdk", old, "--sdk-pin", pin, "--out", self.out, reject=True)
                self.assertIn(name, error["error"]["reason"])
                self.assertFalse(self.out.exists())
                target.write_bytes(original)
        self.assertEqual(seal(old, project.MANIFEST), self.pin)
        self.assertEqual(kit.package(old, self.pin, self.out), self.receipt)
        # Verification of an already-issued kit remains independent of any
        # newer checkout, even when the producer is no longer available.
        with patch.object(kit, "REPO", self.home / "missing"):
            self.assertEqual(kit.verify(self.out, self.receipt["installPin"]), self.receipt)
        self.assertFalse((self.out / "archive.py").exists())

    def test_linked_paths(self):
        shutil.copytree(self.original, self.out)
        target = self.out / "SceneClient/Program.cs"
        duplicate = self.home / "alias"
        os.link(target, duplicate)
        with self.assertRaisesRegex(ValueError, "Program.cs"):
            kit.verify(self.out)
        duplicate.unlink()
        self.assertEqual(kit.verify(self.out), self.receipt)
        try:
            duplicate.symlink_to(self.out, target_is_directory=True)
        except OSError as exc:
            self.skipTest(f"cannot create a directory symbolic link: {exc}")
        with self.assertRaisesRegex(ValueError, "linked"):
            kit.verify(duplicate)
        with self.assertRaisesRegex(ValueError, "linked"):
            kit.package(self.sdk, self.pin, duplicate / "another")
        duplicate.unlink()
        self.assertEqual(kit.verify(self.out), self.receipt)

    def test_overlap_and_interrupted_copy(self):
        project_dir = self.home / "project"
        project_dir.mkdir()
        (project_dir / "nova.project.json").write_bytes(b"{}")
        for output in (self.home, self.sdk / "child", ROOT / "new-kit", project_dir / "kit",
                       self.original / "child"):
            with self.subTest(output=output), self.assertRaises(ValueError):
                kit.package(self.sdk, self.pin, output)
        moved = shutil.copytree(self.original, project_dir / "nested")
        with self.assertRaisesRegex(ValueError, "overlaps"):
            kit.verify(moved)
        inputs = shutil.copytree(self.sdk, self.home / "sdk")
        target = inputs / "Nova.Scene.dll"
        original = target.read_bytes()
        copy = shutil.copyfile

        def changed(src, dest):
            result = copy(src, dest)
            if src == target:
                target.write_bytes(b"changed")
            return result

        with patch.object(kit.shutil, "copyfile", side_effect=changed), self.assertRaisesRegex(ValueError, "Nova.Scene.dll"):
            kit.package(inputs, self.pin, self.out)
        self.assertFalse(self.out.exists())
        target.write_bytes(original)
        self.assertEqual(kit.package(inputs, self.pin, self.out), self.receipt)


if __name__ == "__main__":
    unittest.main()
