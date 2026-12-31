"""Exercise optional C# controls in the same installed UI session as the layout API."""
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
ROOT = HERE.parents[4]
UI = ROOT / "sdk/presentation/ui"
LAYOUT = HERE.parents[1] / "binding"
FIXTURE = HERE.parents[2] / "data/card_fixture.py"
SOURCES = (UI / "install_controls.py", UI / "Nova.Ui.Controls.props", UI / "Nova.Ui.Controls.cs")
CLIENT = (HERE / "Program.cs", HERE / "Controls.csproj")


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def check(ok, message):
    if not ok:
        raise ValueError(message)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def project(out, types, modal):
    fixture = load("control_fixture", FIXTURE)
    fixture.make_project(out, types)
    source, ledger = out / fixture.UI_PATH, out / fixture.HISTORY_PATH
    panel, history = map(lambda p: json.loads(p.read_bytes()), (source, ledger))
    ids = []

    def node(local, kind, x, y, width, height, **extra):
        ids.append(str(local))
        return dict(localId=str(local), type=kind, layout=dict(x=x, y=y, width=width, height=height), **extra)

    rows = [node(25 + i, "Button", 0, i * 60, 280, 60, text="道具", action="buy") for i in range(3)]
    items = [node(17, "Button", 660, 238, 120, 64, text="右卡", action="claim"),
             node(18, "TextInput", 80, 90, 300, 60, text=""),
             node(22, "List", 20, 210, 320, 120, children=rows)]
    if modal:
        items.append(node(30, "Layer", 500, 140, 300, 250, action="dismiss", children=[
            node(31, "TextInput", 10, 20, 270, 48, text=""),
            node(32, "Button", 10, 110, 250, 66, text="确认", action="confirm")]))
    panel["children"] = items
    next(e for e in history["events"] if e["allocate"] == fixture.UI_GUID)["locals"] = ids
    source.write_text(json.dumps(panel, ensure_ascii=False), "utf-8")
    ledger.write_text(json.dumps(history), "utf-8")


def run(out, dotnet, types, native, layout_native=None):
    out = out.resolve()
    package = load("ui_package", LAYOUT / "test_install.py")
    sources = (*SOURCES, *CLIENT, *package.UI_FILES, HERE / "run.py", FIXTURE, LAYOUT / "test_install.py")
    dotnet, types, native = (p.resolve(strict=True) for p in (dotnet, types, native))
    external = {"sdk": dotnet, "types": types, "native": native}
    if layout_native:
        external["layout"] = layout_native.resolve(strict=True)
    check(not any(out.is_relative_to(p) for p in (ROOT, *(p.parent for p in external.values()))),
          "use an independent output directory")
    check(native.name == "NovaUiBinding.dll", "expected installed NovaUiBinding.dll")

    def inputs():
        return {p.relative_to(ROOT).as_posix(): digest(p) for p in sources} | {
            name: digest(p) for name, p in external.items()}

    before = inputs()
    out.mkdir(parents=True)
    base = package.prepare(out / "layout", dotnet, types)
    check(package.inventory(base) == json.loads((out / "layout/summary.json").read_bytes())["files"],
          "inconsistent base assemblies")
    temp = out / "temp"
    temp.mkdir()
    env = package.reader._environment(dotnet, temp)
    env.update(PYTHONUTF8="1", DOTNET_CLI_UI_LANGUAGE="en-US")
    rejected = {}

    def invoke(label, *args, expect=None, cwd=out):
        argv = list(map(str, args))
        process = subprocess.run(argv, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                 timeout=150)
        log = out / (label + ".log")
        log.write_bytes(process.stdout)
        with (out / "commands.jsonl").open("a", encoding="utf-8") as stream:
            print(json.dumps(dict(argv=argv, cwd=str(cwd), code=process.returncode, log=log.name)), file=stream)
        text = process.stdout.decode("utf-8-sig", "replace")
        check((process.returncode and expect in text) if expect else process.returncode == 0, str(log))
        if expect:
            rejected[label] = expect
        return text.strip()

    producer = out / "producer"
    producer.mkdir()
    for src in (*SOURCES, *package.UI_FILES):
        shutil.copyfile(src, producer / src.name)
    prefix = out / "prefix"
    command = (sys.executable, "-B", producer / SOURCES[0].name, "--prefix", prefix)
    invoke("no-base", *command, expect="missing or redirected input")
    check(not prefix.exists(), "failed installation published a directory")
    shutil.copytree(out / "layout/retired SDK", prefix)
    installed = package.inventory(prefix)
    source = producer / "Nova.Ui.cs"
    source.write_bytes(source.read_bytes() + b"\n")
    invoke("mixed-version", *command, expect="mismatched UI source")
    shutil.copyfile(UI / source.name, source)
    staged = producer / "Nova.Ui.Controls.cs"
    backup = staged.rename(out / staged.name)
    invoke("no-controls", *command, expect="missing or redirected input")
    backup.rename(staged)
    check(package.inventory(prefix) == installed, "failed controls installation changed base files")
    invoke("install", *command)
    invoke("duplicate", *command, expect="controls package already exists")
    producer.rename(out / "retired producer")
    moved = prefix.rename(out / "moved SDK")
    installed.update({"share/NovaUiControls/" + p.name: digest(p) for p in SOURCES[1:]})
    check(package.inventory(moved) == installed, "unexpected controls installation")

    client = out / "client"
    client.mkdir()
    for src in CLIENT:
        shutil.copyfile(src, client / src.name)
    config = out / "NuGet.Config"
    config.write_text("<configuration><packageSources><clear/></packageSources></configuration>", "utf-8")

    def build(label, name, assemblies, expect=None):
        dest = out / label
        invoke(label, dotnet, "build", client / "Controls.csproj", "-c", "Release", "--disable-build-servers",
               "--output", dest, "-m:1", "-p:UseSharedCompilation=false", "-p:DebugType=none",
               "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
               f"-p:RestoreConfigFile={config}", f"-p:NovaUiDir={assemblies.as_posix()}",
               f"-p:BaseIntermediateOutputPath={(out / 'obj' / label).as_posix()}/",
               f"-p:AssemblyName={name}", f"-p:NovaShare={(moved / 'share').as_posix()}",
               f"-p:NovaUiNative={native.as_posix()}", expect=expect)
        check((dest / (name + ".dll")).is_file() == (expect is None), f"bad build {name}")
        return dest

    extension = moved / "share/NovaUiControls/Nova.Ui.Controls.cs"
    backup = extension.rename(out / "saved.cs")
    build("missing-source", "Nova.Ui", base, expect="CS2001")
    backup.rename(extension)
    controls = build("controls", "Nova.Ui", base)
    check(package.inventory(moved) == installed, "controls build modified the SDK")
    moved.rename(out / "retired SDK")
    check(digest(base / "Nova.Ui.dll") != digest(controls / "Nova.Ui.dll"), "extension missing")
    for dependency in ("Nova.Assets.dll", "Game.Types.dll"):
        check(digest(base / dependency) == digest(controls / dependency), "reader dependency changed")
    game = build("game", "Controls", controls).rename(out / "relocated game")
    files = {p.name: digest(p) for p in game.glob("*.dll")}
    expected = {p.name: digest(p) for p in controls.glob("*.dll")}
    expected.update({native.name: digest(native), "Controls.dll": digest(game / "Controls.dll")})
    check(files == expected, "inconsistent deployment")
    controls.rename(out / "retired DLLs")

    for label in ("main", "modal"):
        project(out / label, types, label == "modal")
    if layout_native:
        legacy = out / "legacy"
        shutil.copytree(game, legacy, ignore=shutil.ignore_patterns("NovaUiBinding.dll"))
        shutil.copyfile(external["layout"], legacy / "NovaUiBinding.dll")
        check(invoke("legacy-abi", dotnet, "Controls.dll", out, "legacy", cwd=legacy) == "legacy-ok",
              "expected explicit refusal of unavailable optional imports")
    report = json.loads(invoke("exercise", dotnet, "Controls.dll", out, cwd=game))
    check(report["calls"] == [26, 30, 17, 17], "unexpected game action sequence")
    check(before == inputs(), "control inputs changed")
    summary = dict(task="RFUI-02-SDK", passed=True, platform=platform.platform(), python=sys.version,
                   inputs=before, files=files, base=package.inventory(base), rejected=rejected,
                   layout=digest(out / "layout/summary.json"), report=report,
                   dotnet=(out / "layout/sdk.log").read_text("utf-8-sig").strip())
    (out / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n", "utf-8")
    print(json.dumps(report))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("out", "dotnet", "types", "native"):
        parser.add_argument("--" + key, type=Path, required=True)
    parser.add_argument("--layout-native", type=Path, help="additional legacy nine-export bridge")
    run(**vars(parser.parse_args()))
