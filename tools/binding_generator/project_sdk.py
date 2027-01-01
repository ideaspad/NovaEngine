"""Install the optional project-type SDK or package a verified pack build from that SDK."""
from __future__ import annotations

import argparse
from hashlib import sha256
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from xml.etree import ElementTree as ET


ROOT = Path(__file__).resolve().parents[2]
VERSION = "10.0.405"
MANIFEST = "project-sdk.json"
SCHEMA = "nova.project.sdk.v1"
TEMPLATES = ("Nova.Game.cs", "Nova.Spatial.cs", "Nova.UI.cs", "Nova.Vfx.cs")
LANGUAGE = tuple(sorted((*TEMPLATES, "Nova.Language.cs", "Nova.Language.g.cs")))
GENERATOR = ("project_types.py", "project_build.py", "declared_types.py", "declaration_bindings.py",
             "factory_bindings.py", "library_metadata.py", "type_catalog.py",
             "managed/ExportDeclarations.cs", "managed/ExportDeclarations.csproj")
BAKER = ("__init__", "ref_delivery", "incremental", "registry", "atlas", "source_index", "source_json",
         "structured_asset", "asset_identity", "structured_graph")
CHECKER = ("tools/binding_generator/project_sdk.py", "tools/cli/install/sdk_manifest.py")
TOOLS = (*(f"tools/binding_generator/{name}" for name in GENERATOR),
         *(f"tools/asset_baker/nova_baker/{name}.py" for name in BAKER),
         "engine/reflection/managed/Nova.Declarations.cs")
PACKAGES = {
    "NovaAssets": ("Nova.Assets.props", "SourceStore.cs", "SourceIdentity.cs", "FieldCatalog.cs",
                   "AssetReader.cs", "AssetGraph.cs", "PackReader.cs", "PreviewLoader.cs", "Nova.Declarations.cs"),
    "NovaSceneAssets": ("Nova.SceneAssets.props", "Nova.SceneAssets.cs", "Nova.Preview.cs"),
}


def _module(path):
    # Use local tools only, never execute scripts from the input SDK.
    spec = importlib.util.spec_from_file_location(path.stem, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def verify(sdk: Path, pin: str | None = None) -> dict:
    """Read the installation without executing its tools. Pass the external pin for identity."""
    check = _module(ROOT / CHECKER[1])
    path = sdk / MANIFEST
    try:
        files = check._inventory(sdk)
        manifest, digest = check._object(path, pin)
    except OSError as error:
        raise ValueError(f"{path}: {error}") from error
    if files.pop(MANIFEST, None) != digest:
        raise ValueError(f"{path}: changed during verification")
    check._match(files, manifest.get("files"), path)
    keys = {"schema", "dotnet", "tools", "sourcePin", "languageBuildId", "files"}
    if (manifest.keys() != keys or manifest["schema"] != SCHEMA or manifest["dotnet"] != VERSION
            or type(manifest["tools"]) is not bool):
        raise ValueError(f"{path}: unsupported project SDK")
    for key in ("sourcePin", "languageBuildId"):
        check._pin(manifest.get(key), f"{path} {key}")
    names = {"Nova.Language.dll", "Nova.Scene.dll", *CHECKER}
    names.update(f"share/{pkg}/{name}" for pkg, fileset in PACKAGES.items() for name in fileset)
    if manifest["tools"]:
        names.update(TOOLS)
    if files.keys() != names:
        raise ValueError(f"{path}: missing or unexpected SDK inputs {sorted(files.keys() ^ names)}")
    if manifest["tools"] and (files["engine/reflection/managed/Nova.Declarations.cs"]
                              != files["share/NovaAssets/Nova.Declarations.cs"]):
        raise ValueError(f"{path}: inconsistent Nova.Declarations.cs")
    return dict(manifest, installPin=digest)


def _language(sdk, info, work, build):
    # Compare all six installed sources with this revision. Two of them are
    # generated for the no-Halo ABI. Compile only the verified installed bytes.
    local = ROOT / "sdk/csharp"
    generated = work / "expected"
    build._run(work, "language_generation_failed", Path(sys.executable), "-I", "-B", "-S", "-X", "utf8",
               local / "generate.py", "--no-halo", "--platform", "windows",
               "--build-id", info["languageBuildId"], "--out", generated)
    target = work / "Nova.Language"
    target.mkdir()
    for name in (*LANGUAGE, "manifest.json", "abi.json"):
        relative = f'{info["components"]["language"]}/{name}'
        data = (sdk / relative).read_bytes()
        source = local if name in TEMPLATES else generated
        if sha256(data).hexdigest() != info["files"][relative] or data != (source / name).read_bytes():
            raise ValueError(f"{relative}: SDK differs from this revision")
        if name in LANGUAGE:
            (target / name).write_bytes(data)


def _compile(dotnet, work, stage, build):
    if build._version(work, dotnet, target=True) != VERSION:
        raise ValueError(f"expected .NET SDK {VERSION}")
    (work / "NuGet.Config").write_text("<configuration><packageSources><clear/></packageSources></configuration>")
    for name in ("Nova.Language", "Nova.Scene"):
        folder = work / name
        folder.mkdir(exist_ok=True)
        project = folder / (name + ".csproj")
        xml = ET.Element("Project", Sdk="Microsoft.NET.Sdk")
        group = ET.SubElement(xml, "PropertyGroup")
        for key, value in dict(TargetFramework="net10.0", EnableDefaultItems="false", Nullable="enable",
                               TreatWarningsAsErrors="true", Deterministic="true", DebugType="none").items():
            ET.SubElement(group, key).text = value
        items = ET.SubElement(xml, "ItemGroup")
        if name == "Nova.Language":
            ET.SubElement(group, "AllowUnsafeBlocks").text = "true"
            for source in LANGUAGE:
                ET.SubElement(items, "Compile", Include=source)
        else:
            ET.SubElement(items, "Reference", Include="Nova.Language", HintPath="../stage/Nova.Language.dll")
            ET.SubElement(xml, "Import", Project="../scene/share/NovaScene/Nova.Scene.props")
        ET.ElementTree(xml).write(project, encoding="utf-8")
        build._compile(work, dotnet, project, "framework_build_failed")
        shutil.copyfile(folder / "bin/Release/net10.0" / (name + ".dll"), stage / (name + ".dll"))


def _check_sources(scripts, work, stage):
    pairs = [(ROOT / name, stage / name) for name in scripts]
    scene = work / "scene/share/NovaScene"
    pairs.extend((ROOT / "sdk/scene" / file.name, file) for file in scene.iterdir())
    assets = _module(ROOT / "engine/asset/preview/install.py")
    pairs.extend((path, stage / "share/NovaAssets" / path.name) for path in assets.FILES)
    pairs.extend((ROOT / "sdk/scene/assets" / name, stage / "share/NovaSceneAssets" / name)
                 for name in PACKAGES["NovaSceneAssets"])
    for source, installed in pairs:
        if source.read_bytes() != installed.read_bytes():
            raise ValueError(f"{source}: source changed during installation")


def _destination(out, *inputs):
    dest = out.resolve()
    if os.path.lexists(out) or any(dest.is_relative_to(p) for p in (ROOT, *inputs)):
        raise ValueError(f"{out}: expected a new directory outside the repository and inputs")
    for parent in dest.parents:
        markers = (MANIFEST, "sdk.json", "nova.project.json", "build.json", "receipt.json")
        if any((parent / name).is_file() for name in markers):
            raise ValueError(f"{out}: overlaps an existing project, SDK or build at {parent}")


def install(sdk: Path, dotnet: Path, out: Path, *, pin=None, tools=True) -> dict:
    check = _module(ROOT / CHECKER[1])
    build = _module(Path(__file__).with_name("project_build.py"))
    dotnet = dotnet.resolve(strict=True)
    _destination(out, sdk.resolve(), dotnet.parent)
    info = check.verify(sdk, pin)
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out.parent) as temp:
        work = Path(temp).resolve()
        stage = work / "stage"
        stage.mkdir()
        scripts = (*CHECKER, *(TOOLS if tools else ()))
        for name in scripts:
            target = stage / name
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / name, target)
        _language(sdk, info, work, build)
        for package, source in (("scene", "sdk/scene"), ("NovaAssets", "engine/asset/preview"),
                                ("NovaSceneAssets", "sdk/scene/assets")):
            prefix = work / package
            build._run(work, "install_failed", Path(sys.executable), "-I", "-B", "-S", "-X", "utf8",
                       ROOT / source / "install.py", "--prefix", prefix)
            if package != "scene":
                (stage / "share").mkdir(exist_ok=True)
                (prefix / "share" / package).rename(stage / "share" / package)
        _compile(dotnet, work, stage, build)
        # A successful compiler exit cannot authorize a mixed checkout.
        check.verify(sdk, info["installPin"])
        _check_sources(scripts, work, stage)
        manifest = dict(schema=SCHEMA, dotnet=VERSION, tools=tools, sourcePin=info["installPin"],
                        languageBuildId=info["languageBuildId"], files=check._inventory(stage))
        (stage / MANIFEST).write_bytes(check._canonical(manifest) + b"\n")
        result = verify(stage)
        if os.path.lexists(out):
            raise FileExistsError(out)
        stage.rename(out)
        return result


def deliver(build: Path, pin: str, out: Path, sdk_pin: str | None = None) -> dict:
    """Use the installed tools and the exact project snapshot covered by the caller's build pin."""
    if not (ROOT / MANIFEST).is_file():
        raise ValueError("--delivery requires the installed project SDK with tools")
    installation = verify(ROOT, sdk_pin)
    if not installation["tools"]:
        raise ValueError("--delivery requires the installed project SDK with tools")
    build = build.resolve(strict=True)
    _destination(out, build)
    sys.path[:0] = [str(ROOT / "tools/binding_generator"), str(ROOT / "tools/asset_baker")]
    try:
        import project_types
        from nova_baker.ref_delivery import build_delivery

        info = project_types.verify(build, pin)
        if info["profile"] != "pack":
            raise ValueError("--delivery requires a verified --profile pack build")
        if installation["installPin"] != info["sdkPin"]:
            raise ValueError("build requires a different project SDK")
        # Take the factory identity from the same verified receipt as the declarations.
        check = _module(ROOT / CHECKER[1])
        record, _ = check._object(build / "build.json", pin)
        factory = record["files"]["bin/Game.Factory.dll"]
        out.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=out.parent) as temp:
            pending = Path(temp) / "bundle"
            receipt = build_delivery(build / "project", pending, target="windows", abi=1,
                                     build_id=factory, types_sha256=info["digest"])
            project_types.verify(build, pin)
            verify(ROOT, info["sdkPin"])
            if os.path.lexists(out):
                raise FileExistsError(out)
            pending.rename(out)
            return receipt
    finally:
        del sys.path[:2]


def main():
    sys.dont_write_bytecode = True
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--sdk", type=Path, help="input Windows SDK for installation")
    mode.add_argument("--delivery", type=Path, help="pack build to seal with the installed project SDK")
    parser.add_argument("--out", required=True, type=Path, help="new output directory")
    parser.add_argument("--dotnet", type=Path, help="dotnet executable for installation")
    parser.add_argument("--sdk-pin", help="expected SHA-256 of sdk.json or, with --delivery, project-sdk.json")
    parser.add_argument("--pin", help="required SHA-256 of build.json with --delivery")
    parser.add_argument("--libraries-only", action="store_true",
                        help="omit project generators for users of the repository tools")
    args = parser.parse_args()
    try:
        if args.delivery:
            if not args.pin or args.dotnet or args.libraries_only:
                parser.error("use --delivery <build> --pin <SHA-256> [--sdk-pin <SHA-256>] --out <new folder>")
            result = deliver(args.delivery, args.pin, args.out, args.sdk_pin)
        else:
            if not args.dotnet or args.pin is not None:
                parser.error("use --sdk <Windows SDK> --dotnet <exe> [--sdk-pin <SHA-256>] --out <new folder>")
            result = install(args.sdk, args.dotnet, args.out, pin=args.sdk_pin, tools=not args.libraries_only)
        print(json.dumps(result, sort_keys=True))
    except (OSError, ValueError, ImportError, subprocess.TimeoutExpired) as error:
        parser.error(f"{error.code}: {error}" if hasattr(error, "code") else str(error))


if __name__ == "__main__":
    main()
