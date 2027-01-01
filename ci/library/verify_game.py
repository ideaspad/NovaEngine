"""TEST-010-02/05/06/10/13. Run native and managed game checks on a Windows CPU.

Use Python 3.11+ on PATH in an x64 MSVC developer shell with the Windows SDK
and Windows PowerShell. The graphics test links the Null RHI.
Pass --dotnet <.NET 10 SDK directory> --out <new directory outside the checkout>.
Use --suite circuit for the two independent managed checks with Python and
the .NET SDK alone. The default suite includes Starfall, Starport and Circuit.
This complements verify_host.py. It does not open a window, GPU or device.
"""
from __future__ import annotations

import argparse
from functools import partial
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[2]
ENGINE = ROOT / "engine"
SHARED = ROOT / "templates/library/shared"
TESTS = ROOT / "tests/library"
PLATFORM = TESTS / "platform"
STARFALL = TESTS / "starfall"
STARPORT = TESTS / "starport"
CIRCUIT = TESTS / "circuit"
SDK = ROOT / "sdk/csharp"
PYTHON = (sys.executable, "-B")


def confirmed_lines(data, expected):
    lines = data.rstrip().decode("utf-8", errors="replace").splitlines()
    if not lines or lines[-1] != expected:
        raise ValueError("missing final confirmation")
    return lines[:-1]


def coverage_rows(lines, pattern, sizes, label):
    rows = [tuple(map(int, m.groups())) for line in lines if (m := re.fullmatch(pattern, line))]
    if len(rows) != len(sizes) or {row[:2] for row in rows} != sizes:
        raise ValueError(f"incomplete {label} coverage")
    return rows


def starport_results(data):
    lines = confirmed_lines(data, "Starport command regression passed")
    if lines.count("Starport entry, reentrant start, rebind, stale stop and restart passed") != 1:
        raise ValueError("missing Starport lifecycle coverage")
    sizes = {(1080, 1800), (1080, 2400), (720, 1600), (768, 1024), (393, 853)}
    frames = coverage_rows(lines, r"Starport (\d+)x(\d+): frames=(\d+) peakParticles=(\d+) peakSprites=(\d+)",
                           sizes, "Starport portrait")
    exhaust = coverage_rows(lines, r"Starport (\d+)x(\d+) 120Hz: 120 steady frames, minimum left=(\d+) right=(\d+)",
                            sizes, "Starport 120Hz")
    # PortTests.Run checks 191 frames per size, including sustained flight
    # with at least 39 particles and eight fixed sprites. The pool holds 48.
    if any(count < 191 or not 39 <= peak <= 48 or sprites != peak + 8 for _, _, count, peak, sprites in frames):
        raise ValueError("invalid Starport frame coverage")
    if any(min(left, right) < 3 or left + right > 48 for _, _, left, right in exhaust):
        raise ValueError("invalid Starport bilateral exhaust")
    return {"sizes": sorted(sizes), "frames": sum(row[2] for row in frames), "lifecycle": True,
            "steadyFrames120Hz": 120 * len(exhaust), "minimumLeft": min(row[2] for row in exhaust),
            "minimumRight": min(row[3] for row in exhaust)}


def starfall_model(data):
    lines = confirmed_lines(data, "Starfall CPU rules passed")
    pattern = r"(Idle|Collect|Crash) 60Hz offset=0 won=(True|False) elapsed=(\d+) gems=(\d+) lives=\d+ kills=\d+ score=\d+"
    outcomes = sorted(m.groups() for line in lines if (m := re.fullmatch(pattern, line)))
    if (lines.count("routes=256 wins=37 missedGoal=56 depletedLives=163") != 1
            or not any(re.fullmatch(r"distinctObjects=[1-9]\d* across two rounds", line) for line in lines)
            or outcomes != [("Collect", "True", "25", "8"), ("Crash", "False", "11", "0"),
                            ("Idle", "False", "23", "4")]):
        raise ValueError("incomplete Starfall route coverage")
    return {"routes": 256, "wins": 37, "missedGoal": 56, "depletedLives": 163}


def starfall_flight(data):
    pattern = r"PASS CPU frames=(\d+) pauses=(\d+) maxFlight=(\d+)/78 maxSparks=(\d+) events=15"
    rows = data.rstrip().splitlines()
    match = re.fullmatch(pattern, rows[-1].decode("ascii", errors="replace")) if rows else None
    if not match:
        raise ValueError("missing Starfall flight confirmation")
    frames, pauses, peak, sparks = map(int, match.groups())
    # Three viewports, each replaying a 25 s win and a 23 s loss at four rates.
    if frames < 3 * (25 + 23) * (10 + 30 + 60 + 144) or pauses != frames or not 0 < sparks <= peak <= 78:
        raise ValueError("incomplete Starfall flight coverage")
    return {"frames": frames, "pauses": pauses, "peakFlight": peak, "peakSparks": sparks}


def starfall_hud(data):
    sizes = {(960, 540), (2340, 1080), (1080, 2400), (320, 180)}
    lines = data.decode("utf-8", errors="replace").splitlines()
    pattern = r"Starfall HUD (\d+)x(\d+) passed, peak HUD=(\d+), frame=(\d+)"
    rows = coverage_rows(lines, pattern, sizes, "Starfall HUD")
    if any(not 0 < hud <= 40 or not hud <= frame <= 128 for _, _, hud, frame in rows):
        raise ValueError("invalid Starfall HUD coverage")
    return {"sizes": sorted(sizes), "peakHUD": max(row[2] for row in rows), "peakFrame": max(row[3] for row in rows)}


def circuit_results(case, data):
    """Require real coverage rows even if a loop exits early and prints the success line."""
    expected = "Circuit CPU rules passed" if case == "model" else "Circuit GameFrame regression passed"
    lines = confirmed_lines(data, expected)
    if case == "model":
        rows = [m.groups() for line in lines
                if (m := re.fullmatch(r"level=(\d+) shortest=(\d+) path=([UDLR]+)", line))]
        if ([int(level) for level, _, _ in rows] != list(range(1, len(rows) + 1)) or len(rows) < 3
                or any(int(count) != len(path) for _, count, path in rows)):
            raise ValueError("incomplete Circuit solution coverage")
        return {"shortestSteps": [int(count) for _, count, _ in rows]}
    pattern = r"Circuit (\d+)x(\d+) frames=(\d+) peakSprites=(\d+) peakSparks=(\d+) peakUI=(\d+)"
    rows = [tuple(map(int, m.groups())) for line in lines if (m := re.fullmatch(pattern, line))]
    sizes = {(w, h) for w, h, *_ in rows}
    if (len(sizes) < 6 or len(sizes) != len(rows)
            or any(min(w, h, frames, sprites) <= 0 or sprites > 128 or max(sparks, ui) > sprites
                   for w, h, frames, sprites, sparks, ui in rows)):
        raise ValueError("incomplete Circuit frame coverage")
    return {"sizes": sorted(sizes), "frames": sum(row[2] for row in rows),
            "peakSprites": max(row[3] for row in rows)}


def texture_tests(run, out):
    # Compile the actual Runtime, World and resource bridges once. Each test
    # links its own graphics callbacks and reads the same two cooked versions.
    fixture = out / "fixture"
    run("cook", *PYTHON, PLATFORM / "texture_inputs.py", "--out", fixture)
    arguments = (fixture / "argv.txt").read_text(encoding="utf-8").splitlines()
    if len(arguments) != 6 or not all(arguments):
        raise ValueError("expected two delivery paths with compatibility and content digests")
    includes = [out / "generated/include", SHARED, TESTS / "resources",
                ENGINE / "library/public", ENGINE / "asset/library/public", ENGINE / "scene/library/public",
                ENGINE / "rendering/library/public", ENGINE / "scripting/language/public", ENGINE / "foundation",
                ENGINE / "asset/library/src", ENGINE / "scene/library/src", ENGINE / "asset"]
    flags = ["cl.exe", "/nologo", "/std:c++20", "/W4", "/WX", "/utf-8", "/permissive-", "/O2",
             "/MD", "/GR-", "/EHs-c-", "/Gy", "/D_HAS_EXCEPTIONS=0", *(f"/I{p}" for p in includes)]
    sources = [ENGINE / "library/src/runtime.cpp", *sorted((ENGINE / "asset/library/src").glob("*.cpp")),
               TESTS / "resources/project/io.cpp", ENGINE / "bridges/resources/resource_service.cpp",
               ENGINE / "scene/library/src/world.cpp", ENGINE / "scene/library/src/world_commit.cpp",
               ENGINE / "scene/library/src/world_prefab.cpp", ENGINE / "bridges/scene/world_service.cpp",
               ENGINE / "bridges/scene/world_draw.cpp", ENGINE / "bridges/resources/world_resources.cpp"]
    run("compile", *flags, "/c", *sources)
    run("archive", "lib.exe", "/nologo", "/OUT:runtime.lib", *(p.stem + ".obj" for p in sources))
    for case in ("texture_lifecycle", "frame_leases"):
        extra = [SHARED / "frame.cpp"] if case == "frame_leases" else []
        run("build-" + case, *flags, SHARED / "application.cpp", SHARED / "content.cpp", *extra,
            PLATFORM / (case + ".cpp"), "runtime.lib", f"/Fe:{case}.exe", "/link", "/OPT:REF")
        run(case, out / (case + ".exe"), *arguments)


def verify(out, sdk, suite="all"):
    if suite not in ("all", "circuit"):
        raise ValueError("unknown game suite")
    dotnet = sdk / ("dotnet.exe" if os.name == "nt" else "dotnet")
    if not dotnet.is_file():
        raise RuntimeError("--dotnet must point to a .NET 10 SDK directory")
    if suite == "all" and (os.name != "nt" or not all(shutil.which(tool) for tool in ("cl.exe", "lib.exe"))):
        raise RuntimeError("requires an x64 MSVC developer shell and --dotnet pointing at a .NET 10 SDK directory")
    out.mkdir(parents=True)
    tmp = out / "tmp"
    tmp.mkdir()
    env = dict(os.environ, TEMP=str(tmp), TMP=str(tmp), TMPDIR=str(tmp), PYTHONDONTWRITEBYTECODE="1",
               DOTNET_ROOT=str(sdk), DOTNET_CLI_HOME=str(out / "home"), DOTNET_NOLOGO="1",
               DOTNET_GENERATE_ASPNET_CERTIFICATE="false", DOTNET_CLI_TELEMETRY_OPTOUT="1",
               DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true", NUGET_PACKAGES=str(out / "packages"))
    # A Python child of PowerShell 7 can inherit modules incompatible with Windows
    # PowerShell 5.1. Let the latter discover its built-in Get-FileHash normally.
    env.pop("PSMODULEPATH", None)
    steps = {}

    def run(name, *command, check=None):
        log = out / (name + ".log")
        args = list(map(str, command))
        with log.open("xb") as stream:
            process = subprocess.run(args, cwd=out, env=env, stdin=subprocess.DEVNULL, stdout=stream,
                                     stderr=subprocess.STDOUT, timeout=600)
        data = log.read_bytes()
        steps[name] = dict(command=args, exit=process.returncode, sha256=hashlib.sha256(data).hexdigest())
        if check is not None:
            steps[name]["confirmed"] = False
            if process.returncode == 0:
                try:
                    steps[name]["results"] = check(data)
                    steps[name]["confirmed"] = True
                except ValueError as error:
                    steps[name]["error"] = str(error)
        (out / "steps.json").write_text(json.dumps(steps, indent=2), encoding="utf-8")
        if process.returncode:
            raise RuntimeError(f"{name} failed with exit code {process.returncode}. See {log}")
        if check is not None and not steps[name]["confirmed"]:
            reason = steps[name].get("error", "missing final confirmation")
            raise RuntimeError(f"{name} {reason}. See {log}")
        print(name, "OK", flush=True)

    if suite == "all":
        native_and_starfall(run, out, sdk, dotnet)
        run("starport", *PYTHON, STARPORT / "model/run.py", "--out", out / "starport", "--dotnet", sdk,
            check=starport_results)
    for case in ("model", "frames"):
        name = "circuit-" + case
        run(name, *PYTHON, CIRCUIT / case / "run.py", "--out", out / name, "--dotnet", sdk,
            check=partial(circuit_results, case))
    print(f"Game CPU checks passed ({suite}). GPU and device execution not run.")


def native_and_starfall(run, out, sdk, dotnet):
    run("game_native", *PYTHON, TESTS / "language/test_game_native.py", "--out", out / "native")
    run("world_objects", *PYTHON, PLATFORM / "run_world_objects.py", "--out", out / "world")
    identity = hashlib.sha256((SDK / "abi.json").read_bytes()).hexdigest()
    run("contract", *PYTHON, SDK / "generate.py", "--no-halo", "--platform", "windows",
        "--build-id", identity, "--out", out / "generated")
    texture_tests(run, out)
    run("graphics", "powershell.exe", "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "RemoteSigned", "-File",
        TESTS / "resources/multi_texture/run.ps1", "-Out", out / "graphics")
    for name, script, check in (("model", "model/run.py", starfall_model),
                                ("flight", "flight/verify.py", starfall_flight)):
        run(name, *PYTHON, STARFALL / script, "--out", out / name, "--dotnet", sdk, check=check)
    build = out / "hud"
    run("build-hud", dotnet, "build", STARFALL / "hud/HudTests.csproj", "--artifacts-path", build,
        "-c", "Release", f"-p:NovaSdkDir={out / 'generated'}", "-p:UseSharedCompilation=false", "-p:NuGetAudit=false")
    run("hud", dotnet, build / "bin/HudTests/release/HudTests.dll", check=starfall_hud)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--dotnet", type=Path, required=True)
    parser.add_argument("--suite", choices=("all", "circuit"), default="all")
    args = parser.parse_args()
    output = args.out.resolve()
    if output.is_relative_to(ROOT) or output.exists():
        parser.error("--out must be a new directory outside the checkout")
    verify(output, args.dotnet.resolve(strict=True), args.suite)
