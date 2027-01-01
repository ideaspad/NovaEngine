"""Build isolated, single-game Windows S3 consumers from one pinned runtime SDK."""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
VIEW, PLAY, ROOT = HERE.parent, HERE.parents[1], HERE.parents[3]
S2 = PLAY / "edit/desktop"
sys.path.insert(0, str(S2))
sys.path.insert(0, str(VIEW / "starport"))
from prepare import collect_art, digest, inventory, require, save, _environment, _version
from stage import stage

CASES = {
    "Starfall": ("Flight", "Select"),
    "Starport": ("Port", "Select", "List", "Text"),
}
NATIVE = ("LiveDirect", "NovaEffects", "NovaUiBinding", "NovaGlyphs")


def session(base, game, profile, pin):
    label = profile + "-" + game
    source = base / label
    shown = base / "presentation" / label
    tag = json.loads((base / (label + ".json")).read_bytes())
    live = json.loads((source / "session.json").read_bytes())
    pub = json.loads((shown / "presentation.json").read_bytes())
    require(digest(source / "session.json") == tag["pin"] == pub["sessionPin"], "session changed")
    require(pub["runtimePin"] == pin and pub["schema"] == "nova.presentation.v1", "wrong presentation")
    require(tag["installPin"] == live["installPin"] == digest(base / "RuntimeSDK/Authoring/authoring.json"),
            "wrong authoring kit")
    require(pub["namespace"] == tag["namespace"] == live["namespace"] == game.lower() and
            pub["profile"] == tag["profile"] == live["profile"] == profile and
            pub["digest"] == tag["digest"] == live["digest"], "different project or profile")
    files = inventory(source / "client")
    require(files == live["files"]["client"] and files["Nova.Scene.dll"] == pub["scenePin"] and
            files["Nova.Assets.dll"] == pub["assetsPin"], "wrong client")
    require(set(pub["files"]) == {"Nova.Ui.dll", "Nova.Effects.dll", "Nova.Composition.dll"} and
            inventory(shown) == dict(pub["files"], **{"presentation.json": digest(shown / "presentation.json")}),
            "presentation changed")
    return tag, {k: v for k, v in files.items() if k.endswith(".dll")} | pub["files"]


def sources(work, case, game):
    files = [HERE / "Play.csproj", HERE / "Program.cs", S2 / "host/Surface.Native.cs",
             *sorted((VIEW / "surface/host").glob("*.cs"))]
    if case == "Flight":
        files += [*sorted((PLAY / "loop/flight").glob("*.cs")), VIEW / "feedback/BadgeFeedback.cs"]
        files += [ROOT / "games/Starfall/Scripts" / (name + ".cs") for name in ("Game", "Flight", "Hud", "Simulation")]
    if case in ("Flight", "Select") and game == "Starfall":
        files += [S2 / "flight/HangarArt.cs"]
    if case == "Port":
        files += stage(work / "port", ui_source=False)
    if case == "Select":
        files += [PLAY / "session/preview/SourcePreview.cs", ROOT / "engine/bridges/dev_session/PresentedSource.cs"]
    if case in ("List", "Text"):
        files += [VIEW / case.lower() / (case + "Case.cs")]
    src = work / "src"
    src.mkdir()
    for file in files:
        require(not (src / file.name).exists(), file.name)
        shutil.copyfile(file, src / file.name)
    shutil.copyfile(HERE / (case + ".cs"), src / "Scenario.cs")
    return src


def compile_one(args, game, profile, case):
    name = profile + "-" + game
    base = args.matrix
    info, libraries = session(base, game, profile, args.runtime_pin)
    work = args.out / "compile" / name / case
    target = args.out / game / profile / case
    work.mkdir(parents=True)
    src = sources(work, case, game)
    exe = args.dotnet.resolve(strict=True)
    _version(work, exe, target=True)
    config = work / "NuGet.Config"
    config.write_text("<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf-8")
    cmd = [exe, "publish" if profile == "pack" else "build", src / "Play.csproj", "-c", "Release", "--output", target, "-m:1",
           "--configfile", config, "--disable-build-servers", "-p:UseSharedCompilation=false",
           "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
           "-p:ImportDirectoryPackagesProps=false", "-p:DebugSymbols=false", "-p:DebugType=none",
           "-p:TypeBin=" + str(base / name / "client"), "-p:Presentation=" + str(base / "presentation" / name),
           "-p:Game=" + game, "-p:Profile=" + profile, "-p:Scenario=" + case]
    inputs = inventory(src)
    with (work / "build.log").open("xb") as log:
        step = subprocess.run(cmd, cwd=work, env=_environment(work, exe), stdout=log, stderr=subprocess.STDOUT,
                              timeout=240)
    require(step.returncode == 0, f"See {work / 'build.log'}")
    if profile == "pack":
        require((target / "Play.exe").is_file(), "missing local host")
        (target / "Play.exe").rename(target / (game + ".exe"))
    for filename, pin in libraries.items():
        require(digest(target / filename) == pin, "wrong assembly " + filename)
    use = {"Flight": (1,), "List": (2,), "Text": (2, 3)}.get(case, ())
    for i in (0, *use):
        filename = NATIVE[i] + ".dll"
        shutil.copyfile(args.native[i], target / filename)
        require(digest(target / filename) == args.native_pins[i], "native mismatch " + filename)
    if case == "Flight":
        shutil.copyfile(ROOT / "games/Starfall/Assets/p/drone.png", target / "late.png")
    if case in ("List", "Text"):
        shutil.copyfile(base / name / "project/types.json", target / "types.json")
    require((info, libraries) == session(base, game, profile, args.runtime_pin), "source changed")
    return dict(game=game, case=case, profile=profile, sessionPin=info["pin"], buildPin=info["buildPin"],
                presentationPin=digest(base / "presentation" / name / "presentation.json"),
                sources=inputs, files=inventory(target))


def build(args):
    require(not args.out.exists() and not args.out.is_relative_to(ROOT), "use a new external output")
    sdk = args.matrix / "RuntimeSDK"
    require(digest(sdk / "runtime-sdk.json") == args.runtime_pin, "unexpected runtime installation")
    manifest = json.loads((sdk / "runtime-sdk.json").read_bytes())
    require(inventory(sdk) == {**manifest["files"], "runtime-sdk.json": args.runtime_pin}, "runtime changed")
    for file, pin in zip(args.native, args.native_pins, strict=True):
        require(digest(file) == pin, "wrong native input " + file.name)
    args.out.mkdir(parents=True)
    plan = []
    data = dict(runtimePin=args.runtime_pin, games={})
    for original, (game, cases) in zip(args.originals, CASES.items(), strict=True):
        folder = args.out / game
        art = collect_art(original, folder / "art", game)
        data["games"][game] = dict(config=art, art=inventory(folder / "art"), jobs={})
        for case in cases:
            plan.append((game, "preview", case))
            if case in ("Flight", "Port"):
                plan.append((game, "pack", case))
    with ThreadPoolExecutor(max_workers=3) as pool:
        results = [pool.submit(compile_one, args, *item) for item in plan]
        for future in results:
            job = future.result()
            data["games"][job["game"]]["jobs"][job["profile"] + "/" + job["case"]] = job
    for game, case in (("Starfall", "Flight"), ("Starport", "Port")):
        pair = data["games"][game]["jobs"]
        require(pair["preview/" + case]["sources"] == pair["pack/" + case]["sources"], "different sources")
    save(args.out / "build.json", data)
    return dict(ok=True, pin=digest(args.out / "build.json"), jobs=len(plan), runtimePin=args.runtime_pin)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for key in ("dotnet", "matrix", "out"):
        parser.add_argument("--" + key, type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--originals", nargs=2, type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--native", nargs=4, type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--native-pins", nargs=4, required=True)
    parser.add_argument("--runtime-pin", required=True)
    print(json.dumps(build(parser.parse_args())))
