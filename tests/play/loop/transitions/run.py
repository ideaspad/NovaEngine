"""Rebuild Nova.Scene and run owner-thread transitions and the original async regression offline."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import sys
from xml.etree import ElementTree as xml


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(ROOT / "tools/binding_generator"))
import project_build as build


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run(work, sdk, dotnet, repeat):
    if work.is_relative_to(ROOT) or work.is_relative_to(sdk):
        raise ValueError("Choose a new directory outside the source and SDK trees")
    work.mkdir(parents=True)
    version = build._version(work, dotnet, target=True)
    (work / "NuGet.Config").write_bytes(
        b"<configuration><packageSources><clear/></packageSources></configuration>")
    inputs = {"Nova.Language.dll": sdk / "Nova.Language.dll",
              "AsyncFaults.cs": ROOT / "tests/refactor/instances/lifetime/AsyncFaults.cs"}
    for name in ("Nova.Scene.props", "Nova.Scene.cs", "Nova.Transform.cs"):
        inputs[name] = ROOT / "sdk/scene" / name
    sources = ["AsyncFaults.cs"]
    for path in sorted(HERE.glob("*.cs")):
        inputs[path.name] = path
        sources.append(path.name)
    hashes = {name: digest(path) for name, path in inputs.items()}
    for name, path in inputs.items():
        shutil.copyfile(path, work / name)
        if digest(work / name) != hashes[name]:
            raise ValueError(f"{path} changed while copying")
    build._library(work, "Nova.Scene", (), ("Nova.Language",), props="Nova.Scene.props")
    project = build._library(work, "Transitions", sources, ("Nova.Language",))
    tree = xml.parse(project)
    xml.SubElement(tree.find("PropertyGroup"), "OutputType").text = "Exe"
    xml.SubElement(tree.find("ItemGroup"), "ProjectReference", Include="../Nova.Scene/Nova.Scene.csproj")
    tree.write(project, encoding="utf-8")
    build._compile(work, dotnet, project, "transition_build_failed")
    binary = project.parent / "bin/Release/net10.0"
    checks = None
    for index in range(repeat):
        lines = build._run(work, "transition_test_failed", dotnet, binary / "Transitions.dll").splitlines()
        if not lines or (checks is not None and lines != checks):
            raise ValueError(f"Unexpected result on run {index + 1}: {lines}")
        checks = lines
    for name, path in inputs.items():
        if digest(path) != hashes[name]:
            raise ValueError(f"{path} changed during verification")
    result = dict(dotnet=version, inputs=hashes, scene=digest(binary / "Nova.Scene.dll"), repeat=repeat, checks=checks)
    (work / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8", newline="\n")
    print(json.dumps(result))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for argument in ("out", "sdk", "dotnet"):
        parser.add_argument("--" + argument, type=Path, required=True)
    parser.add_argument("--repeat", type=int, default=1)
    args = parser.parse_args()
    if args.repeat < 1:
        parser.error("--repeat must be positive")
    run(args.out.resolve(), args.sdk.resolve(), args.dotnet.resolve(), args.repeat)
