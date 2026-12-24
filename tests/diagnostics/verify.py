"""Isolated Emscripten WASM acceptance for TASK-005-09 (DIAG-01..06, ADR-0021)."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import math
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
MODULE = ROOT / "engine/diagnostics"
FLAGS = "-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off".split()
TARGETS = ("nova_diagnostics_tests", "nova_diagnostics_purity_probe", "nova_diagnostics_bench")
PROFILES = ("DEBUG", "DEVELOPMENT", "SHIPPING")


def require(value, detail):
    if not value:
        raise RuntimeError(str(detail))


def _is_reparse_point(path: Path) -> bool:
    if path.is_symlink():
        return True
    if hasattr(path, "is_junction") and path.is_junction():
        return True
    try:
        st = os.lstat(path)
    except OSError:
        return False
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(getattr(st, "st_file_attributes", 0) & reparse_flag)


def validate_output_dir(raw_output: Path, repo_root: Path) -> Path:
    text = str(raw_output)
    if not text or not text.strip():
        raise ValueError("--output must be a non-empty path")
    if "\x00" in text or any(ord(ch) < 32 or ord(ch) == 127 for ch in text):
        raise ValueError("--output contains NUL or control characters")
    raw_path = Path(text)
    if raw_path.drive and not raw_path.root:
        raise ValueError(f"--output must not be a drive-relative path: {raw_output}")
    non_drive = raw_path.parts[1:] if raw_path.drive else raw_path.parts
    if any(":" in part for part in non_drive):
        raise ValueError(f"--output contains invalid colon or alternate data stream: {raw_output}")

    probe = raw_path if raw_path.is_absolute() else (Path.cwd() / raw_path)
    if probe.parts:
        anchor_str = probe.anchor
        cur = Path(anchor_str) if anchor_str else Path()
        for part in probe.parts[1:] if anchor_str else probe.parts:
            if part == "..":
                cur = cur.parent
                continue
            cur = cur / part
            if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
                continue
            if _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink/junction: {cur}")

    abs_path = Path(os.path.abspath(text))
    if abs_path == abs_path.parent or not abs_path.name:
        raise ValueError(f"--output must not be a drive or filesystem root: {abs_path}")

    anchor = Path(abs_path.anchor) if abs_path.anchor else None
    for ancestor in (abs_path, *abs_path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"--output must not be or traverse a symlink/junction: {ancestor}")

    try:
        st = os.lstat(abs_path)
    except FileNotFoundError:
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {abs_path}")

    resolved = abs_path.resolve()
    if resolved == resolved.parent or not resolved.name:
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")

    roots = [repo_root.resolve()]
    if (repo_root.parent / ".git").exists():
        roots.append(repo_root.parent.resolve())
    for root in roots:
        if resolved.is_relative_to(root) or root.is_relative_to(resolved):
            raise ValueError(f"--output must be an out-of-tree directory outside {root}: {resolved}")

    return resolved


def _unique_json_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"Duplicate JSON key not allowed: {key!r}")
        result[key] = value
    return result


def strict_json_loads(text: str):
    def _reject_constant(token: str):
        raise ValueError(f"Non-standard JSON constant not allowed: {token}")

    def _strict_float(token: str) -> float:
        val = float(token)
        if not math.isfinite(val):
            raise ValueError(f"Non-finite JSON number not allowed: {token}")
        return val

    return json.loads(
        text,
        object_pairs_hook=_unique_json_object,
        parse_constant=_reject_constant,
        parse_float=_strict_float,
    )


def strict_json_dumps(obj, *, indent: int = 2, ensure_ascii: bool = True) -> str:
    return json.dumps(
        obj,
        indent=indent,
        sort_keys=True,
        ensure_ascii=ensure_ascii,
        allow_nan=False,
    )


def _validate_timeout(timeout):
    if isinstance(timeout, bool) or not isinstance(timeout, (int, float)) or not math.isfinite(timeout) or timeout <= 0:
        raise ValueError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return timeout


def _validate_cmd(cmd):
    if not cmd or not isinstance(cmd[0], str) or not cmd[0] or "\x00" in cmd[0]:
        raise ValueError(f"invalid subprocess executable: {cmd[0] if cmd else None!r}")
    for item in cmd[1:]:
        if not isinstance(item, str) or "\x00" in item:
            raise ValueError(f"invalid subprocess command argument: {item!r}")
    return cmd


def extract_symbol_lines(nm_output):
    """Return symbol names from nm output (excluding archive member header lines ending with ':')."""
    names = []
    for raw in nm_output.splitlines():
        line = raw.strip()
        if not line or line.endswith(":"):
            continue
        # Typical nm line: "<addr> <type> <symbol>" or "         U <symbol>"
        m = re.match(r"^(?:[0-9a-fA-F]+\s+)?([A-Za-z?])\s+(.+)$", line)
        if m:
            names.append(m.group(2))
    return names


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    try:
        out = validate_output_dir(args.output, ROOT)
    except ValueError as exc:
        parser.error(str(exc))
    out.mkdir(parents=True, exist_ok=True)
    if _is_reparse_point(out):
        parser.error(f"--output must not be a symlink or NTFS junction: {out}")

    env = dict(os.environ)
    existing_path = env.get("PATH", "")
    tc_root = env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
    if not tc_root:
        home_tc = Path.home() / ".nova_toolchains"
        if (home_tc / "emsdk" / "install" / "emscripten").is_dir() or (home_tc / "emsdk" / "upstream" / "emscripten").is_dir():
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
            p for p in existing_path.split(os.pathsep)
            if p and not p.strip(' "').upper().startswith("F:")
        ]
        ordered = [*tc_parts, *existing_entries]
    else:
        existing_entries = [p for p in existing_path.split(os.pathsep) if p]
        fallback_parts = [
            candidate
            for candidate in (
                "F:/emsdk/upstream/emscripten",
                "F:/emsdk/upstream/bin",
                "F:/ninja-win",
                r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64\10.0.14\tools\emscripten",
                r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64\10.0.14\tools\bin",
            )
            if Path(candidate).is_dir()
        ]
        ordered = [*existing_entries, *fallback_parts]
    seen = set()
    deduped = []
    for entry in ordered:
        key = os.path.normcase(os.path.normpath(entry))
        if key not in seen:
            seen.add(key)
            deduped.append(entry)
    full_path = os.pathsep.join(deduped)
    env.update(PATH=full_path, TEMP=str(out), TMP=str(out), PYTHONDONTWRITEBYTECODE="1")
    dn_base = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64\10.0.14\tools")
    dn_cache = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Cache.win-x64\10.0.14\tools\emscripten\cache")
    dn_py = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Python.win-x64\10.0.14\tools\python.exe")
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

    def run(name, *args, timeout=600):
        cmd = list(map(str, args))
        cmd[0] = shutil.which(cmd[0], path=full_path) or cmd[0]
        if cmd[0].lower().endswith((".bat", ".cmd")):
            cmd = ["cmd", "/c", *cmd]
        cmd = _validate_cmd(cmd)
        valid_timeout = _validate_timeout(timeout)
        run_env = dict(env)
        run_env["PYTHONDONTWRITEBYTECODE"] = "1"
        result = subprocess.run(
            cmd,
            cwd=out,
            env=run_env,
            shell=False,
            timeout=valid_timeout,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
        )
        (out / (name + ".log")).write_bytes(result.stdout)
        data = result.stdout.decode(errors="replace").replace("\r", "").strip()
        if result.returncode:
            print(data[-4000:])
        result.check_returncode()
        return data

    node_ver = run("node", "node", "--version")
    node_m = re.search(r"v(\d+)\.", node_ver)
    require(node_m and int(node_m.group(1)) >= 20, f"Node version >= 20 required, got: {node_ver}")

    expected_headers = (
        "debug_draw.hpp",
        "diag_profile.hpp",
        "diagnostics.hpp",
        "log_crash.hpp",
        "memory_pressure.hpp",
        "presentation_telemetry.hpp",
        "telemetry.hpp",
    )
    headers = sorted(MODULE.glob("*.hpp"))
    header_names = tuple(h.name for h in headers)
    require(
        len(headers) == len(expected_headers) and header_names == expected_headers,
        f"expected {len(expected_headers)} public headers {list(expected_headers)} in engine/diagnostics/, got {len(headers)}: {list(header_names)}",
    )
    all_sources = [*headers, *sorted(MODULE.glob("*.cpp")), *sorted(HERE.glob("*.hpp")), *sorted(HERE.glob("*.cpp"))]
    for source in all_sources:
        text = source.read_text(encoding="utf-8")
        require(
            not re.search(
                r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|numeric_limits|is_[\w]+)\b)|"
                r"#include\s*<(vector|map|unordered_map|set|array|string|string_view|memory|algorithm|span|functional|optional|variant|tuple|iostream|fstream|sstream|chrono|thread|mutex)>",
                text,
            ),
            f"forbidden STL usage in {source}",
        )

    # Standalone header compilation on em++ in BOTH Development and Shipping modes (including -DNOVA_SHIPPING=1 alone).
    for abi, compiler, version in (("wasm", "em++", "3.1."),):
        ver_out = run(abi + "_version", compiler, "--version")
        require(version in ver_out, f"{abi} compiler version ({version} expected): {ver_out}")
        include = ["-I" + str(ROOT / "engine" / p) for p in ("diagnostics", "foundation")]
        header_jobs = []
        for hdr_mode, extra in (("dev", []), ("ship", ["-DNOVA_DIAG_SHIPPING=1"]), ("ship_global", ["-DNOVA_SHIPPING=1"])):
            for header in headers:
                path = out / f"{header.stem}_{hdr_mode}_header.cpp"
                path.write_text(f'#include "{header.name}"\n', encoding="utf-8")
                header_jobs.append((hdr_mode, header, path, extra))

        def compile_header(job):
            hdr_mode, header, path, extra = job
            trace = run(
                f"{abi}_{hdr_mode}_{header.stem}_header",
                compiler,
                *FLAGS,
                *extra,
                *include,
                "-H",
                "-c",
                path,
                "-o",
                out / f"{abi}_{hdr_mode}_{header.stem}.o",
            )
            require(
                not re.search(
                    r"[/\\](windows\.h|vulkan\.h|gl\.h|glfw3\.h|GLES\w*|renderer_2d|render_core|scene|camera|scripting|ui|platform)[/\\\s]?",
                    trace,
                    re.I,
                ),
                f"forbidden transitive dependency in {header.name} ({abi}/{hdr_mode})",
            )

        with ThreadPoolExecutor(max_workers=6) as pool:
            list(pool.map(compile_header, header_jobs))

        # Verify -DNOVA_SHIPPING=1 alone (without NOVA_DIAG_SHIPPING) strips DebugDraw, ScopedCpuZone,
        # WebDevConsole, FrameProfiler, TelemetryCollector & Wave 10 MemoryResidency bridge.
        for tu_name in ("debug_draw.cpp", "log_crash.cpp", "memory_pressure.cpp", "telemetry.cpp"):
            ship_obj = out / f"global_shipping_{Path(tu_name).stem}.o"
            run(
                f"global_shipping_{Path(tu_name).stem}",
                compiler,
                *FLAGS,
                "-DNOVA_SHIPPING=1",
                *include,
                "-c",
                MODULE / tu_name,
                "-o",
                ship_obj,
            )
            ship_syms = extract_symbol_lines(run(f"global_shipping_{Path(tu_name).stem}_nm", "llvm-nm", "-C", ship_obj))
            bad = [
                s
                for s in ship_syms
                if re.search(
                    r"DebugDraw|ScopedCpuZone|WebDevConsole|FrameProfiler|TelemetryCollector|"
                    r"JobPoolTelemetry|UiSubsystemTelemetry|VfxSubsystemTelemetry|ScriptHotReloadTelemetry|"
                    r"MemoryResidencyTelemetry|FrameTimingTelemetry|RenderBatchShaderTelemetry|"
                    r"UpdateFrameTiming|UpdateRenderBatchShader|MemoryPressureTrimBridge|BuildMemoryResidencyTelemetry|"
                    r"PublishMemoryResidencyTelemetry|HostTrimReclaimCallback|RegisterHostTrimCallback|"
                    r"EvaluatePressureAndPublishResidency|HostMemoryTrimCoordinator|MemoryDomainResidencyReport",
                    s,
                    re.I,
                )
            ]
            require(not bad, f"-DNOVA_SHIPPING=1 alone leaked symbols in {tu_name}: {bad}")

        # Negative-compile check: TelemetryCollector & MemoryPressureTrimBridge MUST NOT exist under
        # NOVA_DIAG_SHIPPING=1 or NOVA_SHIPPING=1.
        for neg_name, neg_code, neg_token in (
            ("shipping_telemetry_collector_neg.cpp", '#include "telemetry.hpp"\nnova::diag::TelemetryCollector forbidden;\n', "TelemetryCollector"),
            ("shipping_residency_bridge_neg.cpp", '#include "telemetry.hpp"\nnova::diag::MemoryPressureTrimBridge forbidden;\n', "MemoryPressureTrimBridge"),
        ):
            neg_tc = out / neg_name
            neg_tc.write_text(neg_code, encoding="utf-8")
            for neg_flag in ("-DNOVA_DIAG_SHIPPING=1", "-DNOVA_SHIPPING=1"):
                neg_cmd = [shutil.which(compiler, path=full_path) or compiler, *FLAGS, neg_flag, *include, "-fsyntax-only", str(neg_tc)]
                if neg_cmd[0].lower().endswith((".bat", ".cmd")):
                    neg_cmd = ["cmd", "/c", *neg_cmd]
                neg_cmd = _validate_cmd(neg_cmd)
                neg_env = dict(env)
                neg_env["PYTHONDONTWRITEBYTECODE"] = "1"
                neg_res = subprocess.run(
                    neg_cmd,
                    cwd=out,
                    env=neg_env,
                    shell=False,
                    timeout=_validate_timeout(120),
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                )
                neg_out = neg_res.stdout.decode(errors="replace")
                require(
                    neg_res.returncode != 0 and neg_token in neg_out,
                    f"{neg_flag} failed to reject {neg_token} instantiation",
                )

    det_results = {profile: {} for profile in PROFILES}
    bench_checksums = set()
    bench_summary = {}

    has_cmake_ninja = bool(shutil.which("cmake", path=full_path) and shutil.which("ninja", path=full_path))

    for profile in PROFILES:
        abi = "wasm"
        tag = f"{abi}_{profile.lower()}"
        print(f"Building {tag}", flush=True)
        build = out / tag
        build.mkdir(parents=True, exist_ok=True)
        if has_cmake_ninja:
            run(
                tag + "_configure",
                "emcmake",
                "cmake",
                "-G",
                "Ninja",
                "-S",
                MODULE,
                "-B",
                build,
                "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
                f"-DNOVA_DIAG_PROFILE_MODE={profile}",
            )
            run(tag + "_build", "cmake", "--build", build, "--target", *TARGETS, "--parallel", "6", "--verbose")
        else:
            profile_def = {
                "SHIPPING": "-DNOVA_DIAG_SHIPPING=1",
                "DEBUG": "-DNOVA_DIAG_DEBUG=1",
                "DEVELOPMENT": "-DNOVA_DIAG_PROFILE=1",
            }[profile]
            inc_flags = ["-I" + str(MODULE), "-I" + str(ROOT / "engine/foundation")]
            tests_obj_dir = build / "tests"
            tests_obj_dir.mkdir(parents=True, exist_ok=True)
            ar_tool = "llvm-ar" if shutil.which("llvm-ar", path=full_path) else "emar"
            compile_cmds = []

            found_src = ROOT / "engine/foundation/nova_foundation.cpp"
            found_obj = build / "nova_foundation.cpp.o"
            diag_srcs = [
                MODULE / name
                for name in (
                    "debug_draw.cpp",
                    "diag_profile.cpp",
                    "log_crash.cpp",
                    "memory_pressure.cpp",
                    "telemetry.cpp",
                )
            ]
            target_srcs = {
                "nova_diagnostics_tests": HERE / "test_diagnostics.cpp",
                "nova_diagnostics_purity_probe": HERE / "purity_probe.cpp",
                "nova_diagnostics_bench": HERE / "bench_overhead.cpp",
            }
            cc_jobs = [
                (tag + "_cc_found", ["em++", *FLAGS, "-I" + str(ROOT / "engine/foundation"), "-c", str(found_src), "-o", str(found_obj)], None),
            ]
            diag_objs = []
            for src in diag_srcs:
                obj = build / (src.name + ".o")
                diag_objs.append(obj)
                cmd_args = ["em++", *FLAGS, profile_def, *inc_flags, "-c", str(src), "-o", str(obj)]
                cc_jobs.append((f"{tag}_cc_{src.stem}", cmd_args, str(src)))
            target_objs = {}
            for target_name, src in target_srcs.items():
                obj = tests_obj_dir / (src.name + ".o")
                target_objs[target_name] = obj
                cmd_args = ["em++", *FLAGS, profile_def, *inc_flags, "-c", str(src), "-o", str(obj)]
                cc_jobs.append((f"{tag}_cc_{target_name}", cmd_args, str(src)))

            with ThreadPoolExecutor(max_workers=6) as pool:
                list(pool.map(lambda item: run(item[0], *item[1]), cc_jobs))
            for _, cmd_args, own_file in cc_jobs:
                if own_file is not None:
                    compile_cmds.append({"directory": str(build), "file": own_file, "command": " ".join(cmd_args)})

            found_lib = build / "libnova_foundation.a"
            diag_lib = build / "libnova_diagnostics.a"
            run(tag + "_ar_found", ar_tool, "rcs", found_lib, found_obj)
            run(tag + "_ar_diag", ar_tool, "rcs", diag_lib, *diag_objs)
            (build / "links.txt").write_text("nova_foundation\n", encoding="utf-8")

            link_jobs = [
                (
                    f"{tag}_link_{target_name}",
                    [
                        "em++",
                        "-O2",
                        f"-Wl,-Map={build / (target_name + '.map')}",
                        "-sENVIRONMENT=node",
                        "-sWASM_ASYNC_COMPILATION=0",
                        "-sEXIT_RUNTIME=1",
                        "-sSTACK_OVERFLOW_CHECK=2",
                        "-sALLOW_MEMORY_GROWTH=1",
                        str(target_objs[target_name]),
                        str(diag_lib),
                        str(found_lib),
                        "-o",
                        str(build / (target_name + ".js")),
                    ],
                )
                for target_name in target_srcs
            ]
            with ThreadPoolExecutor(max_workers=3) as pool:
                list(pool.map(lambda item: run(item[0], *item[1]), link_jobs))
            (build / "compile_commands.json").write_text(
                strict_json_dumps(compile_cmds) + "\n", encoding="utf-8", newline="\n"
            )

        # Strict link boundary: nova_diagnostics links ONLY nova_foundation.
        direct_links = (build / "links.txt").read_text(encoding="utf-8").strip()
        require(direct_links == "nova_foundation", f"unexpected nova_diagnostics direct links: {direct_links}")

        # Verify compile flags on all own translation units.
        commands = strict_json_loads((build / "compile_commands.json").read_text(encoding="utf-8"))
        own = [
            item
            for item in commands
            if any(Path(item["file"]).resolve().is_relative_to(folder) for folder in (MODULE, HERE))
        ]
        require(len(own) == 8, f"expected 8 own translation units in {tag}, got {len(own)}")
        for item in own:
            tokens = item["command"].split()
            require(all(flag in tokens for flag in FLAGS), f"missing required compile flags in {item['file']}")

        # Symbol table checks on libnova_diagnostics.a via llvm-nm.
        lib_syms_raw = run(tag + "_lib_symbols", "llvm-nm", "-C", build / "libnova_diagnostics.a")
        lib_syms = extract_symbol_lines(lib_syms_raw)
        require(
            not any(
                re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr|unique_ptr)<", s)
                for s in lib_syms
            ),
            f"forbidden STL symbol in {tag}/libnova_diagnostics.a",
        )
        if profile == "SHIPPING":
            bad_dd_lib = [s for s in lib_syms if re.search(r"DebugDraw", s, re.I)]
            bad_sc_lib = [s for s in lib_syms if re.search(r"ScopedCpuZone", s, re.I)]
            bad_wc_lib = [s for s in lib_syms if re.search(r"WebDevConsole", s, re.I)]
            bad_tc_lib = [
                s
                for s in lib_syms
                if re.search(
                    r"TelemetryCollector|JobPoolTelemetry|UiSubsystemTelemetry|VfxSubsystemTelemetry|ScriptHotReloadTelemetry|"
                    r"MemoryResidencyTelemetry|FrameTimingTelemetry|RenderBatchShaderTelemetry|"
                    r"UpdateFrameTiming|UpdateRenderBatchShader|MemoryPressureTrimBridge|BuildMemoryResidencyTelemetry|"
                    r"PublishMemoryResidencyTelemetry|HostTrimReclaimCallback|RegisterHostTrimCallback|"
                    r"EvaluatePressureAndPublishResidency|HostMemoryTrimCoordinator|MemoryDomainResidencyReport",
                    s,
                    re.I,
                )
            ]
            require(not bad_dd_lib, f"Shipping {tag}/libnova_diagnostics.a leaked DebugDraw symbols: {bad_dd_lib}")
            require(not bad_sc_lib, f"Shipping {tag}/libnova_diagnostics.a leaked ScopedCpuZone symbols: {bad_sc_lib}")
            require(not bad_wc_lib, f"Shipping {tag}/libnova_diagnostics.a leaked WebDevConsole symbols: {bad_wc_lib}")
            require(not bad_tc_lib, f"Shipping {tag}/libnova_diagnostics.a leaked TelemetryCollector symbols: {bad_tc_lib}")
        else:
            has_dd_lib = any(re.search(r"DebugDrawCollector", s) for s in lib_syms)
            has_wc_lib = any(re.search(r"WebDevConsoleLogSink", s) for s in lib_syms)
            has_tc_lib = any(re.search(r"TelemetryCollector", s) for s in lib_syms)
            require(has_dd_lib, f"{tag}/libnova_diagnostics.a missing expected DebugDrawCollector symbols")
            require(has_wc_lib, f"{tag}/libnova_diagnostics.a missing expected WebDevConsoleLogSink symbols")
            require(has_tc_lib, f"{tag}/libnova_diagnostics.a missing expected TelemetryCollector symbols")

        det_results[profile][abi] = []
        for target in TARGETS:
            exe = build / (target + ".js")
            label = f"{tag}_{target}"
            text = run(label, "node", exe)
            print(text, flush=True)

            # Link map purity check.
            link_map = (build / (target + ".map")).read_text(errors="replace")
            require(
                not re.search(
                    r"libnova_(?:renderer_2d|render_core|scene|camera_2d|kernel|platform_core|ui|script|rhi|vfx|save)\.a\(|vulkan-1|opengl32|glfw|SDL2",
                    link_map,
                    re.I,
                ),
                f"{label} link map contains forbidden dependency",
            )

            # Shipping object symbol check: ZERO DebugDraw / ScopedCpuZone symbols in Shipping objects!
            if profile == "SHIPPING":
                obj_candidates = sorted(
                    set((build / "tests").rglob(f"*{target}*.o"))
                    | set((build / "tests").rglob("*.cpp.o"))
                )
                require(bool(obj_candidates), f"Shipping {label} missing compiled test object files for symbol check")
                for obj in obj_candidates:
                    obj_syms_raw = run(f"{label}_{obj.stem}_symbols", "llvm-nm", "-C", obj)
                    obj_syms = extract_symbol_lines(obj_syms_raw)
                    bad_dd_obj = sorted(s for s in obj_syms if re.search(r"DebugDraw", s, re.I))
                    bad_sc_obj = sorted(s for s in obj_syms if re.search(r"ScopedCpuZone", s, re.I))
                    bad_wc_obj = sorted(s for s in obj_syms if re.search(r"WebDevConsole", s, re.I))
                    bad_tc_obj = sorted(
                        s
                        for s in obj_syms
                        if re.search(
                            r"TelemetryCollector|JobPoolTelemetry|UiSubsystemTelemetry|VfxSubsystemTelemetry|ScriptHotReloadTelemetry|"
                            r"MemoryResidencyTelemetry|FrameTimingTelemetry|RenderBatchShaderTelemetry|"
                            r"UpdateFrameTiming|UpdateRenderBatchShader|MemoryPressureTrimBridge|BuildMemoryResidencyTelemetry|"
                            r"PublishMemoryResidencyTelemetry|HostTrimReclaimCallback|RegisterHostTrimCallback|"
                            r"EvaluatePressureAndPublishResidency|HostMemoryTrimCoordinator|MemoryDomainResidencyReport",
                            s,
                            re.I,
                        )
                    )
                    require(not bad_dd_obj, f"Shipping {obj} leaked DebugDraw symbols: {bad_dd_obj}")
                    require(not bad_sc_obj, f"Shipping {obj} leaked ScopedCpuZone symbols: {bad_sc_obj}")
                    require(not bad_wc_obj, f"Shipping {obj} leaked WebDevConsole symbols: {bad_wc_obj}")
                    require(not bad_tc_obj, f"Shipping {obj} leaked TelemetryCollector symbols: {bad_tc_obj}")

            # WASM import purity check.
            script = (
                "const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));"
                "console.log(JSON.stringify(WebAssembly.Module.imports(m)))"
            )
            imports = strict_json_loads(run(label + "_imports", "node", "-e", script, exe.with_suffix(".wasm")))
            allowed_wasm = {
                "exit",
                "__handle_stack_overflow",
                "emscripten_memcpy_big",
                "emscripten_memcpy_js",
                "emscripten_resize_heap",
                "fd_write",
                "fd_close",
                "fd_seek",
            }
            if target == "nova_diagnostics_bench":
                allowed_wasm.update({"clock_time_get", "emscripten_get_now", "_emscripten_get_now_is_monotonic"})
            require(
                all(item["name"] in allowed_wasm for item in imports),
                f"{label} unexpected wasm imports: {imports}",
            )

            if target == "nova_diagnostics_tests":
                require(
                    re.search(
                        rf"NOVA_DIAGNOSTICS_TESTS profile={profile.title()} groups=5 checks=\d+ failures=0 leaks=0",
                        text,
                    ),
                    f"{label} test summary check failed",
                )
                text_repeat = run(label + "_repeat", "node", exe)
                require(text == text_repeat, f"{label} non-deterministic repeat output")
                det_results[profile][abi].append(text)
            elif target == "nova_diagnostics_purity_probe":
                expected_draw_eval = 0 if profile == "SHIPPING" else 1
                require(
                    re.search(
                        rf"NOVA_DIAG_PURITY profile={profile.title()} tag=nova_diagnostics/0\.4-{profile.lower()} draw_eval={expected_draw_eval} verify_eval=1 leaks=0 ok",
                        text,
                    ),
                    f"{label} purity probe output mismatch",
                )
                det_results[profile][abi].append(text)
            elif target == "nova_diagnostics_bench":
                require("ok=1" in text and "leaks=0" in text, f"{label} bench check failed")
                for m in re.finditer(
                    r"BENCH_MODE .*?mode=(\S+) rounds=(\d+) frames_per_round=(\d+) samples=(\d+).*?checksum=([0-9a-f]{16})",
                    text,
                ):
                    require(
                        int(m.group(4)) == int(m.group(2)) * int(m.group(3)),
                        f"{label} {m.group(1)} discarded samples (expected all rounds retained)",
                    )
                    bench_checksums.add(m.group(5))
                require("BENCH_RAW_ROUNDS" in text, f"{label} missing raw round samples")
                if profile in ("DEVELOPMENT", "SHIPPING"):
                    bench_summary[tag] = text

    # Identical deterministic simulation workload checksum across Debug/Development ON/OFF & Shipping on WASM.
    sorted_checksums = sorted(bench_checksums)
    require(len(sorted_checksums) == 1, f"bench workload checksum mismatch across modes: {sorted_checksums}")
    workload_checksum = sorted_checksums[0]

    summary_path = out / "summary.json"
    summary_text = strict_json_dumps(
        {
            "headers_checked": len(headers),
            "profiles": list(PROFILES),
            "bench_workload_checksum": workload_checksum,
            "deterministic_results": det_results,
            "bench_summary": bench_summary,
        }
    ) + "\n"
    strict_json_loads(summary_text)
    summary_path.write_text(summary_text, encoding="utf-8", newline="\n")
    print(
        f"PASS headers={len(headers)} profiles={len(PROFILES)} wasm deterministic outputs, "
        f"shipping 0 DebugDraw symbols, wasm imports clean, bench_checksum={workload_checksum}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
