"""Offline boundary cases. The real compiler exercise lives in run.py."""
import contextlib
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
from xml.etree import ElementTree


ROOT = Path(__file__).resolve().parents[4]
sys.path[:0] = [str(ROOT / "tools/binding_generator"), str(ROOT / "tools/asset_baker")]
import project_build
import project_types


class ProjectBuildTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name).resolve()
        self.project = self.root / "project"
        (self.project / "Types").mkdir(parents=True)
        self.sdk = self.root / "sdk"
        self.sdk.mkdir()
        for name in ("Nova.Language.dll", "Nova.Scene.dll"):
            (self.sdk / name).write_bytes(b"unit")
        self.out = self.root / "release"

    def invoke(self, *args):
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            code = project_types.main(list(map(str, args)))
        result = json.loads(output.getvalue())
        self.assertEqual(2, code)
        self.assertFalse(result["ok"])
        return result["error"]["code"]

    def reject(self, *args, out=None):
        return self.invoke("--project", self.project, "--sdk", self.sdk, "--dotnet", self.root / "tool/dotnet",
                           "--out", out or self.out, "--profile", "preview", *args)

    def test_duplicate_or_mixed_arguments(self):
        self.assertEqual("invalid_arguments", self.reject("--out", self.out))
        self.assertEqual("invalid_arguments", self.reject("--verify", self.root))
        self.assertEqual("invalid_arguments", self.invoke("--ver", self.root))
        self.assertEqual("invalid_arguments", self.invoke("--verify", self.root, "--sdk-pin", "x"))
        self.assertFalse(self.out.exists())

    def test_protected_destinations(self):
        for parent in (self.sdk, self.project, ROOT, self.root / "tool"):
            self.assertEqual("output_overlap", self.reject(out=parent / "fresh-build"))
        self.out.mkdir()
        old = self.out / "build.json"
        old.write_bytes(b"previous result")
        self.assertEqual("output_exists", self.reject())
        self.assertEqual("output_overlap", self.reject(out=self.out / "next"))
        self.assertEqual(b"previous result", old.read_bytes())

    def test_partial_install_never_uses_repository_packages(self):
        self.assertEqual("invalid_sdk", self.reject("--sdk-pin", "0" * 64))
        (self.sdk / "share").mkdir()
        self.assertEqual("invalid_sdk", self.reject())
        self.assertFalse(self.out.exists())

    def test_manifest_keeps_raw_payload_and_replaces_old_generated_pin(self):
        target = self.project / "nova.project.json"
        source = b'{"namespace":"sample","metadata":{"large":9.123456789123456789e+10}}\r\n'
        target.write_bytes(source)
        for digest in ("a" * 64, "b" * 64):
            declaration = dict(version=1, path="types.json", sha256=digest)
            project_types._manifest(self.project, declaration)
            raw = target.read_bytes()
            self.assertIn(b"9.123456789123456789e+10", raw)
            self.assertEqual(declaration, json.loads(raw)["declarations"])
            self.assertEqual(1, raw.count(b'"declarations"'))
        target.write_bytes(b'{"namespace":"a","namespace":"b"}')
        with self.assertRaisesRegex(ValueError, "duplicate_key"):
            project_types._manifest(self.project, declaration)

    def test_incomplete_history_cannot_reset_field_ids(self):
        target = self.project / "nova.project.json"
        target.write_bytes(b'{"namespace":"sample"}')
        self.assertEqual(((), 1), project_types._history(self.project))
        types = self.project / "types.json"
        types.write_bytes(b"{}")
        with self.assertRaises(project_build.Failure) as exc:
            project_types._history(self.project)
        self.assertEqual("invalid_declarations", exc.exception.code)
        project_types._manifest(self.project, dict(path="types.json", version=1, sha256="a" * 64))
        with self.assertRaisesRegex(ValueError, "catalog_digest_mismatch"):
            project_types._history(self.project)
        project_types._manifest(self.project, dict(path="../other.json", version=1, sha256="a" * 64))
        with self.assertRaises(project_build.Failure) as exc:
            project_types._history(self.project)
        self.assertEqual("invalid_declarations", exc.exception.code)

    def test_profiles_and_literal_compile_inputs(self):
        inputs = ["Types/a;%(1).cs", "Types/nested/a.cs"]
        path = project_build._library(self.root, "Game.Types", inputs, ())
        tree = ElementTree.parse(path)
        rows = [item.get("Include") for item in tree.findall("./ItemGroup/Compile")]
        self.assertEqual(["../Types/a%3B%25%281%29.cs", "../Types/nested/a.cs"], rows)
        self.assertIsNotNone(tree.find("./Target/PropertyGroup/DefineConstants"))
        path = project_build._library(self.root, "Nova.Assets", (), ("Game.Types",),
                                      props="NovaAssets/Nova.Assets.props", pack=True)
        tree = ElementTree.parse(path)
        self.assertEqual("true", tree.findtext("./PropertyGroup/NovaPackOnly"))
        self.assertIn("NOVA_PACK_ONLY", tree.findtext("./PropertyGroup/DefineConstants"))
        self.assertEqual("../NovaAssets/Nova.Assets.props", tree.find("Import").get("Project"))

    def test_only_declared_sources_and_no_failed_output(self):
        self.assertEqual("invalid_project", self.reject())
        (self.project / "nova.project.json").write_bytes(b"{}")
        (self.project / "Other.cs").write_text("#error ignored")
        self.assertEqual("invalid_project", self.reject())
        (self.project / "Types/A.cs").write_text("class A {}")
        (self.project / "Types/sub").mkdir()
        (self.project / "Types/sub/A.cs").write_text("class B {}")
        with patch.object(project_build, "install_packages"), patch.object(
                project_build, "extract", side_effect=project_build.Failure("declaration_failed", "invalid")) as call:
            self.assertEqual("declaration_failed", self.reject())
        self.assertEqual(["candidate/project/Types/A.cs", "candidate/project/Types/sub/A.cs"], call.call_args.args[2])
        self.assertEqual({self.project, self.sdk}, set(self.root.iterdir()))

    def test_environment_ignores_parent_msbuild_overrides(self):
        with patch.dict("os.environ", {"MSBuildSDKsPath": "wrong", "DefineConstants": "NOVA_PACK_ONLY",
                                       "NUGET_PACKAGES": "external", "DOTNET_CLI_HOME": "outside"}):
            env = project_build._environment(self.root, self.root / "tool/dotnet")
        self.assertFalse({"MSBuildSDKsPath", "DefineConstants"} & env.keys())
        self.assertTrue(Path(env["DOTNET_CLI_HOME"]).is_relative_to(self.root))
        self.assertTrue(Path(env["NUGET_PACKAGES"]).is_relative_to(self.root))


if __name__ == "__main__":
    unittest.main()
