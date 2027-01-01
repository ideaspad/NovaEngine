"""Run both S3 source-selection loops with a managed off-screen renderer."""
import argparse
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
from xml.sax.saxutils import escape, quoteattr

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import drive


def build(game, project, dotnet, out, env, sessions):
    out.mkdir(parents=True)
    art = out / "art"
    art.mkdir()
    for slot, pixels in drive.textures(game).items():
        (art / f"{slot}.rgba").write_bytes(pixels)
    client = project.parent / "client"
    assemblies = ("Nova.Language", "Nova.Scene", "Nova.Assets", "Nova.SceneAssets", "Game.Types", "Game.Factory")
    authoring = sessions / "RuntimeSDK/Authoring"
    adapter = "SceneClient/ProjectScene.cs"
    paths = [HERE / "CpuHost.cs", HERE / "SourcePreview.cs",
             drive.ROOT / "engine/bridges/dev_session/PresentedSource.cs",
             (authoring if authoring.exists() else drive.ROOT / "sdk/packaging/authoring") / adapter]
    defines = "NOVA_DEV_SESSION"
    if game == "Starfall":
        paths.append(drive.ROOT / "tests/play/edit/desktop/flight/HangarArt.cs")
        defines += ";STARFALL"
    files = "".join(f"<Compile Include={quoteattr(str(p))}/>" for p in paths)
    references = "".join(f'<Reference Include="{name}"><HintPath>{escape(str(client / (name + ".dll")))}</HintPath>'
                         '</Reference>' for name in assemblies)
    target = out / "CpuPreview.csproj"
    target.write_text(f"""<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <OutputType>Exe</OutputType><TargetFramework>net10.0</TargetFramework>
    <EnableDefaultItems>false</EnableDefaultItems><UseAppHost>false</UseAppHost>
    <DefineConstants>{defines}</DefineConstants><TreatWarningsAsErrors>true</TreatWarningsAsErrors>
  </PropertyGroup>
  <ItemGroup>{files}{references}</ItemGroup>
</Project>""", encoding="utf8")
    (out / "NuGet.Config").write_text("<configuration><packageSources><clear/></packageSources></configuration>")
    command = [dotnet, "build", target, "-c", "Release", "-o", out / "bin", "--disable-build-servers"]
    result = subprocess.run(command, capture_output=True, env=env, cwd=out, timeout=120)
    (out / "build.log").write_bytes(result.stdout + result.stderr)
    drive.require(result.returncode == 0, (out, result.stdout.decode("utf8", "replace")))
    return [dotnet, out / "bin/CpuPreview.dll", project, art]


def environment(out, dotnet):
    temp = out / "tmp"
    temp.mkdir()
    return dict(os.environ, TMP=str(temp), TEMP=str(temp), TMPDIR=str(temp), DOTNET_ROOT=str(dotnet.parent),
                DOTNET_CLI_HOME=str(out / "home"), DOTNET_CLI_TELEMETRY_OPTOUT="1",
                DOTNET_CLI_USE_MSBUILD_SERVER="0", DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
                NUGET_PACKAGES=str(out / "nuget"), NUGET_HTTP_CACHE_PATH=str(out / "http"))


def button_edges(label):
    # At 432 x 720 a decimal rounded for Single can move a hit by one
    # texel when read as a Double. Check both directions on the real PNG.
    if label == "edited":
        edges = [([240, 592], [0, 26]), ([241, 592], [2, 26])]
    else:
        edges = [([250, 590], [4, 21]), ([398, 590], None)]
    return [*edges, ([324.1, 612.1], [189, 76])]


def check_edges(cli, label, edges, frame, visible):
    def single(n):
        return struct.unpack("<f", struct.pack("<f", n))[0]

    selected = frame["selection"]
    target, = [d for d in frame["observation"]["frames"][-1]["draws"] if d.get("instance")]
    drive.require(all(single(v) == v for v in target["transform"]), "transform lost Single precision")
    for index, ((point, texel), viewport) in enumerate(zip(edges, frame["probes"], strict=True)):
        request = dict(selected, point=list(map(single, point)))
        drive.require(viewport == (request if texel else None), ("unexpected viewport hit", point, viewport))
        result = cli.call(f"{label}-edge-{index}", "select", request, obs=visible,
                          refused=None if texel else "occluded")
        if texel:
            rendered, = [v for v in result["contributors"] if v["instance"] == selected["instance"]]
            drive.require(rendered["texel"] == texel, ("wrong texel", point, rendered))


def run(game, project, args, out, env):
    command = build(game, project, args.dotnet, out / "compiled", env, args.sessions)
    size = (960, 540) if game == "Starfall" else (432, 720)
    checks = {}
    cli = drive.Commands(project, out / "frame-checks", args.agent, args.agent_pin)
    with (out / "cpu.log").open("wb") as errors, subprocess.Popen(
            command, env=env, cwd=out, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=errors) as proc:
        def call(**request):
            proc.stdin.write(json.dumps(request, separators=(",", ":")).encode() + b"\n")
            proc.stdin.flush()
            line = proc.stdout.readline()
            drive.require(line, (game, "CPU process ended", (out / "cpu.log").read_text()))
            return json.loads(line)

        def render(discovery, copies, label):
            point = drive.pick_point(game, label, *size)
            # The rotated hull's transparent corner and the extra width of
            # the Chinese button use the same selection paths as the center.
            probe = [point[0] + 46, 80] if game == "Starfall" else [404, 612]
            attempt = call(point=point, discovery=discovery, copies=copies, elapsed=500_000_000, present=False)
            drive.require(attempt["selection"] is None, "an unpresented attempt selected an object")
            drive.require(not any(f["presented"] for f in attempt["observation"]["frames"]), "early presentation")
            edges = button_edges(label) if game == "Starport" else []
            frame = call(point=point, elapsed=0, present=True, probe=probe, probes=[p for p, _ in edges])
            drive.require(frame["observation"]["host"]["presentation"] == "cpu", "CPU capture mislabeled")
            retry = call(point=point, elapsed=0, present=False)
            drive.require(frame["selection"] == retry["selection"] and retry["cpuSha256"] == frame["cpuSha256"],
                          "failed presentation displaced selection")
            path = out / (label + "-headless-observation.json")
            before = path, drive.save(path, attempt["observation"])
            description = cli.call(label + "-headless", "discover", obs=before)
            drive.require(description["mode"] == "headless" and not description["capabilities"]["select"],
                          "unpresented frame enabled selection")
            cli.call(label + "-unpresented", "select", frame["selection"], obs=before, refused="unpresented")
            path = out / (label + "-retry-observation.json")
            visible = path, drive.save(path, retry["observation"])
            selection = frame["selection"]
            held = cli.call(label + "-retry", "select", selection, obs=visible)
            drive.require(held["selected"]["id"] == selection["instance"], "CLI lost confirmed selection")
            if edges:
                check_edges(cli, label, edges, frame, visible)
            if game == "Starport" and label == "edited":
                drive.require(frame["probe"] == dict(selection, point=probe), "expanded area unselectable")
                cli.call(label + "-probe", "select", frame["probe"], obs=visible)
            else:
                drive.require(frame["probe"] is None, "invalid probe selection")
                cli.call(label + "-probe", "select", dict(selection, point=probe), obs=visible,
                         refused="occluded" if game == "Starfall" else "no_hit")
            checks[label] = frame["cpuSha256"]
            return frame

        try:
            report = drive.exercise(game, project, out, render, agent=args.agent, agent_pin=args.agent_pin)
            proc.stdin.close()
            drive.require(proc.wait(timeout=15) == 0, "CPU host failed")
        finally:
            if proc.poll() is None:
                proc.kill()
        drive.require(checks["initial"] == checks["undone"] != checks["edited"], checks)
        return dict(report, cpuSha256=checks)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("sessions", "dotnet", "out", "projects"):
        parser.add_argument("--" + name, type=lambda text: Path(text).resolve(), required=True)
    parser.add_argument("--agent", type=lambda text: Path(text).resolve(strict=True))
    parser.add_argument("--agent-pin")
    args = parser.parse_args()
    if args.agent_pin and not args.agent:
        parser.error("--agent-pin requires --agent")
    for folder in (args.projects, args.out):
        drive.require(not folder.is_relative_to(drive.ROOT) and not folder.is_relative_to(args.sessions), folder)
        folder.mkdir(parents=True)
    env = environment(args.out, args.dotnet)
    os.environ.update(env)
    report = {}
    for game in drive.GAMES:
        out = args.out / game
        project = drive.prepare(game, args.sessions / ("preview-" + game), args.projects / game, out,
                                agent=args.agent, agent_pin=args.agent_pin)
        report[game] = run(game, project, args, out, env)
    drive.save(args.out / "report.json", report)
    print(json.dumps(report))


if __name__ == "__main__":
    main()
