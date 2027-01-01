"""PLVIEW-02. Replay Starport on CPU with real project components and synthetic receipts."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
TYPES = ROOT / "tools/binding_generator"
EDIT = ROOT / "tests/play/edit/port"
PROJECT = ROOT / "games/authoring/Starport"
RUNTIME_PIN = "5ad950ba3d03babfce2c8819ff511aacfbd8ef32e761b7bb18e6d6e41c95d8bd"
sys.path[:0] = [str(HERE), str(TYPES), str(EDIT), str(ROOT / "tools/asset_baker")]

from verify import verify
from nova_baker.ref_delivery import build_delivery
from operate import operate
from project_build import _environment
from routes import scenarios
from stage import GAME, PLUME, BUTTONS, stage


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def inventory(folder):
    return {p.relative_to(folder).as_posix(): digest(p) for p in sorted(folder.rglob("*")) if p.is_file()}


def save(path, data):
    path.write_bytes((json.dumps(data, indent=2, ensure_ascii=False, allow_nan=False) + "\n").encode())


def invoke(root, env, log, *args, data=None):
    command = [str(part) for part in args]
    raw = None if data is None else json.dumps(data, allow_nan=False).encode()
    with log.open("xb") as stream, log.with_suffix(".stderr").open("xb") as errors:
        proc = subprocess.run(command, cwd=root, env=env, input=raw, stdout=stream,
                              stderr=errors, timeout=180)
    if proc.returncode:
        raise RuntimeError(f"{command[0]} returned {proc.returncode}, see {log} and .stderr")
    if log.suffix == ".json" and data is None:
        return json.loads(log.read_bytes())


def compile_host(dotnet, candidate, profile, out, env, dlls):
    work = out / profile
    shutil.copytree(out / "code", work)
    name = profile + "-Starport"
    invoke(work, env, work / "build.log", dotnet, "build", "PortView.csproj", "-c", "Release",
           "--configfile", "NuGet.Config", "--disable-build-servers", "-m:1", "-p:UseSharedCompilation=false",
           "-p:NuGetAudit=false", "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
           "-p:ImportDirectoryPackagesProps=false", f"-p:TypeBin={candidate / name / 'client'}",
           f"-p:Profile={profile}", f"-p:Presentation={candidate / 'presentation' / name}")
    binary = work / "bin/Release/net10.0"
    player = out / "players" / profile / "app"
    player.mkdir(parents=True)
    for file in binary.iterdir():
        if file.suffix in (".dll", ".json"):
            shutil.copyfile(file, player / file.name)
    actual = {p.name: digest(p) for p in player.glob("*.dll") if p.name != "PortView.dll"}
    if actual != dlls:
        raise ValueError(f"Mixed {profile} assemblies")
    return player / "PortView.dll"


def snapshots(transaction, project, out):
    shutil.copytree(project, transaction)
    for key in ("shared", "split", "widen", "restore"):
        report = operate(transaction, "inspect" if key == "shared" else key)
        if report["width"] != (420 if key == "widen" else 378) or report["shared"] != (key == "shared"):
            raise ValueError(f"Unexpected state in {key}")
        save(out / (key + ".json"), report)
        shutil.copytree(transaction, out / "sources" / key)


def check_builds(candidate, runtime_pin, env, out):
    sdk = candidate / "RuntimeSDK"
    python = sys.executable, "-I", "-B", "-S", "-X", "utf8"
    runtime = invoke(out, env, out / "runtime.json", *python, ROOT / "sdk/packaging/runtime/install.py",
                     "--verify", sdk, "--pin", runtime_pin)
    builds = {}
    for profile in ("preview", "pack"):
        name = profile + "-Starport"
        session = candidate / name
        libraries = candidate / "presentation" / name
        pin = json.loads(session.with_suffix(".json").read_bytes())["pin"]
        library_pin = json.loads(libraries.with_suffix(".json").read_bytes())["librariesPin"]
        info = invoke(out, env, out / f"{profile}-build.json", *python, sdk / "runtime.py",
                      "--runtime-pin", runtime_pin, "check", "--session", session, "--pin", pin,
                      "--libraries", libraries, "--libraries-pin", library_pin)
        record = json.loads((session / "session.json").read_bytes())
        if not (info["ok"] and info["profile"] == profile and info["namespace"] == "starport"
                and info["digest"] == record["digest"] and record["installPin"] == runtime["installPin"]):
            raise ValueError(f"Expected matching Starport {profile} project")
        dlls = {k: v for k, v in record["files"]["client"].items() if k.endswith(".dll")}
        dlls["Nova.Ui.dll"] = info["files"]["Nova.Ui.dll"]
        builds[profile] = dict(info, playerInputs=dlls)
    preview = candidate / "preview-Starport/project"
    manifest = json.loads((preview / "nova.project.json").read_bytes())
    signature = builds["preview"]["digest"]
    if (builds["pack"]["digest"] != signature or
            manifest.pop("declarations", None) != dict(path="types.json", version=1, sha256=signature)
            or manifest != json.loads((PROJECT / "nova.project.json").read_bytes())):
        raise ValueError("Mismatched Starport declarations")
    expected = inventory(PROJECT)
    expected["nova.project.json"] = digest(preview / "nova.project.json")
    expected["types.json"] = signature
    if inventory(preview) != expected:
        raise ValueError("Expected the current Starport authoring source")
    return builds


def run(dotnet, candidate, out, transaction, runtime_pin):
    protected = ROOT, candidate, dotnet.parent
    if any(dest.is_relative_to(root) for dest in (out, transaction) for root in protected):
        raise ValueError("Use fresh directories outside all inputs")
    if transaction.exists() or out.exists() or out.is_relative_to(transaction) or transaction.is_relative_to(out):
        raise FileExistsError("Use a fresh transaction directory and a new output directory")
    out.mkdir(parents=True)
    env = _environment(out, dotnet)
    originals = inventory(PROJECT)
    files = [GAME, BUTTONS, PLUME, EDIT / "operate.py", *sorted(HERE.glob("*.cs")),
             *sorted(HERE.glob("*.py")), HERE / "PortView.csproj"]
    inputs = {str(p): digest(p) for p in files}
    builds = check_builds(candidate, runtime_pin, env, out)
    project_sdk = candidate / "RuntimeSDK/Authoring/ProjectSDK/project-sdk.json"
    version = json.loads(project_sdk.read_bytes())["dotnet"]
    save(out / "global.json", dict(sdk=dict(version=version, rollForward="disable")))
    code = out / "code"
    stage(code, ui_source=False)
    for file in (HERE / "PortView.csproj", HERE / "Replay.cs"):
        shutil.copyfile(file, code / file.name)
    (code / "NuGet.Config").write_bytes(b"<configuration><packageSources><clear/></packageSources></configuration>")
    snapshots(transaction, candidate / "preview-Starport/project", out)
    events, expected = scenarios()
    save(out / "events.json", events)
    save(out / "expected.json", expected)
    extra, _ = scenarios(recovery=True)
    save(out / "recovery-events.json", extra)
    for profile, build in builds.items():
        host = compile_host(dotnet, candidate, profile, out, env, build["playerInputs"])
        paths = {}
        for key in ("shared", "split", "widen", "restore"):
            src = out / "sources" / key
            if profile == "preview":
                paths[key] = dict(directory=str(src))
            else:
                factory = digest(host.parent / "Game.Factory.dll")
                bundle = out / "bundles" / key
                receipt = build_delivery(src, bundle, target="windows", abi=1, build_id=factory,
                                         types_sha256=builds[profile]["digest"])
                directory = host.parent.parent / key
                shutil.copytree(bundle / "delivery", directory)
                if key == "shared" and inventory(directory) != inventory(candidate / "pack-Starport/delivery"):
                    raise ValueError("Original package differs from the verified Starport delivery")
                paths[key] = dict(directory=str(directory), pin=receipt["contentRevision"], buildId=factory)
        save(out / f"{profile}-sources.json", paths)
        for prefix, cards in (("", events), ("recovery-", extra)):
            invoke(host.parent, env, out / f"{prefix}{profile}.json", dotnet, host,
                   data=dict(sources=paths, events=cards))
    if inputs != {str(p): digest(p) for p in files} or originals != inventory(PROJECT):
        raise ValueError("Source changed during capture. Retain this run and start a new one.")
    save(out / "inputs.json", dict(inputs=inputs, builds=builds, projects=originals, dotnet=version,
                                  python=sys.version, sources=inventory(code)))
    report = verify(out)
    save(out / "summary.json", report)
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("dotnet", "candidate", "out", "transaction"):
        parser.add_argument("--" + flag, type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--runtime-pin", default=RUNTIME_PIN)
    args = parser.parse_args()
    result = run(**vars(args))
    output = args.out / "summary.json"
    print(json.dumps(dict(ok=True, summary=str(output), sha256=digest(output), preview=result["preview"],
                          pack=result["pack"], recovery=result["recovery"], rejected=len(result["rejected"]),
                          conflictCases=result["conflictCases"]), ensure_ascii=False))
