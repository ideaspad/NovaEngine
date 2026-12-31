"""Public command line for an installed Nova library project toolchain."""
import argparse
import json
from pathlib import Path
import sys
from uuid import uuid4

sys.dont_write_bytecode = True
sys.path[:0] = [str(Path(__file__).resolve().parent), str(Path(__file__).resolve().parents[1] / "asset_baker")]

from nova_baker.registry import CookError
from nova_builder.library_project import build_project, inspect_delivery, inspect_project


class CommandParser(argparse.ArgumentParser):
    def error(self, message):
        raise CookError("invalid_arguments", reason=message)


def _parse(installed):
    parser = CommandParser(description="Create, build or validate a Nova library application")
    commands = parser.add_subparsers(dest="stage", required=True)
    commands.add_parser("check-sdk", help="verify all files of the installed SDK")
    init = commands.add_parser("init", help="create a V05 project in a new directory")
    init.add_argument("destination", type=Path)
    init.add_argument("--variant", choices=("content", "host"), default="content")
    build = commands.add_parser("build", help="export content without linking an application")
    link = commands.add_parser("link", help="compile the custom Host entry and application.sources")
    for command in (build, link):
        command.add_argument("root", type=Path)
        command.add_argument("--out", type=Path, required=True)
        command.add_argument("--target", required=True)
        command.add_argument("--profile", default="development", help="development or shipping")
        command.add_argument("--abi", type=int, help="project ABI (development 1, shipping 3)")
    build.add_argument("--tools", type=Path, required=not installed)
    build.add_argument("--cache", type=Path, help="separate import cache (default: <out>/.imports)")
    link.add_argument("--work", type=Path, required=True, help="new directory for configure and build logs")
    link.add_argument("--cmake", default="cmake")
    link.add_argument("--ninja", default="ninja")
    link.add_argument("--toolchain", type=Path, help="Emscripten.cmake (required for web)")
    link.add_argument("--resources", type=Path, help="trusted installed NovaResources prefix for this profile")
    host = commands.add_parser("inspect-host", help="verify a detached application receipt and its binaries")
    host.add_argument("directory", type=Path)
    host.add_argument("--target")
    host.add_argument("--build-id")
    inspect = commands.add_parser("inspect", help="verify one published directory and its packs")
    inspect.add_argument("out", type=Path)
    inspect.add_argument("--startup-only", action="store_true")
    verify = commands.add_parser("verify", help="read a detached content delivery without current.json")
    verify.add_argument("directory", type=Path)
    verify.add_argument("--target")
    verify.add_argument("--compatibility")
    verify.add_argument("--sha256", help="digest of the delivery.json from the build receipt")
    verify.add_argument("--startup-only", action="store_true")
    args = parser.parse_args()
    if args.stage in ("build", "link") and args.abi is None:
        args.abi = 3 if args.profile == "shipping" else 1
    return args


def _execute(args, sdk):
    if sdk is not None:
        from nova_builder.library_export import checked_sdk, writable_output
        manifest = checked_sdk(sdk)
        if args.stage == "check-sdk":
            return manifest
        if args.stage == "init":
            from nova_builder.library_template import create_project
            writable_output(args.destination, sdk)
            return create_project(sdk, args.destination, variant=args.variant)
        if args.stage == "link":
            from nova_builder.library_export import link_host
            return link_host(sdk, args.root, args.out, args.work, target=args.target,
                             profile=args.profile, abi=args.abi, cmake=args.cmake, ninja=args.ninja,
                             toolchain=args.toolchain, resources=args.resources)
        if args.stage == "build":
            if args.tools is not None:
                raise CookError("sdk_tools_override", field="tools")
            writable_output(args.out, sdk)
            if args.cache is not None:
                writable_output(args.cache, sdk)
            args.tools = sdk / "tools"
    if args.stage == "build":
        return build_project(args.root, args.out, target=args.target, tools=args.tools,
                             profile=args.profile, abi=args.abi, cache=args.cache)
    if args.stage == "verify":
        return inspect_delivery(args.directory, target=args.target, compatibility=args.compatibility,
                                delivery_sha256=args.sha256, startup_only=args.startup_only)
    if args.stage == "inspect":
        return inspect_project(args.out, startup_only=args.startup_only)
    if args.stage == "inspect-host":
        from nova_builder.library_artifact import inspect_host
        return inspect_host(args.directory, target=args.target, build_id=args.build_id)
    raise CookError("sdk_required", stage=args.stage)


def main(sdk_root=None):
    response = {"requestId": uuid4().hex, "stage": "arguments", "target": None}
    try:
        # Direct invocation of an installed tool must keep its installation boundary.
        parent = Path(__file__).resolve().parents[2]
        if sdk_root is None and ((parent / "distribution.json").exists() or (parent / "nova.py").exists()):
            sdk_root = parent
        args = _parse(sdk_root is not None)
        response.update(stage=args.stage, target=getattr(args, "target", None))
        result = _execute(args, sdk_root)
        response.update(ok=True, target=result.get("target"), result=result)
    except CookError as error:
        response.update(ok=False, error=error.diagnostic)
    except OSError as error:
        response.update(ok=False, error={"code": "project_io", "path": str(error.filename), "reason": str(error)})
    print(json.dumps(response, ensure_ascii=True, sort_keys=True, allow_nan=False))
    return 0 if response["ok"] else 2


if __name__ == "__main__":
    raise SystemExit(main())
