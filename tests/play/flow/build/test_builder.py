"""CPU-only contract tests for the installed Windows application builder."""
from __future__ import annotations

from contextlib import redirect_stderr
from hashlib import sha256
from importlib.util import module_from_spec, spec_from_file_location
from io import StringIO
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest.mock import patch
import zipfile


ROOT = Path(__file__).resolve().parents[4]


def load(name, file):
    spec = spec_from_file_location(name, ROOT / file)
    module = module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


tool = load("desktop_builder", "sdk/packaging/application/build/application.py")


def pin(raw):
    return sha256(raw).hexdigest()


def files(root):
    return {f.relative_to(root).as_posix(): tool.digest(f) for f in root.rglob("*") if f.is_file()}


def match(a, b, label):
    tool.require(a == b, label)


def split(path, *inputs):
    for other in inputs:
        tool.require(not path.is_relative_to(other) and not other.is_relative_to(path), "overlap")


API = SimpleNamespace(plain_path=lambda p, **kw: p, plain_files=files, _match=match, _separate=split)


class BuilderTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.source = self.root / "单独工程"
        self.source.mkdir()
        self.stage = self.root / "外部 01"
        self.sha = pin(b"kit")
        self.opts = ["--sdk-pin", self.sha, "--project", "source", "--profile", "preview",
                     "--signer", "key", "--out", "output", "--dotnet", "dotnet.exe"]

    def test_build_check_and_init_are_exclusive(self):
        self.assertEqual(tool.arguments(self.opts).profile, "preview")
        self.assertEqual(tool.arguments(self.opts[:2] + ["--check", "check", "--pin", self.sha]).check,
                         Path("check"))
        init = self.opts[:2] + ["--init-signer", "signing", "--dotnet", "dotnet.exe"]
        self.assertEqual(tool.arguments(init).init_signer, Path("signing"))
        for bad in (["--project", "other"], ["--profile", "pack"], ["--check", "root"],
                    ["--pin", self.sha], ["--init-signer", "key"]):
            with self.subTest(bad=bad), self.assertRaises(SystemExit), redirect_stderr(StringIO()):
                tool.arguments(self.opts + bad)

    def test_blank_destination_outside_inputs(self):
        self.assertEqual(tool.fresh(API, self.stage, self.source), self.stage)
        with self.assertRaisesRegex(ValueError, "fresh"):
            tool.fresh(API, self.source)
        with self.assertRaisesRegex(ValueError, "overlap"):
            tool.fresh(API, self.source / "new", self.source)
        (self.source / "nova.project.json").write_bytes(b"{}")
        with self.assertRaisesRegex(ValueError, "project"):
            tool.fresh(API, self.source / "new")
        self.assertFalse((self.source / "new").exists())

    def test_unverified_verifier_is_never_run(self):
        (self.source / "kit").mkdir()
        (self.source / "build").mkdir()
        (self.source / "kit/verify.py").write_bytes(b"# changed")
        (self.source / "build/application.py").write_bytes(b"builder")
        doc = self.source / "application-sdk.json"
        tool.save(doc, dict(schema="nova.application.sdk.v1",
                            files={"build/application.py": pin(b"builder"), "kit/verify.py": pin(b"ok")}))
        with patch.object(tool, "command") as run:
            with self.assertRaisesRegex(ValueError, "SHA-256"):
                tool.installation(self.source, self.sha)
            with self.assertRaisesRegex(ValueError, "verify.py"):
                tool.installation(self.source, tool.digest(doc))
            run.assert_not_called()

    def test_stage_only_manifest_inputs_and_reject_concurrent_change(self):
        (self.source / "Scripts").mkdir()
        script = self.source / "Scripts/试飞.cs"
        script.write_bytes(b"v1")
        (self.source / "ignored.cs").write_bytes(b"not an input")
        info = {"files": {"Scripts/试飞.cs": pin(b"v1")}}
        inspect = lambda root: {"files": files(root)}
        tool.stage_project(self.source, self.stage, info, inspect)
        self.assertEqual(inspect(self.stage), info)
        script.write_bytes(b"v2")
        with self.assertRaisesRegex(ValueError, "source changed"):
            tool.stage_project(self.source, self.root / "new", info, inspect)
        with self.assertRaisesRegex(ValueError, "outside"):
            tool.stage_project(self.source, self.root / "bad", {"files": {"../evil": self.sha}}, inspect)
        self.assertEqual(inspect(self.stage), info)

    def test_profile_catalog_and_image_binding(self):
        info = dict(namespace="demo", width=100, height=200, pin=self.sha, application={"title": "演示"},
                    manifest={"textures": {"firstGuid": "0000000000000001", "slots": ["white"]}})
        preview = dict(art="art", artPin=self.sha, compatibility=self.sha, firstGuid="0000000000000001",
                       profile="preview", content="project", buildId=None, contentPin=None,
                       slots=["white.png"], sessionPin=self.sha, files={"authoring.json": self.sha})
        pack = dict(preview, profile="pack", content="delivery", buildId=self.sha, factoryPin=self.sha,
                    slots=None, contentPin=self.sha, files={"delivery/catalog.json": self.sha})
        self.assertEqual(tool.configuration(info, preview, self.sha)["authoringPin"], self.sha)
        self.assertNotIn("authoringPin", tool.configuration(info, pack, self.sha))
        for bad in (dict(pack, slots=["white.png"]), dict(preview, slots=["unknown.png"]),
                    dict(pack, contentPin=pin(b"old")), dict(preview, contentPin=self.sha),
                    dict(pack, files={**pack["files"], "authoring.json": self.sha}),
                    dict(preview, firstGuid="0000000000000002"), dict(pack, factoryPin=pin(b"other"))):
            with self.subTest(profile=bad["profile"]), self.assertRaises(ValueError):
                tool.configuration(info, bad, self.sha)

    def test_bad_compile_flags_or_additional_source_stop_before_build(self):
        compiler = tool.Compiler.__new__(tool.Compiler)
        compiler.work, compiler.exe, compiler.env = self.root, Path("dotnet.exe"), {}
        for profile, prop, symbols in (("pack", "true", ""), ("pack", "false", "NOVA_PACK_ONLY"),
                                       ("preview", "true", ""), ("preview", "false", "NOVA_PACK_ONLY"),
                                       ("preview", "false", "")):
            report = dict(Properties=dict(NovaPackOnly=prop, DefineConstants=symbols),
                          Items={"Compile": [{"FullPath": str(self.source / "Wrong.cs")}]})
            with self.subTest(report=report), patch.object(tool, "command", return_value=report) as run:
                with self.assertRaisesRegex(ValueError, "profile mismatch|compile list mismatch"):
                    compiler.compile("module", self.source / "Business.csproj", profile=profile,
                                     expected=["Scripts/Expected.cs"])
                self.assertEqual(run.call_count, 1)

    def test_archive_relocates_deterministically_and_check_needs_no_work_tree(self):
        app = self.root / "app"
        (app / "business").mkdir(parents=True)
        (app / "测试.exe").write_bytes(b"test")
        (app / "business/manifest.json").write_bytes(b"manifest")
        table = files(app)
        first = self.root / "release.zip"
        data = tool.archive(app, first, "Demo", table, create=True)
        self.assertEqual(tool.archive(app, self.root / "copy.zip", "Demo", table, create=True)["pin"], data["pin"])
        with self.assertRaises(FileExistsError):
            tool.archive(app, first, "Demo", table, create=True)
        report = self.root / "build.json"
        tool.save(report, dict(schema=tool.SCHEMA, name="Demo", profile="pack", sdkPin=self.sha, files=table,
                               manifestPin=table["business/manifest.json"], archive=data))
        args = SimpleNamespace(check=self.root, pin=tool.digest(report), sdk_pin=self.sha)
        self.assertEqual(tool.check(args, API)["archive"], data)
        with self.assertRaisesRegex(ValueError, "SDK"):
            tool.check(SimpleNamespace(check=self.root, pin=args.pin, sdk_pin=pin(b"old")), API)
        (app / "测试.exe").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "installed"):
            tool.check(args, API)
        (app / "测试.exe").write_bytes(b"test")
        with zipfile.ZipFile(first, "a") as stream:
            stream.writestr("other/hidden", b"unexpected")
        with self.assertRaisesRegex(ValueError, "archive"):
            tool.check(args, API)

    def test_archive_rejects_replaced_bytes_without_extracting(self):
        (self.source / "sample").write_bytes(b"one")
        table = files(self.source)
        (self.source / "sample").write_bytes(b"two")
        with self.assertRaisesRegex(ValueError, "archive changed"):
            tool.archive(self.source, self.root / "bad.zip", "Demo", table, create=True)
        self.assertEqual(files(self.source), {"sample": pin(b"two")})


if __name__ == "__main__":
    unittest.main()
