"""PLKIT-02. Prepare real game inputs, simulating only the Windows platform commands."""
import json
from pathlib import Path
import shutil
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT))
from tests.library.gameplay.test_managed_cli import copy_language_bridge, isolated_cli
from tests.play.kit.test_sdk_manifest import BUILD, LANGUAGE, digest, export, inventory, write
from tools.cli.install import build_game


class ManagedBuild(unittest.TestCase):
    def setUp(self):
        self.work = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.assertFalse(self.work.is_relative_to(ROOT), "use an external temporary directory")
        sdk = self.work / "安装 副本"
        isolated_cli(sdk)
        kit = sdk / "kit"
        language = kit / LANGUAGE
        copy_language_bridge(language)
        for name in ("Nova.Language.cs", "Nova.Language.g.cs", "Nova.Spatial.cs"):
            write(language / name, "// fixture")
        write(language / "manifest.json", dict(platform="windows", callConvention="cdecl", abiVersion=1, buildId=BUILD))
        pin = export(kit)
        self.install = dict(kitPin=pin, sdkPin=json.loads((kit / "kit.json").read_bytes())["sdkSha256"],
                            languageBuildId=BUILD, installPin="a" * 64)
        self.dotnet = self.work / "tool/dotnet.exe"
        self.dotnet.parent.mkdir()
        self.dotnet.touch()
        self.project = shutil.copytree(ROOT / "games/Starport", self.work / "游戏 副本")
        self.options = dict(root=sdk, project=self.project, installation=self.install)
        self.feature = self.project / "Scripts/Features/TrialChange.cs"
        self.feature.parent.mkdir()
        self.feature.write_bytes(b"internal class TrialChange {}\n")
        self.run_tool = build_game._run
        self.enterContext(patch.object(build_game, "_run", self.platform))

    def platform(self, script, stage, *args):
        if script.name != "nova_platform.py":
            return self.run_tool(script, stage, *args)
        options = dict(zip(args[::2], args[1::2], strict=True))
        if stage == "build":
            package = options["--out"]
            staged = shutil.copytree(options["--project"], package / "src/project")
            if self.on_stage:
                self.on_stage(staged)
            app = package / "app"
            for theme, flag in (("p", "--base"), ("q", "--alternate")):
                shutil.copytree(options[flag], app / theme)
            write(app / "NovaGame.exe", "fixture")
            write(app / "Game.pdb", "fixture")
            inputs = dict(project=inventory(staged), kit=options["--kit-pin"], sdkSha256=self.install["sdkPin"],
                          languageBuildId=BUILD, debugSymbols="portable")
            content = json.loads((package.parent / "ready/content/manifest.json").read_bytes())
            receipt = dict(profile=options["--profile"], language=options["--language"], target="windows",
                           content=content["packages"]["windows/development"], inputs=inputs, files=inventory(app),
                           entry="NovaGame.exe", buildId="c" * 64)
            pin = write(package / "receipt.json", receipt)
        else:
            self.assertEqual(stage, "verify")
            path = options["--package"] / "receipt.json"
            pin, receipt = digest(path), json.loads(path.read_bytes())
            self.assertEqual(options["--pin"], pin)
        return dict(receipt=pin, buildId=receipt["buildId"], files=len(receipt["files"]), entry=receipt["entry"])

    def build(self, name, on_stage=None):
        self.on_stage = on_stage
        return build_game.build(**self.options, out=self.work / name, dotnet=self.dotnet,
                                profile="development", jobs=2)

    def test_debug_tracks_nested_scripts_with_equal_leaf_names(self):
        other = self.project / "Scripts/旧 版/TrialChange.cs"
        other.parent.mkdir()
        other.write_bytes(b"internal class PreviousChange {}\n")
        (self.project / "Assets/TrialChange.cs").write_bytes(b"#error excluded")
        result = self.build("development")
        package = Path(result["package"])
        self.assertCountEqual(result["sources"], ["Scripts/Game.cs", "Scripts/Features/TrialChange.cs",
                                                  "Scripts/旧 版/TrialChange.cs"])
        staged = package / "src/project/Features/TrialChange.cs"
        self.assertEqual(staged.read_bytes(), self.feature.read_bytes())
        self.assertEqual((package / "src/project/旧 版/TrialChange.cs").read_bytes(), other.read_bytes())
        options = dict(self.options, package=package, pin=result["receipt"])
        self.assertEqual(build_game.validate_project(**options), result)
        for path in (self.feature, staged):
            with self.subTest(changed=path):
                original = path.read_bytes()
                path.write_bytes(other.read_bytes())
                with self.assertRaisesRegex(ValueError, "Features/TrialChange.cs"):
                    build_game.validate_project(**options)
                if path == self.feature:
                    # Even an updated local record cannot replace the receipt's compile set.
                    record = package.parent / "build.json"
                    saved = record.read_bytes()
                    changed = json.loads(saved)
                    changed["inputs"]["Scripts/Features/TrialChange.cs"] = digest(path)
                    write(record, changed)
                    with self.assertRaisesRegex(ValueError, "compiled Scripts.*Features/TrialChange.cs"):
                        build_game.validate_project(**options)
                    record.write_bytes(saved)
                path.write_bytes(original)
                self.assertEqual(build_game.validate_project(**options), result)

    def test_compiler_error_identifies_the_editable_script_and_preserves_the_log(self):
        package = self.work / "broken/package"
        log = package / "work/managed.log"
        original = self.feature.read_bytes()
        self.feature.write_bytes(b"internal class TrialChange {\n    void Apply() {\n        Missing();\n    }\n}\n")
        error = "TrialChange.cs(3,9): error CS0103: missing symbol"

        def fail(staged):
            log.parent.mkdir()
            line = f"{staged}/Features/{error} [{package}/src/windows/Game.csproj]\n"
            log.write_text(f"{staged}/Nova.UI.cs(14,5): error CS0103: SDK\n" + line.replace("/", "\\") + line,
                           encoding="utf-8-sig")
            raise ValueError("managed build failed")

        with self.assertRaises(ValueError) as caught:
            self.build("broken", fail)
        message = str(caught.exception)
        self.assertEqual(message.count("Scripts/Features/" + error), 1)
        self.assertNotIn("Scripts/Nova.UI.cs", message)
        self.assertNotIn("Game.csproj", message)
        self.assertTrue(log.is_file())
        self.assert_unpublished(package)
        self.feature.write_bytes(original)
        self.assertIn("Scripts/Features/TrialChange.cs", self.build("fixed")["sources"])

    def assert_unpublished(self, package):
        for path in (package / "app", package / "receipt.json", package.parent / "build.json"):
            self.assertFalse(path.exists(), path)

    def test_changed_input_retracts_publication_before_fresh_retry(self):
        original = self.feature.read_bytes()
        with self.assertRaisesRegex(ValueError, "Scripts/Features/TrialChange.cs"):
            self.build("changed", lambda staged: self.feature.write_bytes(b"// edited\n"))
        package = self.work / "changed/package"
        self.assert_unpublished(package)
        self.assertTrue((package / "unverified/NovaGame.exe").is_file())
        self.assertTrue((package / "receipt.failed.json").is_file())
        self.feature.write_bytes(original)
        result = self.build("retry")
        self.assertEqual(result["receipt"], digest(self.work / "retry/package/receipt.json"))
        self.assert_unpublished(package)


if __name__ == "__main__":
    unittest.main()
