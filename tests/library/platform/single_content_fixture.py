"""Cook a single startup texture and stage its managed consumer for an installed platform kit."""
import argparse
import json
from pathlib import Path
import shutil
import sys

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tests/library/assets"))
from startup_project import FIRST_GUID, cook_project, create_project, generators


GAME = """using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Nova.Gameplay;
using Nova.Language;

namespace Desktop;

public static unsafe class Game
{
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static uint Enter(nint bind, NovaLangGame* output) =>
        GameHost.Bind(bind, output, static () => new Seed());
}

internal sealed class Seed : Game2D
{
    public override void Update(ref GameFrame frame)
    {
        frame.Draw(1, frame.Width * 0.25f, frame.Height * 0.25f,
                   frame.Width * 0.5f, frame.Height * 0.5f, objectId: 1);
    }
}
"""


def stage(out, target="windows", profile="development", language=ROOT / "sdk/csharp"):
    out = out.resolve()
    if out.is_relative_to(ROOT) or out.is_relative_to(language.resolve()):
        raise ValueError("choose a fresh output outside the repository and SDK")
    out.mkdir(parents=True)
    generators(out / "tools")
    create_project(out / "inputs")
    folder, pin = cook_project(out / "inputs", out / "tools", out / "build", target, profile)
    shutil.copytree(folder, out / "p")
    delivery = json.loads((out / "p/delivery.json").read_bytes())
    if set(delivery["packs"]) != {"startup"}:
        raise ValueError("expected a single startup pack")
    project = out / "project"
    project.mkdir()
    for name in ("Nova.Game.cs", "Nova.UI.cs", "Nova.Vfx.cs"):
        shutil.copyfile(language / name, project / name)
    shutil.copyfile(language / "Nova.Game.cpp", project / "project.cpp")
    (project / "project.h").write_text(f"#define NOVA_GAME_TEXTURE 0x{FIRST_GUID:016x}ULL\n", encoding="ascii")
    (project / "Game.cs").write_text(GAME, encoding="utf-8")
    args = (str(out / "p"), delivery["compatibility"], pin)
    (out / "argv.txt").write_text("\n".join(args) + "\n", encoding="utf-8")
    return pin


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--target", choices=("windows", "web", "android", "ios"), default="windows")
    parser.add_argument("--profile", choices=("development", "shipping"), default="development")
    parser.add_argument("--language", type=Path, default=ROOT / "sdk/csharp",
                        help="Installed language/share/NovaLanguage directory")
    print(stage(**vars(parser.parse_args())))
