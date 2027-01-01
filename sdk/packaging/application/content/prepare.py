"""Stage one managed application's scene, texture inputs and matching libraries."""
from __future__ import annotations

import argparse
from hashlib import file_digest, sha256
import json
import os
from pathlib import Path
from runpy import run_path
import shutil
import stat
import subprocess
import sys
from tempfile import TemporaryDirectory
from xml.etree import ElementTree as xml


def require(value, reason):
    if not value:
        raise ValueError(reason)


def canonical(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":"), allow_nan=False).encode() + b"\n"


def checked(path, folder):
    info = path.lstat()
    if getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
        raise ValueError(f"linked input: {path}")
    if folder:
        require(stat.S_ISDIR(info.st_mode), f"not an input directory: {path}")
    else:
        require(stat.S_ISREG(info.st_mode) and info.st_nlink == 1, f"expected single-link file: {path}")


def digest(path):
    checked(path, False)
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def inventory(path):
    pending = [path]
    files = {}
    while pending:
        directory = pending.pop()
        checked(directory, True)
        seen = set()
        for child in sorted(directory.iterdir()):
            key = child.name.casefold()
            require(key not in seen, f"duplicate path: {child}")
            seen.add(key)
            if child.is_dir():
                pending.append(child)
            else:
                files[child.relative_to(path).as_posix()] = digest(child)
    return files


def load(path, pin=None):
    checked(path, False)
    data = path.read_bytes()
    require(pin is None or sha256(data).hexdigest() == pin, f"pin mismatch: {path}")
    return json.loads(data)


def component(folder, name, pin):
    record = load(folder / name, pin)
    require(inventory(folder) == {**record["files"], name: pin}, f"component changed: {name}")
    return record


def installations(args):
    # Check both exported inventories before either tool is imported by a child process.
    windows = component(args.windows, "sdk.json", args.windows_pin)
    runtime = component(args.runtime, "runtime-sdk.json", args.runtime_pin)
    language = load(args.runtime / "Authoring/ProjectSDK/project-sdk.json", runtime["projectPin"])
    require(windows["schema"] == "nova.windows.sdk.v1" and windows["target"] == "windows"
            and runtime["schema"] == "nova.runtime.sdk.v1"
            and runtime["sourcePin"] == language["sourcePin"] == args.windows_pin
            and language["languageBuildId"] == windows["languageBuildId"], "different SDK origins")
    return windows, runtime


def run(tool, *argv):
    result = subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8", tool, *argv],
                            stdin=subprocess.DEVNULL, capture_output=True, timeout=420)
    try:
        value = json.loads(result.stdout)
    except ValueError as exc:
        raise ValueError(f"{tool.name} failed: {result.stderr[-2000:].decode('utf-8', 'replace')}") from exc
    require(result.returncode == 0 and value.get("ok") is True,
            f"{tool.name}: {value.get('error', 'unexpected response')}")
    return value


def inspect(args):
    project = args.project
    summary = run(args.windows / "tools/project_builder/nova_game.py", "inspect", "--project", project)["result"]
    checked(project / "Application", True)
    source = project / "Application/Project"
    files = inventory(source)
    game = load(project / "Application/application.json")
    definition = load(source / "nova.project.json", files["nova.project.json"])
    require(game["format"] == "nova.application.v1" and game["content"] == "Project"
            and definition["namespace"] == game["namespace"] == summary["namespace"]
            and isinstance(game["startup"], str) and game["startup"].startswith(summary["namespace"] + ":")
            and definition["groups"]["startup"] == [game["startup"]], "application scene mismatch")
    images = project / summary["assetRoots"][0]
    textures = {theme: inventory(images / theme) for theme in summary["textures"]["themes"]}
    paths = ["Application/application.json", "nova.project.json", summary["project"], *summary["sources"]]
    return summary, game["startup"], dict(project=files, textures=textures,
                                          inputs={name: digest(project / name) for name in paths})


def texture_pack(art, pin, project):
    files = inventory(art)
    data = load(art / "delivery.json", pin)
    catalog = load(art / "catalog.json", data["contentRevision"])
    require(data["schema"] == "nova.library.delivery.v1" and data["target"] == catalog["target"] == "windows"
            and data["catalog"]["file"] == "catalog.json" and catalog["schema"] == "nova.library.catalog"
            and data["profile"] == "shipping" and data["linked"] is False
            and data["compatibility"] == catalog["compatibility"], "wrong texture profile")
    expected = {"delivery.json": pin, "catalog.json": data["catalog"]["sha256"]}
    for group in ("startup", "onDemand"):
        pack = data["packs"][group]
        name = group + ".pack"
        require(pack["file"] == name and (art / name).stat().st_size == pack["size"], "wrong texture pack")
        expected[name] = pack["sha256"]
    require(files == expected, "texture delivery changed")
    first = int(project["textures"]["firstGuid"], 16)
    for index, slot in enumerate(project["textures"]["slots"]):
        entry = catalog["assets"][f"{first + index:016x}"]
        require(entry["type"] == "Texture" and entry["pack"] == "startup"
                and entry["key"] == project["namespace"] + ":art/" + slot,
                f"wrong texture binding: {slot}")
    return data["compatibility"]


def images(args, work, app, windows, project, inputs):
    art = app / "art"
    if args.profile == "preview":
        names = [slot + ".png" for slot in project["textures"]["slots"]]
        source = args.project / project["assetRoots"][0] / "p"
        art.mkdir()
        for name in names:
            shutil.copyfile(source / name, art / name)
        require(inventory(art) == inputs["textures"]["p"], "source images changed")
        return dict(slots=names, compatibility=windows["languageBuildId"],
                    artPin=sha256(canonical(inputs["textures"]["p"])).hexdigest())
    out = work / "cooked"
    output = run(args.windows / "tools/project_builder/nova_game.py", "prepare", "--project", args.project,
                 "--target", "windows", "--profile", "shipping", "--kit", args.windows / "kit",
                 "--kit-pin", windows["kitPin"], "--out", out)["result"]
    require(output["kitPin"] == windows["kitPin"] and output["sdkPin"] == windows["sdkPin"]
            and output["profile"] == "shipping" and output["target"] == "windows"
            and all(output[key] == value for key, value in project.items()), "wrong texture build")
    pin = output["pins"]["p"]
    shutil.copytree(out / "content/windows/shipping/p", art, copy_function=shutil.copyfile)
    return dict(slots=None, compatibility=texture_pack(art, pin, project), artPin=pin)


def player_template(raw):
    """Specialize the installed reader project without its independent authoring entry."""
    try:
        project = xml.fromstring(raw)
    except xml.ParseError as error:
        raise ValueError("invalid scene reader project") from error
    outputs = project.findall(".//OutputType")
    sources = project.findall(".//Compile")
    defines = project.findall(".//DefineConstants")
    require(project.tag == "Project" and project.get("Sdk") == "Microsoft.NET.Sdk"
            and len(outputs) == len(sources) == len(defines) == 1
            and outputs[0].text == "Exe" and not outputs[0].attrib
            and sources[0].attrib == {"Include": "ProjectScene.cs;Program.cs"}
            and project.findtext("PropertyGroup/EnableDefaultCompileItems") == "false"
            and project.findtext("PropertyGroup/TargetFramework") == "net10.0"
            and defines[0].text == "$(DefineConstants);NOVA_PACK_ONLY"
            and defines[0].get("Condition") == "'$(Profile)' == 'pack'"
            and not project.findall(".//Profile") and not project.findall(".//TypeBin"),
            "unexpected scene reader project")
    outputs[0].text = "Library"
    sources[0].set("Include", "ProjectScene.cs")
    options = xml.Element("PropertyGroup")
    xml.SubElement(options, "Profile").text = "pack"
    xml.SubElement(options, "TypeBin").text = "refs"
    project.insert(0, options)
    return xml.tostring(project, encoding="utf-8")


def player_library(args, ready, runtime, libs):
    """Use only the checked installation and this export's six type/scene dependencies."""
    def installed(name):
        path = args.runtime / name
        require(digest(path) == runtime["files"][name], "changed SDK input: " + name)
        return path

    compiler = run_path(str(installed("Authoring/ProjectSDK/tools/binding_generator/project_build.py")))
    references = {name + ".dll": libs[name + ".dll"] for name in compiler["LIBS"]}
    require(set(libs) == set(references) | {"SceneClient.dll", "SceneClient.runtimeconfig.json",
                                           "SceneClient.deps.json"}, "unexpected scene dependencies")
    with TemporaryDirectory(prefix="reader-", dir=ready.parent) as directory:
        work = Path(directory)
        refs = work / "refs"
        refs.mkdir()
        for name in references:
            shutil.copyfile(ready / "session/client" / name, refs / name)
        require(inventory(refs) == references, "changed scene dependencies")
        project = work / "SceneClient.csproj"
        project.write_bytes(player_template(installed("Authoring/SceneClient/SceneClient.csproj").read_bytes()))
        shutil.copyfile(installed("Authoring/SceneClient/ProjectScene.cs"), work / "ProjectScene.cs")
        (work / "NuGet.Config").write_bytes(
            b"<configuration><packageSources><clear/></packageSources></configuration>")
        compiler["_version"](work, args.dotnet, target=True)
        compiler["_compile"](work, args.dotnet, project, "player_reader_failed")
        output = work / "bin/Release/net10.0"
        files = inventory(output)
        reader = (output / "SceneClient.dll").read_bytes()
        require(files == {**references, "SceneClient.dll": sha256(reader).hexdigest(),
                          "SceneClient.deps.json": files["SceneClient.deps.json"]},
                "unexpected player reader output")
        return reader


def assemble(ready, profile, namespace, session_pin, presentation_pin, runtime_pin, *, pack_reader=None):
    """Bind the application to the verified session, presentation and installed reader sources."""
    session, shown = ready / "session", ready / "presentation"
    live = load(session / "session.json", session_pin)
    pub = load(shown / "presentation.json", presentation_pin)
    require(live["schema"] == "nova.scene.client.v1" and pub["schema"] == "nova.presentation.v1"
            and pub["runtimePin"] == runtime_pin and pub["sessionPin"] == session_pin
            and pub["profile"] == live["profile"] == profile
            and pub["namespace"] == live["namespace"] == namespace
            and pub["digest"] == live["digest"], "session or profile mismatch")
    libs = live["files"]["client"]
    require(inventory(session / "client") == libs and libs["Nova.Assets.dll"] == pub["assetsPin"]
            and libs["Nova.Scene.dll"] == pub["scenePin"], "scene reader mismatch")
    require(not libs.keys() & pub["files"].keys()
            and inventory(shown) == {**pub["files"], "presentation.json": presentation_pin},
            "presentation changed")
    client, app = ready / "client", ready / "app"
    client.mkdir()
    app.mkdir()
    binaries = {name: pin for name, pin in libs.items() if name.endswith(".dll")} | pub["files"]
    for library in sorted((session / "client").glob("*.dll")) + sorted(shown.glob("*.dll")):
        if profile == "pack" and library.name == "SceneClient.dll":
            require(pack_reader is not None, "missing player reader builder")
            reader = pack_reader(libs)
            binaries[library.name] = sha256(reader).hexdigest()
            require(reader and binaries[library.name] != libs[library.name], "player requires a separate library")
            (client / library.name).write_bytes(reader)
        else:
            shutil.copyfile(library, client / library.name)
    expected = {"Game.Types", "Game.Factory", "SceneClient", "Nova.Language", "Nova.Scene",
                "Nova.Assets", "Nova.SceneAssets", "Nova.Ui", "Nova.Effects", "Nova.Composition"}
    require(set(binaries) == {name + ".dll" for name in expected} and inventory(client) == binaries,
            "wrong application libraries")

    branch = "project" if profile == "preview" else "delivery"
    data = app / branch
    shutil.copytree(session / branch, data, copy_function=shutil.copyfile)
    if profile == "preview":
        shutil.copyfile(session / "session.json", app / "authoring.json")
        require(digest(app / "authoring.json") == session_pin and digest(data / "types.json") == live["digest"]
                and inventory(data / "Types") == live["files"]["code"] and "buildId" not in live
                and "contentRevision" not in live, "wrong source declarations")
    else:
        catalog = load(data / "catalog.json", live["contentRevision"])
        require(inventory(data) == live["files"]["delivery"] and catalog["profile"] == "shipping"
                and catalog["namespace"] == namespace and catalog["target"] == "windows"
                and catalog["declarations"]["sha256"] == live["digest"]
                and catalog["buildId"] == live["buildId"] == libs["Game.Factory.dll"], "wrong scene delivery")
    return dict(client=binaries, factoryPin=libs["Game.Factory.dll"], digest=live["digest"],
                content=branch, contentPin=live.get("contentRevision"), buildId=live.get("buildId"),
                sessionPin=session_pin, presentationPin=presentation_pin)


def scenes(args, ready, runtime, namespace, key):
    author = (args.runtime / "Authoring/nova.py", "--install-pin", runtime["installPin"])
    display = (args.runtime / "runtime.py", "--runtime-pin", args.runtime_pin)
    session, shown = ready / "session", ready / "presentation"
    created = run(*author, "open" if args.profile == "preview" else "export",
                  "--project", args.project / "Application/Project", "--dotnet", args.dotnet, "--out", session)
    require(created["profile"] == args.profile and created["namespace"] == namespace, "wrong build")
    source = ("--session", session, "--pin", created["pin"])
    read = run(*author, "read", *source, "--dotnet", args.dotnet, "--key", key)
    require(read["profile"] == args.profile and read["key"] == key and read["catalog"] == created["digest"],
            "wrong scene read")
    (ready / "read.json").write_bytes(canonical(read))
    result = run(*display, "presentation", *source, "--dotnet", args.dotnet, "--out", shown)
    verified = run(*display, "check", *source, "--libraries", shown, "--libraries-pin", result["librariesPin"])
    require(verified == result, "changed presentation libraries")
    return assemble(ready, args.profile, namespace, created["pin"], result["librariesPin"], args.runtime_pin,
                    pack_reader=lambda libs: player_library(args, ready, runtime, libs))


def verify_sources(project, ready, inputs, scene):
    """Only the compiled type table and its manifest reference may differ from the source snapshot."""
    original = inputs["project"]
    source_name = "nova.project.json"
    source = load(project / "Application/Project" / source_name, original[source_name])
    folder = ready / "app/project"
    source["declarations"] = dict(path="types.json", sha256=scene["digest"], version=1)
    require(load(folder / source_name) == source, "preview project changed")
    expected = {**original, source_name: digest(folder / source_name), "types.json": scene["digest"]}
    require(inventory(folder) == expected, "preview inputs changed")


def prepare(args):
    roots = (args.windows, args.runtime, args.project)
    require(len(set(roots)) == len(roots), "overlapping inputs")
    for path in (*roots, args.dotnet, args.out):
        for parent in reversed(path.parents):
            if os.path.lexists(parent):
                checked(parent, True)
    for directory in roots:
        checked(directory, True)
        require(not any(directory != other and directory.is_relative_to(other) for other in roots),
                "overlapping inputs")
    checked(args.dotnet, False)
    require(not os.path.lexists(args.out) and not any(args.out.is_relative_to(root)
                                                     for root in (*roots, args.dotnet.parent)),
            "output must be a new directory outside inputs")
    windows, runtime = installations(args)
    project, key, inputs = inspect(args)
    namespace = project["namespace"]
    args.out.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix=".content-", dir=args.out.parent) as folder:
        ready = Path(folder) / "ready"
        ready.mkdir()
        scene = scenes(args, ready, runtime, namespace, key)
        if args.profile == "preview":
            verify_sources(args.project, ready, inputs, scene)
        art = images(args, Path(folder), ready / "app", windows, project, inputs)
        record = dict(schema="nova.application.content.v1", profile=args.profile, namespace=namespace,
                      windowsPin=args.windows_pin, runtimePin=args.runtime_pin, startup=key, art="art",
                      firstGuid=project["textures"]["firstGuid"], files=inventory(ready / "app"),
                      sourcePin=sha256(canonical(inputs)).hexdigest(), **scene, **art)
        (ready / "content.json").write_bytes(canonical(record))
        require((windows, runtime) == installations(args) and (project, key, inputs) == inspect(args),
                "content inputs changed")
        require(not os.path.lexists(args.out), "output exists")
        ready.rename(args.out)
    return dict(ok=True, pin=digest(args.out / "content.json"), **record)


class Once(argparse.Action):
    def __call__(self, parser, namespace, values, option_string=None):
        require(getattr(namespace, self.dest) is None, f"duplicate option: {option_string}")
        setattr(namespace, self.dest, values)


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for key in ("windows", "runtime", "project", "dotnet", "out"):
        parser.add_argument("--" + key, required=True, type=lambda value: Path(os.path.abspath(value)), action=Once)
    for key in ("windows-pin", "runtime-pin"):
        parser.add_argument("--" + key, required=True, action=Once)
    parser.add_argument("--profile", required=True, choices=("preview", "pack"), action=Once)
    try:
        print(json.dumps(prepare(parser.parse_args()), sort_keys=True))
        return 0
    except (OSError, ValueError, KeyError, AttributeError, TypeError, ArithmeticError, RecursionError,
            subprocess.SubprocessError) as error:
        print(json.dumps(dict(ok=False, error=dict(code="content_failed", reason=str(error)))))
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
