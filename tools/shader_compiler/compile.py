"""CLI for a single variant, a complete fixture catalog or verified loading."""
import argparse
import json
from pathlib import Path
import sys

sys.dont_write_bytecode = True
from nova_shader.catalog import catalog
from nova_shader.compiler import Compiler, bind_variant
from nova_shader.request import PROFILES, ROOT, Request, ShaderError
from nova_shader.toolchain import SDK, SLANG, Toolchain


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--sdk", type=Path, default=SDK, help="SDK Bin directory")
    parser.add_argument("--slangc", type=Path, default=SLANG)
    sub = parser.add_subparsers(dest="action", required=True)
    sub.add_parser("catalog")
    build = sub.add_parser("build")
    build.add_argument("--shader-id", required=True)
    build.add_argument("--source", required=True)
    build.add_argument("--entry", default="")
    build.add_argument("--stage", default="")
    build.add_argument("-D", action="append", default=[])
    build.add_argument("--profile", action="append")
    build.add_argument("--surface", default="direct", choices=["direct", "fbo"])
    bind = sub.add_parser("bind")
    bind.add_argument("shader_id")
    bind.add_argument("variant_key")
    bind.add_argument("reflection_sha256")
    args = parser.parse_args()
    try:
        if args.action == "bind":
            products = [bind_variant(args.output, args.shader_id, args.variant_key, args.reflection_sha256,
                                     root=args.root)]
        else:
            requests = catalog() if args.action == "catalog" else [
                Request(args.shader_id, args.source, args.entry, args.stage, tuple(args.D),
                        tuple(args.profile or PROFILES), args.surface)]
            products = Compiler(args.output, args.root, Toolchain(args.sdk, args.slangc)).build(
                requests, replace=args.action == "catalog")
        print(json.dumps([dict(p.record, cacheHit=p.cache_hit) for p in products], indent=2))
    except (ShaderError, OSError) as exc:
        print(exc, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
