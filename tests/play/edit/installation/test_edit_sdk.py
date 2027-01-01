"""Black-box checks for the installed editor. --type-builds adds two NTFS transactions."""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


REPO = Path(__file__).resolve().parents[4]
INSTALLER = REPO / "tools/asset_baker/edit_sdk.py"
MANIFEST = "edit-sdk.json"
CATALOG = "tools/binding_generator/type_catalog.py"
TYPE_BUILDS = None


def inventory(root):
    return {p.relative_to(root).as_posix(): sha256(p.read_bytes()).hexdigest()
            for p in root.rglob("*") if p.is_file()}


class Installation(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory(prefix="nova edit ")
        cls.addClassCleanup(temp.cleanup)
        cls.work = Path(temp.name).resolve()
        (cls.work / "type_catalog.py").write_bytes(b"raise SystemExit(99)\n")
        cls.original = cls.work / "制作 安装"
        cls.receipt = cls.run_json(INSTALLER, "--out", cls.original)
        cls.pin = cls.receipt["installPin"]

    @classmethod
    def run_json(cls, *args, request=None, reject=False):
        command = [sys.executable, "-I", "-B", "-S", "-X", "utf8", *args]
        raw = json.dumps(request).encode() if request is not None else b""
        proc = subprocess.run(command, cwd=cls.work, input=raw, capture_output=True, timeout=60,
                              env={**os.environ, "PYTHONPATH": str(cls.work)})
        if proc.returncode != (2 if reject else 0):
            raise AssertionError((command, proc.returncode, proc.stdout, proc.stderr))
        result = json.loads(proc.stdout)
        if reject and result["error"]["code"] != "invalid_edit_sdk":
            raise AssertionError(result)
        return result

    def setUp(self):
        self.home = self.work / self._testMethodName
        self.sdk = shutil.copytree(self.original, self.home / "搬迁 安装")
        self.cli = self.sdk / "nova_edit.py"

    def test_reproducible_relocation(self):
        second = self.run_json(INSTALLER, "--out", self.home / "second")
        self.assertEqual(second, self.receipt)
        self.assertEqual(self.receipt["schema"], "nova.edit.sdk.v1")
        self.assertEqual(inventory(self.sdk), {**self.receipt["files"], MANIFEST: self.pin})
        self.assertEqual(self.run_json(INSTALLER, "--verify", self.sdk, "--pin", self.pin), second)
        self.assertEqual(self.run_json(self.cli, "doctor", "--pin", self.pin), second)
        for name in self.receipt["files"]:
            self.assertTrue(name in {"nova_edit.py", CATALOG, "tools/asset_baker/nova_edit.py"}
                            or name.startswith("tools/asset_baker/nova_baker/"), name)
            self.assertTrue(name.endswith(".py"), name)
            self.assertFalse(Path(name).name.startswith("test_"), name)
        self.assertEqual(inventory(self.sdk), inventory(self.original))

    def test_incomplete_or_replaced_dependency_stops_before_command(self):
        dep = self.sdk / CATALOG
        data = dep.read_bytes()
        dep.unlink()
        self.run_json(self.cli, "inspect", "--project", self.home, reject=True)
        dep.write_bytes(b"raise SystemExit(99)\n")
        self.run_json(self.cli, "inspect", "--project", self.home, reject=True)
        dep.write_bytes(data)
        self.assertEqual(self.run_json(self.cli, "doctor", "--pin", self.pin), self.receipt)
        extra = self.sdk / "tools/asset_baker/nova_baker/unlisted.py"
        extra.write_bytes(b"pass\n")
        self.run_json(self.cli, "doctor", reject=True)

    def test_external_pin_and_canonical_manifest(self):
        path = self.sdk / MANIFEST
        data = path.read_bytes()
        path.write_bytes(data.rstrip())
        self.run_json(self.cli, "doctor", reject=True)
        path.write_bytes(data)
        self.run_json(self.cli, "doctor", "--pin", "0" * 64, reject=True)
        self.run_json(INSTALLER, "--verify", self.sdk, "--pin", "0" * 64, reject=True)
        dep = self.sdk / CATALOG
        dep.write_bytes(dep.read_bytes() + b"\n")
        doc = json.loads(data)
        doc["files"][CATALOG] = sha256(dep.read_bytes()).hexdigest()
        path.write_bytes(json.dumps(doc, sort_keys=True, separators=(",", ":")).encode() + b"\n")
        self.assertNotEqual(self.run_json(self.cli, "doctor")["installPin"], self.pin)
        self.run_json(self.cli, "--install-pin", self.pin, "inspect", "--project", self.home, reject=True)

    def test_linked_inputs_are_not_independent(self):
        dep = self.sdk / CATALOG
        dep.unlink()
        dep.hardlink_to(self.original / CATALOG)
        try:
            self.run_json(self.cli, "doctor", reject=True)
        finally:
            dep.unlink()

    def test_external_verifier_never_starts_kit(self):
        self.cli.write_bytes(b"raise SystemExit(99)\n")
        self.run_json(INSTALLER, "--verify", self.sdk, "--pin", self.pin, reject=True)

    def test_reject_overlaps_and_existing_directories(self):
        self.run_json(INSTALLER, "--out", self.sdk, reject=True)
        self.run_json(INSTALLER, "--out", self.sdk / "nested", reject=True)
        for marker in ("sdk.json", "project-sdk.json", "nova.project.json", "build.json"):
            prefix = self.home / (marker + "-prefix")
            prefix.mkdir()
            (prefix / marker).write_bytes(b"{}")
            self.run_json(INSTALLER, "--out", prefix / "nested/editor", reject=True)
            self.run_json(INSTALLER, "--out", self.home / "missing/.." / prefix.name / "editor", reject=True)
            self.assertEqual(os.listdir(prefix), [marker])
        self.assertFalse((self.home / "missing").exists())
        self.assertEqual(inventory(self.sdk), inventory(self.original))

    def test_incomplete_install_not_published(self):
        # Reconstruct a production-only input tree, with no tests, .git, or engine.
        sources = self.home / "sources"
        builder = sources / "tools/asset_baker/edit_sdk.py"
        shutil.copytree(self.sdk / "tools", sources / "tools")
        shutil.copyfile(self.cli, builder)
        result = self.run_json(builder, "--out", self.home / "from subset")
        self.assertEqual(result, self.receipt)
        dep = sources / CATALOG
        dep.unlink()
        target = self.home / "incomplete"
        self.run_json(builder, "--out", target, reject=True)
        self.assertFalse(target.exists())
        dep.write_bytes(b"pass\n")
        self.run_json(builder, "--out", target, reject=True)
        self.assertFalse(target.exists())

    def test_two_declared_projects(self):
        if TYPE_BUILDS is None:
            self.skipTest("pass --type-builds to run the Windows NTFS read/write checks")
        cli = [self.cli, "--install-pin", self.pin]
        type_pins = set()
        for game, code, field, before, value in (("Starfall", "211", "speed", 40, 80),
                                                  ("Starport", "222", "width", 378, 420)):
            with self.subTest(game=game):
                candidates = [TYPE_BUILDS / name for name in (f"{game}-preview", f"preview-{game}")
                              if (TYPE_BUILDS / name).is_dir()]
                self.assertEqual(len(candidates), 1, f"expected one {game} preview build in {TYPE_BUILDS}")
                build, = candidates
                receipt = json.loads((build / "build.json").read_bytes())
                self.assertEqual(receipt["schema"], "nova.project.types.v1")
                self.assertEqual(receipt["profile"], "preview")
                self.assertEqual(receipt["namespace"], game.lower())
                type_pins.add(receipt["sdkPin"])
                project = shutil.copytree(build / "project", self.home / game)
                original = inventory(project)
                self.assertEqual(original, {k[8:]: v for k, v in receipt["files"].items()
                                            if k.startswith("project/")})
                index = self.run_json(*cli, "inspect", "--project", project)
                self.assertEqual(index["namespace"], game.lower())
                self.assertEqual(index["declarations"]["sha256"], receipt["digest"])
                address = dict(rootGuid=f"c{code}000000000001", placements=["16"], node="9", component="11",
                               typeGuid=f"f{code}000000000001", stableId="1", field=field)
                request = dict(op="set", address=address, value=value,
                               expected=dict(effective=before, overrideExists=False))
                flags = ["--project", project, "--request", "-"]
                dry = self.run_json(*cli, "plan", *flags, request=request)
                self.assertFalse(dry["committed"])
                self.assertEqual(inventory(project), original)
                approval = ["--approve", dry["plan"]["digest"]]
                self.run_json(self.cli, "--install-pin", "0" * 64, "commit", *flags, *approval,
                              request=request, reject=True)
                self.assertEqual(inventory(project), original)
                done = self.run_json(*cli, "commit", *flags, *approval, request=request)
                self.assertTrue(done["committed"])
                current = self.run_json(*cli, "inspect", *flags, request=dict(op="inspect", address=address))
                self.assertEqual(current["source"]["runtime"], value)
                undo = done["undo"]
                inverse = self.run_json(*cli, "plan", *flags, request=undo)
                self.run_json(*cli, "commit", *flags, "--approve", inverse["plan"]["digest"], request=undo)
                self.assertEqual(inventory(project), original)
                self.assertEqual(inventory(build / "project"), original)
        self.assertEqual(len(type_pins), 1)
        self.assertEqual(inventory(self.sdk), inventory(self.original))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--type-builds", type=Path, help="contains Starfall and Starport preview builds")
    TYPE_BUILDS = parser.parse_args().type_builds
    unittest.main(argv=[sys.argv[0]], verbosity=2)
