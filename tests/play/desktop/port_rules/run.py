"""Run both Starport rule versions against a sealed preview and player installation on CPU."""
from __future__ import annotations

import argparse
from pathlib import Path
import shutil
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
BASE = ROOT / "games/Starport"
UPDATE = ROOT / "games/updates/Starport/B"
sys.path[:0] = [str(ROOT / "sdk/packaging/application/build"), str(ROOT / "tools/binding_generator")]
from application import Compiler, MODULE, command, digest, read, require, save


def inventory(directory):
    return {p.relative_to(directory).as_posix(): digest(p) for p in sorted(directory.rglob("*")) if p.is_file()}


def exercise(dotnet, work, app, build, pin, profile, source=BASE):
    receipt = read(build, pin)
    require(receipt["project"] == "starport" and receipt["business"] == "A"
            and receipt["profile"] == profile and inventory(app) == receipt["files"], "wrong installation")
    # Verify even those originals that will be replaced by the B overlay.
    for key, expected in receipt["inputs"].items():
        original = source / key
        require(original.is_file() and digest(original) == expected, f"changed A input: {key}")
    work.mkdir()
    compiler = Compiler(work, dotnet)
    require(receipt["dotnetSdk"] == compiler.version, "different .NET SDK")
    overlay = inventory(UPDATE)
    require(overlay and overlay.keys() <= set(receipt["sources"]), "unexpected B sources")
    sources = work / "game"
    for key in [*receipt["sources"], "Application/Business.csproj"]:
        dst = sources / key
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(UPDATE / key if key in overlay else source / key, dst)
        require(digest(dst) == overlay.get(key, receipt["inputs"][key]), "source changed while copying")

    libraries = [f"-p:{name}={app}" for name in ("TypeBin", "Presentation", "HostBin")]
    module = compiler.compile("module", sources / "Application/Business.csproj", *libraries,
                              "-p:NovaProject=starport", "-p:NovaHostPin=" + receipt["hostPin"],
                              profile=profile, expected=receipt["sources"]) / MODULE
    require(digest(module) != receipt["modulePin"], "business did not change")
    for name in ("Program.cs", "PortRules.csproj"):
        shutil.copyfile(HERE / name, work / name)
    exe = compiler.compile("runner", work / "PortRules.csproj", *libraries, profile=profile)
    for lib in app.glob("*.dll"):
        if (exe / lib.name).exists():
            require(digest(exe / lib.name) == receipt["files"][lib.name], "runner contains a different library")
    report = {"buildPin": pin, "inputs": inventory(sources), "modules": {}, "results": {}}
    for variant, path in (("A", app / "business" / MODULE), ("B", module)):
        report["modules"][variant] = digest(path)
        report["results"][variant] = command("Starport " + variant, [
            dotnet, exe / "PortRules.dll", app, path, variant], cwd=exe, env=compiler.env)
    require(inventory(app) == receipt["files"] and inventory(UPDATE) == overlay, "input changed during run")
    save(work / "result.json", report)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dotnet", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--source", type=Path, default=BASE,
                        help="original Starport source root, e.g. the sealed work/game (default: games/Starport)")
    for profile in ("preview", "pack"):
        parser.add_argument("--" + profile, required=True, nargs=3, metavar=("INSTALL", "BUILD_JSON", "BUILD_PIN"))
    args = parser.parse_args()
    dotnet, out = args.dotnet.resolve(strict=True), args.out.resolve()
    source = args.source.resolve(strict=True)
    profiles = {"preview": args.preview, "pack": args.pack}
    inputs = [ROOT, source, dotnet.parent, *(Path(app).resolve() for app, _, _ in profiles.values()),
              *(Path(build).resolve().parent for _, build, _ in profiles.values())]
    require(not out.exists() and all(not out.is_relative_to(p) for p in inputs), "use a new external output path")
    out.mkdir(parents=True)
    reports = {profile: exercise(dotnet, out / profile, Path(app).resolve(strict=True), Path(build), pin, profile,
                                 source=source)
               for profile, (app, build, pin) in profiles.items()}
    require(reports["preview"]["results"] == reports["pack"]["results"], "profile behavior differs")
    save(out / "result.json", reports)
    print(f"Passed both profiles. SHA-256 {digest(out / 'result.json')}")


if __name__ == "__main__":
    main()
