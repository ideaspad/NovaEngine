"""Legacy sample flags for the shared managed game content builder."""
import argparse
import json
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "tools/project_builder"), str(ROOT / "tools/asset_baker")]
from nova_builder.game_content import PROFILES, TARGETS, cook_project, texture_header
from nova_builder.library_export import writable_output
from nova_builder.managed_game import THEMES, load_manifest


def main(name, description):
    parser = argparse.ArgumentParser(description=description)
    parser.add_argument("--out", type=Path, required=True, help="new directory, or a new file for --header-only")
    parser.add_argument("--art", type=Path)
    parser.add_argument("--target", choices=TARGETS)
    parser.add_argument("--profile", choices=PROFILES)
    parser.add_argument("--jobs", type=int, choices=range(1, 17), default=1)
    parser.add_argument("--header-only", action="store_true")
    args = parser.parse_args()
    try:
        project = load_manifest(ROOT / "games" / name)
        if args.header_only:
            with writable_output(args.out, ROOT).open("xb") as stream:
                stream.write(texture_header(project))
            return
        manifest = cook_project(project, args.out, args.target, args.profile, args.jobs, art=args.art)
        for pair, packages in manifest["packages"].items():
            pins = {theme: packages[theme]["delivery"] for theme in THEMES}
            print(*pair.split("/"), json.dumps(pins), flush=True)
    except (ValueError, OSError) as error:
        parser.error(str(error))
