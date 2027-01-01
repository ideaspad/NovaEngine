"""RFFLOW-01. Move Windows SDKs, then build two external display DLLs without opening a GPU."""
import argparse
import importlib.util
import json
from pathlib import Path
import re
import shutil
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
COMPOSE = HERE.parent / "effects/compose/native.py"
SPEC = importlib.util.spec_from_file_location("compose_native", COMPOSE)
n = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(n)
gfx, embed = n.gfx, n.embed
require, digest, inventory, write = n.require, n.digest, n.inventory, n.write
DIRECT = ("runtime", "resources", "direct")
COMMON = ("ui/sdk/bin/NovaUiBinding.dll", "glyphs/sdk/bin/NovaGlyphs.dll", "effects/sdk/bin/NovaEffects.dll")
PREVIEW = "NovaDirectPreview.dll"
DISPLAY = "NovaCounter.dll"
BASE_EXPORTS = {"CounterOpen", "CounterNext", "CounterSend", "CounterDraw", "CounterClose"}
SOURCE_EXPORTS = BASE_EXPORTS | {"CounterStage", "CounterDiscard"}
HEADER = "include/nova/direct_preview.hpp"


def binary(run, label, image, required):
    link_map = image.with_suffix(".map")
    symbols = link_map.read_text(encoding="utf-8", errors="replace")
    # Runtime's mailbox guard uses a mutex. Check the individual imports.
    mutex = re.findall(r"\s__imp_(\S+)\s+\w+\s+msvcprt:MSVCP140\.dll", symbols, re.I)
    if mutex:
        require(set(mutex) <= {"_Mtx_lock", "_Mtx_unlock", "?_Throw_Cpp_error@std@@YAXH@Z"},
                f"unexpected C++ runtime imports: {mutex}")
        required.add("msvcp140.dll")
    table, deps = n.imports(run, label, image, required)
    link = run(label + "-link", "ninja", "-C", image.parent, "-t", "commands", image.name).strip().splitlines()[-1]
    errors = n.direct.audit(link, symbols, table)
    require(not errors, f"unexpected native dependency: {errors}")
    info = dict(dll=digest(image), imports=deps, mutex=mutex, map=digest(link_map),
                link=digest(run.work / f"logs/{label}-link.log"))
    return info, symbols, embed.normalized(link)


def preview_exports(exports):
    names = re.findall(r"^\s*\d+\s+[\da-f]+\s+[\da-f]+\s+(\S+)", exports, re.I | re.M)
    methods = {s[1:].split("@", 1)[0] for s in names if s.startswith("?") and "@preview@nova@@" in s}
    expected = {"Open", "OpenWithCapacity", "Stage", "Release", "Draw", "Query", "Close"}
    require(len(names) == len(expected) and methods == expected, f"unexpected preview exports: {names}")
    return methods


def preview(run, compiler, direct):
    """Build a sibling package against the same staged Direct implementation."""
    work = run.work
    source = work / "retired-source"
    project = source / "engine/library/direct_preview"
    sdk = work / "sdk"
    roots = [sdk / name for name in DIRECT[:2]]
    build = work / "build-preview"
    # The nested Direct project inherits this rule from its parent. Do not
    # append a second /sourceDependencies flag when project() runs again.
    run("preview-configure", "cmake", "-S", project, "-B", build, *gfx.lifetime.OPTIONS,
        *gfx.lifetime.search_paths(*roots), "-DNOVA_SHIPPING=ON", f"-DNOVA_DXC={compiler.as_posix()}",
        f"-DCMAKE_PROJECT_NovaDirectPreview_INCLUDE={(work / 'records.cmake').as_posix()}",
        f"-DPython3_EXECUTABLE={Path(sys.executable).as_posix()}", "-DCMAKE_SHARED_LINKER_FLAGS=/MAP")
    units, commands = gfx.compile_checked(run, "preview", build, source, *(p / "include" for p in roots))
    official = work / "retired-build/direct"
    baseline = {source / Path(row["file"]).relative_to(work / "source")
                for row in gfx.read(official / "compile_commands.json")}
    require(units.keys() == baseline | {project / "preview.cpp"}, "unexpected preview implementation")
    for row in commands:
        require(all(flag in row["command"] for flag in ("NOVA_SHIPPING=1", "NOVA_RHI_ENABLE_TEST_HOOKS=0",
                                                       "NOVA_GRAPHICS_DIRECT=1")), "wrong private Direct profile")
    shaders = digest(official / "generated/quad_shaders.hpp")
    require([digest(path) for path in build.rglob("quad_shaders.hpp")] == [shaders], "different Direct shaders")
    image = build / PREVIEW
    info, symbols, _ = binary(run, "preview", image, {"kernel32.dll", "user32.dll", "d3d12.dll", "dxgi.dll"})
    require("__imp_D3D12CreateDevice" in symbols, "missing Direct implementation")
    methods = preview_exports(run("preview-exports", "dumpbin", "/exports", image))
    prefix = work / "initial-preview"
    run("preview-install", "cmake", "--install", build, "--prefix", prefix)
    files = inventory(prefix)
    expected = {HEADER, "bin/" + PREVIEW, "lib/NovaDirectPreview.lib"}
    expected.update("lib/cmake/NovaDirectPreview/NovaDirectPreview" + s + ".cmake"
                    for s in ("Targets", "Targets-release", "Config", "ConfigVersion"))
    require(files.keys() == expected and files["bin/" + PREVIEW] == info["dll"]
            and files[HEADER] == digest(project / "public/nova/direct_preview.hpp"), "preview installation drift")
    require(inventory(sdk) == direct["files"], "preview producer changed the shipping SDK")
    prefix.rename(sdk / "preview")
    build.rename(work / "retired-preview")
    return dict(**info, files=files, units=len(units), exports=sorted(methods), shaders=shaders)


def renderer(out, vs_root=None, dxc=None):
    """Build and relocate both display packages. Also used by the standalone preview tests."""
    out = out.resolve()
    require(not out.exists() and not out.is_relative_to(ROOT), "use a new directory outside the checkout")
    out.mkdir(parents=True)
    tools = (Path(__file__).resolve(), COMPOSE, Path(n.direct.__file__), n.NATIVE / "link_audit.py",
             n.direct.DRIVER, gfx.HELPER, Path(gfx.lifetime.__file__), Path(embed.__file__))
    inputs = {p.relative_to(ROOT).as_posix(): digest(p) for p in tools}
    run = embed.Run(out, vs_root=vs_root)
    compiler = dxc or shutil.which("dxc.exe", path=run.env["PATH"])
    require(compiler, "supply a Windows SDK --dxc")
    compiler = Path(compiler).resolve(strict=True)
    direct = n.renderer(run, compiler, inputs)
    development = preview(run, compiler, direct)
    files = inventory(out / "sdk")
    require(files == {**direct["files"], **{"preview/" + k: v for k, v in development["files"].items()}},
            "Direct packages changed during relocation")
    for name, sha in inputs.items():
        require(digest(ROOT / name) == sha, f"changed input: {name}")
    result = dict(inputs=inputs, commands=digest(out / "commands.jsonl"), direct=direct, preview=development)
    write(out / "report.json", result)
    return result


def stage_project(src, inputs, source):
    for name in ("CMakeLists.txt", "display.cpp", "display.h", "window.cpp", "window.hpp"):
        path = HERE / "native" / name
        key = path.relative_to(ROOT).as_posix()
        previous = inputs.get(key)
        n.stage(inputs, path, src / name)
        require(previous is None or previous == inputs[key], f"shared game source changed: {name}")
    folder = HERE / "native" if source else ROOT / "tests/library/resources/project"
    for suffix in (".hpp", ".cpp"):
        name = ("decode" if source else "io") + suffix
        n.stage(inputs, folder / name, src / name)


def prefixes(sdk, source):
    return [sdk / name for name in (("preview",) if source else DIRECT)]


def mode(source):
    return "-DNOVA_COUNTER_SOURCE=" + ("ON" if source else "OFF")


def display(run, sdk, source):
    work = run.work
    roots = prefixes(sdk, source)
    src, build = work / "project", work / "build"
    n.direct.configure(run, "display", src, build, roots, "-DNOVA_SHIPPING=ON", mode(source))
    units, commands = gfx.compile_checked(run, "display", build, src, *(p / "include" for p in roots))
    header = roots[-1] / (HEADER if source else "include/nova/direct.hpp")
    require(units.keys() == set(src.glob("*.cpp")) and header in units[src / "display.cpp"],
            "display does not consume the installed public header")
    require(all(("NOVA_PACK_ONLY" in row["command"]) != source for row in commands), "wrong display profile")
    image = build / DISPLAY
    required = {"user32.dll", "kernel32.dll"}
    required.update({PREVIEW.lower()} if source else {"d3d12.dll", "dxgi.dll"})
    info, symbols, link = binary(run, "display", image, required)
    exports = n.exports(run, "display", image, SOURCE_EXPORTS if source else BASE_EXPORTS)
    require(("novadirectpreview.lib" in link) == source and ("nova_direct.lib" in link) != source,
            "mixed development and delivery link inputs")
    for root in roots:
        name = "NovaDirectPreview.lib" if source else f"nova_{root.name}.lib"
        require(embed.normalized(str(root / "lib" / name)) in link, f"missing relocated archive: {name}")
    require(("Draw@preview@nova" in symbols) == source and ("Draw@direct@nova" in symbols) != source,
            "wrong display entry point")
    require(("decode.cpp.obj" in symbols) == source and ("io.cpp.obj" in symbols) != source,
            "wrong texture input path")
    return dict(**info, exports=exports, project=inventory(src), includes=digest(work / "display-includes.json"),
                compile=digest(build / "compile_commands.json"))


def deploy(out, label):
    work = out / label
    images = [work / "build" / DISPLAY, *(out / name for name in COMMON)]
    if label == "source":
        images.append(out / "direct/sdk/preview/bin" / PREVIEW)
    app = work / "app"
    app.mkdir()
    for image in images:
        shutil.copyfile(image, app / image.name)
    files = inventory(app)
    require(files == {image.name: digest(image) for image in images}, "display deployment drift")
    return files


def build(out, vs_root=None, dxc=None, ui_root=None):
    out = out.resolve()
    require(not out.exists() and not out.is_relative_to(ROOT), "use a new directory outside the checkout")
    require(ui_root is None or not out.is_relative_to(ui_root.resolve()), "keep the frozen UI read-only")
    out.mkdir(parents=True)
    provider = out / "direct"
    report = renderer(provider, vs_root, dxc)
    inputs = dict(report["inputs"])
    sdk = provider / "sdk"
    expected = {**report["direct"]["files"], **{"preview/" + k: v for k, v in report["preview"]["files"].items()}}
    ui = n.ui_sdk(out / "ui", vs_root, ui_root, inputs)
    n.effects.install(out / "effects", vs_root, consumers=False)
    inputs.update(gfx.read(out / "effects/inputs.json"))
    glyphs = n.glyphs(out / "glyphs", vs_root, inputs)
    clients = {}
    for label in ("source", "pack"):
        work = out / label
        stage_project(work / "project", inputs, label == "source")
        shutil.copyfile(provider / "records.cmake", work / "records.cmake")
        client = display(embed.Run(work, vs_root=vs_root), sdk, label == "source")
        clients[label] = dict(**client, app=deploy(out, label))
    require(clients["source"]["dll"] != clients["pack"]["dll"], "identical display binaries")
    for name in COMMON:
        image = Path(name).name
        require(clients["source"]["app"][image] == clients["pack"]["app"][image] == digest(out / name),
                f"shared DLL changed: {image}")
    require(inventory(sdk) == expected, "display changed an installed package")
    for name, sha in inputs.items():
        require(digest(ROOT / name) == sha, f"changed input: {name}")
    commands = {p.relative_to(out).as_posix(): digest(p) for p in sorted(out.glob("*/commands.jsonl"))}
    result = dict(task="RFFLOW-01-NATIVE", inputs=inputs, commands=commands, ui=ui, glyphs=glyphs,
                  effects=digest(out / "effects/report.json"), direct=report["direct"], preview=report["preview"],
                  renderer=digest(provider / "report.json"), **clients)
    write(out / "report.json", result)
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path)
    parser.add_argument("--dxc", type=Path)
    parser.add_argument("--ui-root", type=Path)
    args = parser.parse_args()
    result = build(**vars(args))
    print(json.dumps(dict(pin=digest(args.out / "report.json"), source=result["source"]["app"],
                          pack=result["pack"]["app"])))
