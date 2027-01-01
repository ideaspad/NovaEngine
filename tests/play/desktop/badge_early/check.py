"""Build the current game against retained, pinned desktop libraries and run CPU-only flights."""
import argparse
import json
import os
from pathlib import Path
import shutil
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
GAME = ROOT / "games/Starfall"
OVERLAY = ROOT / "games/updates/Starfall/B"
sys.path[:0] = [str(ROOT / "tests/play/flow/badge"), str(HERE)]
try:
    from run import TARGET_SDK, digest, execute, files, require, write
    from early_proof import routes, verify
finally:
    del sys.path[:2]


def pinned(path, pin):
    require(digest(path) == pin, "changed reference " + str(path))
    return json.loads(path.read_bytes())


def inputs(public, pin, profile):
    cfg = pinned(public, pin)
    row = pinned(public.parent / "matrix.json", cfg["matrixPin"])["Starfall"][profile]
    receipt = pinned(Path(cfg["receipt"]), cfg["receiptPin"])
    package, = [entry["package"] for entry in receipt["entries"]
                if (entry["package"]["name"], entry["package"]["profile"]) == ("Starfall", profile)]
    app = Path(row["app"]).resolve(strict=True)
    manifest = pinned(app / "business/manifest.json", package["manifestPin"])
    baseline = manifest["baseline"]
    require(package["manifestPin"] == row["aManifestPin"] and baseline["application"] == "starfall"
            and baseline["profile"] == profile, "different app or profile")
    table = baseline["files"]
    config = pinned(app / "application.json", table["application.json"])
    content = "delivery" if profile == "pack" else "project"
    require(config["profile"] == profile and config["content"] == content
            and files(app / content) == {k.removeprefix(content + "/"): v for k, v in table.items()
                                       if k.startswith(content + "/")}, "wrong scene inputs")
    libs = {k: v for k, v in table.items() if k.endswith(".dll") and "/" not in k and k != "NovaSurface.dll"}
    require("NovaEffects.dll" in libs and "Nova.Desktop.dll" in libs, "incomplete CPU library set")
    return app, libs, row["aManifestPin"]


def instrument(name, raw):
    if name == "Business.csproj":
        # The stand-alone executable needs the host's managed libraries in its deps file.
        return raw.replace(b"<Private>false</Private>", b"<Private>true</Private>")
    if name == "BadgeAccount.cs":
        sites = (("stream.Flush(flushToDisk: true);", "Early.Writing(temp, bytes); ", " Early.Flushed(temp);"),
                 ("File.Move(temp, target, overwrite: true);", "", " Early.Moved(temp, target);"))
    elif name == "BadgePanel.cs":
        sites = (("preparations[slot] = Task.Run(() => store.PrepareClaim(gems));", "Early.Queued(gems); ", ""),)
    else:
        return raw
    for key, before, after in sites:
        require(raw.count(key.encode()) == 1, "review instrumentation: " + key)
        raw = raw.replace(key.encode(), (before + key + after).encode())
    return raw


def sources(version):
    items = {Path("Application/Business.csproj"): GAME / "Application/Business.csproj"}
    for folder in ("Scripts", "Application/Badge", "Application/Game"):
        for source in (GAME, OVERLAY) if version == "B" else (GAME,):
            for path in (source / folder).rglob("*.cs"):
                items[path.relative_to(source)] = path
    items[Path("Application/Game/Early.cs")] = HERE / "Early.cs"
    return items


def build(out, net, profile, version, app, libs):
    dest = out / (profile + "-" + version)
    src, bin_dir = dest / "src", dest / "app"
    for rel, path in sources(version).items():
        target = src / rel
        target.parent.mkdir(exist_ok=True, parents=True)
        target.write_bytes(instrument(path.name, path.read_bytes()))
    lib = dest / "lib"
    lib.mkdir()
    for name, pin in libs.items():
        shutil.copyfile(app / name, lib / name)
        require(digest(lib / name) == pin, "wrong library")
    execute(out, dest.name + "-build", net, net, "build", src / "Application/Business.csproj",
            "-c", "Release", "--output", bin_dir, "--artifacts-path", dest / "obj",
            "--configfile", out / "NuGet.Config", "-m:1", "--disable-build-servers",
            "-p:UseSharedCompilation=false", "-p:ImportDirectoryBuildProps=false", "-p:NuGetAudit=false",
            "-p:ImportDirectoryBuildTargets=false", "-p:ImportDirectoryPackagesProps=false", "-p:UseAppHost=false",
            "-p:OutputType=Exe", "-p:RuntimeFrameworkVersion=10.0.16", "-p:RollForward=Disable",
            "-p:HostBin=" + str(lib), "-p:TypeBin=" + str(lib), "-p:Presentation=" + str(lib),
            "-p:Profile=" + profile)
    for name in libs:
        shutil.copyfile(lib / name, bin_dir / name)
    for mode, route in routes(profile, version).items():
        execute(out, dest.name + "-" + mode, net, net, bin_dir / "Game.Business.dll",
                mode, dest / "cases" / mode, app, route)


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--public", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--out", type=Path, required=True)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--dotnet", type=Path)
    group.add_argument("--verify")
    args = parser.parse_args()
    out, public = args.out.resolve(), args.public.resolve()
    report = out / "summary.json"
    refs = {p: inputs(public, args.pin, p) for p in ("pack", "preview")}
    if args.dotnet:
        net = args.dotnet.resolve(strict=True)
        require(os.name == "nt" and not out.exists() and not any(out.is_relative_to(path)
                for path in (ROOT, net.parent, public.parent, *(r[0] for r in refs.values()))), "fresh external output")
        out.mkdir(parents=True)
        write(out / "global.json", dict(sdk=dict(version=TARGET_SDK, rollForward="disable")))
        (out / "NuGet.Config").write_bytes(b"<configuration><packageSources><clear/></packageSources></configuration>")
        require(execute(out, "version", net, net, "--version") == TARGET_SDK, "wrong SDK")
    else:
        pinned(report, args.verify)
    records = {}
    for profile, (app, libs, manifest) in refs.items():
        for version in ("B", "A"):
            if args.dotnet:
                build(out, net, profile, version, app, libs)
            name = profile + "-" + version
            dest = out / name
            src = sources(version)
            require(files(dest / "lib") == libs and all(digest(dest / "app" / k) == v for k, v in libs.items()),
                    "changed CPU library")
            for rel, path in src.items():
                require((dest / "src" / rel).read_bytes() == instrument(path.name, path.read_bytes()),
                        "different source " + str(rel))
            cases = {}
            for mode, route in routes(profile, version).items():
                raw = json.loads((out / (name + "-" + mode + ".log")).read_bytes())
                cases[mode] = verify(raw, dest / "cases" / mode, mode, route, version)
            records[name] = dict(cases=cases, manifest=manifest, app=files(dest / "app"),
                                 sources={p.as_posix(): digest(v) for p, v in src.items()},
                                 compiled=files(dest / "src"), saves=files(dest / "cases"))
    result = dict(cpuOnly=True, publicPin=args.pin, records=records, commands=digest(out / "commands.jsonl"),
                  logs={p.name: digest(p) for p in sorted(out.glob("*.log"))},
                  driver={name: digest(HERE / name) for name in ("check.py", "early_proof.py")})
    if args.dotnet:
        write(report, result)
    else:
        require(result == json.loads(report.read_bytes()), "changed flight evidence")
    print(json.dumps(dict(pin=digest(report), cases=sum(len(r["cases"]) for r in records.values()))))


if __name__ == "__main__":
    main()
