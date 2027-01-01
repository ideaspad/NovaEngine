"""Exercise the installed entry point from a directory with no repository tools."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest


ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT))
from sdk.packaging.package_windows import _layout
from tests.play.kit.test_sdk_manifest import export, fixture, inventory, sdk_manifest
from tools.cli.install import nova


class Cli(unittest.TestCase):
    def setUp(self):
        self.work = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.assertFalse(self.work.is_relative_to(ROOT), "use a temporary directory outside the repository")
        self.root = self.work / "可搬迁 工具"
        self.entry = self.root / "nova.py"

    def call(self, *args, error=None):
        process = subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8", self.entry, *args],
                                 cwd=self.work, capture_output=True, encoding="utf-8", timeout=30)
        self.assertEqual(process.returncode, 2 if error else 0, process)
        self.assertFalse(process.stderr, process)
        reply = json.loads(process.stdout)
        self.assertIs(reply["ok"], not error)
        if error:
            self.assertNotIn("result", reply)
            self.assertEqual(reply["error"]["code"], error, reply)
            return reply["error"]["reason"]
        self.assertEqual(reply["stage"], args[0])
        return reply["result"]

    def install(self):
        # Use real CLI sources and a metadata-only kit. No host or compiler is needed.
        fixture(self.root)
        for name, origin in _layout().items():
            dest = self.root / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(origin, dest)
        kit = self.root / "kit"
        for name in ("__init__.py", "platform.py", "cmake_work.py"):
            shutil.copyfile(self.root / "tools/project_builder/nova_builder" / name, kit / "nova_builder" / name)
        return sdk_manifest.create(self.root, export(kit))

    def test_doctor_and_recovery_after_truncated_manifest_reader(self):
        pin = self.install()
        original = inventory(self.root)
        self.assertEqual(self.call("doctor", "--pin", pin)["installPin"], pin)
        self.call("doctor", "--pin", "1" * 64, error="invalid_installation")
        module = self.root / "tools/cli/install/sdk_manifest.py"
        source = module.read_bytes()
        for broken in (b"", b"def verify("):
            module.write_bytes(broken)
            self.assertIn(module.name, self.call("doctor", error="invalid_installation"))
        module.write_bytes(source)
        self.assertEqual(self.call("doctor")["installPin"], pin)
        self.assertEqual(inventory(self.root), original)

    def test_public_cli_creates_inspects_and_protects_existing_projects(self):
        pin = self.install()
        project = self.work / "独立 工程"
        command = ("new", "--name", "MyGame", "--out", project)
        result = self.call(*command)
        self.assertEqual(result["sources"], self.call("inspect", "--project", project)["sources"])
        before = inventory(project)
        self.call(*command, error="output_exists")
        for root in (self.root, project):
            self.call("new", "--name", "Other", "--out", root / "nested", error="output_overlap")
            self.assertFalse((root / "nested").exists())
        self.assertEqual(inventory(project), before)
        self.assertEqual(self.call("doctor", "--pin", pin)["installPin"], pin)

    def test_arguments_are_checked_before_touching_an_installation(self):
        self.root.mkdir()
        shutil.copyfile(ROOT / "tools/cli/install/nova.py", self.entry)
        for args in ((), ("inspect", "--pro", "p"), ("inspect", "--project", "p", "--project", "q"),
                     ("doctor", "--pin", "a", "--pin", "b"), ("verify", "--package", "p"),
                     ("build", "--profile", "shipping", "--jobs", "0"),
                     ("debug", "--project", "x", "--package", "y", "--pin", "a")):
            with self.subTest(args=args):
                self.call(*args, error="invalid_arguments")

    def test_layout_binds_both_catalogs_and_staged_sources_independent_of_folder_name(self):
        from tests.play.kit.test_sdk_manifest import write
        project = self.work / "renamed/src/project/Game.cs"
        file_pin = write(project, "Game source")
        root = self.work / "renamed"
        files = {}
        for theme in ("p", "q"):
            name = theme + "/catalog.json"
            files[name] = write(root / "app" / name, {"assets": {"1": {"key": "sample:art/a"}}})
        receipt = dict(profile="development", files=files, inputs=dict(project={"Game.cs": file_pin}))
        pin = write(root / "receipt.json", receipt)
        self.assertEqual(nova._package_layout(root, pin), dict(namespace="sample", layout="build"))
        write(project, "Other game")
        with self.assertRaisesRegex(ValueError, "Game.cs"):
            nova._package_layout(root, pin)
        write(project, "Game source")
        files[name] = write(root / "app" / name, {"assets": {"1": {"key": "other:art/a"}}})
        pin = write(root / "receipt.json", receipt)
        with self.assertRaisesRegex(ValueError, "namespace"):
            nova._package_layout(root, pin)


if __name__ == "__main__":
    unittest.main()
