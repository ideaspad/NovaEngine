"""RFFX-03. Build plain and timestamped Windows hosts without launching either."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import sys


HERE = Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("compose_native", HERE.parent / "compose/native.py")
n = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(n)
ROOT, gfx, embed = n.ROOT, n.gfx, n.embed
digest, require, inventory, write = n.digest, n.require, n.inventory, n.write
HOST_EXPORTS = n.HOST | {"NovaComposePoll"}
LEGACY_EXPORTS = {"NovaLegacy" + op for op in ("Create", "Read", "Step", "Destroy")}
TIMED = "nova_direct_timed"
CLOCK = ("PollClock@fx", "PollTimestamps@D3D12Device")
MACROS = {"NOVA_BACKEND_D3D12=1", "NOVA_GRAPHICS_DIRECT=1", "NOVA_RHI_ENABLE_TEST_HOOKS=0", "_HAS_EXCEPTIONS=0"}


def check_records(run, folder, roots):
    # A selected target may build only a subset of compile_commands.json.
    # Read the compiler's per-object reports, including transitive headers.
    reports = [gfx.read(p)["Data"] for p in folder.rglob("*.obj.json")]
    objects = [p for p in folder.rglob("*.obj") if any(part.endswith(".dir") for part in p.parts)]
    units = {Path(row["Source"]).resolve() for row in reports}
    require(units and len(objects) == len(reports) == len(units) and
            all(Path(str(obj) + ".json").is_file() for obj in objects), "incomplete object records")
    allowed = [*roots, folder, *(Path(p).resolve() for p in run.env["INCLUDE"].split(os.pathsep) if p)]
    includes = {Path(f).resolve() for row in reports for f in row["Includes"]}
    for path in units | includes:
        require(any(path.is_relative_to(r) for r in allowed), f"unexpected source or dependency: {path}")
    return units, includes


def legacy(run, inputs):
    work = run.work
    root, project, build = work / "mirror", work / "project", work / "build"
    for folder in ("engine/foundation", "engine/rendering/rhi", "engine/vfx"):
        for p in sorted((ROOT / folder).rglob("*")):
            rel = p.relative_to(ROOT)
            if p.suffix in (".cpp", ".hpp", ".inc", ".txt") and not {"library", "tests"}.intersection(rel.parts):
                n.stage(inputs, p, root / rel)
    for name in ("cmake/NovaFoundation.cmake", "cmake/NovaMsvcIncludes.cmake",
                 "engine/vfx/library/public/nova/effects.h"):
        n.stage(inputs, ROOT / name, root / name)
    for name in ("legacy.h", "legacy.cpp", "CMakeLists.txt"):
        n.stage(inputs, HERE / "legacy" / name, project / name)
    n.direct.configure(run, "legacy", project, build, (), f"-DNOVA_ROOT={root.as_posix()}")
    run("legacy-build", "cmake", "--build", build, "--target", "nova_fx_legacy", "--parallel", "2", "--verbose")
    units, includes = check_records(run, build, (root, project))
    cpu = build / "vfx/links_cpu.txt"
    require(set(cpu.read_text().split(";")) == {"nova_vfx_plan", "nova_foundation", "nova_rhi"}, "legacy graph")
    require(root / "engine/vfx/library/public/nova/effects.h" in includes, "missing public ABI types")
    commands = gfx.read(build / "compile_commands.json")
    require(not any("NOVA_EFFECTS_BUILD" in row["command"] for row in commands), "new clock enabled in legacy")
    require({p.name for p in units if p.is_relative_to(root / "engine/vfx")} ==
            {"emitter.cpp", "particle_buffer.cpp", "vfx_system.cpp", "vfx_cpu_runtime.cpp",
             "vfx_plan.cpp", "nef1_reader.cpp"}, "wrong CPU reference sources")
    image = build / "NovaFxLegacy.dll"
    symbols = build / "NovaFxLegacy.map"
    mapped = symbols.read_text(encoding="utf-8", errors="replace")
    require("nova_vfx_cpu:vfx_system.cpp.obj" in mapped and "PrepareFixedStep@VfxSystem" in mapped and
            "NovaEffects.dll" not in mapped, "legacy must link its own original CPU system")
    names = n.exports(run, "legacy", image, LEGACY_EXPORTS)
    _, deps = n.imports(run, "legacy", image, {"kernel32.dll"})
    return dict(dll=digest(image), exports=names, imports=deps, map=digest(symbols), graph=digest(cpu),
                units=len(units), compile=digest(build / "compile_commands.json"))


def switches(command, timed):
    required = MACROS | {f"NOVA_SHIPPING={int(not timed)}"}
    if timed:
        required.add("NOVA_FX_TIMED=1")
    defines = {d for d in re.findall(r"(?:^|\s)[-/]D([\w=]+)", command) if
               (d.startswith("NOVA_") and not d.startswith("NOVA_MSVC_DEPS_")) or d.startswith("_HAS_EXCEPTIONS")}
    require(defines == required, f"unexpected Direct definitions {defines}")
    require(all(flag in command for flag in ("/O2", "/DNDEBUG", "/GR-", "/EHs-c-", "/fp:precise", "-std:c++20")),
            "Direct must retain Release options")
    return sorted(defines)


def validate_library(run, source, roots, native, timed):
    work = run.work
    build = work / ("instrumented" if timed else "retired-build/direct")
    archive = build / "nova_direct_timed.lib" if timed else roots[2] / "lib/nova_direct.lib"
    label = "timed" if timed else "plain"
    target = TIMED if timed else "nova_direct"
    commands = build / "compile_commands.json"
    selected = [row for row in gfx.read(commands) if target + ".dir" in row["output"]]
    require(selected, "missing Direct commands")
    for item in selected:
        definitions = switches(item["command"], timed)
    if timed:
        require(not (build / "cmake_install.cmake").exists() and not (build / "nova_direct.lib").exists(),
                "private configuration must not install or build a second shipping library")
        units, includes = check_records(run, build, [source, native, *(r / "include" for r in roots[:2])])
        require(units == {Path(u["file"]).resolve() for u in selected} and native / "clock.cpp" in units and
                any(p.name == "d3d12_timestamps.inc" for p in includes), "missing timestamp implementation")
    symbols = run(label + "-archive", "dumpbin", "/linkermember:1", archive)
    require(all((sym in symbols) == timed for sym in CLOCK), f"wrong {label} clock symbols")
    return dict(archive=digest(archive), definitions=definitions, units=len(selected), compile=digest(commands),
                shaders=digest(build / "generated/quad_shaders.hpp"))


def timed_config(run, source, native, roots, dxc, folder, *, install=False, error=None):
    run(folder.name + "-configure", "cmake", "-S", source / "engine/library/direct", "-B", folder,
        *gfx.lifetime.OPTIONS, *gfx.lifetime.search_paths(*roots[:2]), f"-DNOVA_DXC={dxc.as_posix()}",
        f"-DPython3_EXECUTABLE={Path(sys.executable).as_posix()}", f"-DRFFX_NATIVE={native.as_posix()}",
        f"-DCMAKE_PROJECT_INCLUDE={(run.work / 'direct.cmake').as_posix()}",
        "-DCMAKE_SKIP_INSTALL_RULES=" + ("OFF" if install else "ON"), expected_error=error)


def host(run, native, roots, common, timed):
    label = "timed" if timed else "plain"
    work = run.work
    build = work / ("host-" + label)
    archive = work / "instrumented/nova_direct_timed.lib"
    options = (f"-DNOVA_TIMED_ARCHIVE={archive.as_posix()}", f"-DNOVA_DIRECT_INCLUDE={roots[2].as_posix()}/include")
    n.direct.configure(run, label, native, build, roots[:2] if timed else roots, "-DNOVA_SHIPPING=ON",
                       "-DNOVA_FX_TIMED=" + ("ON" if timed else "OFF"), *(options if timed else ()))
    units, commands = gfx.compile_checked(run, label, build, native, *(r / "include" for r in roots))
    require(set(units) == {native / name for name in ("host.cpp", "io.cpp", "hidden_window.cpp")} and
            roots[2] / "include/nova/direct.hpp" in units[native / "host.cpp"], "wrong host dependencies")
    require(all(f"NOVA_FX_TIMED={int(timed)}" in row["command"] for row in commands), "wrong host mode")
    image = build / "NovaCompose.dll"
    names = n.exports(run, label, image, HOST_EXPORTS)
    table, deps = n.imports(run, label, image, {"kernel32.dll", "user32.dll", "d3d12.dll", "dxgi.dll", "msvcp140.dll"})
    link = run(label + "-link", "ninja", "-C", build, "-t", "commands", "NovaCompose").strip().splitlines()[-1]
    link_map = build / "NovaCompose.map"
    symbols = link_map.read_text(encoding="utf-8", errors="replace")
    errors = n.direct.audit(link, symbols, table)
    require(not errors, f"unexpected host service: {errors}")
    require(all((name in symbols) == timed for name in CLOCK), "timestamp symbols in wrong profile")
    require("Draw@direct@nova" in symbols and "__imp_D3D12CreateDevice" in symbols, "missing Direct")
    plain = roots[2] / "lib/nova_direct.lib"
    for path, expected in ((archive, timed), (plain, not timed)):
        require((embed.normalized(str(path)) in embed.normalized(link)) == expected, "cross-linked Direct archive")
    out = work.parent / label / "bin"
    out.mkdir(parents=True)
    for file in (*common, image):
        shutil.copyfile(file, out / file.name)
    files = inventory(out)
    require(files == {file.name: digest(file) for file in (*common, image)}, "deployment drift")
    return dict(bin=files, exports=names, imports=deps, map=digest(link_map), compile=digest(build / "compile_commands.json"))


def build(out, vs_root, dxc=None, ui_root=None):
    out = out.resolve()
    require(not out.exists() and not out.is_relative_to(ROOT), "use a new external output")
    require(ui_root is None or not out.is_relative_to(ui_root.resolve()), "keep the frozen UI read-only")
    out.mkdir(parents=True)
    tools = (Path(__file__).resolve(), Path(n.__file__), Path(n.direct.__file__), n.NATIVE / "link_audit.py",
             n.direct.DRIVER, gfx.HELPER, Path(gfx.lifetime.__file__), Path(embed.__file__))
    inputs = {p.relative_to(ROOT).as_posix(): digest(p) for p in tools}
    work = out / "direct"
    work.mkdir()
    run = embed.Run(work, vs_root=vs_root)
    compiler = dxc or shutil.which("dxc.exe", path=run.env["PATH"])
    require(compiler, "supply a Windows SDK --dxc")
    compiler = Path(compiler).resolve(strict=True)
    sdk = n.renderer(run, compiler, inputs)
    roots = [work / "sdk" / p for p in ("runtime", "resources", "direct")]
    source = work / "retired-source"
    native = work / "native"
    for folder, names in ((HERE / "native", ("CMakeLists.txt", "host.cpp", "host.h", "clock.cpp", "clock.hpp")),
                          (ROOT / "tests/library/resources/project", ("io.cpp", "io.hpp")),
                          (ROOT / "tests/refactor/session/windows", ("hidden_window.cpp", "hidden_window.hpp"))):
        for name in names:
            n.stage(inputs, folder / name, native / name)
    n.stage(inputs, HERE / "direct.cmake", work / "direct.cmake")
    timed_config(run, source, native, roots, compiler, work / "instrumented")
    run("instrumented-build", "cmake", "--build", work / "instrumented", "--target", TIMED,
        "--parallel", "2", "--verbose")
    libraries = {key: validate_library(run, source, roots, native, key == "timed") for key in ("plain", "timed")}
    require(libraries["plain"]["shaders"] == libraries["timed"]["shaders"] and
            libraries["plain"]["units"] + 1 == libraries["timed"]["units"], "unexpected renderer difference")

    old = out / "legacy"
    old.mkdir()
    shutil.copyfile(work / "records.cmake", old / "records.cmake")
    baseline = legacy(embed.Run(old, vs_root=vs_root), inputs)
    ui = n.ui_sdk(out / "ui", vs_root, ui_root, inputs)
    n.effects.install(out / "effects", vs_root, consumers=False)
    inputs.update(gfx.read(out / "effects/inputs.json"))
    text = n.glyphs(out / "glyphs", vs_root, inputs)
    common = [out / path for path in ("ui/sdk/bin/NovaUiBinding.dll", "effects/sdk/bin/NovaEffects.dll",
                                      "glyphs/sdk/bin/NovaGlyphs.dll", "legacy/build/NovaFxLegacy.dll")]
    plain = host(run, native, roots, common, False)
    timed = host(run, native, roots, common, True)
    require(plain["bin"]["NovaCompose.dll"] != timed["bin"]["NovaCompose.dll"], "identical host profiles")
    require(inventory(work / "sdk") == sdk["files"], "official Direct SDK changed")
    for name, pin in inputs.items():
        require(digest(ROOT / name) == pin, f"source changed: {name}")
    commands = {p.relative_to(out).as_posix(): digest(p) for p in sorted(out.glob("*/commands.jsonl"))}
    report = dict(task="RFFX-03-INSTALL", inputs=inputs, commands=commands, ui=ui, glyphs=text, legacy=baseline,
                  effects=digest(out / "effects/report.json"), sdk=sdk, libraries=libraries, plain=plain, timed=timed)
    write(out / "report.json", report)
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path)
    parser.add_argument("--dxc", type=Path)
    parser.add_argument("--ui-root", type=Path)
    args = parser.parse_args()
    result = build(**vars(args))
    print(json.dumps(dict(pin=digest(args.out / "report.json"), libraries=result["libraries"])))
