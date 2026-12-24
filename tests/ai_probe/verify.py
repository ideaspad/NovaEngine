"""Isolated Emscripten WASM verifier for Wave 3 AI Probe subsystem telemetry coverage (C24).

Run from GameEngine root with Python 3.11+:
    python -B tests/ai_probe/verify.py --output %TEMP%\\nova-swarm-w3-diag\\probe
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
MODULE = ROOT / "engine" / "ai_probe"
DIAG_MODULE = ROOT / "engine" / "diagnostics"

FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off".split()

ALLOWED_WASM_IMPORTS = {
    "abort",
    "exit",
    "__handle_stack_overflow",
    "emscripten_memcpy_big",
    "emscripten_memcpy_js",
    "emscripten_resize_heap",
    "fd_write",
    "fd_close",
    "fd_seek",
}


def require(cond: bool, detail: str) -> None:
    if not cond:
        raise RuntimeError(detail)


def extract_symbol_lines(nm_output: str) -> list[str]:
    names: list[str] = []
    for raw in nm_output.splitlines():
        line = raw.strip()
        if not line or line.endswith(":"):
            continue
        m = re.match(r"^(?:[0-9a-fA-F]+\s+)?([A-Za-z?])\s+(.+)$", line)
        if m:
            names.append(m.group(2))
    return names


def build_env(out: Path) -> tuple[dict[str, str], str]:
    env = dict(os.environ)
    existing_path = env.get("PATH", "")
    tc_root = env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
    if not tc_root:
        home_tc = Path.home() / ".nova_toolchains"
        if (home_tc / "emsdk" / "install" / "emscripten").is_dir() or (
            home_tc / "emsdk" / "upstream" / "emscripten"
        ).is_dir():
            tc_root = str(home_tc)

    if tc_root:
        root_path = Path(tc_root)
        tc_candidates = (
            root_path / "emsdk" / "install" / "emscripten",
            root_path / "emsdk" / "install" / "bin",
            root_path / "emsdk" / "upstream" / "emscripten",
            root_path / "emsdk" / "upstream" / "bin",
            root_path / "bin",
            root_path,
        )
        tc_parts = [str(p) for p in tc_candidates if p.is_dir()]
        em_cfg = root_path / "emsdk" / ".emscripten"
        if em_cfg.is_file() and not env.get("EM_CONFIG"):
            env["EM_CONFIG"] = str(em_cfg)
            em_cache = root_path / "emsdk" / "cache"
            if em_cache.is_dir() and not env.get("EM_CACHE"):
                env["EM_CACHE"] = str(em_cache)
                env["EM_FROZEN_CACHE"] = "1"
        existing_entries = [
            p for p in existing_path.split(os.pathsep) if p and not p.strip(' "').upper().startswith("F:")
        ]
        ordered = [*tc_parts, *existing_entries]
    else:
        existing_entries = [p for p in existing_path.split(os.pathsep) if p]
        fallback_parts = [
            cand
            for cand in (
                "F:/emsdk/upstream/emscripten",
                "F:/emsdk/upstream/bin",
                "F:/ninja-win",
                r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64\10.0.14\tools\emscripten",
                r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64\10.0.14\tools\bin",
            )
            if Path(cand).is_dir()
        ]
        ordered = [*existing_entries, *fallback_parts]

    seen: set[str] = set()
    deduped: list[str] = []
    for entry in ordered:
        key = os.path.normcase(os.path.normpath(entry))
        if key not in seen:
            seen.add(key)
            deduped.append(entry)
    full_path = os.pathsep.join(deduped)
    env.update(PATH=full_path, TEMP=str(out), TMP=str(out), PYTHONDONTWRITEBYTECODE="1")

    dn_base = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64\10.0.14\tools")
    dn_cache = Path(
        r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Cache.win-x64\10.0.14\tools\emscripten\cache"
    )
    dn_py = Path(
        r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Python.win-x64\10.0.14\tools\python.exe"
    )
    if not env.get("EM_CONFIG") and (dn_base / "emscripten" / "em++.bat").is_file():
        em_cfg = out / "emconfig.py"
        node_exe = shutil.which("node", path=full_path) or r"C:\Program Files\nodejs\node.exe"
        em_cfg.write_text(
            f"LLVM_ROOT = r'{dn_base / 'bin'}'\n"
            f"BINARYEN_ROOT = r'{dn_base}'\n"
            f"NODE_JS = r'{node_exe}'\n"
            f"CACHE = r'{dn_cache}'\n"
            f"FROZEN_CACHE = True\n",
            encoding="ascii",
        )
        env["EM_CONFIG"] = str(em_cfg)
        env["EM_CACHE"] = str(dn_cache)
        env["EM_FROZEN_CACHE"] = "1"
        if dn_py.is_file() and not env.get("EMSDK_PYTHON"):
            env["EMSDK_PYTHON"] = str(dn_py)

    return env, full_path


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    out = parser.parse_args().output.resolve()
    repo = ROOT.parent if (ROOT.parent / ".git").exists() else ROOT
    require(not out.is_relative_to(repo) and not repo.is_relative_to(out), "use an out-of-tree directory")
    out.mkdir(parents=True, exist_ok=True)

    env, full_path = build_env(out)

    def run(name: str, *args, check: bool = True) -> tuple[int, str]:
        cmd = [str(a) for a in args]
        cmd[0] = shutil.which(cmd[0], path=full_path) or cmd[0]
        if os.name == "nt" and cmd[0].lower().endswith((".bat", ".cmd")):
            cmd = ["cmd", "/c", *cmd]
        res = subprocess.run(cmd, cwd=out, env=env, timeout=600, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out / f"{name}.log").write_bytes(res.stdout)
        text = res.stdout.decode(errors="replace").replace("\r", "").strip()
        if check and res.returncode != 0:
            print(text[-4000:])
            res.check_returncode()
        return res.returncode, text

    # 1. Tool versions.
    _, node_ver = run("node_version", "node", "--version")
    node_m = re.search(r"v(\d+)\.", node_ver)
    require(bool(node_m and int(node_m.group(1)) >= 20), f"Node >= 20 required, got {node_ver}")
    _, em_ver = run("empp_version", "em++", "--version")
    require("3.1." in em_ver, f"em++ 3.1.x expected, got {em_ver}")

    # 2. ADR-0012 zero-STL check on engine/ai_probe and tests/ai_probe.
    stl_re = re.compile(
        r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|nothrow|numeric_limits|is_[\w]+)\b)|"
        r"#include\s*<(vector|map|unordered_map|set|unordered_set|array|string|string_view|memory|algorithm|span|"
        r"functional|optional|variant|tuple|iostream|fstream|sstream|chrono|thread|mutex)>",
        re.M,
    )
    own_sources = sorted([*MODULE.glob("*.hpp"), *MODULE.glob("*.cpp"), *HERE.glob("*.hpp"), *HERE.glob("*.cpp")])
    require(len(own_sources) >= 7, f"expected >= 7 sources across {MODULE} and {HERE}, got {len(own_sources)}")
    for src in own_sources:
        hit = stl_re.search(src.read_text(encoding="utf-8"))
        require(hit is None, f"ADR-0012 STL violation in {src}: {hit.group(0) if hit else ''}")

    inc_public = [
        f"-I{ROOT / 'engine' / p}"
        for p in ("ai_probe", "scripting", "foundation", "scene", "kernel/core", "kernel/jobs", "platform/core")
    ]
    inc_private = [
        *inc_public,
        f"-I{ROOT / 'engine/input'}",
        f"-I{ROOT / 'engine/camera/2d'}",
        f"-I{ROOT / 'engine/diagnostics'}",
    ]

    # 3. Standalone header compilation (Dev & Shipping).
    for mode, extra in (("dev", []), ("shipping", ["-DNOVA_SHIPPING=1"])):
        hdr_cpp = out / f"ai_probe_header_{mode}.cpp"
        hdr_cpp.write_text('#include "ai_probe.hpp"\n', encoding="utf-8")
        _, trace = run(
            f"header_{mode}",
            "em++",
            *FLAGS,
            *extra,
            *inc_public,
            "-H",
            "-c",
            hdr_cpp,
            "-o",
            out / f"ai_probe_header_{mode}.o",
        )
        require(
            not re.search(r"[/\\](windows\.h|vulkan\.h|gl\.h|glfw3\.h|GLES\w*|dascript|backends|rendering|ui)[/\\\s]?", trace, re.I),
            f"forbidden transitive dependency in ai_probe.hpp ({mode})",
        )

    # 4. Shipping negative-compile checks (LocalProbe, WorldStateSource, TelemetryCollector).
    neg_cases = (
        ("neg_local_probe", '#include "ai_probe.hpp"\nnova::probe::LocalProbe forbidden;\n', "LocalProbe"),
        (
            "neg_world_source",
            '#include "ai_probe.hpp"\nstruct Bad : nova::probe::WorldStateSource { nova::probe::WorldSnapshotView QueryWorld() override { return {}; } };\n',
            "WorldStateSource",
        ),
        (
            "neg_telemetry_collector",
            '#include "telemetry.hpp"\nnova::diag::TelemetryCollector forbidden;\n',
            "TelemetryCollector",
        ),
    )
    for name, code, token in neg_cases:
        src_path = out / f"{name}.cpp"
        src_path.write_text(code, encoding="utf-8")
        rc, output = run(
            name,
            "em++",
            *FLAGS,
            *inc_private,
            "-DNOVA_SHIPPING=1",
            "-fsyntax-only",
            src_path,
            check=False,
        )
        require(rc != 0 and token in output, f"NOVA_SHIPPING=1 failed to reject {token}")

    # 5. Shipping TU symbol leak audit: 0 leaked symbols across ai_probe & diagnostics TUs.
    nm_tool = "llvm-nm" if shutil.which("llvm-nm", path=full_path) else "emnm"
    leak_pattern = re.compile(
        r"LocalProbe|WorldStateSource|ObservedEntity|nova::probe::detail|"
        r"TelemetryCollector|JobPoolTelemetry|UiSubsystemTelemetry|VfxSubsystemTelemetry|ScriptHotReloadTelemetry|"
        r"MemoryResidencyTelemetry|FrameTimingTelemetry|RenderBatchShaderTelemetry|"
        r"UpdateFrameTiming|UpdateRenderBatchShader|FrameTimingTelemetryJson|RenderBatchShaderTelemetryJson|"
        r"MemoryPressureTrimBridge|BuildMemoryResidencyTelemetry|"
        r"PublishMemoryResidencyTelemetry|HostTrimReclaimCallback|RegisterHostTrimCallback|"
        r"EvaluatePressureAndPublishResidency|HostMemoryTrimCoordinator|MemoryDomainResidencyReport",
        re.I,
    )
    shipping_tus = (
        MODULE / "ai_probe.cpp",
        MODULE / "compiler.cpp",
        MODULE / "png.cpp",
        DIAG_MODULE / "memory_pressure.cpp",
        DIAG_MODULE / "telemetry.cpp",
    )
    leaked_total = 0
    for tu in shipping_tus:
        obj = out / f"ship_tu_{tu.stem}.o"
        run(f"ship_tu_{tu.stem}", "em++", *FLAGS, *inc_private, "-DNOVA_SHIPPING=1", "-c", tu, "-o", obj)
        _, nm_out = run(f"ship_tu_{tu.stem}_nm", nm_tool, "-C", obj)
        syms = extract_symbol_lines(nm_out)
        bad = [s for s in syms if leak_pattern.search(s)]
        leaked_total += len(bad)
        require(not bad, f"Shipping TU {tu.name} leaked symbols: {bad}")

    # 6. Build and run Dev WASM test suite + Shipping WASM test binary via CMake + Ninja.
    build_dev = out / "build_dev"
    build_dev.mkdir(parents=True, exist_ok=True)
    cmake_src = out / "cmake_harness"
    cmake_src.mkdir(parents=True, exist_ok=True)
    (cmake_src / "CMakeLists.txt").write_text(
        "cmake_minimum_required(VERSION 3.22)\n"
        "project(NovaAiProbeWave3 LANGUAGES C CXX)\n"
        "set(NOVA_STRICT_WARNINGS ON)\n"
        "set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL \"\" FORCE)\n"
        "set(NOVA_BUILD_DIAGNOSTICS_TESTS OFF CACHE BOOL \"\" FORCE)\n"
        "set(NOVA_BUILD_AI_PROBE_TESTS OFF CACHE BOOL \"\" FORCE)\n"
        f"set(CMAKE_SOURCE_DIR \"{ROOT.as_posix()}\")\n"
        f"include(\"{(ROOT / 'cmake/NovaFoundation.cmake').as_posix()}\")\n"
        "set(CMAKE_SOURCE_DIR \"${CMAKE_CURRENT_SOURCE_DIR}\")\n"
        f"add_subdirectory(\"{(ROOT / 'engine/platform/core').as_posix()}\" platform EXCLUDE_FROM_ALL)\n"
        f"add_subdirectory(\"{(ROOT / 'engine/kernel').as_posix()}\" kernel EXCLUDE_FROM_ALL)\n"
        f"add_subdirectory(\"{(ROOT / 'engine/scene').as_posix()}\" scene EXCLUDE_FROM_ALL)\n"
        "foreach(part camera/2d input extension scripting diagnostics ai_probe)\n"
        f"    add_subdirectory(\"{(ROOT / 'engine').as_posix()}/${{part}}\" \"${{part}}\" EXCLUDE_FROM_ALL)\n"
        "endforeach()\n"
        f"add_executable(nova_ai_probe_telemetry_tests \"{(HERE / 'test_ai_probe_telemetry.cpp').as_posix()}\")\n"
        "target_link_libraries(nova_ai_probe_telemetry_tests PRIVATE nova_ai_probe nova_diagnostics)\n"
        "nova_apply_own_target_options(nova_ai_probe_telemetry_tests)\n"
        "target_compile_options(nova_ai_probe_telemetry_tests PRIVATE -ffp-contract=off)\n"
        "target_link_options(nova_ai_probe_telemetry_tests PRIVATE -O2 \"-Wl,-Map=${CMAKE_BINARY_DIR}/nova_ai_probe_telemetry_tests.map\" "
        "-sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1 -sSTACK_OVERFLOW_CHECK=2 -sALLOW_MEMORY_GROWTH=1)\n"
        "set_target_properties(nova_ai_probe_telemetry_tests PROPERTIES SUFFIX \".js\")\n"
        f"add_executable(nova_ai_probe_shipping_tests \"{(HERE / 'test_ai_probe_shipping.cpp').as_posix()}\")\n"
        f"target_include_directories(nova_ai_probe_shipping_tests PRIVATE \"{(ROOT / 'engine/ai_probe').as_posix()}\")\n"
        "target_compile_definitions(nova_ai_probe_shipping_tests PRIVATE NOVA_SHIPPING=1)\n"
        "target_link_libraries(nova_ai_probe_shipping_tests PRIVATE nova_scripting)\n"
        "nova_apply_own_target_options(nova_ai_probe_shipping_tests)\n"
        "target_compile_options(nova_ai_probe_shipping_tests PRIVATE -ffp-contract=off)\n"
        "target_link_options(nova_ai_probe_shipping_tests PRIVATE -O2 \"-Wl,-Map=${CMAKE_BINARY_DIR}/nova_ai_probe_shipping_tests.map\" "
        "-sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1 -sSTACK_OVERFLOW_CHECK=2 -sALLOW_MEMORY_GROWTH=1)\n"
        "set_target_properties(nova_ai_probe_shipping_tests PROPERTIES SUFFIX \".js\")\n",
        encoding="utf-8",
    )

    run(
        "cmake_configure",
        "emcmake",
        "cmake",
        "-G",
        "Ninja",
        "-S",
        cmake_src,
        "-B",
        build_dev,
        "-DCMAKE_BUILD_TYPE=Release",
    )
    run(
        "cmake_build",
        "cmake",
        "--build",
        build_dev,
        "--target",
        "nova_ai_probe_telemetry_tests",
        "nova_ai_probe_shipping_tests",
        "--parallel",
        "6",
    )

    # 7. Run telemetry tests twice for determinism and validate JSON payloads with Python json.loads.
    tel_js = build_dev / "nova_ai_probe_telemetry_tests.js"
    _, out1 = run("run_telemetry_1", "node", tel_js)
    _, out2 = run("run_telemetry_2", "node", tel_js)
    print(out1, flush=True)
    require(out1 == out2, "non-deterministic telemetry test output across repeated runs")
    require(
        bool(re.search(r"NOVA_AI_PROBE_TELEMETRY_TESTS checks=\d+ failures=0 leaks=0", out1)),
        "telemetry test summary check failed",
    )

    parsed_payloads: dict[str, dict] = {}
    for prefix in ("JSON_BASELINE ", "JSON_PARTIAL ", "JSON_FULL "):
        line = next((ln for ln in out1.splitlines() if ln.startswith(prefix)), None)
        require(line is not None, f"missing {prefix.strip()} output line")
        parsed_payloads[prefix.strip()] = json.loads(line[len(prefix) :])

    baseline = parsed_payloads["JSON_BASELINE"]
    for absent in ("jobs", "uiTheme", "vfx", "scripting", "memoryResidency", "frameTiming", "renderBatchShader"):
        require(absent not in baseline, f"baseline InspectSceneJson unexpectedly contained {absent}")

    partial = parsed_payloads["JSON_PARTIAL"]
    require("jobs" in partial and "vfx" in partial, "partial InspectSceneJson missing jobs/vfx")
    require(
        "uiTheme" not in partial
        and "scripting" not in partial
        and "memoryResidency" not in partial
        and "frameTiming" not in partial
        and "renderBatchShader" not in partial,
        "partial InspectSceneJson leaked unpopulated keys",
    )

    full = parsed_payloads["JSON_FULL"]
    require(full["jobs"]["requestedPolicy"] == -1, "full jobs.requestedPolicy mismatch")
    require(full["jobs"]["activeWorkers"] == 4, "full jobs.activeWorkers mismatch")
    require(full["jobs"]["claimed"] == "9007199254741001", "full jobs.claimed lossless mismatch")
    require(full["jobs"]["queuePeak"] == 24, "full jobs.queuePeak mismatch")
    require(full["uiTheme"]["activeThemeId"] == 'high_contrast_"v2"\\dark', "full uiTheme.activeThemeId unescape mismatch")
    require(full["uiTheme"]["colorEmojiGlyphCount"] == 21, "full uiTheme.colorEmojiGlyphCount mismatch")
    require(full["uiTheme"]["virtualListActiveCount"] == 3, "full uiTheme.virtualListActiveCount mismatch")
    require(full["uiTheme"]["activeToastCount"] == 2, "full uiTheme.activeToastCount mismatch")
    require(full["vfx"]["activeInstances"] == 64, "full vfx.activeInstances mismatch")
    require(full["vfx"]["activeGpuGroups"] == 5, "full vfx.activeGpuGroups mismatch")
    require(full["vfx"]["activeCpuGroups"] == 2, "full vfx.activeCpuGroups mismatch")
    require(full["vfx"]["droppedSpawns"] == "11", "full vfx.droppedSpawns mismatch")
    require(full["vfx"]["fallbackCount"] == "3", "full vfx.fallbackCount mismatch")
    require(full["scripting"]["lastReloadDurationUs"] == "850", "full scripting.lastReloadDurationUs mismatch")
    require(full["scripting"]["structuredErrorCount"] == 1, "full scripting.structuredErrorCount mismatch")
    require(full["scripting"]["activeAliasCount"] == 8, "full scripting.activeAliasCount mismatch")
    require("memoryResidency" in full, "full InspectSceneJson missing memoryResidency")
    mem_res = full["memoryResidency"]
    require(mem_res["totalActiveBytes"] == "9007199254742124", "full memoryResidency.totalActiveBytes lossless mismatch")
    require(mem_res["globalPeakBytes"] == "9007199254749000", "full memoryResidency.globalPeakBytes lossless mismatch")
    require(mem_res["liveAllocCount"] == "4220", "full memoryResidency.liveAllocCount mismatch")
    require(mem_res["refusedFreeRetries"] == "4", "full memoryResidency.refusedFreeRetries mismatch")
    require(mem_res["lastTrimReclaimedBytes"] == "1048576", "full memoryResidency.lastTrimReclaimedBytes mismatch")
    require(mem_res["lastTrimSkippedPinnedPools"] == 2, "full memoryResidency.lastTrimSkippedPinnedPools mismatch")
    require(
        mem_res["sizeHistogram"] == ["64", "256", "1024", "4096", "16384", "65536", "262144", "524288"],
        "full memoryResidency.sizeHistogram mismatch",
    )
    require("frameTiming" in full, "full InspectSceneJson missing frameTiming")
    ft = full["frameTiming"]
    require(ft["p50Us"] == "16667", "full frameTiming.p50Us mismatch")
    require(ft["p95Us"] == "18400", "full frameTiming.p95Us mismatch")
    require(ft["p99Us"] == "25100", "full frameTiming.p99Us mismatch")
    require(ft["maxUs"] == "9007199254743124", "full frameTiming.maxUs lossless mismatch")
    require(ft["meanUs"] == "17050", "full frameTiming.meanUs mismatch")
    require(ft["sampleCount"] == 120, "full frameTiming.sampleCount mismatch")
    require(ft["hitstopActive"] is True, "full frameTiming.hitstopActive mismatch")
    require(ft["timeScaleMilli"] == 500, "full frameTiming.timeScaleMilli mismatch")
    require("renderBatchShader" in full, "full InspectSceneJson missing renderBatchShader")
    rbs = full["renderBatchShader"]
    require(rbs["totalBatches"] == 14, "full renderBatchShader.totalBatches mismatch")
    require(rbs["mergedDrawCalls"] == 128, "full renderBatchShader.mergedDrawCalls mismatch")
    require(rbs["breaksByTexture"] == 6, "full renderBatchShader.breaksByTexture mismatch")
    require(rbs["breaksByPipeline"] == 2, "full renderBatchShader.breaksByPipeline mismatch")
    require(rbs["breaksByBlend"] == 3, "full renderBatchShader.breaksByBlend mismatch")
    require(rbs["breaksByScissorClip"] == 1, "full renderBatchShader.breaksByScissorClip mismatch")
    require(rbs["psoCacheHits"] == "9007199254744124", "full renderBatchShader.psoCacheHits lossless mismatch")
    require(rbs["psoPrewarmHits"] == "48", "full renderBatchShader.psoPrewarmHits mismatch")
    require(rbs["psoColdCompiles"] == "2", "full renderBatchShader.psoColdCompiles mismatch")
    require(rbs["psoMaxColdCompileUs"] == "3750", "full renderBatchShader.psoMaxColdCompileUs mismatch")

    # 8. Run Shipping binary & verify WASM imports + link map purity.
    ship_js = build_dev / "nova_ai_probe_shipping_tests.js"
    _, ship_out = run("run_shipping", "node", ship_js)
    print(ship_out, flush=True)
    require("NOVA_AI_PROBE_SHIPPING_TESTS checks=2 failures=0 leaks=0" in ship_out, "shipping test failed")

    # Verify shipping binary object file has 0 leaked symbols.
    ship_objs = list(build_dev.rglob("*test_ai_probe_shipping*.o"))
    require(bool(ship_objs), "shipping test object file not found")
    for obj in ship_objs:
        _, nm_out = run(f"ship_bin_{obj.stem}_nm", nm_tool, "-C", obj)
        bad = [s for s in extract_symbol_lines(nm_out) if leak_pattern.search(s)]
        leaked_total += len(bad)
        require(not bad, f"shipping test object {obj} leaked symbols: {bad}")

    for target_name in ("nova_ai_probe_telemetry_tests", "nova_ai_probe_shipping_tests"):
        link_map = (build_dev / f"{target_name}.map").read_text(errors="replace")
        require(
            not re.search(
                r"libnova_(?:rhi|render_core|renderer_2d|renderer_3d|ui|vfx|editor\w*)\.a\(|vulkan-1|opengl32|d3d12|glfw|SDL2",
                link_map,
                re.I,
            ),
            f"{target_name} link map contains forbidden dependency",
        )
        imp_script = (
            "const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));"
            "console.log(JSON.stringify(WebAssembly.Module.imports(m)))"
        )
        _, imp_raw = run(f"{target_name}_imports", "node", "-e", imp_script, build_dev / f"{target_name}.wasm")
        imports = json.loads(imp_raw)
        require(
            all(item["name"] in ALLOWED_WASM_IMPORTS for item in imports),
            f"{target_name} unexpected wasm imports: {imports}",
        )

    (out / "summary.json").write_text(
        json.dumps(
            {
                "status": "PASS",
                "sources_checked": len(own_sources),
                "shipping_negative_cases": len(neg_cases),
                "shipping_leaked_symbols": leaked_total,
                "deterministic": True,
                "json_sections_verified": [
                    "jobs",
                    "uiTheme",
                    "vfx",
                    "scripting",
                    "memoryResidency",
                    "frameTiming",
                    "renderBatchShader",
                ],
            },
            indent=2,
        ),
        encoding="utf-8",
    )
    print(
        f"PASS ai_probe_wave12_telemetry sources={len(own_sources)} shipping_leaked_symbols={leaked_total} "
        "deterministic=true sections=jobs,uiTheme,vfx,scripting,memoryResidency,frameTiming,renderBatchShader"
    )


if __name__ == "__main__":
    main()
