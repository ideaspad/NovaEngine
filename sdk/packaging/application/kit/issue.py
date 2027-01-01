"""Assemble a Windows application SDK and a reproducible ZIP from approved component pins."""
from __future__ import annotations

import argparse
from pathlib import Path
import shutil
import sys
import tempfile
import zipfile


HERE = Path(__file__).absolute().parent
REPO = HERE.parents[3]
sys.path[:0] = [str(HERE), str(REPO)]
try:
    import verify as v
    from tools.project_builder.nova_builder.platform_windows import expected_framework_files
finally:
    del sys.path[:2]


def check_x64(path):
    """Reject mixed-architecture native inputs before issuing either profile."""
    v.plain(path, False)
    with path.open("rb") as binary:
        header = binary.read(64)
        v.require(len(header) == 64 and header.startswith(b"MZ"), f"not a Windows binary: {path}")
        binary.seek(int.from_bytes(header[60:], "little"))
        v.require(binary.read(6) == b"PE\0\0\x64\x86", f"expected Windows x64: {path}")


def components(native, effects, dotnet):
    """The same application-local .NET 10 selection as the Windows shipping builder."""
    native, effects, dotnet = map(v.location, (native, effects, dotnet))
    inventory = v.inventory(native)
    v.require(inventory.keys() == v.NATIVE, f"unexpected native components: {sorted(inventory.keys() ^ v.NATIVE)}")
    v.require(effects.name == "NovaEffects.dll", "expected NovaEffects.dll")
    for path in (effects, dotnet, *(native / k for k in sorted(inventory))):
        check_x64(path)
    effect_pin = v.digest(effects)
    files = {f"native/{k}": (native / k, value) for k, value in inventory.items()}
    for profile in ("pack", "preview"):
        image = (native / profile / "NovaSurface.dll").read_bytes()
        v.require(all(name in image for name in (b"LiveOpen\0", b"ViewDraw\0", b"ViewBlit\0", b"ViewClose\0"))
                  and all((s in image) == (profile == "preview")
                          for s in (b"ViewImages\0", b"NovaDirectPreview.dll\0", b"OpenWithCapacity")),
                  f"unexpected surface profile: {profile}")
        files[f"native/{profile}/NovaEffects.dll"] = (effects, effect_pin)

    v.require(dotnet.name == "dotnet.exe", "expected path to x64 dotnet.exe")
    framework = f"shared/Microsoft.NETCore.App/{v.FX}"
    root = dotnet.parent
    fx = expected_framework_files(v.inventory(root / framework), development=False)
    for name in ("hostpolicy.dll", "coreclr.dll", "System.Private.CoreLib.dll", "clrjit.dll"):
        v.require(name in fx, f"missing runtime input {name}")
        if name != "System.Private.CoreLib.dll":
            check_x64(root / framework / name)
    for name, value in fx.items():
        files[f"runtime/{framework}/{name}"] = (root / framework / name, value)
    for name in ("LICENSE.txt", "ThirdPartyNotices.txt", f"host/fxr/{v.FX}/hostfxr.dll"):
        path = v.location(root / name)
        if name.endswith(".dll"):
            check_x64(path)
        files[f"runtime/{name}"] = (path, v.digest(path))
    hashes = {k: item[1] for k, item in files.items()}
    inputs = {group: v.group(hashes, group) for group in ("native", "runtime")}
    return dict(ok=True, componentPin=v.pin(v.canonical(inputs)), native=inputs["native"], runtimeFiles=len(fx) + 3), files


def public_files():
    # The host projects glob their directory. An omitted compilation unit could
    # otherwise build successfully and yield a different program in the kit.
    host = REPO / "hosts/windows/application"
    actual = {f"host/{p.relative_to(host).as_posix()}" for d in (host, host / "boot", host / "window")
              for p in d.iterdir() if p.suffix.lower() in {".cs", ".csproj"}}
    expected = {p for p in v.TOOLS if p.startswith("host/") and not p.startswith("host/dev/")}
    v.require(actual == expected, f"review desktop compile inputs: {sorted(actual ^ expected)}")
    for name in sorted(v.TOOLS):
        if name == "README.md":
            source = HERE / "GUIDE.md"
        elif name.startswith("host/dev/"):
            source = REPO / "engine/bridges/dev_session" / Path(name).name
        elif name.startswith("host/"):
            source = REPO / "hosts/windows/application" / name[5:]
        else:
            source = HERE.parent / name
        yield name, v.location(source)


def inputs(args):
    info, files = components(args.native, args.effects, args.dotnet)
    v.require(info["componentPin"] == args.component_pin, "wrong native or runtime component pin")
    for folder, root, manifest, expected, schema in (
            ("NovaSDK", args.windows, "sdk.json", args.windows_pin, "nova.windows.sdk.v1"),
            ("RuntimeSDK", args.runtime, "runtime-sdk.json", args.runtime_pin, "nova.runtime.sdk.v1")):
        hashes = v.inventory(root)
        v.child(root, hashes, manifest, expected, schema)
        files.update({folder + "/" + key: (root / key, value) for key, value in hashes.items()})
    for name in v.NOTICES:
        files["licenses/" + name] = files["NovaSDK/licenses/" + name]
    files.update({name: (source, v.digest(source)) for name, source in public_files()})
    return files


def provenance(args, files):
    """Keep local paths and game identifiers out of the installation and its receipts."""
    checkout = {source.relative_to(REPO).as_posix(): value for source, value in files.values()
                if source.is_relative_to(REPO)}
    for path in (HERE / "issue.py", HERE / "install.py", REPO / "tools/project_builder/nova_builder/platform_windows.py"):
        checkout[path.relative_to(REPO).as_posix()] = v.digest(path)
    return v.canonical(dict(schema="nova.application.inputs.v1", windowsPin=args.windows_pin,
                            runtimePin=args.runtime_pin, componentPin=args.component_pin, dotnetRuntime=v.FX,
                            native={k[7:]: value for k, (_, value) in files.items() if k.startswith("native/")},
                            checkout=checkout))


def archive(root, dest, files):
    with zipfile.ZipFile(dest, "x") as stream:
        for name in sorted(files):
            data = (root / name).read_bytes()
            v.require(v.pin(data) == files[name], f"installed file changed: {name}")
            entry = zipfile.ZipInfo(v.FOLDER + "/" + name, (1980, 1, 1, 0, 0, 0))
            entry.create_system = 3
            entry.external_attr = 0o100644 << 16
            stream.writestr(entry, data, compress_type=zipfile.ZIP_DEFLATED, compresslevel=6)
    with zipfile.ZipFile(dest) as stream:
        v.require(stream.namelist() == [v.FOLDER + "/" + k for k in sorted(files)], "wrong archive entries")
        for name, value in files.items():
            v.require(v.pin(stream.read(v.FOLDER + "/" + name)) == value, f"wrong archive bytes: {name}")
    return dict(file=dest.name, bytes=dest.stat().st_size, pin=v.digest(dest), fileCount=len(files))


def issue(args):
    roots = (REPO, args.windows, args.runtime, args.native, args.effects.parent, args.dotnet.parent)
    out = v.destination(args.out, *roots)
    files = inputs(args)
    sources = provenance(args, files)
    if args.inputs_pin is not None:
        v.require(v.pin(sources) == args.inputs_pin, "different SDK input revision")
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out.parent) as temp:
        release = Path(temp) / "publish"
        stage = release / v.FOLDER
        for name, (source, _) in files.items():
            dest = stage / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, dest)
        manifest = dict(schema=v.SCHEMA, target="win-x64", sourcePin=args.windows_pin,
                        runtimePin=args.runtime_pin, componentPin=args.component_pin,
                        files={name: item[1] for name, item in files.items()})
        contents = v.canonical(manifest)
        (stage / v.MANIFEST).write_bytes(contents)
        report = v.verify(stage, v.pin(contents))
        (release / "inputs.json").write_bytes(sources)
        report["inputsPin"] = v.pin(sources)
        sealed = {**manifest["files"], v.MANIFEST: report["pin"]}
        report["archive"] = archive(stage, release / (v.FOLDER + ".zip"), sealed)
        (release / "issue.json").write_bytes(v.canonical(report))
        v.require(files == inputs(args) and sources == provenance(args, files),
                  "source files changed during SDK assembly")
        v.require(v.destination(args.out, *roots) == out, "output changed")
        release.rename(out)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    modes = parser.add_subparsers(dest="action", required=True)
    for op in ("components", "issue"):
        mode = modes.add_parser(op, allow_abbrev=False)
        for key in ("native", "effects", "dotnet"):
            mode.add_argument("--" + key, type=Path, required=True, action=v.Once)
        if op == "issue":
            mode.add_argument("--inputs-pin", action=v.Once, help="require the same approved inputs.json SHA-256")
            for key in ("windows", "runtime", "out", "windows-pin", "runtime-pin", "component-pin"):
                mode.add_argument("--" + key, type=str if key.endswith("pin") else Path,
                                  required=True, action=v.Once)
    args = parser.parse_args()
    if args.action == "components":
        return components(args.native, args.effects, args.dotnet)[0]
    return issue(args)


if __name__ == "__main__":
    raise SystemExit(v.cli(main))
