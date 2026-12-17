"""Nova asset baker. Run python -B baker.py --help for the source commands."""
import argparse
import json
from pathlib import Path
import sys

from nova_baker.cook import cook
from nova_baker.registry import CookError, KINDS, TARGETS, move, register


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    add = commands.add_parser("register", help="create a persistent .meta sidecar")
    add.add_argument("source", type=Path)
    add.add_argument("path")
    add.add_argument("kind", choices=KINDS)
    add.add_argument("--guid")
    add.add_argument("--dep", action="append", default=[])
    rename = commands.add_parser("move", help="rename a source and its .meta together")
    rename.add_argument("source", type=Path)
    rename.add_argument("old")
    rename.add_argument("new")
    build = commands.add_parser("cook", help="publish a profile atomically")
    build.add_argument("source", type=Path)
    build.add_argument("--output", type=Path, required=True)
    build.add_argument("--cache", type=Path, required=True)
    build.add_argument("--profile", choices=TARGETS, required=True)
    build.add_argument("--clean", action="store_true")
    build.add_argument("--fail-last", action="store_true", help="exercise the pre-commit failure path")
    args = parser.parse_args()
    try:
        if args.action == "register":
            reply = {"guid": register(args.source, args.path, args.kind, asset_id=args.guid, dependencies=args.dep)}
        elif args.action == "move":
            reply = {"guid": move(args.source, args.old, args.new)}
        else:
            report = cook(args.source, args.output, args.cache, args.profile, clean=args.clean, fail_last=args.fail_last)
            reply = {"tree": report.manifest["tree"], "rebuilt": report.rebuilt, "hits": report.hits}
        print(json.dumps(reply, sort_keys=True))
        return 0
    except (CookError, OSError) as exc:
        problem = exc.diagnostic if isinstance(exc, CookError) else {"code": "io", "reason": str(exc)}
        print(json.dumps(problem, sort_keys=True), file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
