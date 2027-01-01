"""Round-trip and reject mixed authoring archives using two independent sample projects."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path[:0] = [str(HERE), str(HERE.parent / "factory")]
try:
    from test_author_install import fixture, inventory, load
    from test_factory import declarations
finally:
    del sys.path[:2]
SCRIPT = ROOT / "sdk/packaging/authoring/archive.py"
tool = load(SCRIPT)


def write(path, data):
    raw = tool.canonical(data)
    path.write_bytes(raw)
    return tool.digest(raw)


def sample(root, name, pin):
    # Exercise real source validation and pack cooking. Binary contents are
    # inert, as the archiver must never run code from the exported sessions.
    source = root / "sources" / name
    (source / "Types").mkdir(parents=True)
    (source / "Types/Meter.cs").write_bytes(name.encode())
    (source / "Assets").mkdir()
    ns = name.lower()
    scene, prefab = "c100000000000001", "c100000000000002"
    manifest = dict(namespace=ns, assetRoots=["Assets"], identityFiles=["assets.ids.json"],
                    groups=dict(startup=[ns + ":room"], onDemand=[]))
    write(source / "nova.project.json", manifest)
    write(source / "assets.ids.json", dict(events=[
        dict(allocate=scene, key=ns + ":room", locals=["1"]),
        dict(allocate=prefab, key=ns + ":gauge", locals=["2", "3"])]))
    write(source / "Assets/room.json", dict(schemaVersion=1, guid=scene, key="room", type="Scene",
          children=[dict(localId="1", name="Meter", prefab=dict(key="gauge"))]))
    write(source / "Assets/gauge.json", dict(schemaVersion=1, guid=prefab, key="gauge", type="Prefab",
          children=[dict(localId="2", name="Gauge", components=[
              dict(localId="3", type="Meter", fields=dict(pace=2))])]))
    project = shutil.copytree(source, root / ("project-" + name))
    digest = write(project / "types.json", declarations(root))
    manifest["declarations"] = dict(version=1, sha256=digest, path="types.json")
    write(project / "nova.project.json", manifest)
    checks = root / "checks"
    check = checks / (name + "-Check")
    (check / "client").mkdir(parents=True)
    for entry in tool.CLIENT:
        path = check / entry
        path.write_bytes(b"fixture" if path.stem in tool.SDK_LIBS else (entry + name).encode())
    client = inventory(check / "client")
    factory = client["Game.Factory.dll"]
    cooked = root / ("cooked-" + name)
    tool.delivery.build_delivery(project, cooked, target="windows", build_id=factory, abi=1, types_sha256=digest)
    files = inventory(shutil.copytree(cooked / "delivery", check / "delivery"))
    shared = dict(namespace=ns, installPin=pin, buildPin="a" * 64, digest=digest)

    def session(path, files, **values):
        info = dict(**shared, **values)
        doc = dict(schema="nova.scene.client.v1", files=dict(client=client, **files), **info)
        receipt = dict(ok=True, pin=write(path / "session.json", doc), **info)
        write(checks / (path.name + ".json"), receipt)

    preview = checks / name
    preview.mkdir()
    session(preview, dict(code=inventory(source / "Types")), profile="preview")
    session(check, dict(delivery=files), profile="pack", buildId=factory, contentRevision=files["catalog.json"])


class Archive(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.work = Path(cls.enterClassContext(tempfile.TemporaryDirectory())).resolve()
        if cls.work.is_relative_to(ROOT):
            raise ValueError("use a temporary directory outside the checkout")
        original = cls.work / "original"
        sdk = cls.work / "project-sdk"
        cls.pin = tool.package.package(sdk, fixture(sdk), original / "kit")["installPin"]
        for name in ("East", "West"):
            sample(original, name, cls.pin)

    def setUp(self):
        self.home = self.work / self._testMethodName
        self.root = shutil.copytree(self.work / "original", self.home / "原始 资料")
        self.sources = self.root / "sources"
        self.checks = self.root / "checks"
        self.kit = self.root / "kit"
        self.out = self.home / "发行 文件"

    def archive(self):
        return tool.archive(self.kit, self.pin, self.sources, self.checks, self.out)

    def cli(self, *extra, reject=True):
        args = [sys.executable, "-I", "-B", "-S", "-X", "utf8", SCRIPT,
                "--kit", self.kit, "--sources", self.sources, "--checks", self.checks, "--out", self.out, *extra]
        proc = subprocess.run(args, cwd=self.home, capture_output=True, timeout=90)
        self.assertEqual(proc.returncode, 2 if reject else 0, (proc.stdout, proc.stderr))
        result = json.loads(proc.stdout)
        self.assertIs(result["ok"], not reject)
        return result

    def test_round_trip(self):
        original = inventory(self.root)
        receipt = self.cli("--kit-pin", self.pin, reject=False)
        raw = (self.out / "release.json").read_bytes()
        release = json.loads(raw)
        self.assertEqual(receipt["releasePin"], tool.digest(raw))
        self.assertEqual(release["installPin"], self.pin)
        expected = {"NovaAuthoring": self.kit, "East": self.sources / "East", "West": self.sources / "West",
                    "East-Check": self.checks / "East-Check", "West-Check": self.checks / "West-Check"}
        self.assertEqual(set(inventory(self.out)), {"release.json"} | {k + ".zip" for k in expected})
        for name, path in expected.items():
            filename = name + ".zip"
            data = release["archives"][filename]
            self.assertEqual(data["files"], inventory(path))
            self.assertEqual(data["sha256"], receipt["archives"][filename])
            self.assertEqual(data["sha256"], tool.digest((self.out / filename).read_bytes()))
            with zipfile.ZipFile(self.out / filename) as z:
                self.assertEqual(z.namelist(), [name + "/" + key for key in sorted(data["files"])])
                z.extractall(self.home / "moved")
            self.assertEqual(inventory(self.home / "moved" / name), data["files"])
            if name.endswith("-Check"):
                self.assertEqual(release["sessions"][name]["pin"], data["files"]["session.json"])
                self.assertFalse(any(k.endswith(".cs") for k in data["files"]))
        first = inventory(self.out)
        os.utime(self.sources / "East/Types/Meter.cs", (1234567890, 1234567890))
        self.out = self.home / "再次归档"
        self.assertEqual(self.archive(), receipt)
        self.assertEqual(inventory(self.out), first)
        self.assertEqual(inventory(self.root), original)

    def test_fail_and_recover(self):
        for name in ("kit/nova.py", "sources/East/Types/Meter.cs", "sources/East/assets.ids.json",
                     "checks/East-Check/client/Game.Types.dll", "checks/East-Check/delivery/startup.pack",
                     "checks/East-Check/delivery/catalog.json", "checks/East-Check/session.json",
                     "checks/East/session.json", "checks/East.json", "checks/East-Check.json"):
            path = self.root / name
            raw = path.read_bytes()
            for change in (None, b"invalid"):
                with self.subTest(path=name, change=change):
                    path.unlink()
                    if change:
                        path.write_bytes(change)
                    with self.assertRaises((OSError, ValueError)):
                        self.archive()
                    self.assertFalse(self.out.exists())
                    path.write_bytes(raw)
        self.assertTrue(self.archive()["ok"])

    def test_unexpected_files_and_links(self):
        for name in ("kit/archive.py", "sources/East/types.json", "checks/East-Check/client/Meter.cs",
                     "checks/East-Check/project.cs", "checks/East-Check/delivery/unlisted.bin"):
            path = self.root / name
            path.write_bytes(b"extra")
            with self.subTest(name=name), self.assertRaises(ValueError):
                self.archive()
            path.unlink()
        target = self.sources / "East/Types/Meter.cs"
        link = self.home / "link"
        os.link(target, link)
        with self.assertRaisesRegex(ValueError, "single-link"):
            self.archive()
        link.unlink()
        self.assertFalse(self.out.exists())
        self.assertTrue(self.archive()["ok"])

    def test_foreign_client_even_with_new_receipt(self):
        check = self.checks / "East-Check"
        path = check / "client/Game.Types.dll"
        path.write_bytes((self.checks / "West-Check/client/Game.Types.dll").read_bytes())
        session = json.loads((check / "session.json").read_bytes())
        session["files"]["client"][path.name] = tool.digest(path.read_bytes())
        receipt = self.checks / "East-Check.json"
        write(receipt, dict(json.loads(receipt.read_bytes()), pin=write(check / "session.json", session)))
        with self.assertRaisesRegex(ValueError, "sessions disagree"):
            self.archive()
        self.assertFalse(self.out.exists())

    def test_bad_usage_overlap_and_existing_output(self):
        for args in [(), ("--kit-pin", "a" * 64), ("--kit-pin", self.pin, "--out", self.out)]:
            self.assertEqual(self.cli(*args)["error"]["code"], "archive_failed")
            self.assertFalse(self.out.exists())
        for output in (self.root, self.kit / "nested", self.checks / "unknown", self.sources / "other", ROOT / "other"):
            with self.subTest(path=output), self.assertRaises(ValueError):
                tool.archive(self.kit, self.pin, self.sources, self.checks, output)
        self.assertTrue(self.archive()["ok"])
        before = inventory(self.out)
        with self.assertRaises(ValueError):
            self.archive()
        self.assertEqual(before, inventory(self.out))

    def test_no_partial_publication(self):
        path = self.sources / "East/Assets/room.json"
        previous = path.read_bytes()
        with patch.object(tool, "_doctor", side_effect=ValueError("broken kit")), self.assertRaises(ValueError):
            self.archive()
        self.assertFalse(self.out.exists())
        with patch.object(tool, "_doctor", side_effect=lambda *_: path.write_bytes(previous + b" ")):
            with self.assertRaisesRegex(ValueError, "input changed"):
                self.archive()
        self.assertFalse(self.out.exists())
        path.write_bytes(previous)
        self.assertTrue(self.archive()["ok"])


if __name__ == "__main__":
    unittest.main()
