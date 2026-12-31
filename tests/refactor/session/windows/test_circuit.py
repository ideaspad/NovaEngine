"""CPU checks of the isolated Circuit instrumentation. Does not produce Windows evidence."""

import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

from prepare_circuit import FIXTURES, ROOT, prepare


PROJECT = """<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <OutputType>Exe</OutputType>
    <TargetFramework>net10.0</TargetFramework>
    <DefineConstants>NOVA_DEV_WINDOW</DefineConstants>
    <AllowUnsafeBlocks>true</AllowUnsafeBlocks>
    <Nullable>enable</Nullable>
    <TreatWarningsAsErrors>true</TreatWarningsAsErrors>
    <UseAppHost>false</UseAppHost>
  </PropertyGroup>
</Project>"""

# Default Session means that all native identities are zero. A device verifier
# must reject these samples even if the managed receipts look correct.
HOST = """using System;
using Desktop;
using Nova.Gameplay;

var game = new Board();
uint desired = 0;
ulong now = 0;

void Frame(int kind = -1, uint x = 856, uint y = 262, uint w = 960, uint h = 540, uint active = 0)
{
    uint[] input = new uint[9 + 64 * 4];
    input[0] = 0x4e470002;
    input[1] = w;
    input[2] = h;
    input[3] = active;
    if (kind == 0)
    {
        input[4] = 2;
        input[9] = 512;
        input[13] = 513;
        input[10] = input[14] = x;
    }
    if (kind is 2 or 3)
    {
        input[4] = 1;
        input[7] = kind == 2 ? 2u : 0u;
        input[9] = 768 | (uint)kind;
        input[10] = 1;
        input[11] = x;
        input[12] = y;
    }
    if (!GameHost.ValidInput(input)) throw new ArgumentException();
    uint[] draw = new uint[GameFrame.HeaderWords + GameFrame.MaxSprites * GameFrame.SpriteWords];
    draw[0] = input[0];
    draw[1] = desired;
    var frame = new GameFrame(default, now += 16_666_667, 16_666_667, input, draw);
    game.Update(ref frame);
    desired = frame.ContentVersion;
    Console.Write("CPU_ONLY " + desired);
    for (int i = 0; i < frame.SpriteCount; ++i)
        Console.Write(" " + draw[GameFrame.HeaderWords + i * GameFrame.SpriteWords + 7]);
    Console.WriteLine();
}

Frame();
switch (args[0])
{
    case "plain":
        Frame(2); Frame(3); Frame(2); Frame(3);
        Frame(2, 700, 433); Frame(3, 700, 433);
        break;
    case "overlay":
        Frame(0, 0); Frame(2); Frame(3);
        Frame(0, 0); Frame(2); Frame(3);
        break;
    case "resize":
        Frame(2); Frame(3, 685, 210, 768, 432);
        Frame(2, 685, 210, 768, 432); Frame(3, 685, 210, 768, 432);
        break;
    case "swap":
        Frame(0, 0); Frame(active: 1);
        Frame(0, 0, active: 1); Frame();
        break;
    case "undo":
        Frame(0, 5); Frame(2); Frame(3);
        break;
    default: throw new ArgumentException();
}
"""


def check(condition, message):
    if not condition:
        raise ValueError(message)


def verify(path, case, fixture):
    rows = []
    desired = []
    for line in path.read_text(encoding="utf-8").splitlines():
        tag, body = line.split(" ", 1)
        if tag == "RF_GAME":
            item = json.loads(body)
            check(item["frame"] == item["id"] == item["runtimeGeneration"] == 0, "unbound session")
            if rows:
                check(rows[-1]["after"] == item["before"], "lost previous state")
            rows.append(item)
        else:
            check(tag == "CPU_ONLY", "unexpected output")
            version, *tags = map(int, body.split())
            desired.append(version)
            for button in rows[-1]["layoutAfter"]:
                check(tags.count(button["tag"]) == 1, "missing button draw")
    check(len(desired) == len(rows), "missing update")
    first = dict(fixture["initial"], level=1)
    advanced = dict(fixture["afterUndo"], level=1, socket=first["socket"])
    check(rows[0]["before"] == first, "incorrect start")
    def edge(i):
        return rows[i]["edges"][0]

    if case == "plain":
        second = dict(fixture["afterSecondPress"], level=1, socket=first["socket"])
        check([edge(i)["clicked"] for i in (2, 4, 6)] == [2, 2, 5], "wrong click")
        check([edge(i)["request"] for i in (2, 4, 6)] == [1, 2, 3], "request order")
        check(all(edge(i)["hit"] == edge(i)["clicked"] == edge(i)["action"] and edge(i)["consumed"]
                  for i in (2, 4, 6)), "action did not match the actual hit")
        check(all(edge(i)["result"] == "applied" for i in (2, 4, 6)), "business status")
        check(all(edge(i)["request"] == 0 and edge(i)["result"] == "none" for i in (1, 3, 5)),
              "press dispatched a request before release")
        check(rows[4]["after"] == second and rows[6]["after"] == advanced, "win and undo")
        check(2 in {b["id"] for b in rows[4]["layout"]}, "missing actual input button")
        top = 7 if second["won"] else 2
        check(top in {b["id"] for b in rows[4]["layoutAfter"]}, "stale presentation layout")
    elif case == "overlay":
        check([edge(i)["hit"] for i in (2, 3, 5, 6)] == [90, 90, 2, 2], "hit stack")
        shield = rows[3]["layout"][-1]
        check(shield["id"] == 90 and not shield["enabled"] and shield["tag"] == 3090, "shield identity")
        check(edge(3)["consumed"] and edge(3)["clicked"] == edge(3)["request"] == 0, "disabled button")
        check(rows[3]["after"] == first and rows[6]["after"] == advanced, "overlay state")
        check(rows[0]["layoutGeneration"] < rows[2]["layoutGeneration"] < rows[5]["layoutGeneration"],
              "reused overlay identity")
    elif case == "resize":
        check(edge(2)["hit"] == 2 and edge(2)["clicked"] == 0 and rows[2]["after"] == first, "old capture")
        check(rows[4]["after"] == advanced and edge(4)["request"] == 1, "new scaled gesture")
    elif case == "swap":
        check(desired == [0, 1, 1, 0, 0], "content intent")
        check([item["layoutGeneration"] for item in rows] == [1, 1, 2, 2, 3], "version transition")
    elif case == "undo":
        check(edge(1)["request"] == 1 and edge(1)["result"] == "rejected", "false success")
        check(edge(3)["request"] == 2 and rows[3]["after"] == advanced, "missing recovery")
    return len(rows)


def run(args, out):
    sdk = args.sdk.resolve(strict=True)
    raw = (sdk.parent / "sdk.json").read_bytes()
    check(sha256(raw).hexdigest() == args.sdk_pin, "unexpected SDK")
    manifest = json.loads(raw)
    dotnet = args.dotnet.resolve(strict=True)
    tmp = out / "tmp"
    tmp.mkdir()
    env = dict(os.environ, TEMP=str(tmp), TMP=str(tmp), TMPDIR=str(tmp), DOTNET_ROOT=str(dotnet.parent),
               DOTNET_CLI_HOME=str(tmp), DOTNET_GENERATE_ASPNET_CERTIFICATE="false", NUGET_PACKAGES=str(tmp / "packages"),
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true", DOTNET_NOLOGO="1")
    config = out / "NuGet.Config"
    config.write_text("<configuration><packageSources><clear/></packageSources></configuration>", "utf-8")
    results = {}
    for variant in ("original", "moved"):
        project = out / variant
        project.mkdir()
        for name in ("Game.cs", "Controls.cs", "Puzzle.cs"):
            shutil.copyfile(ROOT / "samples/library/Circuit" / name, project / name)
        for stem in ("Game", "UI", "Spatial", "Vfx", "Language", "Language.g"):
            relative = f"language/share/NovaLanguage/Nova.{stem}.cs"
            source = (sdk / relative).read_bytes()
            check(sha256(source).hexdigest() == manifest[relative], "SDK input changed")
            (project / Path(relative).name).write_bytes(source)
        # Refuse stale SDK sources before editing any project files. Restore this
        # private copy, then exercise the actual preparation and compiler.
        ui = project / "Nova.UI.cs"
        original = ui.read_bytes()
        ui.write_bytes(original + b"\n// changed after snapshot")
        stale = {p.name: sha256(p.read_bytes()).hexdigest() for p in project.iterdir()}
        try:
            prepare(project, variant)
        except ValueError as error:
            check("Changed source: Nova.UI.cs" in str(error), "unexpected refusal")
        else:
            raise ValueError("Accepted a different SDK")
        check(stale == {p.name: sha256(p.read_bytes()).hexdigest() for p in project.iterdir()},
              "stale preparation wrote files")
        ui.write_bytes(original)
        details = prepare(project, variant)
        details["staleUIRejected"] = True
        results[variant] = details
        try:
            prepare(project, variant)
        except ValueError:
            details["duplicateRejected"] = True
        else:
            raise ValueError("Reinstrumented a modified project")
        (project / "Probe.csproj").write_text(PROJECT, "utf-8")
        (project / "Program.cs").write_text(HOST, "utf-8")
        app = project / "app"
        with (project / "build.log").open("xb") as log:
            subprocess.run([dotnet, "build", project / "Probe.csproj", "--disable-build-servers",
                            "--configuration", "Release", "--output", app, f"-p:RestoreConfigFile={config}",
                            "-p:UseSharedCompilation=false", "-p:ImportDirectoryBuildProps=false",
                            "-p:ImportDirectoryBuildTargets=false"], cwd=project, env=env, check=True,
                           timeout=180, stdout=log, stderr=subprocess.STDOUT)
        fixture = json.loads((FIXTURES / ("circuit.json" if variant == "original" else "circuit-b.json")).read_bytes())
        cases = details["frames"] = {}
        for case in ("plain", "overlay", "resize", "swap", "undo"):
            path = project / f"{case}.log"
            with path.open("xb") as log:
                subprocess.run([dotnet, app / "Probe.dll", case], cwd=app, stdout=log, timeout=30,
                               env=dict(env, NOVA_CIRCUIT_PROBE=case), check=True)
            cases[case] = verify(path, case, fixture)
    return results


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--sdk-pin", required=True)
    parser.add_argument("--dotnet", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    arguments = parser.parse_args()
    folder = arguments.out.resolve()
    if folder.exists() or folder.is_relative_to(ROOT):
        parser.error("Use a new directory outside the repository")
    folder.mkdir(parents=True)
    summary = dict(scope="managed CPU only", sdk=arguments.sdk_pin, argv=sys.orig_argv, results=run(arguments, folder))
    (folder / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n", "utf-8")
    print("PASS managed inputs", folder / "summary.json")
