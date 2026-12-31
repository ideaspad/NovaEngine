"""Run directly with --out, --dotnet and --types for the offline .NET SDK controls."""
import argparse
import importlib.util
import json
from pathlib import Path
import shutil
import sys
from tempfile import TemporaryDirectory
import unittest


HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("counter_sdk", HERE / "sdk.py")
sdk = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sdk)


class TestSdk(unittest.TestCase):
    def test_game_project(self):
        project = HERE / "game/Counter.csproj"
        files = sdk.game_sources(project)
        self.assertIn(project.with_name("Program.cs"), files)
        self.assertIn(project.with_name("Play.cs"), files)
        self.assertIn(project.with_name("PngSource.cs"), files)

    def test_mixed_dependencies(self):
        text = (HERE / "game/Counter.csproj").read_text("utf-8")
        bad = (
            ('Include="Program.cs"', 'Include="../Program.cs"'),
            ('Include="Program.cs"', 'Include="*.cs"'),
            ('Include="Program.cs"', 'Include="SHOP.cs"'),
            ("$(NovaDir)/Nova.Scene.dll", "$(NovaDir)/Nova.Ui.dll"),
            ("$(NovaDir)/Nova.Assets.dll", "Nova.Assets.dll"),
            ("</Project>", '<Import Project="Sdk.props" /></Project>'),
        )
        with TemporaryDirectory() as directory:
            path = Path(directory) / "Counter.csproj"
            for original, replacement in bad:
                with self.subTest(change=replacement):
                    self.assertIn(original, text)
                    path.write_text(text.replace(original, replacement), encoding="utf-8")
                    with self.assertRaises(ValueError):
                        sdk.game_sources(path)

    def test_wrong_declarations_and_reused_output(self):
        with TemporaryDirectory() as directory:
            root = Path(directory)
            folder, out = root / "types", root / "output"
            folder.mkdir()
            catalog = folder / "types.json"
            catalog.write_bytes(b"{}")
            tool = Path(sys.executable)
            with self.assertRaisesRegex(ValueError, "RFTYPE-03"):
                sdk.install(out, tool, catalog)
            self.assertFalse(out.exists())
            out.mkdir()
            with self.assertRaisesRegex(ValueError, "fresh external"):
                sdk.install(out, tool, catalog)
            self.assertEqual(list(out.iterdir()), [])


PUBLIC = """using System;
using Nova.Assets;
using Nova.Gameplay;

public static class Public
{
    public static Type[] All() => [typeof(Demo.Sprite), typeof(Affine2D), typeof(World), typeof(SceneNode),
        typeof(AssetGraph), typeof(Nova.Ui.UiSession), typeof(Nova.Effects.EffectPlayer), typeof(Nova.Composition.PaintQuad)];
"""
SOURCE = """    public static PreviewSnapshot Open(string folder) => new PreviewLoader(folder).Prepare();
    public static Type Preview() => typeof(ScenePreview);
"""
PACKAGE = """    public static Type Reader() => typeof(PackReader);
"""


def verify(out, dotnet, types, ui=None):
    """Compile against both relocated profiles. No native host or GPU required."""
    out, dotnet = out.resolve(), dotnet.resolve(strict=True)
    report = sdk.install(out, dotnet, types, ui)
    compiler = sdk.Compiler(out, dotnet)
    game = out / "probe"
    game.mkdir()
    project = game / "Consumer.csproj"
    references = "\n".join(f'    <Reference Include="$(NovaDir)/{name}" />' for name in sorted(sdk.DLLS))
    project.write_text(f"""<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <TargetFramework>net10.0</TargetFramework>
    <EnableDefaultItems>false</EnableDefaultItems>
  </PropertyGroup>
  <ItemGroup>
    <Compile Include="Public.cs" />
{references}
  </ItemGroup>
</Project>
""", encoding="utf-8")
    outcomes = {}

    def probe(label, refs, body, error=None, detail=None):
        (game / "Public.cs").write_text(PUBLIC + body + "}\n", encoding="utf-8")
        dll = compiler.compile(label, project, "Consumer", NovaDir=refs, expect=error)
        if error:
            text = (out / (label + ".log")).read_text("utf-8-sig")
            sdk.check(any(error in line and detail in line for line in text.splitlines()), f"wrong failure: {label}")
        outcomes[label] = error or sdk.digest(dll)

    source, pack = game / "live refs", game / "delivery refs"
    for name, refs in (("source", source), ("pack", pack)):
        shutil.copytree(out / name / "sdk", refs)
    adapter = source / "Nova.SceneAssets.dll"
    held = adapter.rename(game / "withheld.dll")
    probe("without-adapter", source, SOURCE, "CS0246", "SceneNode")
    held.rename(adapter)
    probe("without-pack", source, PACKAGE, "CS0246", "PackReader")
    probe("source-again", source, SOURCE)
    probe("without-preview", pack, SOURCE, "CS0246", "ScenePreview")
    sdk.check("CS0712" in (out / "without-preview.log").read_text("utf-8-sig"),
              "package unexpectedly supports a project loader")
    probe("pack-again", pack, PACKAGE)
    for name, refs in (("source", source), ("pack", pack)):
        sdk.check(sdk.inventory(refs) == report["installed"][name], f"changed {name} inputs")
    record = dict(sdk=sdk.digest(out / "sdk.json"), commands=sdk.digest(out / "commands.jsonl"),
                  tests=sdk.digest(Path(__file__)), outcomes=outcomes)
    sdk.write(out / "controls.json", record)
    return record


if __name__ == "__main__":
    if "--out" not in sys.argv:
        unittest.main()
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("out", "dotnet", "types"):
        parser.add_argument("--" + key, required=True, type=Path)
    parser.add_argument("--ui-root", type=Path, dest="ui")
    print(json.dumps(verify(**vars(parser.parse_args()))))
