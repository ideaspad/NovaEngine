"""Private, offline .NET build graph for the project_types command."""
from __future__ import annotations

import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
from xml.etree import ElementTree as xml


ROOT = Path(__file__).resolve().parents[2]
SDK_LIBS = ("Nova.Language", "Nova.Scene")
SCENE_REFS = (*SDK_LIBS, "Game.Types", "Nova.Assets")
FACTORY_REFS = (*SCENE_REFS, "Nova.SceneAssets")
LIBS = (*FACTORY_REFS, "Game.Factory")
TARGET_SDK = "10.0.405"


class Failure(ValueError):
    def __init__(self, code, reason, **details):
        super().__init__(str(reason))
        self.code = code
        self.diagnostic = details


def _environment(work, exe):
    # No inherited MSBuild switches, compiler servers or user package caches.
    env = {k: os.environ[k] for k in ("SystemRoot", "SystemDrive", "ProgramFiles", "ProgramData",
                                      "ProgramFiles(x86)", "WINDIR", "ComSpec", "LANG") if k in os.environ}
    home = work / "home"
    home.mkdir(exist_ok=True)
    env.update(PATH=os.pathsep.join((str(exe.parent), os.defpath)), DOTNET_ROOT=str(exe.parent),
               DOTNET_CLI_HOME=str(home), HOME=str(home), USERPROFILE=str(home),
               LOCALAPPDATA=str(home / "local"), APPDATA=str(home / "appdata"),
               TEMP=str(home), TMP=str(home), TMPDIR=str(home),
               NUGET_PACKAGES=str(home / "packages"), DOTNET_MULTILEVEL_LOOKUP="0",
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
               DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true", DOTNET_NOLOGO="1",
               DOTNET_CLI_UI_LANGUAGE="en-US", MSBUILDDISABLENODEREUSE="1")
    return env


def _run(work, code, exe, *args):
    result = subprocess.run([exe, *args], cwd=work, env=_environment(work, exe),
                            capture_output=True, encoding="utf-8", errors="replace", timeout=240)
    if result.returncode:
        detail = (result.stdout + result.stderr).strip()
        raise Failure(code, detail or f"{exe.name} exited with {result.returncode}")
    return result.stdout


def _version(work, exe, *, target=False):
    if not exe.is_file():
        raise Failure("invalid_dotnet", f"Missing dotnet executable: {exe}")
    # Ignore parent global.json and choose an installed SDK, without roll-forward.
    config = work / "global.json"
    if target:
        version = TARGET_SDK
    else:
        config.write_bytes(b'{"sdk":{"allowPrerelease":false}}')
        version = _run(work, "invalid_dotnet", exe, "--version").strip()
        if not re.fullmatch(r"1[01]\.0\.[0-9]+", version):
            raise Failure("invalid_dotnet", f"Unexpected SDK {version} at {exe}")
    config.write_text(json.dumps(dict(sdk=dict(version=version, rollForward="disable"))), encoding="utf-8")
    if _run(work, "invalid_dotnet", exe, "--version").strip() != version:
        raise Failure("invalid_dotnet", f"Expected .NET SDK {version} at {exe}")
    return version


def _compile(work, exe, project, code):
    _run(work, code, exe, "build", project, "-c", "Release", "--disable-build-servers",
         "--configfile", work / "NuGet.Config", "-m:1", "-p:UseSharedCompilation=false",
         "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
         "-p:ImportDirectoryPackagesProps=false", "-p:NuGetAudit=false", "-p:UseAppHost=false",
         "-p:DebugType=none", "-p:DebugSymbols=false", "-p:Deterministic=true", "-v:q")


def install_packages(work, sdk, *, installed):
    """Use checked SDK packages or install both from a source checkout for a DLL-only SDK."""
    for name in SDK_LIBS:
        shutil.copyfile(sdk / (name + ".dll"), work / (name + ".dll"))
    for name, source in (("NovaAssets", "engine/asset/preview"), ("NovaSceneAssets", "sdk/scene/assets")):
        prefix = sdk
        if not installed:
            prefix = work / ("install-" + name)
            _run(work, "install_failed", Path(sys.executable), "-I", "-B", "-S", "-X", "utf8",
                 ROOT / source / "install.py", "--prefix", prefix)
        shutil.copytree(prefix / "share" / name, work / name, copy_function=shutil.copyfile)


def extract(work, exe, sources, *, target=False):
    """Build the existing Roslyn reader against this SDK's own compiler assemblies."""
    version = _version(work, exe, target=target)
    framework = "net" + version.rsplit(".", 1)[0]
    (work / "NuGet.Config").write_bytes(
        b"<configuration><packageSources><clear/></packageSources></configuration>")
    managed = ROOT / "tools/binding_generator/managed"
    tool_dir = work / "tools/binding_generator/managed"
    tool_dir.mkdir(parents=True)
    project = tool_dir / "ExportDeclarations.csproj"
    tree = xml.parse(managed / project.name)
    tree.find("./PropertyGroup/TargetFramework").text = framework
    tree.write(project, encoding="utf-8")
    shutil.copyfile(managed / "ExportDeclarations.cs", tool_dir / "ExportDeclarations.cs")
    declarations = work / "engine/reflection/managed/Nova.Declarations.cs"
    declarations.parent.mkdir(parents=True)
    shutil.copyfile(work / "NovaAssets/Nova.Declarations.cs", declarations)
    _compile(work, exe, project, "extractor_build_failed")
    reader = tool_dir / "bin/Release" / framework / "ExportDeclarations.dll"
    rules = work / "scene-multiplicity.json"
    raw = _run(work, "declaration_failed", exe, reader, "-scene-multiplicity:" + str(rules),
               *("-r:" + str(work / (name + ".dll")) for name in SDK_LIBS),
               *sources)
    export = work / "managed.json"
    export.write_bytes(raw.encode("utf-8"))
    return version, export, rules


def _library(work, name, sources, references, *, props=None, pack=False):
    root = xml.Element("Project", Sdk="Microsoft.NET.Sdk")
    properties = xml.SubElement(root, "PropertyGroup")
    settings = dict(TargetFramework="net10.0", Nullable="enable", EnableDefaultItems="false",
                    TreatWarningsAsErrors="true", NovaPackOnly=str(pack).lower())
    if pack:
        settings["DefineConstants"] = "$(DefineConstants);NOVA_PACK_ONLY"
    for key, value in settings.items():
        xml.SubElement(properties, key).text = value
    items = xml.SubElement(root, "ItemGroup")
    for source in sources:
        escaped = re.sub(r"[%$@();'*?]", lambda match: f"%{ord(match[0]):02X}", source)
        xml.SubElement(items, "Compile", Include="../" + escaped)
    for dependency in references:
        if dependency in SDK_LIBS:
            xml.SubElement(items, "Reference", Include=dependency, HintPath=f"../{dependency}.dll")
        else:
            xml.SubElement(items, "ProjectReference", Include=f"../{dependency}/{dependency}.csproj")
    if props:
        xml.SubElement(root, "Import", Project="../" + props)
    if name == "Game.Types":
        # The Roslyn source reader parses without predefined symbols. A default
        # RELEASE/TRACE/NET* branch must not silently change an exported field.
        clear = xml.SubElement(root, "Target", Name="DeclarationSymbols", BeforeTargets="CoreCompile")
        xml.SubElement(xml.SubElement(clear, "PropertyGroup"), "DefineConstants")
    project = work / name / (name + ".csproj")
    project.parent.mkdir()
    xml.ElementTree(root).write(project, encoding="utf-8")
    return project


def compile_libraries(work, exe, profile, digest, sources):
    """Compile one project graph. Its final contract check never executes game code."""
    version = _version(work, exe, target=True)
    pack = profile == "pack"
    (work / "Reader.g.cs").write_text(
        f'[assembly: System.Reflection.AssemblyMetadata("Nova.Catalog", "{digest}")]\n'
        f'[assembly: System.Reflection.AssemblyMetadata("Nova.Profile", "{profile}")]\n',
        encoding="utf-8")
    _library(work, "Game.Types", ("NovaAssets/Nova.Declarations.cs", *sources,
                                  "candidate/generated/Nova.Types.g.cs"), SDK_LIBS)
    _library(work, "Nova.Assets", ("Reader.g.cs",), ("Game.Types",),
             props="NovaAssets/Nova.Assets.props", pack=pack)
    _library(work, "Nova.SceneAssets", ("Reader.g.cs",), SCENE_REFS,
             props="NovaSceneAssets/Nova.SceneAssets.props", pack=pack)
    _library(work, "Game.Factory", ("candidate/generated/ProjectFactory.g.cs",), FACTORY_REFS)
    reader = "Nova.Assets.PackReader" if pack else "Nova.Gameplay.ScenePreview"
    (work / "Check.g.cs").write_text(f"""
using Nova.Assets;
using Nova.Declarations;
using Nova.Gameplay;
using Nova.Generated;
internal static class Check
{{
    internal const int DigestMatches = 1 / (ProjectFactory.Digest == Catalog.Digest &&
        Catalog.Digest == "{digest}" ? 1 : 0);
    internal static System.Type Profile => typeof({reader});
    internal static bool Supports(string id) => ProjectFactory.Supports(id);
    internal static void Attach(SceneNode node, FieldCatalog catalog) => ProjectFactory.Attach(node, catalog);
}}
""", encoding="utf-8")
    check = _library(work, "Check", ("Check.g.cs",), LIBS)
    _compile(work, exe, check, "compilation_failed")
    dest = work / "candidate/bin"
    dest.mkdir()
    for name in LIBS:
        source = work if name in SDK_LIBS else work / name / "bin/Release/net10.0"
        shutil.copyfile(source / (name + ".dll"), dest / (name + ".dll"))
    return version
