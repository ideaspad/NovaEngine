"""Compatibility entry for assembling the Starport source directory."""
import argparse
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/project_builder"))
from nova_builder.managed_game import assemble, load_project


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--header", required=True, type=Path, help="Output of cook_starport.py")
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--language", type=Path, default=ROOT / "sdk/csharp")
    args = parser.parse_args()
    try:
        out = args.out.resolve()
        if out.is_relative_to(ROOT) or out.exists():
            parser.error("Choose a fresh external directory")
        project = load_project(ROOT / "games/Starport")
        print(assemble(project, args.header, args.language, args.out))
    except (OSError, ValueError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
