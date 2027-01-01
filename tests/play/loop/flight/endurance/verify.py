"""Replay desktop timing samples against two isolated Starfall CPU consumers."""

import argparse
from pathlib import Path
import runpy
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from run import PROBE, ROOT, command, digest, inputs, load, require, save


def code():
    paths = [HERE / "Endurance.csproj", Path(__file__).resolve(),
             ROOT / "tests/play/view/surface/host/Viewport.cs", ROOT / "engine/asset/preview/SourceStore.cs"]
    return {**inputs(), **{path.relative_to(ROOT).as_posix(): digest(path) for path in paths}}


def timing(root):
    gaps, sources = [], {}
    for profile in ("preview", "pack"):
        work = root / f"flight-Starfall-{profile}"
        receipt = load(work / "result.json")
        require(receipt["ok"] and receipt["game"] == "Starfall" and receipt["profile"] == profile,
                "expected paired Starfall desktop recordings")
        pin = receipt["files"]["client/observed.json"]
        frames = load(work / "client/observed.json", pin)["frames"]
        require(len(frames) > 1 and all(f["receipt"]["presented"] == 1 for f in frames), "missing observations")
        samples = [b["observed"] - a["observed"] for a, b in zip(frames, frames[1:])]
        require(min(samples) > 0 and len(set(samples)) > 1, "expected increasing irregular timestamps")
        gaps.extend(samples)
        sources[profile] = dict(pin=pin, count=len(samples), start=frames[0]["observed"], end=frames[-1]["observed"])
    return dict(gaps=gaps, sources=sources, minNs=min(gaps), maxNs=max(gaps))


def exercise(opts, sdk, helper, profile):
    out = opts.out / profile
    out.mkdir()
    (out / "offline").mkdir()
    env = helper["_environment"](opts.dotnet, out)
    client = opts.candidate / f"{profile}-Starfall" / "client"
    libraries = {f"{name}.dll": digest(client / f"{name}.dll") for name in helper["LIBRARIES"]}
    for name in ("Nova.Scene.dll", "Nova.Language.dll"):
        require(libraries[name] == sdk["files"][f"Authoring/ProjectSDK/{name}"], f"mismatched {name}")
    entry = "Authoring/SceneClient/ProjectScene.cs"
    loader = opts.candidate / "RuntimeSDK" / entry
    require(digest(loader) == sdk["files"][entry], "unexpected scene loader")
    version = command([opts.dotnet, "--version"], out, env, "version")
    require(version.startswith("10."), "expected .NET SDK 10")
    command([opts.dotnet, "build", HERE / "Endurance.csproj", "-c", "Release", "-m:1",
             "--disable-build-servers", "--artifacts-path", out / "build", "--output", out / "app",
             "-p:UseSharedCompilation=false", "-p:NuGetAudit=false", "--source", out / "offline",
             "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
             f"-p:Client={client}", f"-p:SceneClient={loader}", f"-p:Profile={profile}"], out, env, "compile")
    for name, pin in libraries.items():
        require(digest(out / "app" / name) == pin, f"mixed assemblies: {name}")
    command([opts.dotnet, out / "app/Endurance.dll", opts.cases, profile, opts.out / "elapsed.json", opts.runs],
            out, env, "execute")
    result = load(out / "result.json")
    require(result["ok"] and result["homeCount"] == opts.runs, "incomplete endurance run")
    return dict(dotnet=version, libraries=libraries, samples=digest(out / "samples.jsonl"), result=result)


def main():
    args = argparse.ArgumentParser(description=__doc__)
    for name in ("cases", "candidate", "observations", "dotnet", "out"):
        args.add_argument("--" + name, type=lambda value: Path(value).resolve(), required=True)
    for name in ("cases-pin", "runtime-pin"):
        args.add_argument("--" + name, required=True)
    args.add_argument("--runs", type=int, default=512)
    opts = args.parse_args()
    require(opts.runs >= 32, "use at least 32 round trips to cross the history limit")
    require(all(not opts.out.is_relative_to(p) for p in
                (ROOT, opts.cases, opts.candidate, opts.observations, opts.dotnet.parent)),
            "use a new isolated output directory")
    cases = load(opts.cases / "result.json", opts.cases_pin)
    require(cases["ok"] and cases["transactions"] == 22, "expected the S2 Hangar stages")
    sdk = load(opts.candidate / "RuntimeSDK/runtime-sdk.json", opts.runtime_pin)
    require(sdk["files"]["Authoring/ProjectSDK/share/NovaAssets/SourceStore.cs"] ==
            digest(ROOT / "engine/asset/preview/SourceStore.cs"), "stale asset preview reader")
    opts.out.mkdir(parents=True)
    stamps = code()
    save(opts.out / "inputs.json", dict(argv=sys.orig_argv, code=stamps, sdk=opts.runtime_pin, cases=opts.cases_pin))
    save(opts.out / "elapsed.json", timing(opts.observations))
    helper = runpy.run_path(str(PROBE))
    profiles = {key: exercise(opts, sdk, helper, key) for key in ("preview", "pack")}
    ignored = {"seconds", "allocated", "managedMin", "managedMax", "managedFirst", "managedEnd"}
    a, b = [row["result"] for row in profiles.values()]
    require(all(a[k] == b[k] for k in a.keys() - ignored), "preview and delivery diverged")
    require(code() == stamps, "source changed during verification")
    result = dict(ok=True, mode="CPU", presented=False, profiles=profiles,
                  trace=digest(opts.out / "preview/trace.json"), inputs=digest(opts.out / "inputs.json"),
                  elapsed=digest(opts.out / "elapsed.json"))
    save(opts.out / "result.json", result)
    print(f"Both profiles passed {a['homeCount']} round trips, {a['outcomes']} battles, "
          f"{a['frames']} frames and {a['compared']} original frame comparisons per profile.")


if __name__ == "__main__":
    main()
