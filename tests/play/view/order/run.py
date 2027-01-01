"""Build the two E4 skins or capture the hidden-window comparison. Use check.py to verify."""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import zipfile
from xml.etree import ElementTree

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
PROBE = ROOT / "reports/architecture-639675f/probes/View.cs"
SKIN = ROOT / "tests/refactor/consumer/game/Showcase.cs"
LAB = "6c9f63e3dfba1c8c20c7c37f285dee62171234e349d7423f067d81bcce63c4a6"
VIEW = "4afeb1b7d4f15ffbe12f3ccece723f2eb1aac31c1e950aa1859c0e1580135dd2"
POSITIONS = (660, 300, 270, 240)


def require(value, message):
    if not value:
        raise ValueError(message)


def pin(path):
    return sha256(path.read_bytes()).hexdigest()


def pins(root):
    return {f.relative_to(root).as_posix(): pin(f) for f in sorted(root.rglob("*")) if f.is_file()}


def save(path, obj):
    path.write_text(json.dumps(obj, ensure_ascii=False, indent=2, sort_keys=True) + "\n", encoding="utf8", newline="\n")


def read(path):
    return json.loads(path.read_bytes())


def invoke(out, cwd, dotnet, tag, *args):
    env = dict(os.environ, DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_NOLOGO="1",
               DOTNET_ROOT=str(dotnet.parent), DOTNET_ROOT_X64=str(dotnet.parent),
               DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true", DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
               MSBUILDDISABLENODEREUSE="1", DOTNET_CLI_USE_MSBUILD_SERVER="0",
               MSBuildEnableWorkloadResolver="false", NUGET_CERT_REVOCATION_MODE="offline")
    for key in ("TEMP", "DOTNET_CLI_HOME", "NUGET_PACKAGES", "NUGET_HTTP_CACHE_PATH", "NUGET_SCRATCH"):
        folder = out / "cache" / key
        folder.mkdir(parents=True, exist_ok=True)
        env[key] = str(folder)
    env["TMP"] = env["TMPDIR"] = env["TEMP"]
    cmd = list(map(str, [dotnet, *args]))
    result = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, timeout=240)
    (out / f"{tag}.log").write_bytes(result.stdout)
    (out / f"{tag}.err").write_bytes(result.stderr)
    save(out / f"{tag}.json", dict(cwd=str(cwd), args=cmd, code=result.returncode))
    require(result.returncode == 0, f"{tag} returned {result.returncode}, see {out}/{tag}.log and .err")
    return result.stdout


def application(root):
    return root / "bin/Release/net10.0/Counter.dll"


def run_probe(out, name, dotnet, mode):
    folder = out / mode
    folder.mkdir()
    shutil.copytree(out / name / "project", folder / "project")
    invoke(out, folder, dotnet, mode, application(out / name), mode, folder)


def build(args):
    out = args.out.resolve()
    lab, dotnet = (p.resolve(strict=True) for p in (args.lab, args.dotnet))
    require(not out.is_relative_to(ROOT) and not out.is_relative_to(dotnet.parent), "choose a new external directory")
    require(pin(lab) == LAB, "expected the archived StarlightLab.zip")
    require(sha256(PROBE.read_bytes().replace(b"\r\n", b"\n")).hexdigest() == VIEW, "changed historical View.cs")
    out.mkdir(parents=True)
    version = invoke(out, out, dotnet, "sdk", "--version").decode().strip()
    require(version.startswith("10."), "use .NET 10 SDK")
    invoke(out, out, dotnet, "runtime", "--list-runtimes")
    prefix = "StarlightLab/StarlightCode/"
    old, new = out / "old", out / "new"
    with zipfile.ZipFile(lab) as archive:
        for name in archive.namelist():
            if name.startswith(prefix) and not name.endswith("/"):
                path = old / name.removeprefix(prefix)
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(archive.read(name))
    shutil.copyfile(PROBE, old / "View.cs")
    shutil.copyfile(HERE / "Order.cs", old / "Order.cs")
    project = ElementTree.parse(old / "Counter.csproj")
    ElementTree.SubElement(project.find("PropertyGroup"), "StartupObject").text = "Order"
    for source in ("View.cs", "Order.cs"):
        ElementTree.SubElement(project.find("ItemGroup"), "Compile", Include=source)
    project.write(old / "Counter.csproj", encoding="utf-8")
    shutil.copytree(old, new)
    shutil.copyfile(SKIN, new / SKIN.name)
    sources = pins(old)
    require({k for k, v in pins(new).items() if sources[k] != v} == {SKIN.name}, "expected only Showcase.cs to change")
    for name in ("old", "new"):
        invoke(out, out / name, dotnet, name + "-build", "build", "Counter.csproj", "-c", "Release",
               "--disable-build-servers", "-m:1", "-p:UseSharedCompilation=false", "-p:NuGetAudit=false")
        run_probe(out, name, dotnet, name + "-cpu")
    cpu = {}
    for x in POSITIONS:
        cpu[x] = {}
        for state in ("idle", "effects"):
            plain = out / "old-cpu" / str(x) / f"{state}.quads"
            fixed = out / "new-cpu" / str(x) / f"{state}.quads"
            late = fixed.with_name(state + "-late.quads")
            require(pin(plain) == pin(late) != pin(fixed) and plain.stat().st_size == fixed.stat().st_size,
                    f"{x} {state} changed commands beyond the caption move")
            cpu[x][state] = dict(count=fixed.stat().st_size // 40, old=pin(plain), fixed=pin(fixed), late=pin(late))
    metadata = dict(python=sys.version, platform=platform.platform(), lab=str(lab), labHash=LAB,
                    dotnet=str(dotnet), dotnetHash=pin(dotnet), sdk=version, sources=sources, candidate=pin(SKIN),
                    cpu=cpu, builds={name: pins(application(out / name).parent) for name in ("old", "new")})
    save(out / "build.json", metadata)
    print(f"CPU comparison complete. See {out / 'build.json'}")


def capture(out):
    require(not out.is_relative_to(ROOT), "use an external build")
    build_info = read(out / "build.json")
    dotnet = Path(build_info["dotnet"])
    require(pin(dotnet) == build_info["dotnetHash"] and pin(SKIN) == build_info["candidate"], "stale build")
    for name in ("old", "new"):
        require(pins(application(out / name).parent) == build_info["builds"][name], f"{name} binaries changed")
        for path, value in build_info["sources"].items():
            expected = build_info["candidate"] if name == "new" and path == SKIN.name else value
            require(pin(out / name / path) == expected, f"{name}/{path} changed since the CPU run")
    run_probe(out, "old", dotnet, "legacy")
    run_probe(out, "new", dotnet, "capture")
    files = {name: pin(out / name) for name in ("build.json", "legacy.log", "capture.log")}
    for directory in ("legacy", "capture"):
        for relative, value in pins(out / directory).items():
            files[f"{directory}/{relative}"] = value
    save(out / "artifacts.json", files)
    print(f"Captured. Verify with check.py --run {out}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    actions = parser.add_subparsers(dest="action", required=True)
    prepare = actions.add_parser("build", help="CPU only, no window")
    for key in ("out", "lab", "dotnet"):
        prepare.add_argument("--" + key, required=True, type=Path)
    actions.add_parser("capture", help="requires Windows-GPU").add_argument("--run", type=Path, required=True)
    args = parser.parse_args()
    try:
        if args.action == "build":
            build(args)
        else:
            capture(args.run.resolve(strict=True))
    except (ValueError, KeyError, OSError, subprocess.SubprocessError) as error:
        sys.exit(f"PLVIEW-01 failed: {error}")
