"""Two readers, one unchanged game. Invoked by replay.py --extractor <.NET 11 directory>."""
from hashlib import sha256
import json
from pathlib import Path
from shutil import copyfile, copytree
from xml.etree.ElementTree import Element, SubElement, ElementTree


def check_binding(src, repo, out, kit, py, dotnet, extractor, run):
    base = out / "mover"
    for folder in ("empty", "project/assets", "changes", "code"):
        (base / folder).mkdir(parents=True)
    tools = repo / "tools/binding_generator"
    code = base / "code"
    for relative in ("tools/binding_generator/managed/ExportDeclarations.cs",
                     "tools/binding_generator/managed/ExportDeclarations.csproj",
                     "engine/reflection/managed/Nova.Declarations.cs"):
        target = code / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        copyfile(repo / relative, target)
    for name in ("Mover.cs", "Program.cs"):
        copyfile(src / "mover" / name, code / name)

    def compile_project(label, project, exe=dotnet):
        dest = base / "bin" / label
        run(label, [exe, "build", project, "-c", "Release", "-o", dest, "--disable-build-servers",
                    "--source", base / "empty", "-m:1", "-p:UseSharedCompilation=false", "-p:NuGetAudit=false",
                    "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
                    "-p:UseAppHost=false", "-p:DebugType=none", "-p:DebugSymbols=false"])
        return dest / (project.stem + ".dll")

    def library(name, sources, references, props=None):
        project = base / name / (name + ".csproj")
        project.parent.mkdir()
        root = Element("Project", Sdk="Microsoft.NET.Sdk")
        group = SubElement(root, "PropertyGroup")
        for key, value in dict(TargetFramework="net10.0", Nullable="enable", EnableDefaultItems="false",
                               TreatWarningsAsErrors="true").items():
            SubElement(group, key).text = value
        if name == "MeadowGame":
            SubElement(group, "OutputType").text = "Exe"
        files = SubElement(root, "ItemGroup")
        for path in sources:
            SubElement(files, "Compile", Include=path.as_posix())
        for path in references:
            SubElement(files, "Reference", Include=path.stem, HintPath=path.as_posix(), Private="true")
        if props:
            SubElement(root, "Import", Project=props.as_posix())
        ElementTree(root).write(project, encoding="utf-8")
        return compile_project(name, project)

    def save(path, value):
        path.write_bytes((json.dumps(value, sort_keys=True, indent=2) + "\n").encode("utf8"))

    def hashes(folder):
        return {file.name: sha256(file.read_bytes()).hexdigest() for file in folder.glob("*.dll")}

    run("install", [*py, repo / "engine/asset/preview/install.py", "--prefix", base / "install"])
    package = base / "install/share/NovaAssets"
    exporter = compile_project("exporter", code / "tools/binding_generator/managed/ExportDeclarations.csproj", extractor)
    libs = kit / "sdk"
    refs = [libs / "Nova.Language.dll", libs / "Nova.Scene.dll"]
    component = code / "Mover.cs"
    run("declare", [extractor, exporter, *["-r:" + str(p) for p in refs], component])
    gen = base / "generated"
    run("generate", [*py, tools / "declared_types.py", "--managed", out / "declare.log",
                     "--version", "1", "--out", gen])
    types = library("Game.Types", [package / "Nova.Declarations.cs", component, gen / "Nova.Types.g.cs"], refs)
    app = library("MeadowGame", [code / "Program.cs"],
                  [*refs, types, libs / "Nova.Assets.dll", libs / "Nova.SceneAssets.dll"])
    project = base / "project"
    copyfile(gen / "types.json", project / "types.json")
    digest = sha256((project / "types.json").read_bytes()).hexdigest()
    scene = "c639000000000081"
    save(project / "nova.project.json", dict(namespace="game", assetRoots=["assets"], identityFiles=["assets.ids.json"],
         declarations=dict(version=1, sha256=digest, path="types.json"), groups=dict(startup=["game:meadow"], onDemand=[])))
    save(project / "assets.ids.json", dict(events=[dict(allocate=scene, key="game:meadow", locals=["17", "19"])]))
    changes = []
    for name, speed in (("initial", 4), ("changed", 8), ("invalid", -1), ("repaired", 6), ("default", None)):
        file = base / "changes" / (name + ".json")
        comp = dict(localId="19", type="Mover", fields={} if speed is None else dict(speed=speed))
        save(file, dict(schemaVersion=1, guid=scene, key="meadow", type="Scene",
                        children=[dict(localId="17", name="Runner", components=[comp])]))
        changes.append(file)
    copyfile(changes[0], project / "assets/meadow.json")
    first = run("shipped", [dotnet, app, project, changes[0]], expected=2)
    reader = library("Nova.Assets", [], [types], package / "Nova.Assets.props")
    fixed = base / "matched"
    copytree(app.parent, fixed)
    copyfile(reader, fixed / reader.name)
    old, new = hashes(app.parent), hashes(fixed)
    if set(old) != set(new) or {k for k in old if old[k] != new[k]} != {"Nova.Assets.dll"}:
        raise ValueError("expected a single changed DLL")
    save(base / "binaries.json", dict(shipped=old, matched=new))
    second = run("matched", [dotnet, fixed / app.name, project, *changes])
    initial, failure = map(json.loads, first.splitlines())
    start, *states = map(json.loads, second.splitlines())
    values = [(s["speed"], s["x"]) for s in states]
    if not (initial["catalog"] == start["catalog"] == digest and failure["code"] == "catalog_digest_mismatch"
            and values == [(4, 2), (8, 4), (8, 4), (6, 3), (1.5, .75)] and states[2]["active"]
            and states[2]["code"] == "field_out_of_range" and states[-1]["layer"] == "default"
            and hashes(fixed) == new):
        raise ValueError("review the changed behavior in shipped.log and matched.log")
