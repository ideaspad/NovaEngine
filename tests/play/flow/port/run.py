"""Run one isolated Starport CPU command comparison against a verified runtime SDK matrix."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
APPLICATION = ROOT / "games/Starport/Application"
CONTRACT = ROOT / "hosts/windows/application/Entry.cs"
sys.path.insert(0, str(ROOT / "tools/binding_generator"))
from project_build import _environment


def sha(file):
    return hashlib.sha256(file.read_bytes()).hexdigest()


def read(path):
    return json.loads(path.read_bytes())


def files(folder):
    return {item.relative_to(folder).as_posix(): sha(item)
            for item in sorted(folder.rglob("*")) if item.is_file()}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def run(candidate, dotnet, out, runtime_pin):
    require(not out.exists() and not any(out.is_relative_to(path) for path in (ROOT, candidate, dotnet.parent)),
            "Use a new external directory")
    sdk = candidate / "RuntimeSDK"
    require(sha(sdk / "runtime-sdk.json") == runtime_pin and files(sdk) == {
        **read(sdk / "runtime-sdk.json")["files"], "runtime-sdk.json": runtime_pin
    }, "Unexpected runtime SDK")
    project = APPLICATION / "Project"
    def inputs():
        return dict(application=files(APPLICATION), scripts=files(APPLICATION.parent / "Scripts"),
                    contract=sha(CONTRACT), tests=files(HERE))

    original = inputs()
    out.mkdir(parents=True)
    env = _environment(out, dotnet)
    version = read(sdk / "Authoring/ProjectSDK/project-sdk.json")["dotnet"]
    (out / "global.json").write_text(json.dumps(dict(sdk=dict(version=version, rollForward="disable"))))
    config = out / "NuGet.Config"
    config.write_text("<configuration><packageSources><clear/></packageSources></configuration>")

    def execute(cwd, log, *args, expected=0):
        with (out / log).open("xb") as stdout, (out / (log + ".stderr")).open("xb") as stderr:
            code = subprocess.run([str(item) for item in args], cwd=cwd, env=env, stdin=subprocess.DEVNULL,
                                  stdout=stdout, stderr=stderr, timeout=180).returncode
        require(code == expected, f"exit {code} in {log} (see {out})")

    # Use the SDK-produced declaration table for this exact type source.
    template = candidate / "preview-Starport/project"
    require(files(template / "Types") == files(project / "Types"), "Rebuild the changed project type table")
    manifest = read(template / "nova.project.json")
    digest = sha(template / "types.json")
    require(manifest.pop("declarations") == dict(path="types.json", sha256=digest, version=1)
            and manifest == read(project / "nova.project.json"), "Wrong Starport project")
    source = shutil.copytree(project, out / "project")
    for name in ("nova.project.json", "types.json"):
        shutil.copyfile(template / name, source / name)
    baseline = files(source)
    tools = sdk / "Authoring/EditSDK/tools"
    sys.path[:0] = [str(tools / "asset_baker"), str(tools / "binding_generator")]
    from nova_baker.ref_delivery import build_delivery
    factory = sha(candidate / "pack-Starport/client/Game.Factory.dll")
    receipt = build_delivery(source, out / "bundle", target="windows", abi=1, build_id=factory, types_sha256=digest)
    evidence = dict(runtimePin=runtime_pin, inputs=original, source=baseline, sdk=version, profiles={})

    for profile in ("preview", "pack"):
        label = profile + "-Starport"
        session, presentation = candidate / label, candidate / "presentation" / label
        identity = read(session.with_suffix(".json"))
        output = out / profile
        output.mkdir()
        execute(output, profile + "-sdk.json", sys.executable, "-I", "-B", "-S", "-X", "utf8", sdk / "runtime.py",
                "--runtime-pin", runtime_pin, "check", "--session", session, "--pin", identity["pin"],
                "--libraries", presentation, "--libraries-pin", read(presentation.with_suffix(".json"))["librariesPin"])
        libraries = read(out / (profile + "-sdk.json"))
        require(libraries["ok"] and libraries["profile"] == profile and libraries["namespace"] == "starport"
                and libraries["digest"] == digest, "Incompatible session")
        app = output / "app"
        host = output / "host"
        host.mkdir()
        for source_file in (CONTRACT, HERE / "Runner.csproj", HERE / "Program.cs"):
            shutil.copyfile(source_file, host / source_file.name)
        source_copy = output / "Starport"
        shutil.copytree(APPLICATION.parent / "Scripts", source_copy / "Scripts")
        game = shutil.copytree(APPLICATION, source_copy / "Application")
        declaration = read(game / "application.json")
        for name, path, target in (("host", host / "Runner.csproj", app),
                                   ("business", game / "Business.csproj", output / "module")):
            metadata = [] if name == "host" else [
                "-p:NovaProject=" + declaration["namespace"], "-p:NovaHostPin=" + sha(app / "Nova.Desktop.dll")]
            execute(output, f"{profile}-{name}.log", dotnet, "build", path, "-c", "Release", "-o", target,
                    "--configfile", config, "--disable-build-servers", "-m:1", "-p:UseSharedCompilation=false",
                    "-p:NuGetAudit=false", "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
                    "-p:ImportDirectoryPackagesProps=false", f"-p:TypeBin={session / 'client'}", f"-p:HostBin={app}",
                    f"-p:Profile={profile}", f"-p:Presentation={presentation}", *metadata)
        shutil.copyfile(output / "module/Game.Business.dll", app / "Game.Business.dll")
        expected = {k: v for k, v in read(session / "session.json")["files"]["client"].items() if k.endswith(".dll")}
        expected["Nova.Ui.dll"] = libraries["files"]["Nova.Ui.dll"]
        require(all(sha(app / k) == v for k, v in expected.items()), "Wrong CPU dependencies")
        content = [source] if profile == "preview" else [out / "bundle/delivery", receipt["contentRevision"], factory]
        command = dotnet, "Nova.Desktop.dll", declaration["entry"], *content
        execute(app, profile + ".json", *command)
        record = read(out / (profile + ".json"))
        opposite = "pack" if profile == "preview" else "preview"
        changed = shutil.copytree(app, output / "incompatible")
        rejections = {}
        for library, reason in (("Nova.Assets.dll", "reader_profile_mismatch"),
                                ("Nova.SceneAssets.dll", "adapter_profile_mismatch")):
            other = candidate / (opposite + "-Starport") / "client" / library
            log = profile + "-" + reason + ".log"
            shutil.copyfile(other, changed / library)
            execute(changed, log, *command, expected=2)
            require(reason.encode() in (out / (log + ".stderr")).read_bytes(), f"unexpected error in {log}")
            rejections[library] = dict(rejected=sha(other), reason=reason)
            shutil.copyfile(app / library, changed / library)
        require(files(changed) == files(app), "Failed to restore the selected profile")
        execute(changed, profile + "-restored.json", *command)
        require(read(out / (profile + "-restored.json")) == record, "Recovered run differs from its baseline")
        evidence["profiles"][profile] = dict(record=record, files=files(app), rejections=rejections)
        require(files(source) == baseline, "Fixture did not restore the baseline")
    require(inputs() == original, "Source changed, repeat the comparison")
    a, b = [evidence["profiles"][p]["record"] for p in ("preview", "pack")]
    require(a["common"] == b["common"], "Preview and pack command streams differ")
    require(a["parity"] == b["parity"], "Preview and pack disagree in the original-game comparison")
    (out / "summary.json").write_bytes((json.dumps(evidence, indent=2, ensure_ascii=False) + "\n").encode())
    return dict(summary=sha(out / "summary.json"), common=a["common"], parity=a["parity"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for option in ("dotnet", "candidate", "out"):
        parser.add_argument("--" + option, type=lambda value: Path(value).resolve(), required=True)
    parser.add_argument("--runtime-pin", required=True)
    print(json.dumps(run(**vars(parser.parse_args()))))
