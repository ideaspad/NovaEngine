"""PLVIEW-04. Starfall CPU presentation, two managed profiles and cold replays."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(ROOT / "tools/binding_generator"))
try:
    from project_build import TARGET_SDK, _environment
finally:
    del sys.path[0]


def check(ok, reason):
    if not ok:
        raise ValueError(reason)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def files(root):
    return {p.relative_to(root).as_posix(): digest(p) for p in sorted(root.rglob("*")) if p.is_file()}


def save(path, data):
    path.write_bytes((json.dumps(data, indent=2, ensure_ascii=False, allow_nan=False) + "\n").encode())


def flight_result(path):
    """Compare every input, frame, effect and command digest across both kinds of content."""
    rows = [json.loads(line) for line in path.read_bytes().splitlines()]
    identity = {key: rows[0]["state"][key] for key in ("session", "revision", "thread")}
    bursts = []
    for i, row in enumerate(rows, 1):
        state, accepted, step = row["state"], row["accepted"], row["Last"]
        check(all(state.pop(k) == v for k, v in identity.items()) and
              accepted.pop("Session") == identity["session"], f"session changed at {i}")
        check(i == row["frames"] == state["frame"] == accepted["Frame"] and
              state["screen"] == accepted["Screen"] and state["generation"] == accepted["Generation"] and
              state["instance"] == accepted["Instance"] and not state["droppedInput"], f"frame mismatch at {i}")
        queued = [int(r["serial"]) for r in row["receipts"] if r["result"] == "Queued"]
        check(queued == ([step["EventId"]] if step["Requested"] else []), f"unmatched event at {i}")
        if queued:
            check(step["Requested"] == step["Accepted"] == row["stars"] == 12 and not step["Dropped"],
                  f"burst mismatch at {i}")
            bursts.append((row["settlement"], state["gems"], i))
    check([(stage, gems) for stage, gems, _ in bursts] == [("immediate", 8), ("delayed", 7)],
          "unexpected settlement result")
    return dict(**identity, frames=len(rows), bursts=bursts, raw=digest(path),
                comparable=sha256(json.dumps(rows, sort_keys=True).encode()).hexdigest())


def stage_flight(types, source, info, src, run, runtime_pin):
    profile = info["profile"]
    runtime = types / "RuntimeSDK"
    presentation = types / "presentation" / source.name
    session_pin = json.loads(source.with_suffix(".json").read_bytes())["pin"]
    libraries_pin = json.loads(presentation.with_suffix(".json").read_bytes())["librariesPin"]
    check(digest(runtime / "runtime-sdk.json") == runtime_pin, "runtime SDK mismatch")
    sdk = json.loads((runtime / "runtime-sdk.json").read_bytes())
    check(digest(runtime / "runtime.py") == sdk["files"]["runtime.py"], "runtime checker mismatch")
    checked = json.loads(run(profile + "-check", sys.executable, "-I", "-B", "-S", "-X", "utf8",
                             runtime / "runtime.py", "--runtime-pin", runtime_pin, "check",
                             "--session", source, "--pin", session_pin, "--libraries", presentation,
                             "--libraries-pin", libraries_pin))
    check(checked["profile"] == profile and checked["sessionPin"] == session_pin and
          checked["digest"] == info["digest"], "presentation does not match the scene")
    effects = "Nova.Effects.dll"
    shutil.copyfile(presentation / effects, src / "lib" / effects)
    check(digest(src / "lib" / effects) == checked["files"][effects], "effect assembly changed")
    scene = "Authoring/SceneClient/ProjectScene.cs"
    flight = src / "Flight"
    flight.mkdir()
    shutil.copyfile(runtime / scene, flight / "ProjectScene.cs")
    check(digest(flight / "ProjectScene.cs") == sdk["files"][scene], "scene loader changed")
    for path in (HERE / "FlightTrial.cs", ROOT / "tests/play/edit/desktop/flight/HangarArt.cs",
                 *(ROOT / "tests/play/loop/flight").glob("*.cs")):
        shutil.copyfile(path, flight / path.name)
    return dict(runtime=runtime_pin, libraries=libraries_pin, revision=info.get("contentRevision"),
                build=info.get("buildId"))


def libraries(types, profile, src, run, runtime_pin):
    """Stage either S2 type outputs or S3 scene clients with their own effects assembly."""
    source = types / (profile + "-Starfall")
    session = runtime_pin is not None
    meta = source / ("session.json" if session else "build.json")
    info = json.loads(meta.read_bytes())
    check(info["namespace"] == "starfall" and info["profile"] == profile, "wrong Starfall profile")
    folder = "client" if session else "bin"
    lib = src / "lib"
    lib.mkdir()
    names = ["Nova.Assets.dll", "Game.Types.dll", "Nova.Language.dll", "Nova.Scene.dll"]
    if session:
        names.extend(("Game.Factory.dll", "Nova.SceneAssets.dll"))
    for name in names:
        pin = info["files"][folder][name] if session else info["files"][folder + "/" + name]
        shutil.copyfile(source / folder / name, lib / name)
        check(digest(lib / name) == pin, f"{profile} input mismatch: {name}")
    flight = stage_flight(types, source, info, src, run, runtime_pin) if session else None
    return dict(receipt=digest(meta), sdk=info["installPin" if session else "sdkPin"],
                types=info["digest"], flight=flight, binaries=files(lib))


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--candidate", type=Path, help="S3 scene clients and presentation libraries")
    mode.add_argument("--types", type=Path, help="S2 types only, without FlightLoop")
    parser.add_argument("--runtime-pin", help="SHA-256 provided by the S3 installation command")
    for name in ("dotnet", "native", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    args = parser.parse_args()
    if (args.candidate is None) != (args.runtime_pin is None):
        parser.error("use --candidate with --runtime-pin or --types alone")
    types, dotnet, native = (p.resolve(strict=True) for p in (args.candidate or args.types, args.dotnet, args.native))
    dll = native / "bin/NovaEffects.dll" if native.is_dir() else native
    out = args.out.resolve()
    if out.exists() or any(out.is_relative_to(p) for p in (ROOT, types, dotnet.parent, native if native.is_dir()
                                                          else native.parent)):
        parser.error("expected fresh external output, separate from inputs")
    out.mkdir(parents=True)
    env = _environment(out, dotnet)

    def run(label, *args, cwd=out, execute=False):
        command = list(map(str, args))
        log = out / (label + ".log")
        result = subprocess.run(command, cwd=cwd, env=dict(env, PATH="") if execute else env,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=180)
        log.write_bytes(result.stdout)
        with (out / "commands.jsonl").open("a", encoding="utf-8") as stream:
            print(json.dumps(dict(argv=command, cwd=str(cwd), exit=result.returncode, log=log.name)), file=stream)
        check(result.returncode == 0, f"see {log}")
        return result.stdout.decode("utf-8-sig").strip()

    if args.candidate:
        run("verify", sys.executable, "-I", "-B", "-S", "-X", "utf8", ROOT / "sdk/packaging/runtime/install.py",
            "--verify", types / "RuntimeSDK", "--pin", args.runtime_pin)
    save(out / "global.json", dict(sdk=dict(version=TARGET_SDK, rollForward="disable")))
    check(run("dotnet", dotnet, "--version") == TARGET_SDK, "wrong .NET SDK")
    config = out / "NuGet.Config"
    config.write_bytes(b"<configuration><packageSources><clear/></packageSources></configuration>")
    inputs, results, traces = {}, {}, {}
    for profile in ("preview", "pack"):
        work = out / profile
        src, app = work / "src", work / "app"
        src.mkdir(parents=True)
        info = libraries(types, profile, src, run, args.runtime_pin)
        if not info["flight"]:
            run(profile + "-install", sys.executable, "-I", "-B", "-S", "-X", "utf8",
                ROOT / "sdk/presentation/vfx/install.py", "--prefix", work / "sdk")
            shutil.copytree(work / "sdk/share/NovaEffects", src / "effects")
        for name in ("Feedback.csproj", "BadgeFeedback.cs", "Program.cs"):
            shutil.copyfile(HERE / name, src / name)
        shutil.copytree(ROOT / "games/Starfall/Scripts", src / "Starfall")
        inputs[profile] = dict(**info, sources=files(src))
        run(profile + "-build", dotnet, "build", src / "Feedback.csproj", "-c", "Release",
            "--disable-build-servers", "--output", app, "--configfile", config, "-m:1",
            f"-p:Profile={profile}", "-p:UseSharedCompilation=false", "-p:NuGetAudit=false",
            "-p:ImportDirectoryBuildProps=false",
            "-p:ImportDirectoryBuildTargets=false", "-p:ImportDirectoryPackagesProps=false")
        shutil.copyfile(dll, app / "NovaEffects.dll")
        if info["flight"]:
            live = types / (profile + "-Starfall")
            shutil.copytree(live / ("project" if profile == "preview" else "delivery"), app / "content")
            if profile == "pack":
                check(set(files(app / "content")) == {"catalog.json", "startup.pack"}, "unexpected packed input")
        before = files(app)
        check(before["NovaEffects.dll"] == digest(dll) and
              all(before[name] == pin for name, pin in info["binaries"].items()), "deployment mismatch")
        def exercise(label):
            command = [dotnet, "Feedback.dll", profile]
            if info["flight"]:
                command.append(out / (label + "-flight.jsonl"))
                if profile == "pack":
                    command.extend((info["flight"]["revision"], info["flight"]["build"]))
            return json.loads(run(label, *command, cwd=app, execute=True))

        observed = exercise(profile)
        check(observed == exercise(profile + "-repeat"), "cold restart")
        check(observed["profile"] == profile and before == files(app), "changed profile or deployment")
        check(observed["managed"] == ("Nova.Effects" if info["flight"] else "Feedback"), "wrong adapter")
        if info["flight"]:
            for label in (profile, profile + "-repeat"):
                traces[label] = flight_result(out / (label + "-flight.jsonl"))
        results[profile] = observed
    for key in ("sdk", "types"):
        check(inputs["preview"][key] == inputs["pack"][key], f"different {key}")
    check(results["preview"]["trace"] == results["pack"]["trace"], "profiles disagree")
    if traces:
        check(len(traces) == 4 and len({r["comparable"] for r in traces.values()}) == 1,
              "a flight frame changed between profiles or cold launches")
        check(inputs["preview"]["flight"]["runtime"] == inputs["pack"]["flight"]["runtime"], "mixed runtime")
        for profile in ("preview", "pack"):
            check(traces[profile]["revision"] == traces[profile + "-repeat"]["revision"], "changed content")
        check(traces["pack"]["revision"] == inputs["pack"]["flight"]["revision"], "wrong packed revision")
    summary = out / "summary.json"
    save(summary, dict(task="PLVIEW-04", scope="CPU", dotnet=TARGET_SDK, native=digest(dll), inputs=inputs,
                       results=results, flights=traces, runner=digest(Path(__file__)),
                       commands=digest(out / "commands.jsonl")))
    print("PLVIEW-04 Starfall CPU", digest(summary))


if __name__ == "__main__":
    main()
