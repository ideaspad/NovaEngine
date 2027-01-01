"""Build RFFX-02 Windows x64 packages and the isolated NovaCompose host. No GPU launch."""
import argparse
import importlib.util
import json
from pathlib import Path
import re
import shutil
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
NATIVE = ROOT / "tests/refactor/native"
GLYPHS = ROOT / "engine/rendering/glyphs"
UI_PIN = "b1bb5974fa5b467154dc061f5130e4fa8be64007be9be545c1afe2ba8684993f"
HEADER = "include/nova/glyphs.h"
LIB = "lib/NovaGlyphs.lib"
DLL = "bin/NovaGlyphs.dll"
FILES = {HEADER, LIB, DLL, *("lib/cmake/NovaGlyphs/NovaGlyphs" + part + ".cmake" for part in
                             ("Config", "ConfigVersion", "Targets", "Targets-release"))}
HOST = {"NovaComposeOpen", "NovaComposeDraw", "NovaComposeClose"}


def module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    result = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(result)
    return result


sys.path.insert(0, str(NATIVE))
try:
    direct = module("direct", NATIVE / "run.py")
finally:
    sys.path.pop(0)
effects = module("effects", HERE.parent / "install.py")
gfx = direct.gfx
embed = gfx.embed
require, digest, inventory, write = gfx.require, gfx.digest, gfx.inventory, gfx.write


def stage(inputs, src, dst):
    require(src.resolve(strict=True) == src, f"redirected input: {src}")
    pin = digest(src)
    inputs[src.relative_to(ROOT).as_posix()] = pin
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(src, dst)
    require(digest(dst) == pin, f"source changed: {src}")


def exports(run, label, image, expected):
    table = run(label + "-exports", "dumpbin", "/exports", image)
    names = re.findall(r"^\s*\d+\s+[\da-f]+\s+[\da-f]+\s+(\S+)", table, re.I | re.M)
    require(len(names) == len(expected) and set(names) == expected, f"unexpected {label} exports: {names}")
    return sorted(names)


def imports(run, label, image, required):
    text = run(label + "-imports", "dumpbin", "/imports", image)
    names = set(re.findall(r"^[ \t]*([^\s]+\.dll)[ \t]*\r?$", text.lower(), re.M))
    crt = r"(?:vcruntime140(?:_1)?|api-ms-win-crt-[a-z0-9-]+)\.dll"
    require({n for n in names if not re.fullmatch(crt, n)} == required, f"unexpected {label} imports: {names}")
    return text, sorted(names)


SMOKE_PROJECT = """cmake_minimum_required(VERSION 3.23)
project(GlyphConsumer LANGUAGES C CXX)
set(CMAKE_C_STANDARD_LIBRARIES "kernel32.lib")
find_package(NovaGlyphs 1.0.0 EXACT CONFIG REQUIRED)
find_package(NovaGlyphs CONFIG REQUIRED)
foreach(prop INTERFACE_LINK_LIBRARIES INTERFACE_COMPILE_DEFINITIONS INTERFACE_COMPILE_OPTIONS
             INTERFACE_LINK_OPTIONS INTERFACE_COMPILE_FEATURES)
    get_target_property(value Nova::Glyphs ${prop})
    if(value)
        message(FATAL_ERROR "Unexpected ${prop}: ${value}")
    endif()
endforeach()
add_library(headers OBJECT only.c only.cpp)
add_executable(glyphs probe.c)
foreach(target headers glyphs)
    target_compile_options(${target} PRIVATE /W4 /WX /utf-8)
    target_link_libraries(${target} PRIVATE Nova::Glyphs)
endforeach()
target_compile_features(headers PRIVATE c_std_11 cxx_std_20)
target_compile_features(glyphs PRIVATE c_std_11)
target_link_options(glyphs PRIVATE /MAP:glyphs.map)
add_custom_command(TARGET glyphs POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different
    "$<TARGET_FILE:Nova::Glyphs>" "$<TARGET_FILE_DIR:glyphs>" VERBATIM)
"""

SMOKE = r'''#include <nova/glyphs.h>

#include <stdio.h>

int main(void) {
    const NovaGlyphRequest request = {{"\xe4\xb8\xad\x41", 4}, {"Segoe UI", 8}, {"zh-CN", 5}, 20.0f, 400, 64, 40};
    NovaGlyphMetrics metrics = {0};
    uint8_t alpha[64 * 40] = {0};
    if (NovaGlyphRasterize(NOVA_GLYPH_ABI + 1, NULL, 0, NULL, 0, NULL, 0) != NOVA_GLYPH_VERSION ||
        NovaGlyphRasterize(NOVA_GLYPH_ABI, NULL, 0, NULL, 0, NULL, 0) != NOVA_GLYPH_OK ||
        NovaGlyphRasterize(NOVA_GLYPH_ABI, &request, 1, alpha, sizeof(alpha), &metrics, 1) != NOVA_GLYPH_OK) {
        return 1;
    }
    unsigned covered = 0;
    for (unsigned i = 0; i < sizeof(alpha); ++i) {
        if (alpha[i]) {
            ++covered;
        }
    }
    printf("{\"covered\":%u,\"fallbacks\":%u}\n", covered, metrics.fallbacks);
    return covered && metrics.width > 0 && metrics.baseline > 0 ? 0 : 2;
}
'''


def probe(run, sdk, label):
    app, build = run.work / "consumer", run.work / label
    run(label + "-configure", "cmake", "-S", app, "-B", build, *gfx.lifetime.OPTIONS, *gfx.lifetime.search_paths(sdk))
    units, _ = gfx.lifetime.compile_checked(run, label, build, app, sdk / "include")
    require(set(units) == {app / f for f in ("only.c", "only.cpp", "probe.c")}
            and all(sdk / HEADER in row for row in units.values()), "glyph header isolation")
    link = run(label + "-link", "ninja", "-C", build, "-t", "commands", "glyphs")
    require(embed.normalized(str(sdk / LIB)) in embed.normalized(link), "missing relocated glyph import library")
    require(digest(build / "NovaGlyphs.dll") == digest(sdk / DLL), "relocated glyph DLL mismatch")
    exe = build / "glyphs.exe"
    _, names = imports(run, label, exe, {"kernel32.dll", "novaglyphs.dll"})
    return dict(exe=digest(exe), imports=names, result=json.loads(run(label, exe)), map=digest(build / "glyphs.map"))


def glyphs(work, vs_root, inputs):
    work.mkdir()
    run = embed.Run(work, vs_root=vs_root)
    provider = work / "producer"
    src, build, prefix, sdk = provider / "src", provider / "build", work / "first install", work / "sdk"
    for name in ("CMakeLists.txt", "NovaGlyphsConfig.cmake.in", "public/nova/glyphs.h", "src/win32.cpp"):
        stage(inputs, GLYPHS / name, src / name)
    run("configure", "cmake", "-S", src, "-B", build, *gfx.lifetime.OPTIONS, "-DCMAKE_SHARED_LINKER_FLAGS=/MAP")
    units, _ = gfx.lifetime.compile_checked(run, "glyphs", build, src)
    require(set(units) == {src / "src/win32.cpp"}, "unexpected glyph implementation")
    binary_map = build / "NovaGlyphs.map"
    symbols = binary_map.read_text(encoding="utf-8", errors="replace")
    require("NovaGlyphRasterize" in symbols and "__imp_DWriteCreateFactory" in symbols,
            "missing glyph implementation or DirectWrite factory")
    link = run("glyphs-link", "ninja", "-C", build, "-t", "commands", "nova_glyphs").strip().splitlines()[-1]
    libs = set(re.findall(r'([\w.-]+\.lib)(?=["\s]|$)', link.lower()))
    require(libs == {"kernel32.lib", "dwrite.lib", "novaglyphs.lib"} and "/implib:novaglyphs.lib" in link.lower(),
            "unexpected glyph link inputs")
    run("install", "cmake", "--install", build, "--prefix", prefix)
    files = inventory(prefix)
    require(files.keys() == FILES and files[HEADER] == digest(src / "public/nova/glyphs.h"), "wrong glyph package")
    provider.rename(work / "retired")
    prefix.rename(sdk)
    names = exports(run, "glyphs", sdk / DLL, {"NovaGlyphRasterize", "NovaGlyphRasterizeLayout"})
    _, deps = imports(run, "glyphs", sdk / DLL, {"kernel32.dll", "dwrite.dll"})
    consumer = work / "consumer"
    consumer.mkdir()
    (consumer / "CMakeLists.txt").write_text(SMOKE_PROJECT, encoding="utf-8")
    (consumer / "probe.c").write_text(SMOKE, encoding="utf-8")
    for language in ("c", "cpp"):
        (consumer / f"only.{language}").write_text("#include <nova/glyphs.h>\n", encoding="utf-8")
    smoke = probe(run, sdk, "smoke")
    require(inventory(sdk) == files, "glyph SDK changed during relocation or consumption")
    return dict(files=files, exports=names, imports=deps, smoke=smoke, map=digest(work / "retired/build/NovaGlyphs.map"))


def ui_sdk(work, vs_root, ui_root, inputs):
    if ui_root is None:
        ui = module("layout", ROOT / "tests/refactor/ui/install.py")
        installed = ui.install(work, vs_root, smoke_only=True)
        inputs.update(installed["inputs"])
        return dict(mode="source", report=digest(work / "install.json"))
    # While the next UI service is being built, replay only the accepted
    # RFUI-01 binary. The caller chooses a root, never an arbitrary DLL.
    root = ui_root.resolve(strict=True)
    require(digest(root / "summary.json") == UI_PIN, "unrecognized RFUI-01 summary")
    summary = gfx.read(root / "summary.json")["native"]
    manifest = root / "native/install.json"
    require(digest(manifest) == summary["install"], "unrecognized RFUI-01 install")
    expected = gfx.read(manifest)["variants"]["full"]["files"]
    require(expected["bin/NovaUiBinding.dll"] == summary["bridge"], "UI bridge mismatch")
    src = root / "native/sdk"
    require(inventory(src) == expected, "UI SDK does not match its manifest")
    shutil.copytree(src, work / "sdk")
    require(inventory(work / "sdk") == expected, "copied UI SDK mismatch")
    return dict(mode="RFUI-01", summary=UI_PIN, report=summary["install"], bridge=summary["bridge"])


def renderer(run, dxc, inputs):
    work = run.work
    source, prefix, sdk = (work / name for name in ("source", "provider", "sdk"))
    gfx.stage_provider(source)
    # Only World value headers are used by Direct. Do not build a World store.
    for area in ("cmake/library", "engine/library", "engine/asset/library", "engine/scene/library/public"):
        shutil.copytree(ROOT / area, source / area, dirs_exist_ok=True)
    for name in ("cmake/NovaMsvcIncludes.cmake", "engine/asset/private/sha256.hpp",
                 "engine/bridges/resources/resource_service.cpp"):
        stage(inputs, ROOT / name, source / name)
    inputs.update(inventory(source))
    compiler = dxc or shutil.which("dxc.exe", path=run.env["PATH"])
    require(compiler, "provide --dxc for the Windows SDK x64 compiler")
    compiler = Path(compiler).resolve(strict=True)
    run("dxc", compiler, "--version")
    (work / "records.cmake").write_text(
        'string(APPEND CMAKE_CXX_COMPILE_OBJECT " /sourceDependencies <OBJECT>.json")\n', encoding="utf-8")
    runtime, resources = prefix / "runtime", prefix / "resources"
    for name, path, roots, flags in (
            ("runtime", "cmake/library", (), ()),
            ("resources", "engine/asset/library", (runtime,),
             ("-DNOVA_RESOURCES_WORLD=OFF", "-DNOVA_RESOURCES_SHIPPING_STRIP=ON")),
            ("direct", "engine/library/direct", (runtime, resources),
             (f"-DNOVA_DXC={compiler.as_posix()}", f"-DPython3_EXECUTABLE={Path(sys.executable).as_posix()}"))):
        build = work / "build" / name
        direct.configure(run, name, source / path, build, roots, *flags)
        gfx.compile_checked(run, name, build, source, *(p / "include" for p in roots))
        run(name + "-install", "cmake", "--install", build, "--prefix", prefix / name)
    files = inventory(prefix)
    require({p for p in files if p.endswith(".lib")} ==
            {f"{p}/lib/nova_{p}.lib" for p in ("runtime", "resources", "direct")}, "unexpected service")
    prefix.rename(sdk)
    source.rename(work / "retired-source")
    (work / "build").rename(work / "retired-build")
    require(inventory(sdk) == files, "Direct relocation drift")
    return dict(files=files, dxc=digest(compiler))


def host(run, inputs):
    work = run.work
    src, build = work / "host", work / "build-host"
    for base, names in ((HERE / "gpu", ("host.cpp", "host.h", "CMakeLists.txt")),
                        (ROOT / "tests/library/resources/project", ("io.hpp", "io.cpp")),
                        (ROOT / "tests/refactor/session/windows", ("hidden_window.hpp", "hidden_window.cpp"))):
        for name in names:
            stage(inputs, base / name, src / name)
    roots = [work / "sdk" / p for p in ("runtime", "resources", "direct")]
    direct.configure(run, "host", src, build, roots, "-DNOVA_SHIPPING=ON")
    units, _ = gfx.compile_checked(run, "host", build, src, *(p / "include" for p in roots))
    require(set(units) == set(src.glob("*.cpp")) and roots[2] / "include/nova/direct.hpp" in units[src / "host.cpp"],
            "host must use the installed Direct SDK")
    link = run("host-link", "ninja", "-C", build, "-t", "commands", "NovaCompose").strip().splitlines()[-1]
    for root in roots:
        require(embed.normalized(str(root / "lib" / f"nova_{root.name}.lib")) in embed.normalized(link),
                f"not linked from the relocated {root.name} archive")
    image = build / "NovaCompose.dll"
    names = exports(run, "host", image, HOST)
    required = {"kernel32.dll", "user32.dll", "d3d12.dll", "dxgi.dll"}
    link_map = build / "NovaCompose.map"
    symbols = link_map.read_text(encoding="utf-8", errors="replace")
    # Runtime's mailbox guard uses a mutex. Verify its actual imports instead
    # of granting blanket access to a C++ library in the composed host.
    mutex = re.findall(r"\s__imp_(\S+)\s+\w+\s+msvcprt:MSVCP140\.dll", symbols, re.I)
    if mutex:
        require(set(mutex) <= {"_Mtx_lock", "_Mtx_unlock", "?_Throw_Cpp_error@std@@YAXH@Z"},
                f"unexpected C++ runtime symbols: {mutex}")
        required.add("msvcp140.dll")
    table, deps = imports(run, "host", image, required)
    errors = direct.audit(link, symbols, table)
    require(not errors, f"unexpected host dependency: {errors}")
    for name in ("Draw@direct@nova", "ResourceService@resources@nova", "CreateRuntime@nova",
                 "__imp_D3D12CreateDevice", "__imp_CreateDXGIFactory2"):
        require(name in symbols, f"missing host implementation: {name}")
    return dict(dll=digest(image), exports=names, imports=deps, mutex=mutex, map=digest(link_map))


def build(out, vs_root, dxc=None, ui_root=None):
    out = out.resolve()
    require(not out.exists() and not out.is_relative_to(ROOT), "use a new directory outside the project")
    require(ui_root is None or not out.is_relative_to(ui_root.resolve()), "keep the upstream UI install read-only")
    out.mkdir(parents=True)
    tools = [Path(__file__).resolve(), Path(direct.__file__), NATIVE / "link_audit.py", direct.DRIVER,
             gfx.HELPER, Path(gfx.lifetime.__file__), Path(embed.__file__)]
    inputs = {p.relative_to(ROOT).as_posix(): digest(p) for p in tools}
    ui = ui_sdk(out / "ui", vs_root, ui_root, inputs)
    effects.install(out / "effects", vs_root, consumers=False)
    inputs.update(gfx.read(out / "effects/inputs.json"))
    text = glyphs(out / "glyphs", vs_root, inputs)
    work = out / "direct"
    work.mkdir()
    run = embed.Run(work, vs_root=vs_root)
    sdk = renderer(run, dxc, inputs)
    gpu = host(run, inputs)
    require(inventory(work / "sdk") == sdk["files"], "host changed render SDK")
    for name, pin in inputs.items():
        require(digest(ROOT / name) == pin, f"changed input {name}")
    binaries = out / "bin"
    binaries.mkdir()
    app = {}
    for image in (out / "ui/sdk/bin/NovaUiBinding.dll", out / "effects/sdk/bin/NovaEffects.dll",
                  out / "glyphs/sdk" / DLL, work / "build-host/NovaCompose.dll"):
        app[image.name] = digest(image)
        shutil.copyfile(image, binaries / image.name)
    require(inventory(binaries) == app, "deployment drift")
    commands = {p.relative_to(out).as_posix(): digest(p) for p in sorted(out.glob("*/commands.jsonl"))}
    report = dict(task="RFFX-02-INSTALL", bin=app, inputs=inputs, commands=commands, ui=ui,
                  effects=digest(out / "effects/report.json"), glyphs=text, direct=sdk, host=gpu)
    write(out / "report.json", report)
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path)
    parser.add_argument("--dxc", type=Path)
    parser.add_argument("--ui-root", type=Path, help="verify and relocate the signed-off RFUI-01 installation")
    args = parser.parse_args()
    report = build(**vars(args))
    print(json.dumps(dict(pin=digest(args.out / "report.json"), bin=report["bin"])))
