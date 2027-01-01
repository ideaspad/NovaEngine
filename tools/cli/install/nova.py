"""Public entry point of a relocatable Nova Windows SDK. All paths are explicit."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys


ROOT = Path(__file__).resolve().parent
if __name__ == "__main__":
    sys.dont_write_bytecode = True
    sys.path[:0] = [str(ROOT / name) for name in ("tools/cli/install", "tools/cli/export",
                                                  "tools/project_builder", "tools/asset_baker", ".")]


class Failure(ValueError):
    def __init__(self, code, reason):
        super().__init__(reason)
        self.code = code


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise Failure("invalid_arguments", message)


class Once(argparse.Action):
    """Ordinary argparse silently uses the last occurrence of a repeated option."""
    def __call__(self, parser, namespace, values, option_string=None):
        if hasattr(namespace, self.dest):
            parser.error(f"specify {option_string} only once")
        setattr(namespace, self.dest, values)


def _parse(argv):
    parser = Parser(description=__doc__, allow_abbrev=False)
    commands = parser.add_subparsers(dest="stage", required=True)
    specs = (
        ("doctor", "check all installed SDK components", "", "pin"),
        ("new", "create a small C# project in a new directory", "name out", ""),
        ("inspect", "list authoring inputs without building", "project", ""),
        ("workspace", "generate a separate IDE workspace", "project dotnet out", "debugger"),
        ("build", "build and verify one Windows game", "project dotnet profile out", "jobs"),
        ("verify", "check an application against its receipt and SDK", "package pin", ""),
        ("run", "check the package and run until its window closes", "package pin", ""),
        ("debug", "stop on Scripts/File.cs:line and capture the managed stack",
         "project package pin debugger breakpoint", "out"),
        ("export", "copy a verified shipping deployment without build inputs", "package pin out", ""),
    )
    for name, help_text, required, optional in specs:
        command = commands.add_parser(name, help=help_text, description=help_text, allow_abbrev=False)
        for key in (required + " " + optional).split():
            options = {}
            if key in ("project", "package", "out", "dotnet", "debugger"):
                options["type"] = Path
            elif key == "profile":
                options["choices"] = ("development", "shipping")
            elif key == "jobs":
                options.update(type=int, choices=range(1, 17))
            command.add_argument("--" + key, required=key in required.split(), default=argparse.SUPPRESS,
                                 action=Once, **options)
    return parser.parse_args(argv)


def _output(out, inputs):
    from nova_baker.registry import CookError
    from nova_builder.library_export import writable_output

    try:
        path = writable_output(out, ROOT)
    except CookError as exc:
        raise Failure("output_overlap", f"Choose a fresh path outside the SDK and packages: {out}") from exc
    if any(path.is_relative_to(p.resolve()) for p in inputs):
        raise Failure("output_overlap", f"Choose an output outside the input directories: {out}")
    _outside_packages(path)
    if os.path.lexists(path):
        raise Failure("output_exists", f"Choose a new directory: {path}")
    return path


def _outside_packages(path):
    for parent in path.parents:
        for name in ("nova.project.json", "sdk.json", "kit.json", "receipt.json"):
            if (parent / name).is_file():
                raise Failure("output_overlap", f"Choose an output outside {parent} (contains {name}): {path}")


def _package_layout(package, pin):
    """Identify a game by both pinned catalogs, even after moving or renaming its package."""
    import build_game

    try:
        receipt = build_game._read(package / "receipt.json", pin)
        names = set()
        for theme in ("p", "q"):
            catalog = f"{theme}/catalog.json"
            assets = build_game._read(package / "app" / catalog, receipt["files"][catalog])["assets"]
            if not assets:
                raise ValueError(f"Empty content catalog: {catalog}")
            for item in assets.values():
                namespace, colon, key = item["key"].partition(":")
                if not (namespace and colon and key):
                    raise ValueError(f"Missing project namespace: {catalog}")
                names.add(namespace)
        if len(names) != 1:
            raise ValueError("Expected one project namespace across both content catalogs")
        if os.path.lexists(package / "src"):
            if os.path.lexists(package / "licenses"):
                raise ValueError("Build directory mixed with a player export")
            build_game._match(build_game.plain_files(package / "src/project"), receipt["inputs"]["project"],
                              "src/project")
            return dict(namespace=names.pop(), layout="build")
        if receipt["profile"] != "shipping":
            raise ValueError("A development build requires src/project and cannot be used as a player export")
        from player import check_licenses
        return dict(namespace=names.pop(), layout="player", licenses=check_licenses(root=ROOT, package=package))
    except (KeyError, AttributeError, TypeError) as exc:
        raise ValueError(f"Invalid project or catalog at {package}: {exc}") from exc


def _invoke(args):
    stage = args.stage
    try:
        from sdk_manifest import verify
    except (ImportError, SyntaxError, OSError) as exc:
        raise Failure("invalid_installation", f"Check {ROOT / 'tools/cli/install/sdk_manifest.py'}: {exc}") from exc
    try:
        install = verify(ROOT, getattr(args, "pin", None) if stage == "doctor" else None)
    except (OSError, ValueError) as exc:
        raise Failure("invalid_installation", f"Check the SDK at {ROOT}: {exc}") from exc

    if stage == "doctor":
        return dict(root=str(ROOT), **{k: v for k, v in install.items() if k != "files"},
                    files=len(install["files"]))
    if hasattr(args, "out"):
        args.out = _output(args.out, [getattr(args, k) for k in ("project", "package") if hasattr(args, k)])
    if stage == "new":
        from new_project import create_project
        return create_project(out=args.out, name=args.name)

    import build_game
    if stage == "inspect":
        return build_game.inspect_project(root=ROOT, project=args.project)
    if stage == "workspace":
        from workspace import create_workspace
        return create_workspace(root=ROOT, project=args.project, out=args.out, dotnet=args.dotnet,
                                debugger=getattr(args, "debugger", None))
    if stage == "build":
        return build_game.build(root=ROOT, project=args.project, out=args.out, dotnet=args.dotnet,
                                profile=args.profile, jobs=getattr(args, "jobs", 2), installation=install)

    package = args.package.absolute()
    shared = dict(root=ROOT, installation=install, package=package, pin=args.pin)
    if stage == "debug":
        import debug_session
        try:
            info = build_game.validate_project(project=args.project, **shared)
        except (OSError, ValueError) as exc:
            raise Failure("project_mismatch", str(exc)) from exc
        result = debug_session.run(project=args.project, package=package, debugger=args.debugger,
                                   breakpoint=args.breakpoint, out=getattr(args, "out", None))
        return {**result, "receipt": args.pin, "buildId": info["buildId"]}
    if stage == "export":
        from player import export_player
        layout = _package_layout(package, args.pin)
        return dict(export_player(out=args.out, **shared), namespace=layout["namespace"], layout="player")
    try:
        info = build_game.verify_package(**shared)
        if info["profile"] == "shipping":
            from player import check_player
            check_player(package, pin=args.pin)
        info.update(_package_layout(package, args.pin))
    except (OSError, ValueError) as exc:
        raise Failure("invalid_package", str(exc)) from exc
    if stage == "run":
        # Keep stdout a single JSON object. The game writes its own logs on stderr.
        app = package / "app"
        process = subprocess.run([str(app / "NovaGame.exe")], cwd=app, stdout=sys.stderr)
        if process.returncode:
            raise Failure("game_failed", f"NovaGame.exe exited {process.returncode}")
        info["exitCode"] = process.returncode
    return info


def main(argv=None):
    stage = "arguments"
    try:
        args = _parse(argv)
        stage = args.stage
        response = dict(ok=True, stage=stage, result=_invoke(args))
    except (ValueError, RuntimeError, OSError, ImportError, KeyError, subprocess.SubprocessError) as exc:
        diagnostic = getattr(exc, "diagnostic", {})
        code = getattr(exc, "code", None) or diagnostic.get("code") or f"{stage}_failed"
        response = dict(ok=False, stage=stage, error=dict(code=code, reason=str(exc) or type(exc).__name__))
    print(json.dumps(response, allow_nan=False, sort_keys=True))
    return 0 if response["ok"] else 2


if __name__ == "__main__":
    raise SystemExit(main())
