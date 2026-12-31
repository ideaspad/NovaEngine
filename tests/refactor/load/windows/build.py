"""Freeze a standalone RFLOAD-02 Windows preview. No launch or asset build."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
WINDOW = HERE.parents[1] / "session/windows"
BUILDER = ROOT / "tools/project_builder"
sys.path[:0] = [str(HERE.parent), str(WINDOW), str(BUILDER)]
try:
    import prepare
    import materials
    from materials import KIT, SOURCES, checked, digest, inventory, require, write
    from nova_builder import platform_windows as win
finally:
    del sys.path[:3]

ENTRY = "NovaPreview.exe"
NATIVE = ("native_main.cpp", "preview_bridge.cpp", "preview_bridge.hpp",
          "preview_surface.cpp", "preview_surface.hpp", "CMakeLists.txt")
SHARED = ("src/shared/project.hpp", "src/coreclr/coreclr_launcher.hpp", "src/coreclr/coreclr_launcher.cpp")
PRIVATE = ("engine/asset/library/src/texture_port.hpp", "engine/rendering/library/src/graphics_internal.hpp")
TOOLS = ("__init__.py", "platform.py", "platform_windows.py", "cmake_work.py")


def _copy(source, target, pin):
    target.parent.mkdir(parents=True, exist_ok=True)
    with source.open("rb") as src, target.open("xb") as dst:
        shutil.copyfileobj(src, dst)
    require(digest(target) == pin, f"input changed: {source}")


def _stage(out, sdk, sdk_pin, types, runner):
    # These private headers must be the ones used to build the installed
    # graphics archive. Never search the current engine tree for substitutes.
    base = sdk.parents[1]
    kit = checked(base / "kit/kit.json", KIT)
    require(kit["sdkSha256"] == sdk_pin, "expected the RFBASE-01 a07 SDK")
    manifest = checked(sdk.parent / "sdk.json", sdk_pin)
    source = checked(base / "source.json", SOURCES)
    require(digest(types) == prepare.CATALOG, "expected the RFTYPE-03 full catalog")
    windows = out / "src/windows"
    for name, pin in manifest.items():
        if name.startswith(("runtime/", "world/", "resources/", "language/", "coreclr/", "graphics/dev/")):
            if not name.startswith("resources/ship/"):
                _copy(sdk / name, out / "sdk" / name, pin)
    for name in SHARED:
        _copy(base / "kit" / name, out / name, kit["files"][name])
    for name, pin in source.items():
        if name in PRIVATE or (name.startswith(("engine/foundation/", "engine/rendering/rhi/"))
                               and name.endswith((".hpp", ".inc"))):
            _copy(base / "src" / name, out / "src" / name, pin)
    for name in prepare.SDK_FILES:
        _copy(out / "sdk" / name, windows / Path(name).name, manifest[name])
    _copy(types.with_name("Nova.Types.g.cs"), windows / "Nova.Types.g.cs", prepare.BINDINGS)
    bridge = "language/share/NovaLanguage/Nova.Game.cpp"
    _copy(out / "sdk" / bridge, out / "src/project/project.cpp", manifest[bridge])
    (out / "src/project/project.h").write_text(
        "#pragma once\n#define NOVA_GAME_TEXTURE 0xc300000000000012ull\n#define NOVA_GAME_SLICE 7ull\n", "ascii")

    local = [p for p in prepare.HOST if p.name not in ("Host.cs", "Host.csproj")]
    local += [HERE.parent / "PreviewBurst.cs", HERE / "Game.cs", HERE / "Game.csproj",
              WINDOW / "hidden_window.cpp", WINDOW / "hidden_window.hpp", *(HERE / name for name in NATIVE)]
    tools = [Path(__file__), Path(prepare.__file__), Path(materials.__file__), Path(runner.__file__)]
    for name in TOOLS:
        path = BUILDER / "nova_builder" / name
        require(digest(path) == kit["files"]["nova_builder/" + name], "changed Windows build helper")
        tools.append(path)
    inputs = {p.relative_to(ROOT).as_posix(): digest(p) for p in local + tools}
    for path in local:
        _copy(path, windows / path.name, inputs[path.relative_to(ROOT).as_posix()])
    return inputs


def _check_units(out, native, env):
    allowed = [out / "src", out / "sdk", native]
    allowed += [Path(p).resolve() for p in env["INCLUDE"].split(";") if p]
    rows = [json.loads(p.read_text("utf-8-sig"))["Data"] for p in native.rglob("*.obj.json")]
    expected = {p.resolve() for p in (out / "src").rglob("*.cpp")}
    require({Path(row["Source"]).resolve() for row in rows} == expected and len(rows) == len(expected),
            "missing or duplicate translation units")
    used = {Path(path).resolve() for row in rows for path in row["Includes"]}
    for path in used:
        require(any(path.is_relative_to(p) for p in allowed), f"unexpected header: {path}")
    require({native / "game_identity.hpp", *(out / "src" / p for p in PRIVATE)} <= used,
            "missing managed binding or source texture bridge")
    write(out / "includes.json", rows)


def _check_link(link, link_map, imports, archives):
    win._check_host(link_map, imports, True)
    names = re.findall(r"(?i)\bnova_\w+\.lib\b", link)
    require(sorted(name.lower() for name in names) == sorted(p.name.lower() for p in archives),
            f"wrong link inputs: {names}")
    mapped = link_map.read_bytes()
    for symbol in (b"?Play@project@nova", b"?LoadGame@coreclr@nova", b"?Render@detail@graphics@nova",
                   b"?Upload@detail@graphics@nova", b"?ReadPixels@detail@graphics@nova"):
        require(symbol in mapped, f"missing linked symbol {symbol!r}")
    require(b"@test@graphics" not in mapped and b"?DrawObserved@graphics" not in mapped,
            "unexpected graphics profile")
    require({"d3d12.dll", "dxgi.dll"} <= set(imports.lower().split()), "missing D3D12 or DXGI")


def _compile(out, dotnet, jobs, build_id, env, invoke):
    source, sdk, work, stage = (out / p for p in ("src", "sdk", "work", "stage"))
    native = work / "native"
    flags, archives = win._package_paths(sdk, managed=True, development=True)
    with win.cmake_work(work) as cwd:
        invoke("configure", "cmake", "-S", source / "windows", "-B", native, "-G", "Ninja",
               "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
               f"-DNOVA_LIBRARY_BUILD_ID={build_id}", *flags, cwd=cwd)
    language_id = win._verify_packages(sdk, native, archives)
    stage.mkdir()
    runtime = win._managed(source, sdk, work, native, stage, {"dotnet": dotnet}, env, invoke, development=True)
    invoke("compile", "cmake", "--build", native, "--verbose", "--parallel", jobs)
    _check_units(out, native, env)
    link = invoke("link", "ninja", "-C", native, "-t", "commands", "NovaPreview").strip().splitlines()[-1]
    imports = invoke("imports", shutil.which("dumpbin.exe", path=env["PATH"]),
                     "/nologo", "/dependents", native / ENTRY)
    link_map = native / "NovaPreview.map"
    _check_link(link, link_map, imports, archives)
    _copy(native / ENTRY, stage / ENTRY, digest(native / ENTRY))
    return dict(languageBuildId=language_id, runtime=runtime, map=digest(link_map), link=link,
                includes=digest(out / "includes.json"), commands=digest(work / "commands.jsonl"),
                archives={p.relative_to(sdk).as_posix(): digest(p) for p in archives})


def _deployment(stage, dotnet):
    # The player receives just the program, the managed application and a
    # runtime. The SDK, source project and compiler outputs stay separate.
    _, fxr, framework = win._runtime(dotnet.parent)
    expected = {f"dotnet/{framework.as_posix()}/{key}": value
                for key, value in inventory(dotnet.parent / framework).items()}
    for name in (fxr.as_posix(), "LICENSE.txt", "ThirdPartyNotices.txt"):
        expected["dotnet/" + name] = digest(dotnet.parent / name)
    for name in (ENTRY, *win._MANAGED_FILES):
        expected[name] = digest(stage / name)
    require(inventory(stage) == expected, "changed runtime or unexpected application files")
    return expected


def build(out: Path, dotnet: Path, sdk: Path, sdk_pin: str, types: Path, jobs=2):
    out, dotnet, sdk, types = prepare.isolated(out, dotnet, sdk, types)
    require(os.name == "nt" and 1 <= jobs <= 16, "use Windows x64 and 1..16 build jobs")
    require(not out.is_relative_to(sdk.parents[1]), "keep the RFBASE-01 snapshot read-only")
    out.mkdir(parents=True)
    runner = materials.baseline()
    inputs = _stage(out, sdk, sdk_pin, types, runner)
    work = out / "work"
    work.mkdir()
    saved = os.environ.copy()
    try:
        runner.setup(out, dotnet)
        env, invoke = win._tools(work, jobs)
    finally:
        os.environ.clear()
        os.environ.update(saved)
    tools = {"dotnet": digest(dotnet)}
    for name in ("cmake", "ninja", "cl", "link", "dumpbin"):
        path = shutil.which(name + ".exe", path=env["PATH"])
        require(path, f"missing {name}")
        tools[name] = digest(Path(path))
    invoke("compiler", shutil.which("cl.exe", path=env["PATH"]))
    invoke("cmake", "cmake", "--version")
    invoke("ninja", "ninja", "--version")
    sealed = dict(inputs=inputs, tools=tools, sdk=sdk_pin, types=prepare.CATALOG, kit=KIT, sources=SOURCES,
                  staged=inventory(out / "src"), packages=inventory(out / "sdk"))
    build_id = write(out / "inputs.json", sealed)
    result = _compile(out, dotnet, jobs, build_id, env, invoke)
    require(all(digest(ROOT / name) == pin for name, pin in inputs.items()) and
            inventory(out / "src") == sealed["staged"] and inventory(out / "sdk") == sealed["packages"],
            "inputs changed during build")
    stage = out / "stage"
    files = _deployment(stage, dotnet)
    stage.rename(out / "app")
    report = dict(task="RFLOAD-02-BUILD", entry=ENTRY, buildId=build_id, sdk=sdk_pin,
                  types=prepare.CATALOG, inputs=inputs, files=files, **result)
    pin = write(out / "report.json", report)
    return dict(out=str(out), pin=pin, buildId=build_id)


def arguments(description):
    parser = argparse.ArgumentParser(description=description)
    for name in ("out", "dotnet", "sdk", "types"):
        parser.add_argument("--" + name, required=True, type=Path)
    parser.add_argument("--sdk-pin", required=True)
    parser.add_argument("--jobs", type=int, default=2)
    return parser.parse_args()


if __name__ == "__main__":
    print(json.dumps(build(**vars(arguments(__doc__)))))
