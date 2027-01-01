"""Compile a business-only change against a sealed desktop A, or check a previous output."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[4]
sys.path[:0] = [str(ROOT / p) for p in (
    "tools/cli/verify/seal", "tools/cli/install", "tools/binding_generator",
    "sdk/packaging/application/source", "sdk/packaging/application/build")]

import application
import build_game
import project_source
import seal
import seal_archive as archive
from seal_archive import canonical, digest, inventory, parse, pin, read, require, sha
from signature import verify_signature


SCHEMA = "nova.application.update.v1"
MODULE = application.MODULE
UNSIGNED = "work/compiled/module/" + MODULE


def inspect(project):
    return project_source.inspect_project(project, nova_sdk=ROOT)


def changes(overlay, info):
    """Allow only changed C# files in the business roots declared by the sealed project."""
    roots = info["application"]["sourceRoots"]
    result = {}
    for path in project_source._collect(overlay, ".cs"):
        relative = path.relative_to(overlay)
        name = relative.as_posix()
        require(len(relative.parts) >= 3 and relative.parts[0] == "Application"
                and relative.parts[1] in roots, "not a business source: " + name)
        value = digest(path)
        require(info["files"].get(name) != value, "unchanged overlay file: " + name)
        result[name] = value
    require(result, "empty business overlay")
    names = info["files"].keys() | result.keys()
    require(len({k.casefold() for k in names}) == len(names), "ambiguous replacement")
    return result


def baseline(app, receipt_path, receipt_pin, sdk_pin, info):
    """Use the independent receipt to identify the exact A. Never trust the app alone."""
    receipt = parse(read(receipt_path, pin(receipt_pin)))
    seal._matrix(receipt)
    require(receipt["sdkPin"] == pin(sdk_pin), "different SDK receipt")
    files = inventory(app)
    matches = [e for e in receipt["entries"] if e["package"]["manifestPin"] == files.get(archive.MANIFEST)]
    require(len(matches) == 1, "installation missing from sealed receipt")
    entry = matches[0]
    package = entry["package"]
    meta = {name: read(app / name, files[name]) for name in (archive.MANIFEST, archive.SIGNATURE)}
    original = archive._signed(files, meta, sdk_pin, pin(receipt["trustPin"]), package["profile"])
    base = original["baseline"]
    require(package["version"] == info["business"] == "A" and package["sdkPin"] == sdk_pin
            and package["project"] == info["namespace"] == base["application"]
            and package["name"] == info["name"] and package["sourceRevision"] == info["pin"]
            and package["hostPin"] == files[archive.HOST]
            and package["baselinePin"] == original["baselineSha256"]
            and package["modulePin"] == files[archive.MODULE]
            and package["signaturePin"] == files[archive.SIGNATURE],
            "source, host or signed A differs from receipt")
    return package, original, receipt["trustPin"], entry["build"]["dotnetSdk"]


def validate_candidate(folder, original, trust_pin, version, module_pin):
    files = inventory(folder)
    require(set(files) == {MODULE, "manifest.json", "manifest.sig"} and files[MODULE] == module_pin,
            "unexpected candidate contents")
    raw = read(folder / "manifest.json", files["manifest.json"], limit=2 << 20)
    signature = read(folder / "manifest.sig", files["manifest.sig"], limit=64)
    verify_signature(trust_pin, original["baseline"]["trust"], raw, signature)
    _, marker, suffix = raw.rpartition(b',"baseline":')
    require(marker and suffix.endswith(b"}") and sha(suffix[:-1]) == original["baselineSha256"]
            and parse(raw) == dict(original, version=version, moduleSha256=module_pin),
            "candidate does not match the sealed combination")
    return files


def result(args, folder, base, signed):
    package, original, trust_pin, sdk_version = base
    module = folder / ("candidate/" + MODULE if signed else UNSIGNED)
    module_pin = sha(read(module, limit=16 << 20))
    require(module_pin != package["modulePin"], "module still matches A")
    require(signed or not os.path.lexists(folder / "candidate"), "unexpected signed output")
    candidate = validate_candidate(folder / "candidate", original, trust_pin,
                                   args.version, module_pin) if signed else None
    info = inspect(args.project)
    require(info["pin"] == package["sourceRevision"], "project changed")
    overlay = changes(args.overlay, info)
    return dict(schema=SCHEMA, project=package["project"], profile=package["profile"],
                version=args.version, receiptPin=args.receipt_pin, sdkPin=args.sdk_pin,
                dotnetSdk=sdk_version, trustPin=trust_pin, hostPin=package["hostPin"],
                baselinePin=package["baselinePin"], originalManifestPin=package["manifestPin"],
                originalModulePin=package["modulePin"], sourceRevision=info["pin"], overlay=overlay,
                effectiveRevision=sha(canonical(info["files"] | overlay)), modulePin=module_pin,
                module=module.relative_to(folder).as_posix(), candidate=candidate)


def compile_module(args, base, info, overlay):
    package, _, _, sdk_version = base
    work = args.out / "work"
    work.mkdir()
    game = work / "game"
    application.stage_project(args.project, game, info, inspect)
    for name, expected in overlay.items():
        target = game / name
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(read(args.overlay / name, expected))
    staged = inspect(game)
    require(staged["files"] == info["files"] | overlay, "unexpected change to business inputs")
    # Use a private copy of the sealed references. MSBuild has no output path in the install.
    refs = work / "references"
    refs.mkdir()
    for name in archive.DLLS:
        dll = name + ".dll"
        shutil.copyfile(args.app / dll, refs / dll)
        require(digest(refs / dll) == package["libraries"][dll], "installed reference changed: " + dll)
    compiler = application.Compiler(work, args.dotnet)
    require(compiler.version == sdk_version, "different compiler version")
    target = compiler.compile(
        "module", game / "Application/Business.csproj",
        "-p:TypeBin=" + str(refs), "-p:Presentation=" + str(refs), "-p:HostBin=" + str(refs),
        "-p:NovaHostPin=" + package["hostPin"], "-p:NovaProject=" + package["project"],
        profile=package["profile"], expected=staged["sources"])
    require(inspect(game) == staged and inventory(refs) == {n + ".dll": package["libraries"][n + ".dll"]
                                                            for n in archive.DLLS},
            "staged inputs changed during compilation")
    require(digest(target / MODULE) != package["modulePin"], "module still matches A")
    return compiler, target / MODULE


def issue(args, compiler, module, base):
    # Only the explicit local issuer opens the signing material. Never persist its command line.
    package, original, trust_pin, _ = base
    path = compiler.work / "issued"
    try:
        issued = application.command("candidate", [
            args.dotnet, args.issuer, "candidate", "--key", args.signer, "--app", args.app,
            "--module", module, "--sdk", args.sdk_pin, "--version", args.version, "--out", path],
            cwd=compiler.work, env=compiler.env)
    except (subprocess.TimeoutExpired, OSError, ValueError):
        raise ValueError("candidate signing failed, check local issuer and signing identity") from None
    files = validate_candidate(path, original, trust_pin, args.version, digest(module))
    require(issued["ok"] is True and issued["version"] == args.version
            and issued["baselineSha256"] == package["baselinePin"]
            and issued["manifestSha256"] == files["manifest.json"]
            and issued["moduleSha256"] == files[MODULE], "issuer output mismatch")
    return path


def arguments(argv):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for key in ("app", "project", "overlay", "receipt"):
        parser.add_argument("--" + key, type=Path, required=True, action=application.Once)
    for key in ("receipt-pin", "sdk-pin", "version"):
        parser.add_argument("--" + key, required=True, action=application.Once)
    for key in ("dotnet", "issuer", "signer", "out", "check"):
        parser.add_argument("--" + key, type=Path, action=application.Once)
    parser.add_argument("--pin", action=application.Once)
    parser.add_argument("--compile-only", action="store_true")
    args = parser.parse_args(argv)
    if not re.fullmatch("[a-zA-Z0-9]{1,64}", args.version) or args.version == "A":
        parser.error("candidate requires 1 to 64 ASCII letters or digits, excluding A")
    if args.check:
        if not args.pin or any((args.out, args.dotnet, args.issuer, args.signer, args.compile_only)):
            parser.error("use --check <output> --pin <update.json SHA-256> without build options")
    elif args.pin or not args.out or not args.dotnet or (args.compile_only and args.signer) or (
            not args.compile_only and not (args.signer and args.issuer)):
        parser.error("use --out, --dotnet and either --compile-only or both --issuer and --signer")
    return args


def run(argv):
    args = arguments(argv)
    for key in ("project", "overlay", "app", "receipt"):
        setattr(args, key, build_game.plain_path(getattr(args, key)))
    build_game._separate(args.app, args.project, args.overlay, args.receipt)
    build_game._separate(args.overlay, args.project)
    info = inspect(args.project)
    overlay = changes(args.overlay, info)

    def checked_base():
        return baseline(args.app, args.receipt, args.receipt_pin, args.sdk_pin, info)

    base = checked_base()
    if args.check:
        folder = build_game.plain_path(args.check)
        data = parse(read(folder / "update.json", pin(args.pin)))
        signed = data["candidate"] is not None
        require(data == result(args, folder, base, signed), "changed update evidence")
        update_pin = args.pin
    else:
        args.dotnet = build_game.plain_path(args.dotnet)
        protected = [ROOT, args.project, args.app, args.overlay, args.receipt.parent, args.dotnet.parent]
        if args.signer:
            args.issuer = build_game.plain_path(args.issuer)
            try:
                args.signer = build_game.plain_path(args.signer)
                build_game._separate(args.signer, ROOT, args.project, args.app, args.overlay)
                build_game._separate(args.signer, args.out.absolute())
                require(args.signer.is_file(), "missing local signer")
            except ValueError:
                raise ValueError("invalid local signing path") from None
            protected.append(args.issuer.parent)
        folder = args.out = application.fresh(build_game, args.out, *protected)
        folder.mkdir(parents=True)
        compiler, module = compile_module(args, base, info, overlay)
        compiled_pin = digest(module)

        def inputs_unchanged():
            require(checked_base() == base and inspect(args.project) == info and changes(args.overlay, info) == overlay
                    and digest(module) == compiled_pin, "update inputs changed")

        inputs_unchanged()
        signed = not args.compile_only
        if signed:
            candidate = issue(args, compiler, module, base)
            inputs_unchanged()
            candidate.rename(folder / "candidate")
        data = result(args, folder, base, signed)
        require(data["overlay"] == overlay and data["modulePin"] == compiled_pin and checked_base() == base,
                "input changed during publication")
        application.save(folder / "update.json", data)
        update_pin = digest(folder / "update.json")
    return dict(ok=True, signed=signed, project=data["project"], profile=data["profile"], version=args.version,
                pin=update_pin, module=data["module"], modulePin=data["modulePin"],
                manifestPin=data["candidate"]["manifest.json"] if signed else None)


if __name__ == "__main__":
    try:
        print(json.dumps(run(sys.argv[1:])))
    except (OSError, ValueError, KeyError, TypeError, AttributeError, RuntimeError, subprocess.SubprocessError) as error:
        print(json.dumps(dict(ok=False, error=str(error))), file=sys.stderr)
        sys.exit(2)
