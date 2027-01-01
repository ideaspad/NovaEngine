"""PLCASE-02. Replay trusted Starport sources against an installed NovaLanguage, CPU only."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from starport.routes import routes
from starport.verify import verify

SDK_FILES = ("Nova.Language.cs", "Nova.Language.g.cs", "Nova.Game.cs", "Nova.UI.cs",
             "Nova.Vfx.cs", "Nova.Spatial.cs")


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def write(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, allow_nan=False), encoding="utf-8")
    return digest(path)


def stage(project, language, out, trial):
    manifest = json.loads((project / "nova.project.json").read_text(encoding="utf-8"))
    app = manifest["application"]
    if (manifest["namespace"] != "starport" or app["orientation"] != "portrait" or
            app["project"] != "Starport.csproj" or
            app["entry"] != "Scripts/Game.cs" or app["sources"] != "Scripts"):
        raise ValueError("expected the portrait Starport project")
    scripts = {p.relative_to(project).as_posix() for p in (project / "Scripts").rglob("*.cs")}
    expected = {"Scripts/Game.cs"}
    if trial:
        expected.add("Scripts/Features/TrialChange.cs")
    if scripts != expected:
        raise ValueError(f"wrong Starport source set: {sorted(scripts ^ expected)}")
    files = [(HERE, name, name) for name in ("Capture.csproj", "Capture.cs")]
    files += [(language, name, f"Nova/{name}") for name in SDK_FILES]
    files += [(project, name, name) for name in sorted(scripts)]
    hashes = {"nova.project.json": digest(project / "nova.project.json")}
    for root, name, relative in files:
        source = root / name
        if not source.resolve(strict=True).is_relative_to(root):
            raise ValueError(f"out-of-tree source: {source}")
        dest = out / relative
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, dest)
        hashes[relative] = digest(dest)
    return hashes


def capture(dotnet, out):
    tmp = out / "tmp"
    tmp.mkdir()
    env = dict(os.environ, DOTNET_ROOT=str(dotnet.parent), DOTNET_CLI_HOME=str(out / "home"),
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
               DOTNET_NOLOGO="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="1",
               NUGET_PACKAGES=str(out / "packages"), TMP=str(tmp), TEMP=str(tmp), TMPDIR=str(tmp))
    (out / "NuGet.Config").write_text(
        "<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf-8")
    with (out / "build.log").open("wb") as log:
        subprocess.run([dotnet, "build", "Capture.csproj", "-c", "Release", "-o", "bin",
                        "-p:UseSharedCompilation=false", "--disable-build-servers"], cwd=out, env=env,
                       stdout=log, stderr=subprocess.STDOUT, check=True, timeout=120)
    with (out / "inputs.json").open("rb") as inputs, (out / "capture.log").open("wb") as log:
        result = subprocess.run([dotnet, "bin/Capture.dll"], cwd=out, env=env, stdin=inputs,
                                stderr=log, stdout=subprocess.PIPE, check=True, timeout=60)
    return json.loads(result.stdout)


def run(args):
    project, language, dotnet = (path.resolve(strict=True) for path in
                                 (args.project, args.language, args.dotnet))
    out = args.out.resolve()
    protected = [HERE, project, language]
    protected.extend(root for root in HERE.parents if (root / "AGENTS.md").is_file())
    protected.extend(root for root in language.parents if (root / "sdk.json").is_file() or
                     (root / "kit.json").is_file())
    if out.exists() or any(out.is_relative_to(parent) for parent in protected):
        raise ValueError("--out must be new and outside the checkout, project and language directory")
    out.mkdir(parents=True)
    plan = routes(args.trial)
    expected_pin = write(out / "expected.json", plan)
    inputs_pin = write(out / "inputs.json", [row["input"] for row in plan["frames"]])
    sources = stage(project, language, out, args.trial)
    recording = {"format": "starport.commands.v1", "game": "starport", "baseline": "1dcaa0d",
                 "liftPercent": plan["liftPercent"], "sourceSha256": sources,
                 "frames": capture(dotnet, out)}
    commands_pin = write(out / "commands.json", recording)
    result = verify(recording, args.trial)
    result.update(expectedSha256=expected_pin, inputsSha256=inputs_pin,
                  commandsSha256=commands_pin, assemblySha256=digest(out / "bin/Capture.dll"),
                  routesSha256=digest(HERE / "routes.py"), out=str(out))
    write(out / "result.json", result)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("project", "language", "dotnet", "out"):
        parser.add_argument("--" + name, type=Path)
    parser.add_argument("--check", type=Path, help="Recheck commands.json without a compiler")
    parser.add_argument("--trial", action="store_true", help="Expect PLFIRST-02's 18%% lift")
    args = parser.parse_args()
    try:
        paths = [args.project, args.language, args.dotnet, args.out]
        if args.check and not any(paths):
            result = verify(json.loads(args.check.read_bytes()), args.trial)
            result["commandsSha256"] = digest(args.check)
        elif not args.check and all(paths):
            result = run(args)
        else:
            raise ValueError("supply --check alone or --project, --language, --dotnet and --out")
    except (OSError, ValueError, TypeError, KeyError, subprocess.SubprocessError) as exc:
        print(json.dumps({"ok": False, "stage": "starport-cpu",
                          "error": {"code": type(exc).__name__, "reason": str(exc)}}))
        return 2
    print(json.dumps({"ok": True, "stage": "starport-cpu", "result": result}))
    return 0


if __name__ == "__main__":
    sys.exit(main())
