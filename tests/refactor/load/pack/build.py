"""RFLOAD-03. Build and inspect two isolated Windows fixtures without launching a game."""
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil


HERE = Path(__file__).resolve().parent
WINDOWS = HERE.parent / "windows"
SPEC = importlib.util.spec_from_file_location("preview_build", WINDOWS / "build.py")
preview = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(preview)
ROOT, win, prepare = preview.ROOT, preview.win, preview.prepare
digest, inventory, require = preview.digest, preview.inventory, preview.require
checked, write, copy = preview.checked, preview.write, preview._copy
MODES = ("source", "package")
ENTRY = "NovaFixture.exe"
EXPORTS = {"NovaGameInput", "NovaGameDraw", "NovaPackImage", "NovaPackBind"}
READER = prepare.PREVIEW / "PackReader.cs"
GAME = ("CMakeLists.txt", "native_main.cpp", "Game.cs", "Game.csproj", "EffectDraw.cs")


def _stage(source, sdk, sdk_pin, types, runner):
    base = sdk.parents[1]
    kit = checked(base / "kit/kit.json", preview.KIT)
    require(kit["sdkSha256"] == sdk_pin, "wrong RFBASE-01 SDK")
    manifest = checked(sdk.parent / "sdk.json", sdk_pin)
    originals = checked(base / "source.json", preview.SOURCES)
    require(digest(types) == prepare.CATALOG, "expected RFTYPE-03 full")
    folder = source / "src/windows"
    for name, pin in manifest.items():
        if (name.startswith(("runtime/", "world/", "resources/", "language/", "coreclr/", "graphics/dev/"))
                and not name.startswith("resources/ship/")):
            copy(sdk / name, source / "sdk" / name, pin)
    for name in preview.SHARED:
        copy(base / "kit" / name, source / name, kit["files"][name])
    for name, pin in originals.items():
        if name in preview.PRIVATE or (name.startswith(("engine/foundation/", "engine/rendering/rhi/"))
                                      and name.endswith((".hpp", ".inc"))):
            copy(base / "src" / name, source / "src" / name, pin)
    for name in prepare.SDK_FILES:
        copy(source / "sdk" / name, folder / Path(name).name, manifest[name])
    copy(types.with_name("Nova.Types.g.cs"), folder / "Nova.Types.g.cs", prepare.BINDINGS)
    bridge = "language/share/NovaLanguage/Nova.Game.cpp"
    copy(source / "sdk" / bridge, source / "src/project/project.cpp", manifest[bridge])
    (source / "src/project/project.h").write_text(
        "#pragma once\n#define NOVA_GAME_TEXTURE 0xc300000000000012ull\n#define NOVA_GAME_SLICE 7ull\n", "ascii")

    common = [p for p in prepare.HOST if p.name not in ("Host.cs", "Host.csproj")]
    common += [HERE.parent / "PreviewBurst.cs", *(HERE / name for name in GAME),
               *(WINDOWS / f"preview_surface.{ext}" for ext in ("cpp", "hpp")),
               *(preview.WINDOW / f"hidden_window.{ext}" for ext in ("cpp", "hpp"))]
    tools = [Path(__file__), *(Path(m.__file__) for m in (preview, prepare, runner, preview.materials))]
    for name in preview.TOOLS:
        path = preview.BUILDER / "nova_builder" / name
        require(digest(path) == kit["files"]["nova_builder/" + name], "changed Windows build helper")
        tools.append(path)
    pins = {p: digest(p) for p in [*common, *tools, READER]}
    for p in common:
        copy(p, folder / p.name, pins[p])
    return {p.relative_to(ROOT).as_posix(): pin for p, pin in pins.items()}


def _pair(out, sdk, sdk_pin, types, runner):
    roots = {mode: out / "work" / mode for mode in MODES}
    source, package = (roots[mode] for mode in MODES)
    inputs = _stage(source, sdk, sdk_pin, types, runner)
    shutil.copytree(source, package)
    folder = package / "src/windows"
    copy(READER, folder / READER.name, inputs[READER.relative_to(ROOT).as_posix()])
    (folder / "pack.only").touch(exist_ok=False)
    return roots, inputs


def _exports(text):
    names = re.findall(r"^\s*\d+\s+[\dA-Fa-f]+\s+[\dA-Fa-f]+\s+(\S+)", text, re.MULTILINE)
    require(len(names) == len(EXPORTS) and set(names) == EXPORTS, f"unexpected fixture exports: {names}")
    return sorted(names)


def _compile(root, dotnet, jobs, build_id, env, invoke):
    source, sdk, work, stage = (root / name for name in ("src", "sdk", "work", "stage"))
    native = work / "native"
    flags, archives = win._package_paths(sdk, managed=True, development=True)
    with win.cmake_work(work) as cwd:
        invoke("configure", "cmake", "-S", source / "windows", "-B", native, "-G", "Ninja",
               "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
               f"-DNOVA_LIBRARY_BUILD_ID={build_id}", *flags, cwd=cwd)
    language = win._verify_packages(sdk, native, archives)
    stage.mkdir()
    runtime = win._managed(source, sdk, work, native, stage, {"dotnet": dotnet}, env, invoke, development=True)
    invoke("compile", "cmake", "--build", native, "--verbose", "--parallel", jobs)
    preview._check_units(root, native, env)
    link = invoke("link", "ninja", "-C", native, "-t", "commands", "NovaFixture").strip().splitlines()[-1]
    dumpbin = shutil.which("dumpbin.exe", path=env["PATH"])
    imports = invoke("imports", dumpbin, "/nologo", "/dependents", native / ENTRY)
    exports = _exports(invoke("exports", dumpbin, "/nologo", "/exports", native / ENTRY))
    link_map = native / "NovaFixture.map"
    preview._check_link(link, link_map, imports, archives)
    copy(native / ENTRY, stage / ENTRY, digest(native / ENTRY))
    return dict(languageBuildId=language, runtime=runtime, map=digest(link_map), link=link, exports=exports,
                includes=digest(root / "includes.json"), commands=digest(work / "commands.jsonl"),
                identity=digest(native / "game_identity.hpp"),
                archives={p.relative_to(sdk).as_posix(): digest(p) for p in archives})


# Read the compiled type and method tables without loading either game into a CLR.
INSPECTOR = """using System.Reflection;
using System.Reflection.Metadata;
using System.Reflection.PortableExecutable;
using System.Text.Json;
using var file = File.OpenRead(args[0]);
using var pe = new PEReader(file);
var reader = pe.GetMetadataReader();
var result = new Dictionary<string, object>();
foreach (var handle in reader.TypeDefinitions)
{
    var type = reader.GetTypeDefinition(handle);
    string name = reader.GetString(type.Name);
    string scope = reader.GetString(type.Namespace);
    if (!(scope == "Nova.Assets" && name is "SourceStore" or "PreviewLoader" or "PackReader")
        && !(scope == "Desktop" && name == "Game")) continue;
    var methods = type.GetMethods().Select(reader.GetMethodDefinition).ToArray();
    result.Add(name, new {
        statics = type.Attributes.HasFlag(TypeAttributes.Abstract | TypeAttributes.Sealed),
        methods = methods.Select(m => reader.GetString(m.Name)),
        nested = type.GetNestedTypes().Select(h => reader.GetString(reader.GetTypeDefinition(h).Name)),
        imports = methods.Where(m => m.Attributes.HasFlag(MethodAttributes.PinvokeImpl))
                         .Select(m => reader.GetString(m.GetImport().Name))
    });
}
Console.WriteLine(JsonSerializer.Serialize(result));
"""


def _check_managed(mode, meta, image, build_id):
    package = mode == "package"
    require(("PackReader" in meta) == package, f"{mode}: wrong delivery reader")
    require(set(meta["Game"]["imports"]) == {"NovaPackImage", "NovaPackBind"}, "unexpected native imports")
    require(build_id.encode("utf-16-le") in image and "NOVA_FIXTURE_SESSION".encode("utf-16-le") in image
            and "NOVA_PREVIEW_".encode("utf-16-le") not in image, "wrong managed identity or control channel")
    loader, store = meta["PreviewLoader"], meta["SourceStore"]
    require(loader["statics"] == store["statics"] == package, "wrong loader profile")
    if package:
        require(set(loader["methods"]) == {"Decode"}, "preview operations in package")
        require(set(store["methods"]) == {"Parse", "CheckName", "ValidRect", "ValidateImage"}
                and "Snapshot" not in store["nested"], "project access in package")
    else:
        require({"Prepare", "Verify", "Decode", "Closure", "get_Reads", ".ctor"} <= set(loader["methods"])
                and {"Capture", "Verify", "Scan", "Read", ".ctor"} <= set(store["methods"]),
                "missing project access in source fixture")


def _inspect(out, roots, dotnet, build_id):
    folder = out / "inspect"
    folder.mkdir()
    env, invoke = win._tools(folder, 1)
    env.update(prepare._environment(dotnet, folder / "temp"))
    project = folder / "Inspect.csproj"
    project.write_text('<Project Sdk="Microsoft.NET.Sdk"><PropertyGroup><OutputType>Exe</OutputType>'
                       '<TargetFramework>net10.0</TargetFramework><ImplicitUsings>enable</ImplicitUsings>'
                       '</PropertyGroup></Project>', "utf-8")
    (folder / "Inspect.cs").write_text(INSPECTOR, "utf-8")
    config = roots["source"] / "work/NuGet.Config"
    invoke("build", dotnet, "build", project, "-c", "Release", "-o", folder / "bin", "--disable-build-servers",
           f"-p:RestoreConfigFile={config}", "-p:UseSharedCompilation=false",
           "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false")
    results = {}
    for mode, root in roots.items():
        assembly = root / "stage/Game.dll"
        meta = json.loads(invoke(mode, dotnet, folder / "bin/Inspect.dll", assembly))
        _check_managed(mode, meta, assembly.read_bytes(), build_id)
        results[mode] = meta
    return results


def _files(stage, dotnet):
    _, fxr, framework = win._runtime(dotnet.parent)
    expected = {f"dotnet/{framework.as_posix()}/{key}": pin
                for key, pin in inventory(dotnet.parent / framework).items()}
    for name in (fxr.as_posix(), "LICENSE.txt", "ThirdPartyNotices.txt"):
        expected["dotnet/" + name] = digest(dotnet.parent / name)
    for name in (ENTRY, *win._MANAGED_FILES):
        expected[name] = digest(stage / name)
    require(inventory(stage) == expected, "unexpected deployment or runtime")
    return expected


def _differences(left, right):
    return {name for name in left.keys() | right.keys() if left.get(name) != right.get(name)}


def build(out, dotnet, sdk, sdk_pin, types, jobs=2):
    out, dotnet, sdk, types = prepare.isolated(out, dotnet, sdk, types)
    require(os.name == "nt" and 1 <= jobs <= 16, "use Windows x64 and 1..16 build jobs")
    require(not out.is_relative_to(sdk.parents[1]), "keep the RFBASE-01 snapshot read-only")
    out.mkdir(parents=True)
    runner = preview.materials.baseline()
    roots, inputs = _pair(out, sdk, sdk_pin, types, runner)
    drivers = {}
    saved = os.environ.copy()
    try:
        runner.setup(out, dotnet)
        for mode, root in roots.items():
            work = root / "work"
            work.mkdir()
            drivers[mode] = win._tools(work, jobs)
    finally:
        os.environ.clear()
        os.environ.update(saved)
    env = drivers["source"][0]
    tools = {"dotnet": digest(dotnet)}
    for name in ("cmake", "ninja", "cl", "link", "dumpbin"):
        path = shutil.which(name + ".exe", path=env["PATH"])
        require(path, f"missing {name}")
        tools[name] = digest(Path(path))
    sources = {mode: inventory(root / "src") for mode, root in roots.items()}
    require(_differences(*sources.values()) == {"windows/pack.only", "windows/PackReader.cs"},
            "unpaired fixture sources")
    packages = inventory(roots["source"] / "sdk")
    sealed = dict(inputs=inputs, tools=tools, sdk=sdk_pin, types=prepare.CATALOG, kit=preview.KIT,
                  originals=preview.SOURCES, sources=sources, packages=packages)
    build_id = write(out / "inputs.json", sealed)
    code = f'namespace Desktop; internal static class FixtureId {{ internal const string Build = "{build_id}"; }}\n'
    results, files = {}, {}
    for mode, root in roots.items():
        path = root / "src/windows/Build.g.cs"
        path.write_text(code, "utf-8")
        sources[mode]["windows/Build.g.cs"] = digest(path)
        env, invoke = drivers[mode]
        invoke("compiler", shutil.which("cl.exe", path=env["PATH"]))
        results[mode] = _compile(root, dotnet, jobs, build_id, env, invoke)
        require(inventory(root / "src") == sources[mode] and inventory(root / "sdk") == packages,
                f"{mode}: inputs changed during build")
        files[mode] = _files(root / "stage", dotnet)
    require(_differences(*files.values()) == {ENTRY, "Game.dll"}, "unexpected deployment differences")
    metadata = _inspect(out, roots, dotnet, build_id)
    require(all(digest(ROOT / p) == h for p, h in inputs.items()), "fixture inputs changed during build")
    for mode, root in roots.items():
        (root / "stage").rename(out / mode)
        require(inventory(out / mode) == files[mode], "deployment changed")
    report = dict(task="RFLOAD-03-BUILD", entry=ENTRY, buildId=build_id, sdk=sdk_pin, types=prepare.CATALOG,
                  inputs=inputs, files=files, targets=results, metadata=metadata)
    return dict(out=str(out), pin=write(out / "report.json", report), buildId=build_id)


if __name__ == "__main__":
    print(json.dumps(build(**vars(preview.arguments(__doc__)))))
