"""PLTYPE-03. Compare the authoring CLI before/after ILLink, with no game-specific linker roots."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
from zipfile import ZipFile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from probe import _environment, LIBRARIES
from run import ROOT, GAMES, digest, package, require, save, verify
from scene_client import SOURCES, TEMPLATE


# Same isolated ILLink experiment as tests/play/types/measurement.
LINKER = "134764dcc75bf66ab8e69ac8326eeb580df4ed6ac149a997db5e94bf38c38e45"
HISTORICAL = {
    "Program.cs": "f70adbb99c259b60ab51ee27ec7263723ec5704c12bd0b66faa36aa9853bf58d",
    "ProjectScene.cs": "ea8e55f4bc3d4e665c29e0338c90624f6cd875eae405b604f707911ce13a5332",
    "SceneClient.csproj": "b15b1b811c8ccd4cfff2729d934d83687f8b34154ebb26e8ef538205e62bb258",
}


def measure(args):
    dotnet, build, tools = (x.resolve(strict=True) for x in (args.dotnet, args.pack, args.linker))
    template = (args.baseline_template or TEMPLATE).resolve(strict=True)
    runtime = dotnet.parent / "shared/Microsoft.NETCore.App/10.0.16"
    require(runtime.is_dir() and digest(tools) == LINKER, "expected ILLink and .NET runtime 10.0.16")
    info = verify(build, "pack", args.pin)
    game = info["namespace"]
    key = game + ":" + GAMES[game]["scene"]
    out = args.out.resolve()
    require(not any(out.is_relative_to(path) for path in (ROOT, build, dotnet.parent, template)), "output overlap")
    out.mkdir(parents=True)
    env = _environment(dotnet, out)
    commands = []

    def execute(label, *params, expected=0):
        cmd = [str(x) for x in (dotnet, *params)]
        proc = subprocess.run(cmd, capture_output=True, cwd=out, env=env, timeout=300)
        (out / (label + ".log")).write_bytes(proc.stdout)
        (out / (label + ".err")).write_bytes(proc.stderr)
        commands.append(dict(label=label, args=cmd, code=proc.returncode))
        save(out / "commands.json", commands)
        require(proc.returncode == expected, f"{label} returned {proc.returncode}, see {out}")
        return proc.stdout.decode("utf-8")

    save(out / "global.json", {"sdk": {"version": "10.0.405", "rollForward": "disable"}})
    require(execute("version", "--version").strip() == "10.0.405", "unexpected compiler")
    src = out / "template"
    src.mkdir()
    for name in SOURCES:
        shutil.copyfile(template / name, src / name)
    inputs = {name: digest(src / name) for name in SOURCES}
    legacy = args.baseline_template is not None
    if legacy:
        require(inputs == HISTORICAL, "historical comparison requires the recorded first template")
    with ZipFile(tools) as package_file:
        for name in package_file.namelist():
            if name.startswith("tools/net/") and not name.endswith("/"):
                package_file.extract(name, out / "linker")
    linker = out / "linker/tools/net/illink.dll"
    before, after = out / "before", out / "after"
    execute("compile", "build", src / "SceneClient.csproj", "--disable-build-servers", "-c", "Release",
            "-p:TypeBin=" + str(build / "bin"), "-p:Profile=pack", "--artifacts-path", out / "artifacts",
            "--output", before, "-p:UseSharedCompilation=false")
    for name in LIBRARIES:
        file = name + ".dll"
        require(digest(before / file) == digest(build / "bin" / file), "unexpected " + file)
    log = execute("link", linker, "-d", before, "-d", runtime, "--action", "skip", "--trim-mode", "skip",
                  "--action", "link", "Game.Types", "--skip-unresolved", "false", "--deterministic",
                  "-out", after, "-a", before / "SceneClient.dll", "all", "--action", "copy", "SceneClient",
                  "--action", "link", "Nova.Assets", "--action", "link", "Game.Factory",
                  "--action", "link", "Nova.SceneAssets")
    for file in ("SceneClient.deps.json", "SceneClient.runtimeconfig.json", "Nova.Language.dll", "Nova.Scene.dll"):
        shutil.copyfile(before / file, after / file)
    require(("IL2075" in log) == legacy, "unexpected getter/field trimming analysis")
    if not legacy:
        require("IL2026" not in log, "reflection-based JSON serialization reached the linked client")
    project = shutil.copytree(build / "project", out / "inputs")
    cases = {folder.name: package(project, out / "packages" / folder.name,
                                   folder / "Game.Factory.dll", info["digest"]) for folder in (before, after)}
    require(project.resolve() == out / "inputs", "unexpected source path")
    project.rename(out / "archived-inputs")
    report = dict(input=info, source=inputs, linker=LINKER, historical=legacy,
                  warnings=[line for line in log.splitlines() if "warning" in line])
    for folder in (before, after):
        request = cases[folder.name]
        broken = legacy and game == "starport" and folder == after
        output = execute(folder.name, folder / "SceneClient.dll", "--key", key, "--delivery", request["pack"],
                         "--pin", request["pin"], "--build-id", request["buildId"], expected=2 if broken else 0)
        result = json.loads(output)
        if broken:
            require(not result["ok"] and result["message"] == "Unreadable member Width",
                    "expected the original missing getter")
        else:
            require(result["ok"] and result["revision"] == request["pin"] and result["catalog"] == info["digest"],
                    "inconsistent scene revision")
            if folder == after:
                require(result["items"] == report["before"]["result"]["items"], "loaded fields changed after link")
        report[folder.name] = dict(request=request, result=result, assemblies={
            f.name: dict(bytes=f.stat().st_size, sha256=digest(f)) for f in sorted(folder.glob("*.dll"))})
    require(verify(build, "pack", args.pin) == info, "input changed")
    save(out / "report.json", report)
    return dict(game=game, historical=legacy, loaded=report["after"]["result"]["ok"], report=str(out / "report.json"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for option in ("dotnet", "pack", "linker", "out"):
        parser.add_argument("--" + option, type=Path, required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--baseline-template", type=Path,
                        help="Only to reproduce the original reflection-based build and its expected failure")
    print(json.dumps(measure(parser.parse_args())))
