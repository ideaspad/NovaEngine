"""PLCASE-02. Run unmodified Starfall project scripts and SDK sources on the CPU."""

import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from origins.check import Mismatch, fixture
from starfall.observations import cases, inputs, rejection_tests, validate
from starfall.routes import BOUNDARIES, IDENTITY


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def stage(project, language, out, trial):
    """Copy only build inputs. The full project and texture check belongs to PLCASE-01."""
    origin = fixture("starfall")
    pins = origin["sourceLfSha256"].copy()
    if trial:
        # Reviewed PLFIRST-02 source, a single non-inlined title color method.
        pins["Scripts/Features/TrialChange.cs"] = "7bfc5bb2e3421264201b30f7606e993a10d25baa0a2a2d8f393218d3729de456"
    actual = {p.relative_to(project).as_posix() for p in (project / "Scripts").rglob("*.cs")}
    if set(pins) != actual:
        raise ValueError(f"unexpected Starfall sources: {sorted(actual ^ set(pins))}")
    for name in ("nova.project.json", "Starfall.csproj"):
        pins[name] = origin["projectLfSha256"][name]
    for name, expected in pins.items():
        content = (project / name).read_bytes()
        normalized = content.replace(b"\r\n", b"\n")
        if trial and name == "Scripts/Hud.cs":
            if normalized.count(b"TrialChange.TitleAccent()") != 1:
                raise ValueError("missing trial title call")
            normalized = normalized.replace(b"TrialChange.TitleAccent()", b"Mint")
        if sha256(normalized).hexdigest() != expected:
            raise ValueError(f"wrong Starfall baseline: {name}")
        (out / name).parent.mkdir(parents=True, exist_ok=True)
        (out / name).write_bytes(content)
    (out / "Nova").mkdir()
    for module in ("Language", "Language.g", "Game", "UI", "Vfx", "Spatial"):
        name = f"Nova.{module}.cs"
        shutil.copyfile(language / name, out / "Nova" / name)
    shutil.copyfile(HERE / "Replay.cs", out / "Replay.cs")
    (out / "Directory.Build.targets").write_text(
        '<Project><ItemGroup><Compile Include="Replay.cs" /></ItemGroup></Project>', encoding="utf-8")
    (out / "NuGet.Config").write_text(
        "<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf-8")
    return {p.relative_to(out).as_posix(): digest(p) for p in sorted(out.rglob("*")) if p.is_file()}


def verify(trace, trial):
    wins = missed = dead = samples = 0
    boundaries = {}
    rejected = {}
    with trace.open(encoding="utf-8") as stream:
        for case in cases():
            line = stream.readline()
            if not line:
                raise ValueError(f"missing route {case['route']}")
            record = json.loads(line)
            validate(case, record, trial)
            if case["pause"]:
                rejected = rejection_tests(case, record, trial)
            samples += len(record["frames"])
            result = record["frames"][-2]["model"]
            if case["route"] in BOUNDARIES and not case["pause"]:
                boundaries[case["route"]] = result
            if not case["pause"] and case["route"] != "midpoint":
                if result["won"]:
                    wins += 1
                elif result["lives"]:
                    missed += 1
                else:
                    dead += 1
        if stream.read():
            raise ValueError("extra route")
    if (wins, missed, dead) != (37, 56, 163):
        raise ValueError(f"wrong distribution: {wins}/{missed}/{dead}")
    return {**IDENTITY, "trial": trial, "wins": wins, "missedGoal": missed, "deaths": dead,
            "midpoint": True, "pause": True, "observations": samples, "boundaries": boundaries,
            "traceSha256": digest(trace), "rejected": rejected}


def run(args):
    out = args.out.resolve()
    project = args.project.resolve(strict=True)
    language = args.language.resolve(strict=True)
    dotnet = args.dotnet.resolve(strict=True)
    protected = [HERE.parent, project, language]
    protected.extend(root for root in HERE.parents if (root / "AGENTS.md").is_file())
    if out.exists() or any(out.is_relative_to(root) for root in protected):
        raise ValueError("choose a fresh directory outside the checkout, game and SDK sources")
    out.mkdir(parents=True)
    sources = stage(project, language, out, args.trial)
    (out / "sources.json").write_text(json.dumps(sources, indent=2), encoding="utf-8")
    (out / "expected.json").write_text(json.dumps(list(cases())), encoding="utf-8")
    with (out / "inputs.jsonl").open("w", encoding="utf-8", newline="\n") as stream:
        for case in cases():
            payload = dict(route=case["route"], pause=case["pause"], inputs=list(inputs(case)))
            print(json.dumps(payload, separators=(",", ":")), file=stream)
    tmp = out / "tmp"
    tmp.mkdir()
    env = dict(os.environ, DOTNET_ROOT=str(dotnet.parent), DOTNET_CLI_HOME=str(out / "home"),
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
               DOTNET_NOLOGO="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="1",
               NUGET_PACKAGES=str(out / "packages"), TEMP=str(tmp), TMP=str(tmp), TMPDIR=str(tmp))
    trace = out / "observed.jsonl"
    with (out / "build.log").open("wb") as log:
        subprocess.run([dotnet, "build", "Starfall.csproj", "-c", "Release", "-o", "app",
                        "-p:NovaLanguageDir=Nova", "-p:OutputType=Exe", "-p:UseAppHost=false",
                        "-p:UseSharedCompilation=false", "--disable-build-servers"], cwd=out, env=env, check=True,
                       timeout=120, stdout=log, stderr=subprocess.STDOUT)
    with trace.open("wb") as raw, (out / "replay.log").open("wb") as log:
        subprocess.run([dotnet, "app/Starfall.dll", "trial" if args.trial else "original"],
                       cwd=out, env=env, check=True, timeout=120, stdout=raw, stderr=log)
    result = verify(trace, args.trial)
    result.update(out=str(out), expectedSha256=digest(out / "expected.json"),
                  sourcesSha256=digest(out / "sources.json"), assemblySha256=digest(out / "app/Starfall.dll"),
                  inputsSha256=digest(out / "inputs.jsonl"), routesSha256=digest(HERE / "routes.py"))
    (out / "result.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--trial", action="store_true", help="check the PLFIRST-02 title accent change")
    parser.add_argument("--check", type=Path, help="only recheck an observed.jsonl, without compiling")
    for name in ("project", "language", "dotnet", "out"):
        parser.add_argument(f"--{name}", type=Path)
    args = parser.parse_args()
    paths = [args.project, args.language, args.dotnet, args.out]
    if (args.check and any(paths)) or (not args.check and not all(paths)):
        parser.error("use --check alone or --project, --language, --dotnet and --out together")
    try:
        result = verify(args.check, args.trial) if args.check else run(args)
    except (Mismatch, OSError, ValueError, KeyError, TypeError, IndexError, subprocess.SubprocessError) as exc:
        print(json.dumps(dict(ok=False, stage="starfall-cpu", error=dict(code=type(exc).__name__, reason=str(exc)))))
        return 2
    print(json.dumps(dict(ok=True, stage="starfall-cpu", result=result)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
