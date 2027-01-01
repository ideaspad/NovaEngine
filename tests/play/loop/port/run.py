"""Replay two Starport registrations through the installed Windows GameHost, without a display."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
GAME = ROOT / "games/Starport"
LANGUAGE = "kit/sdk/language/share/NovaLanguage"
SDK_PIN = "7e0dc8d9edd668ffe87c2da726cee5b5b077640faa290cfc813f750155cb9f83"
TYPES_PIN = "668358450a477f1d976ab5a92dd1e633aa90b95d1a19a30acbc083bdf370ae84"
RUNTIME_PIN = "5ad950ba3d03babfce2c8819ff511aacfbd8ef32e761b7bb18e6d6e41c95d8bd"
sys.path.insert(0, str(HERE))
from cases import compare, plan, verify, reject_mutations


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save(path, value):
    with path.open("x", encoding="utf-8", newline="\n") as stream:
        json.dump(value, stream, ensure_ascii=False, indent=2, allow_nan=False)
        stream.write("\n")


def inventory(root):
    return {p.relative_to(root).as_posix(): digest(p) for p in sorted(root.rglob("*")) if p.is_file()}


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def settings(out, dotnet):
    env = os.environ.copy()
    temp = out / "tmp"
    temp.mkdir()
    env.update(TMP=str(temp), TEMP=str(temp), TMPDIR=str(temp), DOTNET_ROOT=str(dotnet.parent),
               NUGET_PACKAGES=str(out / "packages"), DOTNET_CLI_HOME=str(out), DOTNET_NOLOGO="1",
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_GENERATE_ASPNET_CERTIFICATE="false")
    return env


def invoke(env, log, *args, data=None):
    with log.open("xb") as stdout, log.with_suffix(".stderr").open("xb") as stderr:
        result = subprocess.run(args, env=env, cwd=log.parent, stdout=stdout, stderr=stderr,
                                input=data, timeout=240)
    require(not result.returncode, f"Exit {result.returncode}, see {log} and .stderr")


def native(args, env):
    root = args.dotnet.parent
    fxr = root / "host/fxr/10.0.16/hostfxr.dll"
    headers = root / "packs/Microsoft.NETCore.App.Host.win-x64/10.0.16/runtimes/win-x64/native"
    require(fxr.is_file() and (headers / "hostfxr.h").is_file(), "Need x64 .NET 10.0.16")
    target = args.out / "native"
    invoke(env, args.out / "configure.log", args.cmake, "-S", HERE, "-B", target,
           "-G", "Visual Studio 18 2026", "-A", "x64", f"-DHostInclude={headers}",
           f"-DLangInclude={args.sdk / 'kit/sdk/language/include'}")
    invoke(env, args.out / "native.log", args.cmake, "--build", target, "--config", "Release")
    return [target / "Release/PortCpu.exe", fxr, root]


def runtime_inputs(args, env, mode):
    """Verify the actual installed libraries, including the reader profile and session identity."""
    name = mode + "-Starport"
    candidate = args.candidate
    sdk = candidate / "RuntimeSDK"
    session = candidate / name
    libraries = candidate / "presentation" / name
    document = sdk / "runtime-sdk.json"
    require(digest(document) == args.runtime_pin, "Runtime SDK receipt mismatch")
    runtime = json.loads(document.read_bytes())
    require(runtime["sourcePin"] == args.sdk_pin and inventory(sdk) ==
            {**runtime["files"], "runtime-sdk.json": args.runtime_pin}, "Runtime SDK changed")
    pin = json.loads((candidate / f"{name}.json").read_bytes())["pin"]
    lib_pin = json.loads(libraries.with_suffix(".json").read_bytes())["librariesPin"]
    log = args.out / f"check-{mode}.json"
    invoke(env, log, sys.executable, "-I", "-B", "-S", "-X", "utf8", sdk / "runtime.py",
           "--runtime-pin", args.runtime_pin, "check", "--session", session, "--pin", pin,
           "--libraries", libraries, "--libraries-pin", lib_pin)
    check = json.loads(log.read_bytes())
    require(check["ok"] and (check["profile"], check["namespace"]) == (mode, "starport"),
            "Wrong presentation libraries")
    record = json.loads((session / "session.json").read_bytes())
    require(record["installPin"] == runtime["installPin"] and record["digest"] == check["digest"],
            "Mismatched scene client")
    if mode == "preview":
        project = session / "project"
        source = ROOT / "games/authoring/Starport"
        expected = inventory(source)
        manifest = json.loads((project / "nova.project.json").read_bytes())
        binding = manifest.pop("declarations", None)
        require(binding == dict(path="types.json", sha256=record["digest"], version=1) and
                manifest == json.loads((source / "nova.project.json").read_bytes()), "Unexpected declarations")
        expected["nova.project.json"] = digest(project / "nova.project.json")
        expected["types.json"] = record["digest"]
        require(inventory(project) == expected, "Unexpected source snapshot")
    return session, libraries, check


def compile_game(mode, args, env):
    work = args.out / mode
    work.mkdir()
    src = work / "src"
    src.mkdir()
    presentation = None
    build_inputs = {}
    origin = None
    if mode == "base":
        # Keep the original project's source selection and Game.Enter factory.
        shutil.copytree(GAME / "Scripts", src / "Scripts")
        project = shutil.copyfile(GAME / "Starport.csproj", src / "Starport.csproj")
        shutil.copyfile(HERE / "Driver.cs", src / "Scripts/Driver.cs")
        options = [f"-p:NovaLanguageDir={args.sdk / LANGUAGE}"]
    else:
        sys.path.insert(0, str(HERE.parents[1] / "view/starport"))
        from stage import stage
        stage(src, GAME / "Scripts/Game.cs", ui_source=mode == "view")
        project = shutil.copyfile(HERE / "View.csproj", src / "View.csproj")
        shutil.copyfile(HERE / "Driver.cs", src / "Driver.cs")
        if mode == "view":
            origin = args.types
            shutil.copyfile(ROOT / "sdk/packaging/authoring/SceneClient/ProjectScene.cs", src / "ProjectScene.cs")
            libraries = origin / "bin"
            build_inputs = inventory(libraries)
            options = [f"-p:TypeBin={libraries}"]
        else:
            origin, folder, presentation = runtime_inputs(args, env, mode)
            libraries = origin / "client"
            shutil.copyfile(origin / "session.json", work / "session.json")
            build_inputs = {f.name: digest(f) for f in libraries.glob("*.dll")}
            build_inputs["Nova.Ui.dll"] = presentation["files"]["Nova.Ui.dll"]
            options = [f"-p:TypeBin={libraries}", f"-p:Presentation={folder}", f"-p:Profile={mode}"]
        branch = "delivery" if mode == "pack" else "project"
        shutil.copytree(origin / branch, work / branch)
    sources = inventory(src)
    invoke(env, work / "build.log", args.dotnet, "build", project, "-c", "Release", "-o", work / "app",
           "--artifacts-path", work / "obj", "--configfile", args.out / "NuGet.Config", "--disable-build-servers",
           "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
           "-p:ImportDirectoryPackagesProps=false", "-p:UseSharedCompilation=false", "-p:OutputType=Exe",
           "-p:UseAppHost=false", "-p:NuGetAudit=false", *options)
    for name, pin in build_inputs.items():
        require(digest(work / "app" / name) == pin, f"Wrong library {name}")
    return work / "app" / project.with_suffix(".dll").name, sources, origin, presentation, build_inputs


def check_inputs(args):
    receipt = args.sdk / "sdk.json"
    require(digest(receipt) == args.sdk_pin, "Wrong S1 SDK receipt")
    sdk = json.loads(receipt.read_bytes())
    sources = [p for p in sdk["files"] if p.startswith(LANGUAGE + "/") and p.endswith(".cs")]
    sources.append("kit/sdk/language/include/nova/language.h")
    require(len(sources) >= 7, "Incomplete language package")
    for name in sources:
        require(digest(args.sdk / name) == sdk["files"][name], f"Wrong SDK file {name}")
    if args.types:
        build = args.types / "build.json"
        require(digest(build) == args.types_pin, "Wrong Starport type receipt")
        typed = json.loads(build.read_bytes())
        require((typed["profile"], typed["namespace"]) == ("preview", "starport"), "Starport preview required")
        require(inventory(args.types) == {**typed["files"], "build.json": args.types_pin},
                "Changed type build or project")
    return dict(game=inventory(GAME / "Scripts"), project=digest(GAME / "Starport.csproj"),
                sdk=args.sdk_pin, language=sdk["languageBuildId"], types=args.types_pin if args.types else None)


def play(args, env, host, mode, events):
    work = args.out / mode
    app, sources, origin, presentation, libraries = compile_game(mode, args, env)

    def replay(name, steps):
        log = work / (name + ".jsonl")
        invoke(env, log, *host, app, data=json.dumps(steps, allow_nan=False).encode("utf-8"))
        frames = [json.loads(line) for line in log.read_bytes().splitlines()]
        require([frame["step"] for frame in frames] == steps, f"Missing or reordered events in {log}")
        return frames

    together = replay("trace", events)
    revision = None
    if mode == "pack":
        revision = digest(work / "delivery/catalog.json")
        require(inventory(work / "delivery") == inventory(origin / "delivery"), "Delivery changed")
    elif mode != "base":
        # Match the preview reader's ordinal JSON read set independently of its observed revision.
        values = inventory(origin / "project")
        snapshot = hashlib.sha256()
        for key in sorted(values, key=lambda s: s.encode("utf-16be")):
            if key.endswith(".json"):
                snapshot.update(key.encode("utf-8") + b"\0" + bytes.fromhex(values[key]))
        revision = snapshot.hexdigest()
        require(inventory(work / "project") == values, "Project changed during preview")
    details = verify(together, mode, revision)
    # Independent processes are the control, including A's restart and the old callbacks.
    controls = {}
    for who in (1, 2):
        alone = replay(f"only-{who}", [step for step in events if step["id"] == who])
        expected = [row for row in together if row["step"]["id"] == who]
        # The independent run allocates its own process-local instance IDs.
        # Require a one-to-one rename, and compare all other values verbatim.
        identities = {}
        for row, reference in zip(alone, expected, strict=True):
            if row["observed"] and reference["observed"]:
                actual = row["observed"]["instanceId"]
                identity = reference["observed"]["instanceId"]
                row["observed"]["instanceId"] = identities.setdefault(actual, identity)
            require(row == reference, f"Cross-session change on {row['step']['name']}")
        require(len(set(identities.values())) == len(identities), "Instance IDs collapsed")
        controls[who] = dict(count=len(alone), trace=digest(work / f"only-{who}.jsonl"))
    faults = reject_mutations(together, mode, revision)
    summary = dict(app=digest(app), sources=sources, trace=digest(work / "trace.jsonl"),
                   installed=presentation, libraries=libraries,
                   controls=controls, rejected=faults, **details)
    save(work / "result.json", summary)
    return summary, together


def run(args):
    for origin in (ROOT, args.sdk, args.dotnet.parent, args.types, args.candidate):
        require(not origin or not args.out.is_relative_to(origin), "Select a new isolated output")
    inputs = check_inputs(args)
    args.out.mkdir(parents=True)
    env = settings(args.out, args.dotnet)
    save(args.out / "global.json", {"sdk": {"version": "10.0.405", "rollForward": "disable"}})
    (args.out / "NuGet.Config").write_bytes(b"<configuration><packageSources><clear/></packageSources></configuration>")
    invoke(env, args.out / "dotnet.log", args.dotnet, "--version")
    require((args.out / "dotnet.log").read_text("utf-8").strip() == "10.0.405", "Wrong .NET SDK")
    events = plan()
    save(args.out / "events.json", events)
    host = native(args, env)
    report = dict(cpuOnly=True, inputs=inputs, bridge=digest(host[0]), events=digest(args.out / "events.json"),
                  hostfxr=digest(host[1]), testSources=inventory(HERE))
    report["base"], baseline = play(args, env, host, "base", events)
    modes = (["view"] if args.types else []) + (["preview", "pack"] if args.candidate else [])
    report["comparison"] = {}
    preview = None
    for mode in modes:
        report[mode], view = play(args, env, host, mode, events)
        report["comparison"][mode] = compare(baseline, view)
        if mode == "preview":
            preview = view
        if mode == "pack":
            # Source revisions identify JSON and packed catalogs respectively.
            # They were independently checked above. All game facts must agree.
            for expected, row in zip(preview, view, strict=True):
                left, right = (dict(item["observed"] or {}) for item in (expected, row))
                left.pop("activeRevision", None)
                right.pop("activeRevision", None)
                require(left == right, f"Preview/pack divergence at {row['step']['name']}")
            report["matchingViewEvents"] = len(view)
    if args.candidate:
        require(report["preview"]["sources"] == report["pack"]["sources"], "Mixed adapters between profiles")
        require(report["preview"]["installed"]["digest"] == report["pack"]["installed"]["digest"],
                "Mixed project types")
    require(inputs == check_inputs(args), "Inputs changed during playback")
    save(args.out / "result.json", report)
    print(json.dumps(dict(ok=True, modes=["base", *modes],
                          frames=report["base"]["frames"], pin=digest(args.out / "result.json"))))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for key in ("sdk", "dotnet", "out", "types", "candidate"):
        parser.add_argument("--" + key, type=lambda raw: Path(raw).resolve(), required=key in ("sdk", "dotnet", "out"))
    parser.add_argument("--cmake", default="cmake")
    parser.add_argument("--sdk-pin", default=SDK_PIN)
    parser.add_argument("--types-pin", default=TYPES_PIN)
    parser.add_argument("--runtime-pin", default=RUNTIME_PIN)
    run(parser.parse_args())
