"""SPEC-012 PLPAIR. Consume only the public game CLI and its on-disk results."""
from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest


ROOT = Path(__file__).resolve().parents[3]
CLI = ROOT / "tools/project_builder/nova_game.py"


def snapshot(root, *, excluding=None):
    return {p.relative_to(root): sha256(p.read_bytes()).digest() if p.is_file() else None
            for p in root.rglob("*") if excluding is None or not p.is_relative_to(excluding)}


def isolated_cli(root):
    # Exercise a copy with no tests/, samples/, SDK sources or known game
    # directories to fall back to. This is a preparation fixture, not an SDK.
    for pattern in ("tools/project_builder/nova_game.py", "tools/project_builder/nova_builder/*.py",
                    "tools/asset_baker/nova_baker/*.py", "tools/binding_generator/library_metadata.py",
                    "engine/bridges/registration/generate.py"):
        for source in ROOT.glob(pattern):
            if not source.name.startswith("test_"):
                destination = root / source.relative_to(ROOT)
                destination.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(source, destination)
    return root / CLI.relative_to(ROOT)


def copy_language_bridge(language):
    language.mkdir(parents=True, exist_ok=True)
    for name in ("Nova.Game.cpp", "Nova.Game.cs", "Nova.UI.cs", "Nova.Vfx.cs"):
        shutil.copyfile(ROOT / "sdk/csharp" / name, language / name)
    # Distinguish the supplied bridge from a silent checkout fallback.
    for name in ("Nova.Game.cpp", "Nova.UI.cs"):
        with (language / name).open("ab") as stream:
            stream.write(b"\n// relocated SDK\n")


class ManagedGameCli(unittest.TestCase):
    def setUp(self):
        self.work = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.assertFalse(self.work.is_relative_to(ROOT), "use an external temporary directory")
        self.project = self.work / "游戏 副本"
        self.out = self.work / "交付 目录"
        self.cli = CLI

    def invoke(self, stage, *args, success=True, response_stage=None):
        # The caller is outside the checkout and supplies a relative project path.
        cmd = [sys.executable, "-I", "-B", "-S", "-X", "utf8", self.cli, stage,
               "--project", self.project.name, *args]
        proc = subprocess.run(cmd, cwd=self.work, capture_output=True, timeout=120)
        self.assertEqual(proc.returncode, 0 if success else 2, (proc.stdout, proc.stderr))
        # A human progress message on stdout would corrupt this contract.
        reply = json.loads(proc.stdout)
        self.assertIs(reply["ok"], success)
        self.assertEqual(reply["stage"], response_stage or stage)
        if success:
            return reply["result"]
        self.assertNotIn("result", reply)
        self.assertTrue(reply["error"]["code"])
        self.assertTrue(reply["error"]["reason"])
        return reply["error"]["code"]

    def check_delivery(self, result, target, profile, orientation):
        self.assertEqual((result["target"], result["profile"]), (target, profile))
        self.assertEqual(result["content"], f"content/{target}/{profile}")
        self.assertEqual(result["game"], "game")
        game = self.out / result["game"]
        self.assertEqual({p.name for p in game.glob("Game.*.cs")}, {f"Game.{orientation}.cs"})
        self.assertEqual((game / "project.h").read_bytes(), (self.out / "content/project.h").read_bytes())
        for source in (self.project / "Scripts").rglob("*.cs"):
            staged = game / source.relative_to(self.project / "Scripts")
            self.assertEqual(staged.read_bytes(), source.read_bytes(), source.name)
        pair = self.out / result["content"]
        self.assertEqual(result["pins"], json.loads((pair / "pins.json").read_bytes()))
        self.assertEqual(set(result["pins"]), {"p", "q"})
        self.assertNotEqual(result["pins"]["p"], result["pins"]["q"])
        manifest = json.loads((self.project / "nova.project.json").read_bytes())
        textures = manifest["textures"]
        for theme, pin in result["pins"].items():
            folder = pair / theme
            self.assertEqual(pin, sha256((folder / "delivery.json").read_bytes()).hexdigest())
            catalog = json.loads((folder / "catalog.json").read_bytes())
            for index, slot in enumerate(textures["slots"]):
                key = f"{int(textures['firstGuid'], 16) + index:016x}"
                self.assertEqual(catalog["assets"][key]["key"], f"{manifest['namespace']}:art/{slot}")
                image = self.project / "Assets" / theme / (slot + ".png")
                used = self.out / "content/source" / theme / "art" / image.name
                self.assertEqual(image.read_bytes(), used.read_bytes(), image.name)

    def check_language_bridge(self, language):
        self.assertEqual((self.out / "game/Nova.UI.cs").read_bytes(), (language / "Nova.UI.cs").read_bytes())
        for folder in ("content/source/p", "content/source/q", "game"):
            bridge = self.out / folder / "project.cpp"
            self.assertEqual(bridge.read_bytes(), (language / "Nova.Game.cpp").read_bytes(), folder)

    def test_renamed_starfall_uses_its_own_sources_art_and_language(self):
        self.cli = isolated_cli(self.work / "工具 副本")
        shutil.copytree(ROOT / "games/Starfall", self.project)
        manifest = self.project / "nova.project.json"
        data = json.loads(manifest.read_bytes())
        data["namespace"] = "comet"
        data["application"]["project"] = "Comet.csproj"
        (self.project / "Starfall.csproj").rename(self.project / "Comet.csproj")
        data["textures"]["slots"][1] = "craft"
        for theme in ("p", "q"):
            art = self.project / "Assets" / theme
            (art / "ship.png").rename(art / "craft.png")
        manifest.write_text(json.dumps(data), encoding="utf-8")
        enemy = self.project / "Scripts/Gameplay/Enemy.cs"
        enemy.parent.mkdir()
        enemy.write_text("namespace Desktop; internal sealed class Enemy {}\n", encoding="utf-8")
        language = self.work / "自备 SDK"
        copy_language_bridge(language)
        before = snapshot(self.work)
        info = self.invoke("inspect")
        self.assertEqual(snapshot(self.work), before)
        self.assertEqual((info["namespace"], info["project"], info["entry"], info["orientation"]),
                         ("comet", "Comet.csproj", "Scripts/Game.cs", "landscape"))
        self.assertCountEqual(info["sources"], [p.relative_to(self.project).as_posix()
                                                for p in (self.project / "Scripts").rglob("*.cs")])
        self.assertEqual(info["textures"]["slots"], data["textures"]["slots"])
        args = ("--target", "windows", "--profile", "shipping", "--language", language, "--jobs", "2")
        for guarded in (self.project, language):
            error = self.invoke("prepare", *args, "--out", guarded / "package", success=False)
            self.assertEqual(error, "output_overlap")
        result = self.invoke("prepare", *args, "--out", self.out)
        self.assertEqual(result["sources"], info["sources"])
        self.assertTrue({"kitPin", "sdkPin"}.isdisjoint(result))
        self.check_delivery(result, "windows", "shipping", "Landscape")
        self.assertFalse((self.out / "game/StarArt.cs").exists())
        self.check_language_bridge(language)
        self.assertEqual(snapshot(self.work, excluding=self.out), before)

    def export_kit(self):
        # Generate a language-only SDK for prepare. No native platform build is required.
        sdk = self.work / "sdk"
        language = sdk / "language/share/NovaLanguage"
        csharp = ROOT / "sdk/csharp"
        python = [sys.executable, "-E", "-B", "-S", "-X", "utf8"]
        subprocess.run([*python, csharp / "generate.py", "--no-halo", "--platform", "windows",
                        "--build-id", "a" * 64, "--out", language], check=True, cwd=self.work, timeout=30)
        copy_language_bridge(language)
        shutil.copyfile(csharp / "Nova.Spatial.cs", language / "Nova.Spatial.cs")
        files = {p.as_posix(): digest.hex() for p, digest in snapshot(sdk).items() if digest is not None}
        # Export authenticates the provided bytes, including the SDK producer's formatting.
        encoded = json.dumps(files, sort_keys=True, indent=2).encode()
        (self.work / "sdk.json").write_bytes(encoded)
        sdk_pin = sha256(encoded).hexdigest()
        kit = self.work / "平台 套件"
        export = subprocess.run([*python, CLI.with_name("nova_platform.py"), "export", "--target", "windows",
                                 "--sdk", sdk, "--sdk-pin", sdk_pin, "--out", kit],
                                cwd=self.work, capture_output=True, timeout=30)
        self.assertEqual(export.returncode, 0, export.stderr)
        return kit, json.loads(export.stdout)["kit"], sdk_pin

    def test_prepare_requires_a_matching_exported_kit(self):
        self.cli = isolated_cli(self.work / "工具 副本")
        shutil.copytree(ROOT / "games/Starfall", self.project)
        # Keep the two themes distinct while avoiding another full-size sky bake.
        for theme, texture in (("p", "gem.png"), ("q", "rock.png")):
            art = self.project / "Assets" / theme
            shutil.copyfile(art / texture, art / "sky.png")
        kit, pin, sdk_pin = self.export_kit()
        language = kit / "sdk/language/share/NovaLanguage"
        before = snapshot(self.work)
        args = ("--profile", "shipping", "--jobs", "2")
        pair = ("--kit", kit, "--kit-pin", pin)

        def reject(code, *options, target="windows", out=None):
            dest = out or self.out
            stage = "arguments" if code == "invalid_arguments" else "prepare"
            actual = self.invoke("prepare", *args, "--target", target, "--out", dest, *options,
                                 success=False, response_stage=stage)
            self.assertEqual(actual, code, options)
            self.assertFalse(dest.exists())

        reject("invalid_arguments", "--kit", kit)
        reject("invalid_arguments", "--kit-pin", pin)
        reject("invalid_arguments", *pair, "--language", language)
        reject("invalid_kit", "--kit", kit, "--kit-pin", sdk_pin)
        reject("invalid_kit", *pair, target="android")
        reject("output_overlap", *pair, out=kit / "package")
        manifest = kit / "kit.json"
        original = manifest.read_bytes()
        for field, invalid in (("languageBuildId", "0" * 64), ("sdkSha256", "bad digest")):
            with self.subTest(mismatch=field):
                data = json.loads(original)
                data[field] = invalid
                # Re-pin the changed manifest to exercise validation inside the kit.
                modified = json.dumps(data, sort_keys=True, separators=(",", ":")).encode() + b"\n"
                manifest.write_bytes(modified)
                reject("invalid_kit", "--kit", kit, "--kit-pin", sha256(modified).hexdigest())
        manifest.write_bytes(original)
        bridge = language / "Nova.Game.cpp"
        source = bridge.read_bytes()
        bridge.write_bytes(source + b"// stale\n")
        reject("invalid_kit", *pair)
        bridge.write_bytes(source)
        result = self.invoke("prepare", *args, "--target", "windows", "--out", self.out, *pair)
        self.assertEqual((result["kitPin"], result["sdkPin"]), (pin, sdk_pin))
        self.check_language_bridge(language)
        self.check_delivery(result, "windows", "shipping", "Landscape")
        self.assertEqual(snapshot(self.work, excluding=self.out), before)

    def test_starport_rejects_bad_content_then_retries_same_destination(self):
        shutil.copytree(ROOT / "games/Starport", self.project)
        args = ("--target", "android", "--profile", "development", "--out", self.out)
        image = self.project / "Assets/q/15.png"
        original = image.read_bytes()
        image.write_bytes(b"truncated")
        broken = snapshot(self.project)
        self.invoke("prepare", *args, success=False)
        self.assertFalse(self.out.exists())
        self.assertEqual(snapshot(self.project), broken)
        image.write_bytes(original)
        before = snapshot(self.project)
        self.assertEqual(self.invoke("inspect")["orientation"], "portrait")
        self.check_delivery(self.invoke("prepare", *args), "android", "development", "Portrait")
        published = snapshot(self.out)
        self.invoke("prepare", *args, success=False)
        self.assertEqual(snapshot(self.out), published)
        self.assertEqual(snapshot(self.project), before)


if __name__ == "__main__":
    unittest.main()
