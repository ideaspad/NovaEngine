"""Isolated Emscripten WASM acceptance for engine/asset/ (RFC-0012 G05 / ADR-0021)."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti".split()
TARGETS = ("nova_asset_tests", "nova_asset_purity_probe")
CORE_HEADERS = ("asset.hpp", "asset_manager.hpp", "bundle.hpp", "presentation_catalog.hpp")
GPU_BRIDGE_HEADERS = ("texture_hydrator.hpp", "hydration.hpp")

VERSION_TIMEOUT_SEC = 30
COMPILE_TIMEOUT_SEC = 180
BUILD_TIMEOUT_SEC = 240
RUN_TIMEOUT_SEC = 120

FORBIDDEN_STL_SRC_RE = re.compile(
    r"\bstd::(?!(?:"
    r"atomic(?:_flag)?|memory_order_\w+|move|forward|swap|thread|this_thread|mutex|numeric_limits|"
    r"is_(?:trivially_copyable|standard_layout|copy_constructible|copy_assignable|"
    r"move_constructible|move_assignable|trivially_destructible|same|unsigned|signed|"
    r"integral|enum|aggregate|empty|polymorphic)_v|"
    r"underlying_type_t|enable_if_t|remove_cv_t|remove_reference_t|decay_t"
    r")\b)|"
    r"#\s*include\s*[<\"](?:"
    r"vector|map|unordered_map|set|unordered_set|array|string|string_view|memory|memory_resource|"
    r"algorithm|span|list|deque|forward_list|queue|stack|functional|optional|variant|tuple|any|"
    r"bitset|iostream|fstream|sstream|ios|istream|ostream|iomanip|regex|chrono|filesystem|ranges|"
    r"numeric|iterator|valarray|format|expected"
    r")[>\"]"
)

FORBIDDEN_STL_SYM_RE = re.compile(
    r"std::(?:__\w+::)?(?:vector|basic_string|basic_string_view|map|unordered_map|set|unordered_set|"
    r"deque|list|function|shared_ptr|unique_ptr)<"
)

ASSET_TESTS_SUMMARY_RE = re.compile(r"^NOVA_ASSET_TESTS groups=15 checks=(\d+) leaks=0$", re.MULTILINE)


def require(value, detail):
    if not value:
        raise RuntimeError(str(detail))


def is_reparse_or_symlink(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
    except OSError:
        return True
    isjunction = getattr(os.path, "isjunction", None)
    if isjunction is not None:
        try:
            if isjunction(path):
                return True
        except OSError:
            return True
    if os.name == "nt":
        try:
            st = os.lstat(path)
        except FileNotFoundError:
            return False
        except OSError:
            return True
        attrs = getattr(st, "st_file_attributes", 0)
        if attrs & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x0400):
            return True
    return False


def validate_out_of_tree_output(output: Path, repo_root: Path = ROOT) -> Path:
    raw_text = str(output)
    require(bool(raw_text.strip()) and "\x00" not in raw_text, "invalid --output path")
    raw_abs = Path(os.path.abspath(raw_text))
    repo_raw = Path(os.path.abspath(str(repo_root)))
    repo_res = repo_root.resolve()
    require(not is_reparse_or_symlink(raw_abs), "output path must not be a symlink or junction")
    for candidate in (raw_abs, *raw_abs.parents):
        if candidate.exists() and is_reparse_or_symlink(candidate):
            if candidate.resolve().is_relative_to(repo_res):
                raise RuntimeError("output path must not traverse a link into repository")
    resolved = raw_abs.resolve()
    require(not raw_abs.is_relative_to(repo_raw) and not raw_abs.is_relative_to(repo_res),
            "use an out-of-tree directory")
    require(not resolved.is_relative_to(repo_raw) and not resolved.is_relative_to(repo_res),
            "use an out-of-tree directory")
    require(not repo_res.is_relative_to(resolved) and not repo_raw.is_relative_to(raw_abs),
            "output directory must not be an ancestor of repository")
    if resolved.exists():
        require(resolved.is_dir(), "output path exists and is not a directory")
    return resolved


def parse_strict_json(text: str, label: str):
    def _reject_constant(val: str):
        raise ValueError(f"non-finite JSON constant in {label}: {val}")

    try:
        return json.loads(text, parse_constant=_reject_constant)
    except ValueError as exc:
        raise RuntimeError(f"invalid JSON in {label}: {exc}") from exc


def audit_zero_stl_sources(base_dir: Path = HERE) -> tuple[list[Path], list[Path]]:
    # ADR-0012 permits std::mutex as a low-level synchronization primitive.
    mutex_sample = "#include <mutex>\nstd::mutex gate{};\nstd::mutex& ref = gate;\n"
    require(FORBIDDEN_STL_SRC_RE.search(mutex_sample) is None, "STL scanner rejects std::mutex")
    # Negative self-check ensures the ADR-0012 scanner cannot silently become a no-op.
    for sample in (
        "#include <vector>\n",
        '#include "string"\n',
        "#include <unordered_map>\n",
        "#include <memory>\n",
        "#include <algorithm>\n",
        "std::vector<int> v;\n",
        "std::string s;\n",
        "std::unique_ptr<int> p;\n",
        "std::function<void()> f;\n",
        "std::sort(a, b);\n",
        "std::mutex_guard guard;\n",
        "std::lock_guard<std::mutex> guard(gate);\n",
    ):
        require(FORBIDDEN_STL_SRC_RE.search(sample) is not None, f"STL scanner self-check failed: {sample!r}")

    headers = sorted(base_dir.glob("*.hpp"))
    all_sources = sorted([*base_dir.rglob("*.hpp"), *base_dir.rglob("*.cpp")])
    require(len(headers) >= len(CORE_HEADERS) + len(GPU_BRIDGE_HEADERS), "missing expected asset headers")
    for source in all_sources:
        hit = FORBIDDEN_STL_SRC_RE.search(source.read_text(encoding="utf-8"))
        require(hit is None, f"ADR-0012 STL violation in {source}: {hit.group(0) if hit else ''}")
    return headers, all_sources


def resolve_parallel_jobs(env: dict[str, str]) -> str:
    raw = env.get("CMAKE_BUILD_PARALLEL_LEVEL", "6").strip()
    if raw.isdigit():
        val = int(raw)
        if 1 <= val <= 64:
            return str(val)
    return "6"


def seed_sdk(em_cache: Path):
    empp = shutil.which("em++")
    if not empp or (em_cache / "sysroot_install.stamp").is_file():
        return
    src_cache = Path(empp).resolve().parent / "cache"
    if not src_cache.is_dir():
        return
    for item_name in ("sysroot", "symbol_lists", "sanity.txt", "sysroot_install.stamp"):
        src_item = src_cache / item_name
        dst_item = em_cache / item_name
        if src_item.is_dir():
            shutil.copytree(src_item, dst_item, dirs_exist_ok=True, ignore=shutil.ignore_patterns("*.lock", "cache.lock"))
        elif src_item.is_file():
            shutil.copy2(src_item, dst_item)


def discover_emscripten_env(out: Path) -> dict[str, str]:
    env = dict(os.environ, TEMP=str(out), TMP=str(out), TMPDIR=str(out), PYTHONDONTWRITEBYTECODE="1")
    if not shutil.which("em++", path=env.get("PATH")):
        dotnet_sdk = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64\10.0.14\tools")
        dotnet_cache = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Cache.win-x64\10.0.14\tools\emscripten\cache")
        dotnet_py = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Python.win-x64\10.0.14\tools\python.exe")
        if (dotnet_sdk / "emscripten" / "em++.bat").is_file():
            env["PATH"] = f"{dotnet_sdk / 'emscripten'}{os.pathsep}{dotnet_sdk / 'bin'}{os.pathsep}" + env.get("PATH", "")
            if not env.get("EM_CONFIG") and dotnet_cache.is_dir():
                cfg = out / "emconfig.py"
                node_js = shutil.which("node", path=env.get("PATH")) or "node"
                cfg.write_text(
                    f"LLVM_ROOT = r'{dotnet_sdk / 'bin'}'\n"
                    f"BINARYEN_ROOT = r'{dotnet_sdk}'\n"
                    f"NODE_JS = r'{node_js}'\n"
                    f"CACHE = r'{dotnet_cache}'\n"
                    f"FROZEN_CACHE = True\n",
                    encoding="ascii",
                )
                env["EM_CONFIG"] = str(cfg)
                env["EM_CACHE"] = str(dotnet_cache)
                env["EM_FROZEN_CACHE"] = "1"
            if dotnet_py.is_file():
                env["EMSDK_PYTHON"] = str(dotnet_py)
    if not env.get("EM_CACHE"):
        em_cache = out / "em_cache"
        em_cache.mkdir(parents=True, exist_ok=True)
        seed_sdk(em_cache)
        env["EM_CACHE"] = str(em_cache)
    return env


def build_direct_empp(out: Path, build: Path, run):
    build.mkdir(parents=True, exist_ok=True)
    inc_core = ["-I" + str(ROOT / "engine" / p) for p in ("asset", "foundation")]
    inc_rhi = [*inc_core, "-I" + str(ROOT / "engine/rendering/rhi")]
    objs_core = []
    for name, src in (
        ("nova_foundation.o", ROOT / "engine/foundation/nova_foundation.cpp"),
        ("asset_manager.o", HERE / "asset_manager.cpp"),
        ("bundle.o", HERE / "bundle.cpp"),
        ("presentation_catalog.o", HERE / "presentation_catalog.cpp"),
    ):
        obj = build / name
        run("cc_" + name, "em++", *FLAGS, *inc_core, "-c", src, "-o", obj, timeout=COMPILE_TIMEOUT_SEC)
        objs_core.append(obj)
    asset_lib = build / "libnova_asset.a"
    run("ar_asset", "emar", "rcs", asset_lib, build / "asset_manager.o", build / "bundle.o", build / "presentation_catalog.o",
        timeout=COMPILE_TIMEOUT_SEC)
    (build / "asset_links.txt").write_text("nova_foundation", encoding="utf-8")

    # Build pure asset probe (zero RHI, zero Scene!).
    run(
        "link_purity",
        "em++",
        *FLAGS,
        *inc_core,
        HERE / "tests/purity_probe.cpp",
        asset_lib,
        build / "nova_foundation.o",
        "-sENVIRONMENT=node",
        "-sWASM_ASYNC_COMPILATION=0",
        "-sEXIT_RUNTIME=1",
        "-sSTACK_OVERFLOW_CHECK=2",
        f"-Wl,-Map={build / 'nova_asset_purity_probe.map'}",
        "-o",
        build / "nova_asset_purity_probe.js",
        timeout=BUILD_TIMEOUT_SEC,
    )

    # Build RHI core + NullDevice strictly for nova_asset_tests (TextureHydrator GPU bridge test).
    rhi_root = ROOT / "engine/rendering/rhi"
    rhi_srcs = sorted(
        p for p in rhi_root.rglob("*.cpp")
        if "tests" not in p.parts and "vulkan" not in p.parts and "webgl2" not in p.parts
    )
    rhi_objs = []
    for idx, src in enumerate(rhi_srcs):
        obj = build / f"rhi_{idx}_{src.stem}.o"
        run(f"cc_rhi_{idx}", "em++", *FLAGS, *inc_rhi, "-c", src, "-o", obj, timeout=COMPILE_TIMEOUT_SEC)
        rhi_objs.append(obj)
    run(
        "link_tests",
        "em++",
        *FLAGS,
        *inc_rhi,
        HERE / "tests/test_asset.cpp",
        asset_lib,
        *rhi_objs,
        build / "nova_foundation.o",
        "-sENVIRONMENT=node",
        "-sWASM_ASYNC_COMPILATION=0",
        "-sEXIT_RUNTIME=1",
        "-sSTACK_OVERFLOW_CHECK=2",
        "-sALLOW_MEMORY_GROWTH=1",
        f"-Wl,-Map={build / 'nova_asset_tests.map'}",
        "-o",
        build / "nova_asset_tests.js",
        timeout=BUILD_TIMEOUT_SEC,
    )


def validate_compile_commands(cc_path: Path, expected_dir: Path = HERE) -> int:
    require(cc_path.is_file(), f"missing compile_commands.json: {cc_path}")
    commands = parse_strict_json(cc_path.read_text(encoding="utf-8"), "compile_commands.json")
    require(isinstance(commands, list) and len(commands) > 0, "compile_commands.json must be a non-empty list")
    own_checked = 0
    for idx, item in enumerate(commands):
        require(isinstance(item, dict), f"compile_commands.json[{idx}] must be an object")
        file_str = item.get("file")
        cmd_str = item.get("command")
        require(isinstance(file_str, str) and bool(file_str.strip()), f"compile_commands.json[{idx}].file invalid")
        require(isinstance(cmd_str, str) and bool(cmd_str.strip()), f"compile_commands.json[{idx}].command invalid")
        if Path(file_str).resolve().is_relative_to(expected_dir):
            tokens = cmd_str.split()
            missing = [flag for flag in FLAGS if flag not in tokens]
            require(not missing, f"missing required flags {missing} in {file_str}")
            own_checked += 1
    require(own_checked >= 3, f"expected >= 3 own asset TUs in compile_commands.json, found {own_checked}")
    return own_checked


def validate_runtime_outputs(tests_output: str, purity_output: str, abi: str) -> int:
    match = ASSET_TESTS_SUMMARY_RE.search(tests_output)
    require(match is not None, f"{abi}: missing strict NOVA_ASSET_TESTS groups=15 leaks=0 summary:\n{tests_output[-1000:]}")
    checks = int(match.group(1))
    require(checks >= 60000, f"{abi}: unexpected low check count in nova_asset_tests: {checks}")
    require(purity_output == "NOVA_ASSET_PURITY ok", f"{abi}: unexpected purity output: {purity_output!r}")
    return checks


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    out = validate_out_of_tree_output(parser.parse_args().output, ROOT)
    out.mkdir(parents=True, exist_ok=True)
    env = discover_emscripten_env(out)

    def run(name, *args, timeout=BUILD_TIMEOUT_SEC):
        require(isinstance(timeout, (int, float)) and not isinstance(timeout, bool) and timeout > 0,
                f"timeout must be positive for {name}: {timeout!r}")
        cmd = [str(a) for a in args]
        require(len(cmd) > 0 and all("\x00" not in a for a in cmd), f"invalid command for {name}")
        cmd[0] = shutil.which(cmd[0], path=env.get("PATH")) or cmd[0]
        if cmd[0].lower().endswith((".bat", ".cmd")):
            cmd = ["cmd", "/c", *cmd]
        result = subprocess.run(
            cmd,
            cwd=out,
            env=env,
            shell=False,
            timeout=timeout,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
        )
        (out / (name + ".log")).write_bytes(result.stdout)
        data = result.stdout.decode(errors="replace").replace("\r", "").strip()
        if result.returncode:
            print(data[-4000:])
        result.check_returncode()
        return data

    node_ver = run("node", "node", "--version", timeout=VERSION_TIMEOUT_SEC)
    require(node_ver.startswith("v"), "Node version: " + node_ver)
    headers, _ = audit_zero_stl_sources(HERE)

    abi, compiler = "wasm", "em++"
    print("Building", abi, flush=True)
    em_ver = run(abi + "_version", compiler, "--version", timeout=VERSION_TIMEOUT_SEC)
    require("emcc" in em_ver.lower() or "3." in em_ver, "compiler version: " + em_ver)

    # Verify core asset headers compile cleanly with ONLY asset + foundation includes (ZERO scene/rhi!).
    inc_core = ["-I" + str(ROOT / "engine" / p) for p in ("asset", "foundation")]
    for hname in CORE_HEADERS:
        path = out / (Path(hname).stem + "_header.cpp")
        path.write_text(f'#include "{hname}"\n', encoding="utf-8")
        trace = run(
            abi + "_" + Path(hname).stem + "_header",
            compiler,
            *FLAGS,
            *inc_core,
            "-H",
            "-c",
            path,
            "-o",
            out / f"{abi}_{Path(hname).stem}.o",
            timeout=COMPILE_TIMEOUT_SEC,
        )
        require(bool(trace), "empty header dependency trace for " + hname)
        require(
            not re.search(r"[/\\](windows\.h|vulkan\.h|gl\.h|glfw3\.h|GLES\w*|scene|rhi|kernel|platform|scripting|backends|ui)[/\\\s]?",
                          trace, re.I),
            "forbidden upward/platform dependency in core header " + hname,
        )

    # Verify separated GPU bridge headers + hydration.cpp compile cleanly with asset + foundation + rhi
    # (ZERO scene/kernel/platform/OS).
    inc_gpu = [*inc_core, "-I" + str(ROOT / "engine/rendering/rhi")]
    for hname in GPU_BRIDGE_HEADERS:
        path = out / (Path(hname).stem + "_header.cpp")
        path.write_text(f'#include "{hname}"\n', encoding="utf-8")
        trace = run(
            abi + "_" + Path(hname).stem + "_header",
            compiler,
            *FLAGS,
            *inc_gpu,
            "-H",
            "-c",
            path,
            "-o",
            out / f"{abi}_{Path(hname).stem}.o",
            timeout=COMPILE_TIMEOUT_SEC,
        )
        require(bool(trace), "empty header dependency trace for " + hname)
        require(
            not re.search(r"[/\\](windows\.h|vulkan\.h|gl\.h|glfw3\.h|GLES\w*|scene|kernel|platform|scripting|backends|ui)[/\\\s]?",
                          trace, re.I),
            "forbidden dependency in GPU bridge header " + hname,
        )

    hydration_obj = out / f"{abi}_hydration_tu.o"
    hydration_trace = run(
        abi + "_hydration_tu",
        compiler,
        *FLAGS,
        *inc_gpu,
        "-H",
        "-c",
        HERE / "hydration.cpp",
        "-o",
        hydration_obj,
        timeout=COMPILE_TIMEOUT_SEC,
    )
    require(bool(hydration_trace), "empty header dependency trace for hydration.cpp")
    require(
        not re.search(r"[/\\](windows\.h|vulkan\.h|gl\.h|glfw3\.h|GLES\w*|scene|kernel|platform|scripting|backends|ui)[/\\\s]?",
                      hydration_trace, re.I),
        "forbidden dependency in hydration.cpp",
    )
    hydration_syms = run("hydration_tu_symbols", "llvm-nm", "-C", hydration_obj, timeout=VERSION_TIMEOUT_SEC)
    require(not FORBIDDEN_STL_SYM_RE.search(hydration_syms), "STL symbol in hydration.cpp")

    build = out / abi
    has_cmake_ninja = bool(shutil.which("cmake", path=env.get("PATH")) and shutil.which("ninja", path=env.get("PATH")))
    if has_cmake_ninja:
        run(
            abi + "_configure",
            "emcmake",
            "cmake",
            "-G",
            "Ninja",
            "-S",
            HERE,
            "-B",
            build,
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
            timeout=BUILD_TIMEOUT_SEC,
        )
        run(
            abi + "_build",
            "cmake",
            "--build",
            build,
            "--target",
            *TARGETS,
            "--parallel",
            resolve_parallel_jobs(env),
            "--verbose",
            timeout=BUILD_TIMEOUT_SEC,
        )
        validate_compile_commands(build / "compile_commands.json", HERE)
    else:
        build_direct_empp(out, build, run)

    require((build / "asset_links.txt").read_text(encoding="utf-8").strip() == "nova_foundation",
            "nova_asset core must link ONLY nova_foundation")
    symbols = run("asset_symbols", "llvm-nm", "-C", build / "libnova_asset.a", timeout=VERSION_TIMEOUT_SEC)
    require(bool(symbols.strip()), "empty symbol table for libnova_asset.a")
    require(not FORBIDDEN_STL_SYM_RE.search(symbols), "STL symbol in asset")
    require(not re.search(r"nova::(?:rhi|scene)::", symbols), "RHI or Scene symbol leaked into libnova_asset.a")

    results = []
    for target in TARGETS:
        exe = build / (target + ".js")
        require(exe.is_file(), f"missing built target: {exe}")
        label = abi + "_" + target
        text = run(label, "node", exe, timeout=RUN_TIMEOUT_SEC)
        print(text)
        results.append(text)
        map_path = build / (target + ".map")
        require(map_path.is_file(), f"missing link map: {map_path}")
        link = map_path.read_text(errors="replace")
        require(bool(link.strip()), f"empty link map: {map_path}")
        require(not re.search(r"libnova_(?:scene|kernel|platform_core|ui|script)\.a\(|vulkan-1|opengl32|glfw|SDL2",
                              link, re.I), label + " link map")
        if target == "nova_asset_purity_probe":
            require(not re.search(r"libnova_rhi\.a\(|nova::rhi::", link, re.I),
                    "RHI symbol leaked into nova_asset_purity_probe")
    validate_runtime_outputs(results[0], results[1], abi)
    print(f"PASS headers={len(headers)} targets={len(TARGETS)} abi=wasm32 symbols_clean=1")


if __name__ == "__main__":
    main()
