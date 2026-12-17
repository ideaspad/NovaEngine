"""Single-source Emscripten build. No writes to the engine or upstream checkouts."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BASE = Path("C:/AA/.temp/NovaEngine")
WORK = BASE / "M0-WEBGL-COMBINED"
TC = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT", BASE / "TASK-008-03/toolchain"))
EM = TC / "emsdk/install/emscripten"
DAS = BASE / "deps/dascript-886801f9"
RML = BASE / "deps/rmlui-58c75153"
LOCK = {DAS: "886801f9d006a878deb83de86f73f02545459338", RML: "58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad"}
NODE = Path("C:/nvm4w/nodejs/node.exe")
GEN = BASE / "TASK-001-01/run-20261215/standalone_gen"
CHROME = Path("C:/Program Files/Google/Chrome/Application/chrome.exe")


def sha(data):
    return hashlib.sha256(data).hexdigest()


def hashes(folder):
    return {p.relative_to(folder).as_posix(): sha(p.read_bytes())
            for p in sorted(folder.rglob("*")) if p.is_file()}


def write(path, value):
    path.write_text(json.dumps(value, indent=2, ensure_ascii=False), encoding="utf8")


def check(ok, reason):
    if not ok:
        raise RuntimeError(reason)


def environment():
    check(TC.drive.lower() == "c:", TC)
    paths = [p for p in os.get_exec_path() if p and not p.strip(' "').lower().startswith("f:")]
    os.environ.update(PATH=os.pathsep.join(map(str, [TC / "w64devkit/bin", EM, TC, *paths])),
                      EM_CONFIG=str(TC / "emsdk/.emscripten"), NOVA_TOOLCHAIN_ROOT=str(TC),
                      PYTHONDONTWRITEBYTECODE="1", EMCC_CORES="4", BINARYEN_CORES="4")
    temp = WORK / "temp"
    temp.mkdir(parents=True, exist_ok=True)
    os.environ.update(TEMP=str(temp), TMP=str(temp), TMPDIR=str(temp))
    cache = WORK / "cache"
    if not cache.exists():
        shutil.copytree(EM / "cache", cache)
    os.environ["EM_CACHE"] = str(cache)
    for folder, commit in LOCK.items():
        def git(*args):
            return subprocess.check_output(["git", "-C", folder, *args], text=True).strip()
        check(git("rev-parse", "HEAD") == commit and git("status", "--porcelain") == "", folder)


def run(folder, name, *args):
    folder.mkdir(exist_ok=True, parents=True)
    argv = [p.as_posix() if isinstance(p, Path) else str(p) for p in args]
    log = folder / (name + ".log")
    print(name, flush=True)
    with log.open("wb") as f:
        result = subprocess.run(argv, cwd=folder, stdout=f, stderr=subprocess.STDOUT, shell=False)
    with (folder / "commands.jsonl").open("a", encoding="utf8") as f:
        print(json.dumps(dict(argv=argv, log=log.name, exit=result.returncode)), file=f)
    check(result.returncode == 0, f"{log}\n{log.read_text(errors='replace')[-2000:]}")


def dependencies(only=None):
    for name, targets in [("restore", ["nova_das_full", "nova_das_isolated_oz", "nova_restore_writer"]),
                          ("ui", ["rmlui_core"]), ("script", ["nova_das_nano"])]:
        if only and name not in only:
            continue
        folder = WORK / ("joined-" + name if name != "restore" else name)
        run(folder, "configure", "cmake", "-G", "Ninja", "-S", HERE.parent / name, "-B", folder,
            f"-DCMAKE_MAKE_PROGRAM={TC.as_posix()}/ninja.exe", "-DCMAKE_BUILD_TYPE=Release",
            f"-DCMAKE_TOOLCHAIN_FILE={EM.as_posix()}/cmake/Modules/Platform/Emscripten.cmake",
            f"-DRMLUI_SOURCE_DIR={RML.as_posix()}", f"-DDASCRIPT_DIR={DAS.as_posix()}")
        run(folder, "vendor", TC / "ninja.exe", "-j6", *targets)


if __name__ == "__main__":
    environment()
    dependencies()

MATRIX = [f"C{script}{ui}" for script in range(5) for ui in range(2)]
R = WORK / "restore"
S = WORK / "joined-script"
U = WORK / "joined-ui"
SCRIPT = HERE.parent / "script"
RESTORE = HERE.parent / "restore"
UI = HERE.parent / "ui"
FOUNDATION = ROOT / "engine/foundation"
EMXX = [sys.executable, "-B", EM / "em++.py"]
OBJS = WORK / "objects"
DAS_ABI = ["-msimd128", "-mnontrapping-fptoint", "-DDAS_NO_ASSERTIONS=1",
           "-DSIZE_OF_VOID_P=4", "-D_EMSCRIPTEN_VER=1"]
DAS_FLAGS = [*DAS_ABI, "-DDAS_ENABLE_EXCEPTIONS=1", "-DDAS_ENABLE_DYN_INCLUDES=1",
             "-fwasm-exceptions", "-I", DAS / "include", "-I", DAS / "3rdparty/fmt/include",
             "-I", DAS / "3rdparty/uriparser/include", "-I", R / "das_gen/include"]
RML_FLAGS = ["-DRMLUI_CUSTOM_RTTI", "-DRMLUI_NO_THIRDPARTY_CONTAINERS", "-DRMLUI_STATIC_LIB",
             "-I", RML / "Include", "-fno-exceptions"]
NANO_FLAGS = [*DAS_ABI, "-fno-exceptions", "-I", GEN, "-I", SCRIPT,
              "-I", DAS / "nano/include", "-I", DAS / "include"]


def objects():
    check(hashes(GEN) == {
        "host_a_nano.das.cpp": "386e5dd0274f6eb0062d800c16f5b9cd130b84bf7ea814b7a68ad0ad0e6ceacd",
        "host_a_nano.das.h": "65c645b084b395b7bda9df758310c28539c2759e6d8cb6820d25e525ddfaf562"
    }, "unexpected static AOT inputs")
    inputs = {
        "foundation": (FOUNDATION / "nova_foundation.cpp", ["-fno-exceptions"]),
        "graphics": (HERE / "graphics.cpp", ["-fno-exceptions", "-I", FOUNDATION]),
        "control": (HERE / "control.cpp", ["-fno-exceptions"]),
        "ui": (HERE / "ui.cpp", RML_FLAGS), "font": (UI / "rml_font_bridge.cpp", RML_FLAGS),
        "source": (HERE / "interpreter.cpp", [*DAS_FLAGS, "-DDAS_FUSION=2"]),
        "full": (RESTORE / "restore_reader.cpp", [*DAS_FLAGS, "-DDAS_FUSION=2", "-DNOVA_RESTORE_FULL_SHELL=1"]),
        "isolated": (RESTORE / "restore_reader.cpp", [*DAS_FLAGS, "-DDAS_FUSION=0"]),
        "nano": (SCRIPT / "standalone_bridge.cpp", NANO_FLAGS),
        "aot": (GEN / "host_a_nano.das.cpp", [*NANO_FLAGS, "-w", "-fno-strict-aliasing", "-fwrapv"]),
    }
    for name, (src, flags) in inputs.items():
        run(OBJS, name, *EMXX, "-Oz", "-DNDEBUG", "-fno-rtti",
            "-std=c++17" if name in ("source", "full", "isolated", "nano", "aot") else "-std=c++20",
            *(["-Wall", "-Wextra", "-Werror"] if src.parent == HERE and name != "source" else []),
            *flags, "-c", src, "-o", name + ".o")


def link(out, key):
    site = out / "shell"
    site.mkdir(parents=True, exist_ok=True)
    script = int(key[1])
    exports = ["malloc", "free", "boot", "active_bytes", "scene", "batch", "release_graphics",
               "nova_step", "nova_reset", "nova_read", "nova_event_count", "nova_shutdown"]
    parts = ["graphics", "foundation", ["control", "source", "nano", "full", "isolated"][script]]
    libraries = []
    if key.endswith("1"):
        parts.extend(["ui", "font"])
        exports.extend(["ui_init", "ui_open", "ui_click", "ui_render", "ui_close"])
        libraries.append(U / "librmlui.a")
    if script in (1, 3):
        libraries.extend([R / "libnova_das_full.a", R / "libnova_das_uriparser.a"])
    if script == 4:
        libraries.append(R / "libnova_das_isolated_oz.a")
    if script == 1:
        exports.append("source_load")
    if script == 2:
        parts.append("aot")
        libraries.append(S / "libnova_das_nano.a")
        exports.append("nova_select_program")
    if script in (3, 4):
        exports.extend(["nova_restore_load", "nova_compiler_entry_count", "nova_source_read_count"])
    run(out / "links", key, *EMXX, *(OBJS / (p + ".o") for p in parts), *libraries, "-Oz",
        *(["-fwasm-exceptions"] if script in (1, 3, 4) else []),
        "-sMODULARIZE=1", "-sEXPORT_NAME=Nova", "-sENVIRONMENT=web", "-sALLOW_MEMORY_GROWTH=1",
        "-sINITIAL_MEMORY=33554432", "-sSTACK_SIZE=2097152", "-sMIN_WEBGL_VERSION=2", "-sMAX_WEBGL_VERSION=2",
        "-sEXPORTED_FUNCTIONS=" + ",".join("_" + item for item in exports),
        "-Wl,--gc-sections", f"-Wl,-Map,{key}.map",
        "-o", site / (key + ".js"))


def matrix(out):
    for key in MATRIX:
        link(out, key)
    run(out / "links", "serialize", NODE, RESTORE / "wasm_restore_runner.cjs", "write",
        R / "nova_restore_writer.js", R / "nova_restore_writer.wasm", out / "shell/A.nvprog", out / "altered.nvprog")

