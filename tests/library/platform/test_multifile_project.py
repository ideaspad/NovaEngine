"""Exercise the project boundary used by installed platform kits."""
from pathlib import Path
import json
import shutil
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools/project_builder"))
from nova_builder import platform
from test_package import cook, digest, write


def prepare(project):
    """Split real bridge and managed code. Omitting either helper must break the build."""
    shutil.copytree(Path(__file__).with_name("project"), project)
    actors = project / "actors/player"
    actors.mkdir(parents=True)
    (actors / "Clock.h").write_text("bool IsClockAvailable() noexcept;\n", encoding="utf-8")
    (actors / "Clock.cpp").write_text(
        '#include "Clock.h"\nbool IsClockAvailable() noexcept { return true; }\n', encoding="utf-8")
    bridge = project / "project.cpp"
    body = bridge.read_text(encoding="utf-8")
    marker = "bool Clock(uint64_t& ticks) noexcept {"
    if body.count(marker) != 1:
        raise ValueError("project clock changed")
    bridge.write_text('#include "actors/player/Clock.h"\n' + body.replace(
        marker, marker + "\n    if (!IsClockAvailable()) { return false; }"), encoding="utf-8")
    (project / "Player.cs").write_text(
        "namespace Desktop; internal static class Player { public const float Alpha = Outfit.Alpha; }\n",
        encoding="utf-8")
    (actors / "Outfit.cs").write_text(
        "namespace Desktop; internal static class Outfit { public const float Alpha = 1.0f; }\n",
        encoding="utf-8")
    game = project / "Game.cs"
    body = game.read_text(encoding="utf-8")
    if body.count("TargetOpacity = 1.0f") != 1:
        raise ValueError("managed entry changed")
    game.write_text(body.replace("TargetOpacity = 1.0f", "TargetOpacity = Player.Alpha"), encoding="utf-8")


class MultiFileProjectTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.project = self.root / "game"
        prepare(self.project)

    def test_selected_entry_and_paths(self):
        files = platform._files(self.project)
        for language, entry in (("native", "native.cpp"), ("managed", "Game.cs")):
            other = "Game.cs" if language == "native" else "native.cpp"
            platform._check_project({k: v for k, v in files.items() if k != other}, language)
            for missing in ("project.h", "project.cpp", entry):
                with self.subTest(missing=missing, language=language), self.assertRaises(ValueError):
                    platform._check_project({k: v for k, v in files.items() if k != missing}, language)
        for name in ("../Player.cs", "player.cs", "x;y.cpp", "bad/../x.h", "x.dll", "obj/Game.csproj"):
            with self.subTest(name=name), self.assertRaises(ValueError):
                platform._check_project(files | {name: digest(b"extra")}, "managed")
        platform._check_project(files | {"角色 数据/Model.hpp": digest(b"extra")}, "managed")

    def test_mobile_managed_sources_keep_relative_names(self):
        app = self.root / "managed-app"
        app.mkdir()
        (self.project / "actors/Player.cs").write_bytes(b"// another player")
        (self.project / "MainActivity.cs").write_bytes(b"// game")
        (app / "MainActivity.cs").write_bytes(b"// host")
        platform._stage_managed_project(self.project, app)
        expected = {("project/" + k if k != "Game.cs" else k): v
                    for k, v in platform._files(self.project).items() if k.endswith(".cs")}
        self.assertEqual(platform._files(app), expected | {"MainActivity.cs": digest(b"// host")})

    def test_relocated_kit_pins_each_extra_file_and_rejects_input_drift(self):
        # The stand-in tests publication and identity only. Use prepare() with a real SDK for linking.
        sdk, kit = self.root / "sdk", self.root / "kit"
        manifest = sdk / "language/share/NovaLanguage/manifest.json"
        manifest.parent.mkdir(parents=True)
        write(manifest, dict(platform="windows", callConvention="cdecl", abiVersion=1, buildId="a" * 64))
        (sdk / "sample.lib").write_bytes(b"library")
        pin = write(self.root / "sdk.json", platform._files(sdk))
        exported = platform.export(sdk=sdk, sdk_pin=pin, target="windows", out=kit)
        kit = kit.rename(self.root / "relocated")
        p, q = self.root / "p", self.root / "q"
        args = dict(kit_pin=exported["kit"], project=self.project, language="native", profile="development",
                    jobs=1, base=p, base_pin=cook(p, b"A"), alternate=q, alternate_pin=cook(q, b"B"))

        def compile_fixture(**kw):
            (kw["work"] / "test.map").write_bytes(b"map")
            ids = [kw["build_id"], "a" * 64, args["base_pin"], args["alternate_pin"]]
            (kw["output"] / "NovaGame.exe").write_bytes(" ".join(ids).encode("ascii"))
            if drift:
                (kw["source"] / "project/actors/player/Clock.cpp").write_bytes(b"changed")
            return dict(entry="NovaGame.exe", backend="d3d12", map="test.map", runtime=None,
                        languageBuildId="a" * 64, archives={"sample.lib": digest(b"library")})

        with patch.object(platform, "_HERE", kit), patch.object(platform, "_tools", return_value={}), \
                patch("nova_builder.platform_windows.build", side_effect=compile_fixture):
            drift = False
            previous = None
            for i, name in enumerate((None, "Player.cs", "actors/player/Clock.cpp", "actors/player/Clock.h")):
                if name:
                    with (self.project / name).open("ab") as source:
                        source.write(b"\n")
                out = self.root / str(i)
                result = platform.build(out=out, **args)
                self.assertNotEqual(previous, result["buildId"])
                previous = result["buildId"]
                self.assertEqual(result, platform.verify(package=out, pin=result["receipt"]))
                receipt = json.loads((out / "receipt.json").read_bytes())
                inputs = receipt["inputs"]
                self.assertEqual(inputs["project"], platform._files(self.project))
                for key, value in inputs["project"].items():
                    self.assertEqual(value, inputs["sources"]["project/" + key])
            del inputs["sources"]["project/actors/player/Clock.h"]
            receipt["buildId"] = digest(platform._canonical(inputs))
            with self.assertRaisesRegex(ValueError, "project sources.*Clock.h"):
                platform._deployment(out / "app", receipt)
            drift = True
            out = self.root / "drift"
            with self.assertRaisesRegex(ValueError, "Clock.cpp"):
                platform.build(out=out, **args)
            self.assertFalse((out / "app").exists())
            self.assertFalse((out / "receipt.json").exists())


if __name__ == "__main__":
    unittest.main()
