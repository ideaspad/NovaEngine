"""Build the source directory for the Starfall managed platform sample."""
import argparse
from pathlib import Path
import shutil

ROOT = Path(__file__).resolve().parents[3]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--header", required=True, type=Path, help="Output of cook_starfall.py")
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--language", type=Path, default=ROOT / "sdk/csharp")
    args = parser.parse_args()
    out = args.out.resolve()
    if out.is_relative_to(ROOT) or out.exists():
        parser.error("Choose a fresh external directory")
    game = ROOT / "samples/library/Starfall"
    files = {name: game / name for name in ("Game.cs", "Flight.cs", "Simulation.cs", "Hud.cs")}
    for name in ("Nova.Game.cs", "Nova.UI.cs", "Nova.Vfx.cs"):
        files[name] = args.language / name
    files["project.cpp"] = args.language / "Nova.Game.cpp"
    files["project.h"] = args.header
    for path in files.values():
        if not path.is_file():
            parser.error(f"Missing input {path}")
    out.mkdir(parents=True)
    for name, source in files.items():
        shutil.copyfile(source, out / name)
    (out / "Game.Landscape.cs").write_text("// Select the landscape Android host.\n", encoding="utf8")
    print(out)


if __name__ == "__main__":
    main()
