"""Build or consume four installed scene clients and their matching optional managed libraries."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from xml.etree import ElementTree as xml


HERE = Path(__file__).absolute().parent
REPO = HERE.parents[3]
sys.path.insert(0, str(REPO))
try:
    from tools.binding_generator import project_build as compiler
    from sdk.packaging.authoring import package
    from sdk.packaging.runtime import runtime
finally:
    sys.path.pop(0)

ISSUER = REPO / "sdk/packaging/runtime/install.py"
PROJECTS = {
    "Starfall": ("starfall:hangar", [("16", "Speed", 40, 20), ("17", "Speed", 40, 20)]),
    "Starport": ("starport:port", [("16", "Width", 378, 0), ("16", "State", 0, 0),
                                  ("17", "Width", 378, 0), ("17", "State", 2, 0)]),
}


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def store(path, data):
    path.write_bytes(package._canonical(data))


def call(work, *args, error=None):
    result = subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8", *args],
                            cwd=work, capture_output=True, timeout=360)
    if result.returncode not in (0, 2):
        raise ValueError(f"{args[0]}: {result.stderr.decode('utf-8', 'replace')}")
    reply = json.loads(result.stdout)
    success = error is None
    require(reply["ok"] is success and result.returncode == (0 if success else 2), (args, reply))
    if not success:
        require(error in reply["error"]["reason"], (args, reply))
    return reply


def probe(work, net, session, libraries, record, key):
    work.mkdir()
    compiler._version(work, net, target=True)
    (work / "NuGet.Config").write_bytes(
        b"<configuration><packageSources><clear/></packageSources></configuration>")
    # Compile a separate application against the binary interfaces alone.
    tree = xml.Element("Project", Sdk="Microsoft.NET.Sdk")
    group = xml.SubElement(tree, "PropertyGroup")
    for name, value in dict(OutputType="Exe", TargetFramework="net10.0", EnableDefaultItems="false",
                            Nullable="enable", TreatWarningsAsErrors="true").items():
        xml.SubElement(group, name).text = value
    refs = xml.SubElement(tree, "ItemGroup")
    xml.SubElement(refs, "Compile", Include="Probe.cs")
    shutil.copyfile(HERE / "Probe.cs", work / "Probe.cs")
    for folder, names in [(session / "client", (*compiler.LIBS, "SceneClient")), (libraries, runtime.MODULES)]:
        for name in names:
            file = name + ".dll"
            shutil.copyfile(folder / file, work / file)
            xml.SubElement(refs, "Reference", Include=name, HintPath=file)
    project = work / "Probe.csproj"
    xml.ElementTree(tree).write(project, encoding="utf-8")
    compiler._compile(work, net, project, "probe_compile_failed")
    args = [record["profile"], session / "project", key, runtime.digest(session / "client/Nova.Assets.dll")]
    if record["profile"] == "pack":
        args[1] = session / "delivery"
        args.extend((record["contentRevision"], record["buildId"]))
    data = json.loads(compiler._run(work, "probe_failed", net, work / "bin/Release/net10.0/Probe.dll", *args))
    require(data["ok"] and data["catalog"] == record["digest"] and data["key"] == key, data)
    return data


def exercise(work, root, sdk, net, *, build, publish):
    runner = root / "RuntimeSDK"
    run = (runner / "runtime.py", "--runtime-pin", sdk["runtimePin"])
    author = (runner / "Authoring/nova.py", "--install-pin", sdk["installPin"])
    require(call(work, *run, "doctor") == sdk, "runtime doctor")
    require(call(work, *author, "doctor")["projectPin"] == sdk["projectPin"], "authoring doctor")
    rows = {}
    for profile, command in (("preview", "open"), ("pack", "export")):
        for game, (key, expected) in PROJECTS.items():
            label = f"{profile}-{game}"
            session = root / label
            libraries = root / "presentation" / label
            source = REPO / "games/authoring" / game
            originals = {p.relative_to(source): p.read_bytes() for p in source.rglob("*") if p.is_file()}
            if build:
                record = call(work, *author, command, "--project", source, "--dotnet", net, "--out", session)
                branch = "project" if profile == "preview" else "delivery"
                record["session"] = str(publish / label)
                record[branch] = str(publish / label / branch)
                store(root / (label + ".json"), record)
                lib = call(work, *run, "presentation", "--session", session, "--pin", record["pin"],
                           "--dotnet", net, "--out", libraries)
                store(libraries.with_suffix(".json"), lib)
            else:
                record = json.loads((root / (label + ".json")).read_bytes())
                lib = json.loads(libraries.with_suffix(".json").read_bytes())
            session_args = ("--session", session, "--pin", record["pin"])
            check = call(work, *run, "check", *session_args, "--libraries", libraries,
                         "--libraries-pin", lib["librariesPin"])
            require(check == lib and lib["profile"] == profile and lib["scenePin"] == sdk["scenePin"], label)
            require(lib["digest"] == record["digest"] and lib["namespace"] == game.lower(), label)
            read = call(work, *author, "read", *session_args, "--key", key, "--dotnet", net)
            values = [("/".join(item["placement"]), item["member"], item["value"], item["dx"])
                      for item in read["items"]]
            require(values == expected and read["profile"] == profile and read["catalog"] == record["digest"],
                    f"{label}: wrong scene values {values}")
            if profile == "preview":
                require(all((session / "project" / name).read_bytes() == data
                            for name, data in originals.items() if name.name != "nova.project.json"), label)
            else:
                require(set(p.name for p in session.iterdir()) == {"session.json", "delivery", "client"}
                        and not list(session.rglob("*.cs")), "source in pack session")
            validated = probe(work / label, net, session, libraries, record, key)
            require(validated["fields"] == len(expected), "missing instance bindings")
            require(originals == {p.relative_to(source): p.read_bytes() for p in source.rglob("*") if p.is_file()},
                    "original project changed")
            rows[label] = dict(libraries=lib, probe=validated, values=values)
    require(len({row["libraries"]["assetsPin"] for row in rows.values()}) == 4, "wrong asset reader set")
    return rows


def rejections(work, root, sdk, rows):
    # Exercise refusal and recovery on disposable copies only.
    runner = root / "RuntimeSDK"
    run = (runner / "runtime.py", "--runtime-pin", sdk["runtimePin"])
    label = "preview-Starfall"
    selected = rows[label]["libraries"]
    session = shutil.copytree(root / label, work / "session")
    libs = shutil.copytree(root / "presentation" / label, work / "libraries")
    check = (*run, "check", "--session", session, "--pin", selected["sessionPin"])
    matching = ("--libraries", libs, "--libraries-pin", selected["librariesPin"])
    failures = {}

    def reject(name, args, reason):
        failures[name] = call(work, *args, error=reason)["error"]["code"]

    for own, info in rows.items():
        for other, foreign in rows.items():
            if own != other:
                reject(own + "+" + other,
                       (*run, "check", "--session", root / own, "--pin", info["libraries"]["sessionPin"],
                        "--libraries", root / "presentation" / other,
                        "--libraries-pin", foreign["libraries"]["librariesPin"]), "do not match")
    for path in (libs / "Nova.Ui.dll", session / "client/Nova.Scene.dll"):
        original = path.read_bytes()
        path.write_bytes(original + b"changed")
        reject(path.name, (*check, *matching), path.name)
        path.write_bytes(original)
        require(call(work, *check, *matching) == selected, "recovery failed")
    moved = shutil.copytree(runner, work / "移动 安装")
    verify = (ISSUER, "--verify", moved, "--pin", sdk["runtimePin"])
    for target in ("share/NovaScene/Nova.Transform.cs", "Authoring/ProjectSDK/Nova.Scene.dll",
                   "share/NovaEffects/Nova.Effects.props", "share/NovaUiControls/Nova.Ui.Controls.cs"):
        path = moved / target
        data = path.read_bytes()
        path.unlink()
        reject(target, verify, path.name)
        path.write_bytes(data)
    extra = moved / "extra.cs"
    extra.write_bytes(b"unexpected")
    reject("extra", verify, extra.name)
    extra.unlink()
    reject("wrongPin", (ISSUER, "--verify", moved, "--pin", "0" * 64), "pin mismatch")
    require(call(work, *verify) == sdk, "moved runtime")
    require(call(work, moved / "runtime.py", "--runtime-pin", sdk["runtimePin"], "doctor") == sdk,
            "installed doctor after relocation")
    return failures


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--dotnet", type=Path, required=True)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--sdk", type=Path)
    mode.add_argument("--candidate", type=Path)
    parser.add_argument("--runtime-pin")
    parser.add_argument("--sdk-pin")
    parser.add_argument("--project-sdk", type=Path)
    parser.add_argument("--project-pin")
    args = parser.parse_args()
    net = args.dotnet.resolve(strict=True)
    inputs = [REPO, net.parent]
    if args.candidate:
        if not args.runtime_pin or args.sdk_pin or args.project_sdk or args.project_pin:
            parser.error("--candidate requires --runtime-pin and no build inputs")
        inputs.append(args.candidate.absolute())
    else:
        if not args.sdk_pin or not args.project_sdk or not args.project_pin or args.runtime_pin:
            parser.error("build requires --sdk --sdk-pin --project-sdk --project-pin")
        inputs.extend((args.sdk.absolute(), args.project_sdk.absolute()))
    dest = runtime.destination(package, args.out, *inputs)
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent) as temp:
        work = Path(temp)
        stage = work / "output"
        stage.mkdir()
        if args.candidate:
            root = args.candidate.absolute()
            sdk = call(work, ISSUER, "--verify", root / "RuntimeSDK", "--pin", args.runtime_pin)
        else:
            root = stage
            sdk = call(work, ISSUER, "--sdk", args.sdk.absolute(), "--sdk-pin", args.sdk_pin,
                       "--project-sdk", args.project_sdk.absolute(), "--project-pin", args.project_pin,
                       "--dotnet", net, "--out", root / "RuntimeSDK")
            store(root / "RuntimeSDK.json", sdk)
        rows = exercise(work, root, sdk, net, build=not args.candidate, publish=dest)
        failures = rejections(work, root, sdk, rows)
        require(call(work, ISSUER, "--verify", root / "RuntimeSDK", "--pin", sdk["runtimePin"]) == sdk,
                "installation changed")
        result = dict(ok=True, sdk=sdk, profiles=rows, rejections=failures, nativeServices=False)
        store(stage / "evidence.json", result)
        require(runtime.destination(package, args.out, *inputs) == dest, "destination changed")
        stage.rename(dest)
    return dict(ok=True, runtimePin=sdk["runtimePin"], profiles=len(rows), rejections=len(failures),
                evidencePin=runtime.digest(dest / "evidence.json"))


if __name__ == "__main__":
    raise SystemExit(runtime.cli(main))
