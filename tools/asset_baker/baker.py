"""Nova asset baker. Run python -B baker.py --help for the source commands."""
import argparse
import json
import os
from pathlib import Path
import sys

# Resolve the CLI helpers from the same checkout even in Python safe-path mode.
if __name__ == "__main__":
    sys.path.insert(0, str(Path(__file__).resolve().parent))

from nova_baker.cook import cook, cook_presentation
from nova_baker.effect_hook import EffectCompilerTool
from nova_baker.registry import (MAX_METADATA_BYTES, CookError, KINDS, TARGETS, document, move,
                                 register, register_batch)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    add = commands.add_parser("register", help="create a persistent .meta sidecar")
    add.add_argument("source", type=Path)
    add.add_argument("path")
    add.add_argument("kind", choices=KINDS)
    add.add_argument("--guid")
    add.add_argument("--dep", action="append", default=[])
    add.add_argument("--params-json", help="optional JSON object stored under import params")
    batch = commands.add_parser("register-batch", help="register assets from a JSON array, resolving path or GUID dependencies")
    batch.add_argument("source", type=Path)
    batch.add_argument("specs", type=Path)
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
    pres = commands.add_parser("cook-presentation", help="publish an NPAC/NBL1 presentation catalog atomically")
    pres.add_argument("source", type=Path)
    pres.add_argument("--output", type=Path, required=True)
    pres.add_argument("--cache", type=Path, required=True)
    pres.add_argument("--profile", choices=TARGETS, required=True)
    pres.add_argument("--variant", type=int, default=0)
    pres.add_argument("--quality-tier", type=int, default=0)
    pres.add_argument("--root", action="append", default=None)
    pres.add_argument("--effect-compiler", type=Path, default=None)
    pres.add_argument("--effect-compiler-digest", default="")
    pres.add_argument("--effect-compiler-protocol", choices=("p12_cli", "manifest"), default="p12_cli")
    pres.add_argument("--reflection-json", type=Path, default=None)
    pres.add_argument("--allow-spine", action="store_true")
    pres.add_argument("--disable-effect-compute", action="store_true",
                      help="omit Compute variants when compiling for a project that disables Compute")
    pres.add_argument("--allow-empty", action="store_true")
    pres.add_argument("--clean", action="store_true")
    args = parser.parse_args()
    try:
        if args.action == "register":
            params = document(args.params_json.encode("utf-8"), "--params-json") if args.params_json else None
            reply = {"guid": register(args.source, args.path, args.kind, asset_id=args.guid,
                                      dependencies=args.dep, params=params)}
        elif args.action == "register-batch":
            with args.specs.open("rb") as stream:
                raw = stream.read(MAX_METADATA_BYTES + 1)
            if len(raw) > MAX_METADATA_BYTES:
                raise CookError("metadata_budget", path=str(args.specs), limit=MAX_METADATA_BYTES)
            specs = document(raw, str(args.specs), array=True)
            reply = {"guids": register_batch(args.source, specs)}
        elif args.action == "move":
            reply = {"guid": move(args.source, args.old, args.new)}
        elif args.action == "cook-presentation":
            test_fail_last = os.environ.get("NOVA_BAKER_TEST_FAIL_LAST") == "1"
            effect_tool = None
            if args.effect_compiler is not None:
                if args.effect_compiler_protocol == "p12_cli":
                    effect_tool = EffectCompilerTool.for_p12_cli(
                        args.effect_compiler,
                        build_digest=args.effect_compiler_digest,
                        use_test_reflection=False,
                    )
                else:
                    effect_tool = EffectCompilerTool(
                        executable=args.effect_compiler,
                        build_digest=args.effect_compiler_digest,
                    )
            refl = (document(args.reflection_json.read_bytes(), str(args.reflection_json))
                    if args.reflection_json is not None else None)
            report = cook_presentation(
                args.source,
                args.output,
                args.cache,
                args.profile,
                variant=args.variant,
                quality_tier=args.quality_tier,
                roots=args.root,
                effect_tool=effect_tool,
                shader_reflection=refl,
                target_capabilities=({"profile": args.profile, "computeEnabled": False}
                                     if args.disable_effect_compute else None),
                allow_spine=args.allow_spine,
                allow_empty=args.allow_empty,
                clean=args.clean,
                fail_last=test_fail_last,
            )
            reply = {
                "buildId": report.manifest["buildId"],
                "catalogSha256": report.catalog_sha256,
                "payloadSha256": report.payload_sha256,
                "rebuilt": report.rebuilt,
                "hits": report.hits,
            }
        else:
            test_fail_last = os.environ.get("NOVA_BAKER_TEST_FAIL_LAST") == "1"
            report = cook(args.source, args.output, args.cache, args.profile,
                          clean=args.clean, fail_last=test_fail_last)
            reply = {"tree": report.manifest["tree"], "rebuilt": report.rebuilt, "hits": report.hits}
        print(json.dumps(reply, sort_keys=True))
        return 0
    except (CookError, OSError) as exc:
        problem = exc.diagnostic if isinstance(exc, CookError) else {"code": "io", "reason": str(exc)}
        print(json.dumps(problem, sort_keys=True), file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
