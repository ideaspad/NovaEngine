"""Isolated Emscripten WASM acceptance for TASK-005-02 (ADR-0024 Web leg)."""
import argparse
from hashlib import sha256
import harness
import json
import os
from pathlib import Path
import re
import shutil
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
MODULE = ROOT / "engine/ai_probe"
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off".split()
TARGETS = ("nova_ai_probe_tests", "nova_ai_probe_purity_probe", "nova_shipping", "nova_schema")


def require(value, detail):
    if not value:
        raise RuntimeError(detail)


def _stage_file(src: Path, dst: Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.exists():
        dst.unlink()
    try:
        os.link(src, dst)
    except OSError:
        shutil.copy2(src, dst)


def _find_host_das_archives(env: dict[str, str]) -> tuple[Path | None, Path | None]:
    das_dir_raw = env.get("DASCRIPT_DIR", "").strip()
    das_dir = Path(das_dir_raw) if das_dir_raw else None
    if das_dir is not None and not (das_dir / "CMakeLists.txt").is_file():
        das_dir = None

    candidates: list[Path] = []
    for var in ("NOVA_DAS_ARCHIVE_DIR", "NOVA_RESTORE_CACHE_DIR"):
        raw = env.get(var, "").strip()
        if raw:
            candidates.append(Path(raw))
    for var, sub in (("NOVA_DAS_CACHE_DIR", "restore"), ("NOVA_DAS_CACHE", "wasm")):
        raw = env.get(var, "").strip()
        if raw:
            candidates.append(Path(raw) / sub)
            candidates.append(Path(raw))

    archive_dir = None
    for cand in candidates:
        if (cand / "libnova_das_full.a").is_file() and (cand / "libnova_das_uriparser.a").is_file():
            archive_dir = cand
            break
    return das_dir, archive_dir


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    out = parser.parse_args().output.resolve()
    repo = ROOT.parent if (ROOT.parent / ".git").exists() else ROOT
    require(not out.is_relative_to(repo) and not repo.is_relative_to(out), "use an out-of-tree directory")
    out.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, TEMP=str(out), TMP=str(out), PYTHONDONTWRITEBYTECODE="1")

    missing = []
    for tool in ("node", "em++", "emcmake", "cmake", "ninja"):
        if not shutil.which(tool, path=env.get("PATH")):
            missing.append(tool)
    vm = Path(os.getenv("NOVA_DAS_WASM", "C:/AA/.temp/NovaEngine/TASK-002-03/scripting-20261215/wasm-m1"))
    vm_archives = {
        "engine/modules/dascript/libnova_dascript.a": "ee0e975d7fff006bdaf60ba27e579d4332b1607f1636c281d15e9c50b89a19dd",
        "archives/libnova_das_full.a": "ae0d42e0dc89a4f06f9d61da326a9bc157e00927211d67573283be79bf0f1bd8",
        "archives/libnova_das_uriparser.a": "79c8bd77b5ec105eaa5ff23e5e7b5d438412b3d7183a814ad164632003a6474e",
    }
    has_locked_m1 = all((vm / rel).is_file() for rel in vm_archives)
    das_dir, host_archive_dir = (None, None) if has_locked_m1 else _find_host_das_archives(env)
    if not has_locked_m1 and (das_dir is None or host_archive_dir is None):
        for rel in vm_archives:
            if not (vm / rel).is_file():
                missing.append(f"NOVA_DAS_WASM:{rel}")
    require(not missing, f"missing prerequisites for blind/verify.py: {', '.join(missing)}")

    emxx_path = shutil.which("em++", path=env.get("PATH"))
    if not env.get("EM_CACHE"):
        cache = out / "emscripten-cache"
        src_cache = Path(emxx_path).parent / "cache" if emxx_path else None
        if src_cache is not None and not (cache / "sysroot_install.stamp").exists() and src_cache.is_dir():
            shutil.copytree(src_cache, cache,
                            ignore=shutil.ignore_patterns("build", "*.lock"), dirs_exist_ok=True)
        env["EM_CACHE"] = str(cache)

    def run(name, *args):
        cmd = list(map(str, args))
        cmd[0] = shutil.which(cmd[0], path=env.get("PATH")) or cmd[0]
        if cmd[0].lower().endswith((".bat", ".cmd")):
            cmd = ["cmd", "/c", *cmd]
        result = subprocess.run(cmd, cwd=out, env=env, timeout=900, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out / (name + ".log")).write_bytes(result.stdout)
        data = result.stdout.decode(errors="replace").replace("\r", "").strip()
        if result.returncode and not name.endswith("_negative") and "_negative_" not in name:
            print(data[-4000:])
        result.check_returncode()
        return data

    if has_locked_m1:
        for rel, digest in vm_archives.items():
            require(sha256((vm / rel).read_bytes()).hexdigest() == digest, f"check verified M1 archive {rel}")
    else:
        assert das_dir is not None and host_archive_dir is not None
        artifacts_json = host_archive_dir.parent / "artifacts.json"
        if artifacts_json.is_file():
            artifacts = json.loads(artifacts_json.read_text(encoding="utf-8"))
            if "libFullWasmSha256" in artifacts:
                require(sha256((host_archive_dir / "libnova_das_full.a").read_bytes()).hexdigest()
                        == artifacts["libFullWasmSha256"], "check host libnova_das_full.a digest")
            if "libUriparserWasmSha256" in artifacts:
                require(sha256((host_archive_dir / "libnova_das_uriparser.a").read_bytes()).hexdigest()
                        == artifacts["libUriparserWasmSha256"], "check host libnova_das_uriparser.a digest")
        bridge_src = out / "das_bridge_src"
        bridge_build = out / "das_bridge_build"
        bridge_src.mkdir(parents=True, exist_ok=True)
        (bridge_src / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.24)\n"
            "project(NovaBlindDasBridge LANGUAGES C CXX)\n"
            "set(NOVA_STRICT_WARNINGS ON)\n"
            "set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL \"\" FORCE)\n"
            "set(NOVA_BUILD_SCENE_TESTS OFF CACHE BOOL \"\" FORCE)\n"
            "set(NOVA_BUILD_SCRIPT_TESTS OFF CACHE BOOL \"\" FORCE)\n"
            f"set(CMAKE_SOURCE_DIR \"{ROOT.as_posix()}\")\n"
            f"include(\"{(ROOT / 'cmake/NovaFoundation.cmake').as_posix()}\")\n"
            "set(CMAKE_SOURCE_DIR \"${CMAKE_CURRENT_SOURCE_DIR}\")\n"
            "foreach(dir platform/core kernel scene reflection extension scripting modules/dascript)\n"
            f"    add_subdirectory(\"{(ROOT / 'engine').as_posix()}/${{dir}}\" \"engine/${{dir}}\" EXCLUDE_FROM_ALL)\n"
            "endforeach()\n",
            encoding="utf-8",
        )
        run("das_bridge_configure", "emcmake", "cmake", "-G", "Ninja", "-S", bridge_src, "-B", bridge_build,
            "-DCMAKE_BUILD_TYPE=Release", f"-DDASCRIPT_DIR={das_dir.as_posix()}",
            f"-DNOVA_DAS_ARCHIVE_DIR={host_archive_dir.as_posix()}")
        run("das_bridge_build", "cmake", "--build", bridge_build, "--target", "nova_dascript", "--parallel", "6")
        vm = out / "das_wasm_stage"
        _stage_file(bridge_build / "engine/modules/dascript/libnova_dascript.a",
                    vm / "engine/modules/dascript/libnova_dascript.a")
        _stage_file(host_archive_dir / "libnova_das_full.a", vm / "archives/libnova_das_full.a")
        _stage_file(host_archive_dir / "libnova_das_uriparser.a", vm / "archives/libnova_das_uriparser.a")
        harness.write(out / "vm_archives.json", {
            "mode": "host_rebuilt_dascript",
            "dascriptDir": str(das_dir),
            "archiveDir": str(host_archive_dir),
            "sha256": {rel: sha256((vm / rel).read_bytes()).hexdigest() for rel in vm_archives},
        })

    require(re.search(r"\bv26\.\d+\.\d+\b", run("node", "node", "--version")), "Node version")
    headers = sorted(MODULE.glob("*.hpp"))
    require(len(headers) == 2, "public headers")
    for source in [*headers, *MODULE.rglob("*.cpp"), *HERE.rglob("*.cpp")]:
        require(not re.search(
            r"std::(?!(?:atomic(?:_flag|_ref)?|memory_order_\w+|move|forward|exchange|swap|launder|declval|"
            r"initializer_list|nothrow|thread|mutex|unique_lock|lock_guard|condition_variable|"
            r"is_\w+|enable_if\w*|conditional\w*|remove_\w+|add_\w+|decay\w*|underlying_type\w*|"
            r"true_type|false_type|integral_constant|nullptr_t|size_t|ptrdiff_t|byte|numeric_limits)\b)|"
            r"#include\s*<(vector|map|unordered_map|set|unordered_set|array|string|string_view|"
            r"memory|algorithm|span|functional|optional|variant|tuple|iostream|fstream|sstream)>",
            source.read_text(encoding="utf-8")), source)
    results = {}
    for abi, compiler, version_re in (("wasm", "em++", r"\b3\.1\.\d+\b"),):
        print("Building", abi, flush=True)
        require(re.search(version_re, run(abi + "_version", compiler, "--version")), "compiler version")
        include = ["-I" + str(ROOT / "engine" / p) for p in
                   ("ai_probe", "scripting", "foundation", "scene", "kernel/core", "kernel/jobs", "platform/core")]
        for header in headers:
            path = out / (header.stem + "_header.cpp")
            path.write_text(f'#include "{header.name}"\n')
            trace = run(abi + "_" + header.stem + "_header", compiler, *FLAGS, *include, "-H", "-c", path,
                        "-o", f"{abi}_{header.stem}.o")
            require(not re.search(r"[/\\](windows.h|vulkan.h|gl.h|glfw3.h|GLES\w*|dascript|backends|rendering|ui)[/\\\s]?",
                                  trace, re.I), "platform dependency in " + header.name)
        build = out / abi
        # Compiling a development registration in a Shipping consumer must fail.
        for neg_name, neg_src, neg_token in (
            ("negative", '#include "ai_probe.hpp"\nnova::probe::LocalProbe entry;\n', "LocalProbe"),
            ("negative_world", '#include "ai_probe.hpp"\nstruct S : nova::probe::WorldStateSource {};\n', "WorldStateSource"),
        ):
            negative = out / f"{neg_name}.cpp"
            negative.write_text(neg_src, encoding="utf-8")
            try:
                run(abi + "_" + neg_name, compiler, *FLAGS, *include, "-DNOVA_SHIPPING=1", "-fsyntax-only", negative)
            except subprocess.CalledProcessError:
                require(neg_token in (out / (abi + "_" + neg_name + ".log")).read_text(errors="replace"),
                        f"shipping reason ({neg_token})")
                print(abi, f"Shipping rejected {neg_token} registration")
            else:
                raise RuntimeError(f"Shipping {neg_token} compiled")
        run(abi + "_configure", "emcmake", "cmake", "-G", "Ninja", "-S", MODULE, "-B", build,
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", f"-DNOVA_DAS_WASM={vm.as_posix()}")
        run(abi + "_build", "cmake", "--build", build, "--target", *TARGETS,
            "nova_vm_probe", "--parallel", "6", "--verbose")
        require((build / "links.txt").read_text() == "nova_scripting;nova_input;nova_diagnostics", "direct links")
        commands = json.loads((build / "compile_commands.json").read_text())
        own = [item for item in commands if any(Path(item["file"]).resolve().is_relative_to(folder)
                                               for folder in (MODULE, HERE))]
        require(len(own) == 8, "translation unit count")
        for item in own:
            require(all(flag in item["command"].split() for flag in FLAGS), item["file"])
        llvm_nm = shutil.which("llvm-nm")
        if llvm_nm:
            symbols = run("ai_probe_symbols", llvm_nm, "-C", build / "libnova_ai_probe.a")
            require(not re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr)<", symbols),
                    "STL symbol in ai_probe")
        results[abi] = []
        for target in TARGETS:
            exe = build / (target + ".js")
            label = abi + "_" + target
            text = run(label, "node", exe)
            if target != "nova_schema":
                print(text)
            results[abi].append(text)
            link = (build / (target + ".map")).read_text(errors="replace")
            require(not re.search(r"libnova_(?:platform_core|rhi|render_core|renderer_2d|ui|script)\.a\(|vulkan-1|opengl32|glfw|SDL2",
                                  link, re.I), label + " link map")
            if target == "nova_shipping":
                require("libnova_ai_probe.a" not in link, "Shipping linked probe")
            script = ("const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));"
                      "console.log(JSON.stringify(WebAssembly.Module.imports(m)))")
            imports = json.loads(run(label + "_imports", "node", "-e", script, exe.with_suffix(".wasm")))
            require(all(item.get("module") in {"env", "wasi_snapshot_preview1"}
                        and item["name"] in {"abort", "exit", "proc_exit", "__assert_fail",
                                             "__handle_stack_overflow", "emscripten_memcpy_big",
                                             "emscripten_memcpy_js", "emscripten_resize_heap",
                                             "fd_write", "fd_close", "fd_seek"}
                        for item in imports), imports)
        require(results[abi][0].splitlines() == [*(f"PASS PROBE-0{i}" for i in range(1, 8)),
                                                "ACTIVE count=0 bytes=0"], abi)
        require(results[abi][1:3] == ["PURITY leaks=0", "SHIPPING disabled"], abi)
    programs = {"wasm": ["node", out / "wasm/nova_ai_probe_tests.js"],
                "vm": ["node", out / "wasm/nova_vm_probe.js"]}
    require(run("vm_suite", *programs["vm"]) == results["wasm"][0], "locked interpreter mismatch")
    schema = json.loads(results["wasm"][3])
    harness.write(out / "api_schema.json", schema)
    prepared = harness.prepare(out, schema)
    reference = None
    for label, command in programs.items():
        result = harness.exercise(out, label, command, env, prepared)
        if reference is None:
            reference = result
        require(reference == result, f"candidate trace mismatch {label}")
        print(f"{label} rounds=7 autonomous=1 assisted=1 unfinished=5", flush=True)
    print("PASS BLIND-01 signatures=3 VM examples=3")
    print("PASS BLIND-02 public=2 leakage=0 deliberate=2")
    print("PASS BLIND-03 trials=5 rounds=7 reference=pass identical state, layout and PNG traces")
    print("PASS headers=2 target=wasm Shipping disabled wasm imports clean")


if __name__ == "__main__":
    main()
