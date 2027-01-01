"""Reproduce the local 639675f audit. Results describe this revision, not a release gate."""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
from shutil import copytree, copyfile, ignore_patterns
import subprocess
import sys
from xml.etree import ElementTree

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--kit", type=Path, required=True, help="original StarlightCode directory")
parser.add_argument("--dotnet", type=Path, required=True, help="private .NET 10 SDK directory")
parser.add_argument("--out", type=Path, required=True, help="new external directory")
parser.add_argument("--installed", type=Path, help="optional extracted V05 distribution containing nova.py")
parser.add_argument("--extractor", type=Path, help="also test Mover with the supplied .NET 11 SDK directory")
parser.add_argument("--presentation", action="store_true", help="also exercise CPU composition and effect reports")
parser.add_argument("--gpu", action="store_true", help="also run D3D12 hidden-window probes")
args = parser.parse_args()
src = Path(__file__).resolve().parent
repo = src.parents[2]
kit, sdk, out = [path.resolve(strict=True) for path in (args.kit, args.dotnet)] + [args.out.resolve()]
installed = args.installed.resolve(strict=True) if args.installed else None
if any(out.is_relative_to(p) for p in (repo, kit, sdk, installed) if p):
    parser.error("output must be outside the source, kit and SDK directories")
out.mkdir(parents=True, exist_ok=False)
env = os.environ.copy()
for key in ("DOTNET_CLI_HOME", "NUGET_PACKAGES", "NUGET_HTTP_CACHE_PATH", "NUGET_SCRATCH", "TEMP"):
    path = out / key
    path.mkdir()
    env[key] = str(path)
env.update(DOTNET_ROOT=str(sdk), DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_NOLOGO="1",
           DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true", DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
           DOTNET_TieredCompilation="0", DOTNET_CLI_USE_MSBUILD_SERVER="0", MSBUILDDISABLENODEREUSE="1",
           MSBuildEnableWorkloadResolver="false", NUGET_CERT_REVOCATION_MODE="offline",
           PYTHONDONTWRITEBYTECODE="1", PYTHONUTF8="1", TMP=env["TEMP"],
           PATH=str(sdk) + os.pathsep + env["PATH"])
dotnet = sdk / "dotnet.exe"
py = [sys.executable, "-B", "-X", "utf8"]
commands = []

def run(tag, command, cwd=out, expected=0):
    cmd = list(map(str, command))
    print(tag, flush=True)
    local = env.copy()
    if Path(cmd[0]).name == "dotnet.exe":
        local["DOTNET_ROOT"] = local["DOTNET_ROOT_X64"] = str(Path(cmd[0]).parent)
    result = subprocess.run(cmd, cwd=cwd, env=local, capture_output=True, timeout=600)
    commands.append(dict(stage=tag, cwd=str(cwd), args=cmd, code=result.returncode))
    (out / "commands.json").write_text(json.dumps(commands, indent=2), "utf8")
    (out / (tag + ".log")).write_bytes(result.stdout)
    (out / (tag + ".err")).write_bytes(result.stderr)
    if result.returncode != expected:
        raise RuntimeError(f"{tag} returned {result.returncode}. See {tag}.log and {tag}.err")
    return result.stdout

def build(label, hook=None, single=None):
    app = out / label
    copytree(kit, app, ignore=ignore_patterns("bin", "obj", ".vs", ".git"))
    project = app / "Counter.csproj"
    if single:
        # Use only the kit's references and native dependencies, not the shop game.
        tree = ElementTree.parse(project)
        for group in tree.findall("ItemGroup"):
            for node in group.findall("Compile"):
                if node.get("Include") != "Program.cs":
                    group.remove(node)
        tree.write(project, encoding="utf-8")
        copyfile(src / single, app / "Program.cs")
    if hook:
        # Add a test entry point while preserving the game and all kit references.
        file, entry = hook
        copyfile(src / file, app / file)
        raw = project.read_text("utf8")
        raw = raw.replace("</PropertyGroup>", f"<StartupObject>{entry}</StartupObject></PropertyGroup>", 1)
        raw = raw.replace("<ItemGroup>", f'<ItemGroup><Compile Include="{file}" />', 1)
        project.write_text(raw, "utf8")
    run("build-" + label, [dotnet, "build", project, "-c", "Release", "-v:q", "--nologo",
                          "-p:UseSharedCompilation=false", "-p:NuGetAudit=false"], cwd=app)
    return app / "bin/Release/net10.0/Counter.dll"

def pins(directory):
    return {p.relative_to(directory).as_posix(): sha256(p.read_bytes()).hexdigest()
            for p in sorted(directory.rglob("*")) if p.is_file() and
            not {"bin","obj",".vs",".git","__pycache__"}.intersection(p.relative_to(directory).parts)}

inputs = dict(kit=pins(kit), probes=pins(src))
(out / "inputs.json").write_text(json.dumps(inputs, indent=2), "utf8")
run("dotnet", [dotnet, "--version"], cwd=kit)
if installed:
    cli = [*py, installed / "nova.py"]
    run("sdk", [*cli, "check-sdk"])
    for variant in ("content", "host"):
        root = out / variant
        run("init-" + variant, [*cli, "init", "--variant", variant, root])
        run("export-" + variant, [*cli, "build", root, "--target", "windows", "--profile", "shipping",
                                  "--out", out / (variant + "-export")])
    # An explicit cross-product control. A failure here does not invalidate V05.
    r = run("cross", [*cli, "build", kit / "project", "--target", "windows", "--profile", "shipping",
                      "--out", out / "cross-export"], expected=2)
    if json.loads(r)["error"]["code"] != "identity_mismatch":
        raise RuntimeError("unexpected V05 error")
run("seeds", [*py, src / "seed.py", repo, kit, out / "pack"])
core = build("core", ("Review.cs", "Review"))
run("core", [dotnet, core, kit / "project"])
cases = out / "cases"
run("cases", [*py, src / "cases.py", kit, cases])
study = [*py, src / "study.py", cases, src / "proposals.jsonl"]
run("score", study)
if args.extractor:
    from typed import check_binding
    check_binding(src, repo, out, kit, py, dotnet, args.extractor.resolve(strict=True) / "dotnet.exe", run)
if args.presentation:
    text = build("labels", single="TextProbe.cs")
    run("labels", [dotnet, text, "完成任务领取奖励", "100", "24", "4"], cwd=kit / "project")
    run("labels3", [dotnet, text, "完成每日任务领取额外奖励", "84", "20", "4"], cwd=kit / "project")
    fx = build("effects", single="EffectProbe.cs")
    run("effects", [dotnet, fx, "17", "42", "43"])
    run("reverse", [dotnet, fx, "16", "43", "42"])
if args.gpu:
    game = build("original")
    run("replay", [*study, dotnet, game, out / "pixels"])
    overlay = build("instrumented", ("View.cs", "Play.Session"))
    for name in ("A", "B", "E", "overlap"):
        copytree(cases / ("A" if name == "overlap" else name) / "base/project", out / "live" / name)
    run("view", [dotnet, overlay, out / "live", out / "pixels"])
if inputs != dict(kit=pins(kit), probes=pins(src)):
    raise RuntimeError("inputs changed during replay")
print("Audit replay complete", out)
