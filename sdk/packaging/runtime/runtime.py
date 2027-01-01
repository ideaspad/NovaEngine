"""Verify an installed managed SDK and compile optional libraries for one exact scene client."""
from __future__ import annotations

from hashlib import sha256
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
from xml.etree import ElementTree as xml


ROOT = Path(__file__).absolute().parent
MANIFEST = "runtime-sdk.json"
LIBRARIES = "presentation.json"
SCHEMA = "nova.runtime.sdk.v1"
PUBLIC = {
    "NovaScene": ("Nova.Scene.props", "Nova.Scene.cs", "Nova.Transform.cs"),
    "NovaUi": ("Nova.Ui.props", "Nova.Ui.cs"),
    "NovaUiControls": ("Nova.Ui.Controls.props", "Nova.Ui.Controls.cs"),
    "NovaEffects": ("Nova.Effects.props", "Nova.Effects.cs"),
    "NovaComposition": ("Nova.Composition.props", "Nova.Composition.cs", "Nova.Glyphs.cs"),
}
MODULES = {
    "Nova.Ui": ("NovaUi", "NovaUiControls"),
    "Nova.Effects": ("NovaEffects",),
    "Nova.Composition": ("NovaComposition",),
}
EXTRA = {"runtime.py", "README.md"} | {
    f"share/{folder}/{file}" for folder, files in PUBLIC.items() for file in files}


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def check_pin(value):
    require(isinstance(value, str) and re.fullmatch("[0-9a-f]{64}", value), "expected a lowercase SHA-256 pin")


def destination(package, out, *parents):
    out = package._outside(out)
    if (os.path.lexists(out) or any(out.is_relative_to(p) for p in parents)
            or any(os.path.lexists(p / name) for p in out.parents for name in (MANIFEST, LIBRARIES))):
        raise ValueError(f"{out}: expected a new destination outside inputs and installations")
    return out


def verify(package, root, pin):
    """The issuing checkout can verify a moved tree without loading any of its modules."""
    check_pin(pin)
    root = package._outside(root)
    package._check_path(root, directory=True)
    package._check_path(root / MANIFEST)
    meta, _ = package._manifest(root / MANIFEST, pin)
    fields = ("sourcePin", "baselinePin", "installPin", "projectPin", "scenePin")
    require(meta.keys() == {"schema", "files", *fields} and meta["schema"] == SCHEMA, "invalid runtime SDK")
    for key in fields:
        check_pin(meta[key])
    files = meta["files"]
    require(isinstance(files, dict) and {k for k in files if not k.startswith("Authoring/")} == EXTRA,
            "unexpected runtime sources or tools")
    package._check_tree(root, {**files, MANIFEST: pin})
    author = package.verify(root / "Authoring", meta["installPin"])
    project = root / "Authoring/ProjectSDK/project-sdk.json"
    child, _ = package._manifest(project, meta["projectPin"])
    require(author["projectPin"] == meta["projectPin"] and child["sourcePin"] == meta["sourcePin"]
            and child["files"]["Nova.Scene.dll"] == meta["scenePin"], "mismatched project SDK")
    return dict(ok=True, schema=SCHEMA, runtimePin=pin, fileCount=len(files) + 1,
                **{k: meta[k] for k in fields})


def _session(package, runtime, session, pin):
    import nova
    import project_build as compiler
    check_pin(pin)
    session = package._outside(session)
    package._check_path(session, directory=True)
    record = nova._check_session(session, pin, runtime)
    for key in ("digest", "buildPin"):
        check_pin(record[key])
    require(package._canonical(record) == (session / "session.json").read_bytes(), "invalid session encoding")
    files = record["files"]["client"]
    expected = {name + ".dll" for name in compiler.LIBS} | {
        "SceneClient.dll", "SceneClient.runtimeconfig.json", "SceneClient.deps.json"}
    require(files.keys() == expected, "unexpected scene client layout")
    for name in compiler.SDK_LIBS:
        dll = name + ".dll"
        require(files[dll] == digest(ROOT / "Authoring/ProjectSDK" / dll), f"{dll}: SDK mismatch")
    if record["profile"] == "pack":
        require(record["buildId"] == files["Game.Factory.dll"]
                and record["contentRevision"] == record["files"]["delivery"]["catalog.json"],
                "wrong packed client")
    return dict(schema="nova.presentation.v1", runtimePin=runtime["runtimePin"], sessionPin=pin,
                profile=record["profile"], namespace=record["namespace"], digest=record["digest"],
                assetsPin=files["Nova.Assets.dll"], scenePin=files["Nova.Scene.dll"])


def _project(work, name, imports, identity):
    tree = xml.Element("Project", Sdk="Microsoft.NET.Sdk")
    properties = xml.SubElement(tree, "PropertyGroup")
    for key, value in dict(TargetFramework="net10.0", EnableDefaultItems="false", Nullable="enable",
                           TreatWarningsAsErrors="true").items():
        xml.SubElement(properties, key).text = value
    items = xml.SubElement(tree, "ItemGroup")
    for label, key in (("Profile", "profile"), ("Catalog", "digest"), ("Assets", "assetsPin")):
        xml.SubElement(items, "AssemblyMetadata", Include="Nova." + label, Value=identity[key])
    if name == "Nova.Composition":
        for dep in ("Nova.Ui", "Nova.Effects"):
            xml.SubElement(items, "ProjectReference", Include=f"../{dep}/{dep}.csproj")
    else:
        xml.SubElement(items, "Reference", Include="Nova.Assets", HintPath="../client/Nova.Assets.dll")
    for folder in imports:
        xml.SubElement(tree, "Import", Project=f"../share/{folder}/{PUBLIC[folder][0]}")
    path = work / name / (name + ".csproj")
    path.parent.mkdir()
    xml.ElementTree(tree).write(path, encoding="utf-8")
    return path


def _check_libraries(package, path, pin, identity):
    check_pin(pin)
    path = package._outside(path)
    package._check_path(path, directory=True)
    package._check_path(path / LIBRARIES)
    meta, _ = package._manifest(path / LIBRARIES, pin)
    files = meta.pop("files")
    require(meta == identity, "libraries do not match this runtime and session")
    require(files.keys() == {name + ".dll" for name in MODULES}, "wrong set of presentation libraries")
    package._check_tree(path, {**files, LIBRARIES: pin})
    return dict(ok=True, librariesPin=pin, files=files, **identity)


def compile_libraries(package, runtime, session, pin, exe, out):
    import project_build as compiler
    identity = _session(package, runtime, session, pin)
    exe = exe.resolve(strict=True)
    targets = ROOT, session.absolute(), exe.parent
    dest = destination(package, out, *targets)
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent) as temp:
        work = Path(temp)
        compiler._version(work, exe, target=True)
        (work / "NuGet.Config").write_bytes(
            b"<configuration><packageSources><clear/></packageSources></configuration>")
        (work / "client").mkdir()
        for lib in compiler.LIBS:
            file = lib + ".dll"
            shutil.copyfile(session / "client" / file, work / "client" / file)
        require(digest(work / "client/Nova.Assets.dll") == identity["assetsPin"], "changed asset reader")
        for name, imports in MODULES.items():
            for folder in imports:
                shutil.copytree(ROOT / "share" / folder, work / "share" / folder, copy_function=shutil.copyfile)
            _project(work, name, imports, identity)
        compiler._compile(work, exe, work / "Nova.Composition/Nova.Composition.csproj", "presentation_failed")
        stage = work / "result"
        stage.mkdir()
        files = {}
        for module in MODULES:
            file = module + ".dll"
            shutil.copyfile(work / module / "bin/Release/net10.0" / file, stage / file)
            files[file] = digest(stage / file)
        (stage / LIBRARIES).write_bytes(package._canonical(dict(files=files, **identity)))
        result = _check_libraries(package, stage, digest(stage / LIBRARIES), identity)
        require(verify(package, ROOT, runtime["runtimePin"]) == runtime
                and _session(package, runtime, session, pin) == identity, "inputs changed during compilation")
        require(destination(package, out, *targets) == dest, "destination changed")
        stage.rename(dest)
    return result


def run():
    sys.path.insert(0, str(ROOT / "Authoring"))
    import package
    parser = package.Parser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--runtime-pin", required=True, action=package.Once)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("doctor", allow_abbrev=False)
    for mode in ("presentation", "check"):
        part = commands.add_parser(mode, allow_abbrev=False)
        part.add_argument("--session", required=True, type=Path, action=package.Once)
        part.add_argument("--pin", required=True, action=package.Once)
        if mode == "presentation":
            part.add_argument("--dotnet", required=True, type=Path, action=package.Once)
            part.add_argument("--out", required=True, type=Path, action=package.Once)
        else:
            part.add_argument("--libraries", required=True, type=Path, action=package.Once)
            part.add_argument("--libraries-pin", required=True, action=package.Once)
    args = parser.parse_args()
    runtime = verify(package, ROOT, args.runtime_pin)
    if args.command == "doctor":
        return runtime
    sdk = ROOT / "Authoring/ProjectSDK"
    sys.path[:0] = [str(sdk / "tools/binding_generator"), str(sdk / "tools/asset_baker")]
    if args.command == "presentation":
        return compile_libraries(package, runtime, args.session, args.pin, args.dotnet, args.out)
    identity = _session(package, runtime, args.session, args.pin)
    return _check_libraries(package, args.libraries, args.libraries_pin, identity)


def cli(action):
    sys.dont_write_bytecode = True
    try:
        print(json.dumps(action(), sort_keys=True))
    except (OSError, ValueError, TypeError, KeyError, AttributeError, ImportError, SyntaxError,
            RecursionError, ArithmeticError, subprocess.SubprocessError, xml.ParseError) as error:
        print(json.dumps(dict(ok=False, error=dict(code=getattr(error, "code", "invalid_runtime_sdk"),
                                                   reason=str(error)))))
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(cli(run))
