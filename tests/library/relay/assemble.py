"""Assemble the Orbit source and cook both skins using the shared arcade texture slots."""
import argparse
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[3]
SAMPLES = ROOT / "samples/library"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--language", type=Path, default=ROOT / "sdk/csharp")
    parser.add_argument("--target", choices=("windows", "web", "android", "ios"), default="windows")
    parser.add_argument("--profile", choices=("shipping", "development"), default="shipping")
    args = parser.parse_args()
    out = args.out.resolve()
    art = out.with_name(out.name + "-art")
    content = out.with_name(out.name + "-content")
    if any(p.exists() or p.is_relative_to(ROOT) for p in (out, art, content)):
        parser.error("Choose a fresh external prefix for source, art and content")
    for theme in ("p", "q"):
        shutil.copytree(ROOT / "games/Starfall/Assets" / theme, art / theme)
        for slot in ("title", "start", "resume", "retry", "won", "lost"):
            shutil.copyfile(SAMPLES / "RelayArt" / (slot + ".png"), art / theme / (slot + ".png"))
    subprocess.run([sys.executable, "-B", str(SAMPLES / "cook_starfall.py"), "--out", str(content),
                    "--art", str(art), "--target", args.target, "--profile", args.profile,
                    "--jobs", "2"], check=True)
    out.mkdir()
    for name in ("Nova.Game.cs", "Nova.UI.cs", "Nova.Vfx.cs"):
        shutil.copyfile(args.language / name, out / name)
    shutil.copyfile(args.language / "Nova.Game.cpp", out / "project.cpp")
    shutil.copyfile(content / "project.h", out / "project.h")
    shutil.copyfile(SAMPLES / "Relay/Game.cs", out / "Game.cs")
    (out / "Game.Landscape.cs").write_text("// Select the landscape Android host.\n", encoding="utf8")
    print(out)


if __name__ == "__main__":
    main()
