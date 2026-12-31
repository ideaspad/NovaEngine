"""Execute one isolated, relocated managed game against the installed native UI bridge."""
import argparse
from hashlib import sha256
import importlib.util
import json
from pathlib import Path
import platform
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
SOURCES = [ROOT / "sdk/presentation/ui" / name for name in ("Nova.Ui.cs", "Nova.Ui.props")]
SOURCES += [HERE / name for name in ("Program.cs", "Binding.csproj", "run.py", "test_install.py")]
FIXTURE = HERE.parents[1] / "data/card_fixture.py"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def projects(out, types):
    fixture = load("ui_cards", FIXTURE)
    for label in ("original", "wide", "nested", "empty"):
        root = out / label
        fixture.make_project(root, types)
        if label == "original":
            continue
        ui = root / fixture.UI_PATH
        panel = json.loads(ui.read_bytes())
        right = panel["children"][1]
        right["layout"]["width"] = 120
        right["overrides"] = [dict(placements=["4"], node="9", component="11", field="opacity", value=0.25)]
        if label in ("nested", "empty"):
            ledger = root / fixture.HISTORY_PATH
            history = json.loads(ledger.read_bytes())
            allocation = next(row for row in history["events"] if row["allocate"] == fixture.UI_GUID)
            if label == "nested":
                allocation["locals"].append("18")
                panel["children"] = [dict(type="Panel", localId="18", children=panel["children"])]
            else:
                allocation["locals"] = []
                panel["children"] = []
            ledger.write_text(json.dumps(history), encoding="utf-8")
        ui.write_text(json.dumps(panel, ensure_ascii=False), encoding="utf-8")


def run(out: Path, dotnet: Path, types: Path, native: Path):
    out = out.resolve()
    dotnet, types, native = (p.resolve(strict=True) for p in (dotnet, types, native))
    if any(out.is_relative_to(p) for p in (ROOT, dotnet.parent, types.parent, native.parent)):
        raise ValueError("use an independent output directory")
    if native.name != "NovaUiBinding.dll" or not native.is_file():
        raise ValueError("expected the installed NovaUiBinding.dll")
    out.mkdir(parents=True)

    def inputs():
        pins = {p.relative_to(ROOT).as_posix(): digest(p) for p in [*SOURCES, FIXTURE]}
        pins.update({p.name: digest(p) for p in (types, native, dotnet)})
        return pins

    before = inputs()
    package = load("test_ui_install", HERE / "test_install.py")
    assemblies = package.prepare(out / "package", dotnet, types)
    package_report = out / "package/summary.json"
    info = json.loads(package_report.read_bytes())
    temp = out / "temp"
    temp.mkdir()
    env = package.reader._environment(dotnet, temp)
    env["DOTNET_CLI_UI_LANGUAGE"] = "en-US"
    project = out / "app"
    project.mkdir()
    for name in ("Binding.csproj", "Program.cs"):
        shutil.copyfile(HERE / name, project / name)
    config = out / "NuGet.Config"
    config.write_text("<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf-8")

    def invoke(label, cwd, *args):
        command = [str(dotnet), *map(str, args)]
        process = subprocess.run(command, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                 timeout=150)
        log = out / (label + ".log")
        log.write_bytes(process.stdout)
        with (out / "commands.jsonl").open("a", encoding="utf-8") as stream:
            print(json.dumps(dict(argv=command, cwd=str(cwd), code=process.returncode, log=log.name)), file=stream)
        if process.returncode:
            raise RuntimeError(f"{label} failed, see {log}")
        return process.stdout.decode("utf-8-sig").strip()

    build = out / "build"
    invoke("build", project, "build", "Binding.csproj", "-c", "Release", "--disable-build-servers",
           "--output", build, "-m:1", "-p:UseSharedCompilation=false", "-p:DebugType=none",
           "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
           f"-p:RestoreConfigFile={config}", f"-p:NovaUiDir={assemblies.as_posix()}",
           f"-p:NovaUiNative={native.as_posix()}")
    expected = dict(info["files"])
    expected[native.name] = digest(native)
    expected["Binding.dll"] = digest(build / "Binding.dll")
    deployed = build.rename(out / "relocated game")
    if expected != {p.name: digest(p) for p in deployed.glob("*.dll")}:
        raise RuntimeError("the game did not deploy the exact installed assemblies and bridge")
    projects(out / "projects", types)
    report = json.loads(invoke("game", deployed, "Binding.dll", out / "projects"))
    if report["activations"] != [17, 17, 16] or report["alternate"] != 1:
        raise RuntimeError("action dispatch did not match the active presentation")
    if before != inputs():
        raise RuntimeError("inputs changed during the run")
    summary = dict(task="RFUI-01-SDK", passed=True, platform=platform.platform(), python=sys.version,
                   dotnet=info["dotnet"], inputs=before, files=expected, package=digest(package_report), report=report)
    path = out / "summary.json"
    path.write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print(json.dumps(dict(summary=digest(path), report=report)))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("out", "dotnet", "types", "native"):
        parser.add_argument("--" + key, type=Path, required=True)
    run(**vars(parser.parse_args()))
