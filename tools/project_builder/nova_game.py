"""Inspect a managed game or prepare its sources and content for nova_platform.py."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory


ROOT = Path(__file__).resolve().parents[2]
if __name__ == "__main__":
    # The same entry point works under python -I -B -S from outside the checkout.
    sys.dont_write_bytecode = True
    sys.path[:0] = [str(ROOT / "tools/project_builder"), str(ROOT / "tools/asset_baker")]

from nova_baker.registry import CookError, digest
from nova_builder.managed_game import SDK_SOURCES, THEMES, assemble, language_root, load_project


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise CookError("invalid_arguments", reason=message)


def _parse(argv):
    parser = Parser(description=__doc__, allow_abbrev=False)
    commands = parser.add_subparsers(dest="stage", required=True)
    inspect = commands.add_parser("inspect", help="list project-relative inputs without building",
                                  allow_abbrev=False)
    prepare = commands.add_parser("prepare", help="assemble one target and profile", allow_abbrev=False)
    for command in (inspect, prepare):
        command.add_argument("--project", type=Path, required=True, help="directory containing nova.project.json")
    prepare.add_argument("--target", choices=("windows", "android", "ios", "web"), required=True)
    prepare.add_argument("--profile", choices=("shipping", "development"), required=True)
    source = prepare.add_mutually_exclusive_group()
    source.add_argument("--language", type=Path, help="NovaLanguage directory (default: the checkout's sdk/csharp)")
    source.add_argument("--kit", type=Path, help="directory exported by nova_platform.py, requires --kit-pin")
    prepare.add_argument("--kit-pin", help="SHA-256 of the exported kit.json, requires --kit")
    prepare.add_argument("--out", type=Path, required=True, help="new directory outside the project, kit and checkout")
    prepare.add_argument("--jobs", type=int, choices=range(1, 17), default=1)
    args = parser.parse_args(argv)
    if args.stage == "prepare" and (args.kit is None) != (args.kit_pin is None):
        prepare.error("--kit and --kit-pin must be supplied together")
    return args


def _describe(project):
    def relative(path):
        return path.relative_to(project.root).as_posix()

    return dict(namespace=project.namespace, project=relative(project.csproj), entry=relative(project.entry),
                orientation=project.orientation, sources=[relative(path) for path in project.sources],
                assetRoots=[relative(project.art)],
                textures=dict(slots=project.slots, firstGuid=f"{project.first_guid:016x}",
                              previewGuid=project.preview_guid, themes=THEMES))


def _language(args):
    """Return the language directory, protected root, export identity and expected source hashes."""
    from nova_builder.library_project import _fingerprint

    if args.kit is None:
        language, sdk = language_root(args.language or ROOT / "sdk/csharp")
        return language, sdk, {}, _fingerprint(language, SDK_SOURCES)

    from nova_builder import platform

    try:
        language, sdk = language_root(args.kit / "sdk/language/share/NovaLanguage")
        root = sdk.parent
        platform._plain(root / "kit.json")
        kit = platform._read(root / "kit.json", args.kit_pin)
        platform._check(kit.get("schema") == "nova.platform.kit.v1" and kit.get("target") == args.target,
                        f"expected platform kit for {args.target}")
        # The pinned export binds the original sdk.json digest to the SDK inventory.
        # sdk.json itself is not exported and its byte formatting can vary by producer.
        platform._check(platform._digest(kit.get("sdkSha256")) and isinstance(kit.get("files"), dict),
                        "missing or invalid SDK pin or kit inventory")
        platform._match(platform._files(root, exclude="kit.json"), kit["files"], root)
        files = {name[4:]: pin for name, pin in kit["files"].items() if name.startswith("sdk/")}
        for name in ("Nova.Language.cs", "Nova.Language.g.cs", "Nova.Spatial.cs"):
            platform._check(f"language/share/NovaLanguage/{name}" in files, f"missing SDK source {name}")
        platform._check(platform._language(sdk, args.target, files) == kit.get("languageBuildId"),
                        "language build does not match the exported kit")
        sources = {name: files[f"language/share/NovaLanguage/{name}"] for name in SDK_SOURCES}
        return language, root, dict(kitPin=args.kit_pin, sdkPin=kit["sdkSha256"]), sources
    except (OSError, ValueError, KeyError, TypeError) as error:
        raise CookError("invalid_kit", path=str(args.kit), reason=str(error)) from error


def _destination(path, project, protected):
    from nova_builder.library_export import writable_output

    # Preserve the original spelling for the builder's junction and symlink checks.
    dest = writable_output(path, ROOT)
    if dest.is_relative_to(project.root) or dest.is_relative_to(protected):
        raise CookError("output_overlap", path=str(path), reason="Choose a path outside the project and SDK or kit.")
    if os.path.lexists(dest):
        raise CookError("output_exists", path=str(path), reason="Choose a new output directory.")
    return dest


def _inputs(project):
    from nova_builder.library_project import _fingerprint

    images = (project.art / theme / f"{slot}.png" for theme in THEMES for slot in project.slots)
    paths = (project.root / "nova.project.json", project.csproj, *project.sources, *images)
    return _fingerprint(project.root, (p.relative_to(project.root).as_posix() for p in paths))


def _matches_staged(ready, project, before, sdk_sources, manifest):
    """Check what each stage consumed, even if a temporary edit was reverted."""
    from nova_builder.game_content import texture_header
    from nova_builder.library_project import _fingerprint

    def original(path):
        return before[path.relative_to(project.root).as_posix()]

    game = dict(sdk_sources)
    game["project.cpp"] = game.pop("Nova.Game.cpp")
    game["project.h"] = digest(texture_header(project))
    for path in project.sources:
        game[path.relative_to(project.entry.parent).as_posix()] = original(path)

    sources = {}
    for theme in THEMES:
        for name in ("project.cpp", "project.h"):
            sources[f"source/{theme}/{name}"] = game[name]
        for slot in project.slots:
            sources[f"source/{theme}/art/{slot}.png"] = original(project.art / theme / f"{slot}.png")
    if manifest.get("header") != game["project.h"] or not sources.items() <= manifest["sources"].items():
        return False
    sources["project.h"] = game["project.h"]
    try:
        return (_fingerprint(ready / "game", game) == game
                and _fingerprint(ready / "content", sources) == sources)
    except (CookError, OSError):
        return False


def _prepare(project, args):
    from nova_builder.game_content import cook_project

    selection = _language(args)
    language, protected, identity, sdk_sources = selection
    out = _destination(args.out, project, protected)
    before = _inputs(project)
    out.parent.mkdir(parents=True, exist_ok=True)
    # Publish both input trees in a single rename. A failed prepare never cleans
    # the user's output directory and cannot expose just one half of the pair.
    with TemporaryDirectory(prefix=".nova-game-", dir=out.parent) as temp:
        ready = Path(temp) / "ready"
        ready.mkdir()
        content = ready / "content"
        manifest = cook_project(project, content, args.target, args.profile, args.jobs, language=language)
        assemble(project, content / "project.h", language, ready / "game")
        pair = content / args.target / args.profile
        pins = json.loads((pair / "pins.json").read_bytes())
        packages = manifest["packages"][f"{args.target}/{args.profile}"]
        if pins != {key: packages[key]["delivery"] for key in THEMES}:
            raise CookError("delivery_mismatch", path="pins.json", reason="Content pins do not match the packages.")
        if (load_project(args.project) != project or _language(args) != selection or _inputs(project) != before
                or not _matches_staged(ready, project, before, sdk_sources, manifest)):
            raise CookError("source_changed", reason="Project or SDK changed during prepare. Retry with stable inputs.")
        result = dict(target=args.target, profile=args.profile, game="game",
                      content=pair.relative_to(ready).as_posix(), pins=pins, **identity)
        if _destination(args.out, project, protected) != out:
            raise CookError("output_changed", path=str(args.out))
        ready.rename(out)
    return result


def main(argv=None):
    stage = "arguments"
    code = "invalid_project"
    try:
        args = _parse(argv)
        stage = args.stage
        project = load_project(args.project)
        result = _describe(project)
        if stage == "prepare":
            code = "prepare_failed"
            result.update(_prepare(project, args))
        response = dict(ok=True, stage=stage, result=result)
    except CookError as error:
        diagnostic = dict(error.diagnostic)
        diagnostic.setdefault("reason", diagnostic["code"])
        response = dict(ok=False, stage=stage, error=diagnostic)
    except OSError as error:
        response = dict(ok=False, stage=stage, error=dict(code="project_io", reason=str(error)))
    except (ValueError, RuntimeError) as error:
        response = dict(ok=False, stage=stage, error=dict(code=code, reason=str(error)))
    print(json.dumps(response, sort_keys=True, allow_nan=False))
    return 0 if response["ok"] else 2


if __name__ == "__main__":
    raise SystemExit(main())
