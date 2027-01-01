"""Portable policy tests. Synthetic files do not count as installed application evidence."""
from hashlib import sha256
import io
import json
from pathlib import Path
import runpy
import tempfile
import unittest
import zipfile


ROOT = Path(__file__).absolute().parents[4]
KIT = ROOT / "sdk/packaging/application/kit"
issue = runpy.run_path(str(KIT / "issue.py"))
reader = runpy.run_path(str(KIT / "install.py"))
v = issue["v"]


def put(path, raw):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(raw)
    return sha256(raw).hexdigest()


def stamp(path, schema, **fields):
    files = v.inventory(path.parent)
    return put(path, v.canonical(dict(schema=schema, files=files, **fields)))


def fixture(root):
    for name in v.TOOLS:
        put(root / name, name.encode())
    for name in v.NATIVE:
        put(root / "native" / name, name.encode())
    for profile in ("preview", "pack"):
        put(root / "native" / profile / "NovaEffects.dll", b"fx")
    for name in ("LICENSE.txt", "ThirdPartyNotices.txt", f"host/fxr/{v.FX}/hostfxr.dll"):
        put(root / "runtime" / name, name.encode())
    for name in ("coreclr.dll", "hostpolicy.dll", "System.Private.CoreLib.dll", "clrjit.dll"):
        put(root / "runtime" / f"shared/Microsoft.NETCore.App/{v.FX}" / name, name.encode())
    source, runtime = root / "NovaSDK", root / "RuntimeSDK"
    for name in v.NOTICES:
        for folder in (source, root):
            put(folder / "licenses" / name, name.encode())
    kit_pin = put(source / "kit/kit.json", b"{}")
    win = stamp(source / "sdk.json", "nova.windows.sdk.v1", target="windows", components=dict(
        architecture="x64", backend="d3d12"), languageBuildId="1" * 64, kitPin=kit_pin)
    project = runtime / "Authoring/ProjectSDK"
    scene = put(project / "Nova.Scene.dll", b"scene")
    lib = stamp(project / "project-sdk.json", "nova.project.sdk.v1", sourcePin=win,
                tools=True, languageBuildId="1" * 64, dotnet=v.NET)
    author = put(runtime / "Authoring/authoring.json", b"{}")
    net = stamp(runtime / "runtime-sdk.json", "nova.runtime.sdk.v1", sourcePin=win,
                scenePin=scene, projectPin=lib, installPin=author)
    parts = {k: v.inventory(root / k) for k in ("native", "runtime")}
    return stamp(root / v.MANIFEST, v.SCHEMA, target="win-x64", sourcePin=win, runtimePin=net,
                 componentPin=v.pin(v.canonical(parts)))


class ApplicationSDK(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.work = Path(work.name)
        self.root = self.work / "独立 工具"
        self.pin = fixture(self.root)

    def verify(self):
        return v.verify(self.root, self.pin)

    def repin(self, **fields):
        raw = json.loads((self.root / v.MANIFEST).read_bytes())
        raw.update(fields)
        raw["files"] = v.inventory(self.root)
        del raw["files"][v.MANIFEST]
        self.pin = put(self.root / v.MANIFEST, v.canonical(raw))

    def test_bad_installation_pin_and_recovery(self):
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            v.verify(self.root, "0" * 64)
        self.assertEqual(self.verify()["pin"], self.pin)

    def test_every_engine_layer_is_pinned(self):
        for name in sorted(v.TOOLS | {"RuntimeSDK/Authoring/ProjectSDK/Nova.Scene.dll",
                                      "native/pack/NovaSurface.dll", "licenses/LICENSE-Godot.txt"}):
            with self.subTest(name=name):
                path = self.root / name
                original = path.read_bytes()
                path.write_bytes(b"different")
                with self.assertRaisesRegex(ValueError, "changed"):
                    self.verify()
                path.write_bytes(original)
        self.assertTrue(self.verify()["ok"])

    def test_missing_source_and_empty_folder(self):
        path = self.root / "host/Entry.cs"
        path.unlink()
        with self.assertRaisesRegex(ValueError, "missing host/Entry.cs"):
            self.verify()
        put(path, b"host/Entry.cs")
        folder = self.root / "build/tmp"
        folder.mkdir()
        with self.assertRaisesRegex(ValueError, "empty folder"):
            self.verify()
        folder.rmdir()
        self.assertTrue(self.verify()["ok"])

    def test_repackaging_a_mixed_installation_does_not_make_it_match(self):
        put(self.root / "NovaSDK/kit/kit.json", b"changed")
        self.repin()
        with self.assertRaisesRegex(ValueError, "sdk.json: changed kit/kit.json"):
            self.verify()

    def test_preview_components_do_not_enter_player_profile(self):
        put(self.root / "native/pack/NovaDirectPreview.dll", b"extra")
        self.repin()
        with self.assertRaisesRegex(ValueError, "wrong native profiles"):
            self.verify()

    def test_unlisted_script_cannot_become_a_bridge(self):
        put(self.root / "host/dev/New.cs", b"unexpected")
        self.repin()
        with self.assertRaisesRegex(ValueError, "application inputs"):
            self.verify()

    def test_duplicate_manifest_member(self):
        path = self.root / v.MANIFEST
        self.pin = put(path, b'{"schema":"unused",' + path.read_bytes()[1:])
        with self.assertRaisesRegex(ValueError, "duplicate member"):
            self.verify()

    def test_native_architecture_is_checked_before_publication(self):
        candidate = self.work / "native.dll"
        header = b"MZ" + bytes(58) + (64).to_bytes(4, "little") + b"PE\0\0"
        for raw in (b"incomplete", header + b"\x4c\x01", header + b"\x64\xaa"):
            put(candidate, raw)
            with self.assertRaisesRegex(ValueError, "Windows"):
                issue["check_x64"](candidate)
        put(candidate, header + b"\x64\x86")
        issue["check_x64"](candidate)

    def test_hardlinked_file_is_not_a_standalone_copy(self):
        script = self.root / "build/application.py"
        other = self.work / "also.py"
        try:
            other.hardlink_to(script)
        except OSError as error:
            self.skipTest(f"hard links unavailable: {error}")
        with self.assertRaisesRegex(ValueError, "independent file"):
            self.verify()
        other.unlink()
        self.assertTrue(self.verify()["ok"])

    def test_published_archive_is_reproducible_and_relocatable(self):
        files = v.inventory(self.root)
        receipts = [issue["archive"](self.root, self.work / n, files) for n in ("one.zip", "二.zip")]
        self.assertEqual(receipts[0]["pin"], receipts[1]["pin"])
        archive = self.work / "one.zip"
        install, pin = reader["install"], receipts[0]["pin"]
        dest = self.work / "另一路径 安装"
        for bad_zip, bad_sdk in (("0" * 64, self.pin), (pin, "0" * 64)):
            with self.assertRaisesRegex(ValueError, "SHA-256"):
                install(archive, bad_zip, bad_sdk, dest)
            self.assertFalse(dest.exists())
        self.assertEqual(install(archive, pin, self.pin, dest), self.verify())
        with self.assertRaisesRegex(ValueError, "new directory"):
            install(archive, pin, self.pin, dest)
        self.assertEqual(v.inventory(dest), files)

    def test_no_nested_installation_or_overwrite(self):
        for path in (self.root, self.root / "sub/new", self.root / "NovaSDK/new"):
            with self.subTest(path=path), self.assertRaises(ValueError):
                v.destination(path)

    def test_ambiguous_names_rejected_before_extraction(self):
        for name in ("../not-inside", r"folder\one", "C:drive", "folder//two", "nul", "x ", "x.",
                     "name/file", "NAME"):
            with self.subTest(name=name), zipfile.ZipFile(io.BytesIO(), "w") as stream:
                for key in ("name", name, v.MANIFEST):
                    entry = zipfile.ZipInfo(v.FOLDER + "/" + key)
                    entry.external_attr = 0o100644 << 16
                    stream.writestr(entry, b"_")
                with self.assertRaises(ValueError):
                    reader["members"](stream)

    def test_sources_are_explicit_and_never_come_from_tests(self):
        paths = dict(issue["public_files"]())
        self.assertEqual(paths.keys(), v.TOOLS)
        for name, path in paths.items():
            with self.subTest(name=name):
                self.assertTrue(path.is_file())
                relative = path.relative_to(ROOT).parts
                self.assertIn(relative[0], {"sdk", "engine", "hosts"})
                self.assertFalse({"games", "tests", "samples", "__pycache__"}.intersection(relative))


if __name__ == "__main__":
    unittest.main()
