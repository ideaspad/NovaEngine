"""Reflection ClassDB & Variant hardening and property-regression verifier.

Run from GameEngine root with Python 3.11+:
    python -B tests/harden_reflection/verify.py --output C:/AA/.temp/NovaEngine/unit-harden-7
All temporary builds, logs, and reports are written out-of-tree under --output.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]

sys.path.insert(0, str(ROOT / "scripts"))
try:
    from wasm_link_map import wasm_link_names
finally:
    sys.path.pop(0)
DEFAULT_OUT = Path(r"C:\AA\.temp\NovaEngine\unit-harden-7")
DEFAULT_TOOLCHAIN_ROOT = Path(r"C:\AA\.temp\NovaEngine\TASK-008-03\toolchain")

PROBE_FLAGS = "-std=c++20 -O1 -Wall -Wextra -Werror -fno-rtti -fno-exceptions".split()
NODE_FLAGS = "-sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1".split()

SANITIZER_EXPECT = {
    "undefined": ("-DNOVA_CHECK_UNDEFINED", "runtime error: signed integer overflow"),
    "address": ("-DNOVA_CHECK_ADDRESS", "ERROR: AddressSanitizer: heap-buffer-overflow"),
}

FORBIDDEN_LINK = re.compile(
    r"\b(?:user32|gdi32|vulkan|opengl|webgl|rmlui|d3d(?:9|11|12)|dxgi|"
    r"winmm|xaudio|dsound|wasapi|webaudio|openal|miniaudio|mmdevapi|glfw|sdl2|"
    r"dascript|luajit|quickjs|box2d|jolt|bulletphysics|physx|rapier|liblua|libv8|"
    r"libgl|nova_(?:kernel|jobs|platform_core|rhi|scene|ui|script|asset|input|physics|render|save)|godot|webgpu)\b",
    re.I,
)

ALLOWED_WASM_IMPORTS = {
    ("env", "exit"),
    ("env", "__handle_stack_overflow"),
    ("env", "emscripten_memcpy_big"),
    ("env", "emscripten_memcpy_js"),
    ("env", "emscripten_resize_heap"),
    ("wasi_snapshot_preview1", "fd_write"),
    ("wasi_snapshot_preview1", "fd_close"),
    ("wasi_snapshot_preview1", "fd_seek"),
}


def require(cond: bool, detail: str) -> None:
    if not cond:
        raise RuntimeError(detail)


def build_tool_env(out: Path) -> dict[str, str]:
    env = dict(os.environ)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    tc_root = Path(env.get("NOVA_TOOLCHAIN_ROOT", str(DEFAULT_TOOLCHAIN_ROOT)))
    extra_dirs = [
        tc_root / "emsdk" / "upstream" / "emscripten",
        tc_root / "emsdk" / "upstream" / "bin",
        tc_root / "emsdk" / "install" / "emscripten",
        tc_root / "emsdk" / "install" / "bin",
        tc_root,
    ]
    current_path = env.get("PATH", "")
    path_parts = [p for p in current_path.split(os.pathsep) if p]
    for d in extra_dirs:
        if d.is_dir():
            ds = str(d)
            if ds.lower() not in {p.lower() for p in path_parts}:
                path_parts.append(ds)
    env["PATH"] = os.pathsep.join(path_parts)
    if not env.get("EM_CACHE"):
        em_cache = out / "em_cache"
        em_cache.mkdir(parents=True, exist_ok=True)
        env["EM_CACHE"] = str(em_cache)
    return env


def invoke(log_dir: Path, base_env: dict[str, str], *args, check: bool = True, timeout: int = 300):
    exe = shutil.which(str(args[0]), path=base_env.get("PATH")) or str(args[0])
    cmd = [exe, *[str(a) for a in args[1:]]]
    if os.name == "nt" and cmd[0].lower().endswith((".bat", ".cmd")):
        cmd = ["cmd", "/c", *cmd]
    env = dict(base_env, TEMP=str(log_dir), TMP=str(log_dir))
    t0 = time.monotonic()
    run = subprocess.run(
        cmd,
        cwd=log_dir,
        env=env,
        capture_output=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout,
    )
    elapsed = time.monotonic() - t0
    with (log_dir / "commands.log").open("a", encoding="utf-8") as log:
        print(f"> [{elapsed:.2f}s] {subprocess.list2cmdline(cmd)}", file=log)
        print(f"exit={run.returncode}", file=log)
        if run.stdout:
            print("STDOUT:\n" + run.stdout.rstrip(), file=log)
        if run.stderr:
            print("STDERR:\n" + run.stderr.rstrip(), file=log)
        print("", file=log)
    if check and run.returncode != 0:
        raise RuntimeError(
            f"Command failed (exit {run.returncode}): {subprocess.list2cmdline(cmd)}\n"
            f"STDOUT:\n{run.stdout[-2500:]}\nSTDERR:\n{run.stderr[-2500:]}"
        )
    return run, elapsed


def parse_kv(line: str) -> dict[str, str]:
    out: dict[str, str] = {}
    for token in line.strip().split()[1:]:
        if "=" in token:
            k, v = token.split("=", 1)
            out[k] = v
    return out


def check_stl_purity() -> None:
    pattern = re.compile(
        r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|numeric_limits|launder|is_trivially_copyable_v)\b)|"
        r"#include\s*<(vector|map|unordered_map|set|unordered_set|array|string|string_view|memory|algorithm|span|functional|optional|variant|iostream|sstream|fstream|random)>",
        re.M,
    )
    sources = sorted([*HERE.glob("*.cpp"), *HERE.glob("*.hpp")])
    require(len(sources) >= 2, f"Expected C++ sources in {HERE}")
    for src in sources:
        text = src.read_text(encoding="utf-8")
        hit = pattern.search(text)
        require(hit is None, f"ADR-0012 STL violation in {src.name}: {hit.group(0) if hit else ''}")


def run_sanitizer_selfcheck(out: Path, base_env: dict[str, str]) -> dict:
    probe_dir = out / "sanitizer_selfcheck"
    probe_dir.mkdir(parents=True, exist_ok=True)
    target = "emscripten_wasm32"
    results: dict = {target: {}}

    for mode, (define_flag, expected_msg) in SANITIZER_EXPECT.items():
        extra_flags = [f"-fsanitize={mode}", "-fno-sanitize-recover=all", "-g", "-Wno-limited-postlink-optimizations"]

        defect_out = probe_dir / f"{target}_{mode}_defect.js"
        comp, _ = invoke(
            probe_dir,
            base_env,
            "em++",
            *PROBE_FLAGS,
            *extra_flags,
            define_flag,
            HERE / "sanitizer_probe.cpp",
            *NODE_FLAGS,
            "-o",
            defect_out,
            check=False,
        )
        if comp.returncode != 0:
            err = (comp.stderr or comp.stdout).strip()
            raise RuntimeError(f"Unexpected sanitizer probe compile failure ({target} {mode}):\n{err}")

        run_defect, _ = invoke(probe_dir, base_env, "node", defect_out, check=False)
        combined = run_defect.stdout + "\n" + run_defect.stderr
        if run_defect.returncode == 0 or expected_msg not in combined:
            raise RuntimeError(
                f"Sanitizer probe failed to detect {mode} on {target} (exit={run_defect.returncode}):\n{combined}"
            )

        clean_out = probe_dir / f"{target}_{mode}_clean.js"
        invoke(
            probe_dir,
            base_env,
            "em++",
            *PROBE_FLAGS,
            *extra_flags,
            "-DNOVA_CHECK_CLEAN",
            HERE / "sanitizer_probe.cpp",
            *NODE_FLAGS,
            "-o",
            clean_out,
        )
        run_clean, _ = invoke(probe_dir, base_env, "node", clean_out, check=True)
        matched = next((ln.strip() for ln in combined.splitlines() if expected_msg in ln), expected_msg)
        results[target][mode] = {
            "status": "LIVE",
            "defect_exit_code": run_defect.returncode,
            "clean_exit_code": run_clean.returncode,
            "matched_diagnostic": matched,
        }
        print(
            f"[SAN-CHECK] {target} {mode}: LIVE (defect_exit={run_defect.returncode}, clean_exit={run_clean.returncode})",
            flush=True,
        )

    (out / "sanitizer_selfcheck.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
    return results


def verify_wasm_imports(imports: list[dict]) -> None:
    for item in imports:
        require(
            item["kind"] == "function" and (item["module"], item["name"]) in ALLOWED_WASM_IMPORTS,
            f"Unexpected wasm release import: {item}",
        )


def build_config(out: Path, base_env: dict[str, str], name: str, sanitizer: str = "") -> Path:
    build_dir = out / f"build_{name}"
    build_dir.mkdir(parents=True, exist_ok=True)
    cmake_cmd = [
        "emcmake",
        "cmake",
        "-G",
        "Ninja",
        "-S",
        HERE,
        "-B",
        build_dir,
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
        f"-DCMAKE_BUILD_TYPE={'RelWithDebInfo' if sanitizer else 'Release'}",
    ]
    if sanitizer:
        cmake_cmd.append(f"-DNOVA_SANITIZER={sanitizer}")

    invoke(build_dir, base_env, *cmake_cmd)
    invoke(build_dir, base_env, "cmake", "--build", build_dir, "--target", "harden_reflection_runner", "--parallel", "6")

    expected_flags = [
        "-std=c++20",
        "-O1" if sanitizer else "-O2",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-fno-rtti",
        "-fno-exceptions",
    ]
    commands = json.loads((build_dir / "compile_commands.json").read_text(encoding="utf-8"))
    checked_own = 0
    for item in commands:
        src_path = Path(item["file"]).resolve()
        if src_path.is_relative_to(HERE):
            tokens = item["command"].split()
            for flag in expected_flags:
                require(flag in tokens, f"Missing {flag} for {src_path} in {name}")
            checked_own += 1
    require(checked_own >= 1, f"No own source entries in compile_commands.json for {name}")

    map_path = build_dir / "harden_reflection_runner.map"
    map_text = map_path.read_text(encoding="utf-8", errors="replace")
    hit = FORBIDDEN_LINK.search(wasm_link_names(map_text))
    if hit:
        snippet = map_text[max(0, hit.start() - 80) : hit.end() + 80]
        raise RuntimeError(f"Forbidden link dependency in {map_path}: {snippet}")

    if not sanitizer:
        nm_tool = "llvm-nm" if shutil.which("llvm-nm", path=base_env.get("PATH")) else "emnm"
        nm_refl, _ = invoke(build_dir, base_env, nm_tool, "-C", build_dir / "reflection" / "libnova_reflection.a")
        require(
            not re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr)<", nm_refl.stdout),
            "STL symbol detected in libnova_reflection.a",
        )
        obj_dir = build_dir / "CMakeFiles" / "harden_reflection_runner.dir"
        obj_candidates = list(obj_dir.glob("*.o")) + list(obj_dir.glob("*.obj"))
        require(len(obj_candidates) >= 1, "Missing harden_reflection_runner object file")
        nm_runner, _ = invoke(build_dir, base_env, nm_tool, "-C", obj_candidates[0])
        require(
            not re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr)<", nm_runner.stdout),
            f"STL symbol detected in {obj_candidates[0].name}",
        )
        wasm_file = build_dir / "harden_reflection_runner.wasm"
        script = (
            "const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));"
            "console.log(JSON.stringify(WebAssembly.Module.imports(m)))"
        )
        imp_run, _ = invoke(build_dir, base_env, "node", "-e", script, wasm_file)
        verify_wasm_imports(json.loads(imp_run.stdout))

    print(f"[BUILD] {name}: OK (compile flags, link map, symbols & imports clean)", flush=True)
    return build_dir


def verify_canonical_schema_json(
    out: Path, base_env: dict[str, str], wasm_js: Path, peer_js: Path
) -> dict:
    schema_dir = out / "schema_check"
    schema_dir.mkdir(parents=True, exist_ok=True)
    rel_res, _ = invoke(schema_dir, base_env, "node", wasm_js, "--emit-canonical-schema")
    peer_res, _ = invoke(schema_dir, base_env, "node", peer_js, "--emit-canonical-schema")

    rel_text = rel_res.stdout.replace("\r\n", "\n")
    peer_text = peer_res.stdout.replace("\r\n", "\n")
    require(rel_text == peer_text, "WASM Release vs Sanitizer --emit-canonical-schema output diverged")
    require(len(rel_text) > 200, "Canonical schema output unexpectedly short")

    sha256_hex = hashlib.sha256(rel_text.encode("utf-8")).hexdigest()
    (schema_dir / "canonical_schema.json").write_text(rel_text, encoding="utf-8", newline="\n")

    parsed = validate_canonical_schema(rel_text)
    print(
        f"[SCHEMA] RFC-8259 JSON valid, sorted, runtime-ID-free, wasm==wasm_undefined sha256={sha256_hex}",
        flush=True,
    )
    return {
        "sha256": sha256_hex,
        "bytes": len(rel_text.encode("utf-8")),
        "enums": len(parsed["enums"]),
        "types": len(parsed["types"]),
    }


def _unique_object(pairs: list[tuple[str, object]]) -> dict:
    obj = {}
    for key, value in pairs:
        require(key not in obj, f"Duplicate schema key: {key}")
        obj[key] = value
    return obj


def _reject_constant(token: str) -> None:
    raise RuntimeError(f"Invalid JSON constant: {token}")


def _schema_id(value: object, label: str) -> int:
    # ClassDB exports stable identifiers as decimal strings to preserve all 64 bits.
    require(isinstance(value, str) and re.fullmatch(r"[1-9][0-9]{0,19}", value) is not None,
            f"Invalid {label}: {value!r}")
    number = int(value)
    require(number < 1 << 64, f"Out-of-range {label}: {value}")
    return number


def validate_canonical_schema(text: str) -> dict:
    parsed = json.loads(text, object_pairs_hook=_unique_object, parse_constant=_reject_constant)
    require(isinstance(parsed, dict), "Expected a schema object")
    version = parsed.get("schemaVersion")
    require(type(version) is int and version == 1, f"Unexpected schemaVersion: {version}")
    abi = parsed.get("abi")
    require(abi == {"major": 1, "minor": 0} and all(type(v) is int for v in abi.values()),
            f"Unexpected abi: {abi}")

    enums = parsed.get("enums", [])
    require(len(enums) == 4, f"Expected 4 enums, got {len(enums)}")
    enum_guids = [_schema_id(e["guid"], "enum GUID") for e in enums]
    require(enum_guids == sorted(enum_guids) and len(set(enum_guids)) == len(enum_guids), f"Unsorted enum GUIDs: {enum_guids}")
    for e in enums:
        vals = [int(v["value"]) for v in e["values"]]
        require(vals == sorted(set(vals)), f"Unsorted or duplicate enum values in {e['name']}: {vals}")

    types = parsed.get("types", [])
    require(len(types) == 6, f"Expected 6 types, got {len(types)}")
    type_guids = [_schema_id(t["guid"], "type GUID") for t in types]
    require(type_guids == sorted(type_guids) and len(set(type_guids)) == len(type_guids), f"Unsorted type GUIDs: {type_guids}")

    found_escaped_label = False
    for t in types:
        for forbidden_key in ("typeId", "propertyId", "methodId", "signalId", "byteOffset"):
            require(forbidden_key not in t, f"Forbidden key {forbidden_key} on type {t.get('name')}")
        props = t.get("properties", [])
        fids = [_schema_id(p["stableFieldId"], "stableFieldId") for p in props]
        require(fids == sorted(set(fids)), f"Unsorted or duplicate stableFieldId in {t['name']}: {fids}")
        for p in props:
            for forbidden_key in ("propertyId", "byteOffset"):
                require(forbidden_key not in p, f"Forbidden key {forbidden_key} on property {p.get('name')}")
            if t["name"] == "EntityLinks" and p["name"] == "label":
                require(
                    p["defaultValue"]["value"] == 'line1\n"quoted"\\slash\t\x01',
                    f"Unexpected escaped string value: {p['defaultValue']['value']!r}",
                )
                found_escaped_label = True
        methods = t.get("methods", [])
        # ClassDB rejects ambiguous overloads, so name and argument types identify each method.
        signatures = [(m["name"], tuple(p["type"] for p in m["parameters"])) for m in methods]
        require(signatures == sorted(set(signatures)), f"Unsorted or duplicate methods in {t['name']}: {signatures}")
        for m in methods:
            require("methodId" not in m, f"Forbidden key methodId on method {m.get('name')}")
        signals = t.get("signals", [])
        sig_names = [s["name"] for s in signals]
        require(sig_names == sorted(set(sig_names)), f"Unsorted or duplicate signals in {t['name']}: {sig_names}")
        for s in signals:
            require("signalId" not in s, f"Forbidden key signalId on signal {s.get('name')}")

    require(found_escaped_label, "Missing EntityLinks.label escaped string verification")
    return parsed


def main() -> int:
    parser = argparse.ArgumentParser(description="Reflection ClassDB & Variant hardening verifier")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--seed", default="0x2026121552454607")
    parser.add_argument("--shuffles", type=int, default=64)
    args = parser.parse_args()

    out = args.output.resolve()
    require(not out.is_relative_to(ROOT), "Output directory must be outside GameEngine repository")
    require(args.shuffles >= 32, "--shuffles must be >= 32")
    out.mkdir(parents=True, exist_ok=True)

    base_env = build_tool_env(out)
    check_stl_purity()

    versions: dict[str, str] = {}
    for tool in ("em++", "cmake", "ninja", "node", sys.executable):
        r, _ = invoke(out, base_env, tool, "--version")
        key = "python" if tool == sys.executable else tool
        versions[key] = r.stdout.splitlines()[0].strip() if r.stdout else ""

    san_check = run_sanitizer_selfcheck(out, base_env)

    builds = {
        "wasm": {"dir": build_config(out, base_env, "wasm"), "sanitizer": ""},
    }
    for mode in ("undefined", "address"):
        if san_check["emscripten_wasm32"][mode]["status"] == "LIVE":
            builds[f"wasm_{mode}"] = {
                "dir": build_config(out, base_env, f"wasm_{mode}", sanitizer=mode),
                "sanitizer": mode,
            }

    require(
        "wasm_address" in builds and "wasm_undefined" in builds,
        "Expected both Emscripten ASan and UBSan builds to be LIVE",
    )

    run_dir = out / "runs"
    run_dir.mkdir(parents=True, exist_ok=True)
    results: dict = {}
    baseline_hashes = None
    baseline_normalized = None

    for cfg_name, info in builds.items():
        exe = info["dir"] / "harden_reflection_runner.js"
        res, elapsed = invoke(run_dir, base_env, "node", exe, "--seed", args.seed, "--shuffles", str(args.shuffles), timeout=300)
        lines = [ln.strip() for ln in res.stdout.replace("\r", "").splitlines() if ln.strip()]

        layout_line = next((ln for ln in lines if ln.startswith("VARIANT_LAYOUT ")), None)
        tag_line = next((ln for ln in lines if ln.startswith("SUITE_VARIANT_TAGS ")), None)
        num_line = next((ln for ln in lines if ln.startswith("SUITE_NUMERIC_BOUNDS ")), None)
        enum_line = next((ln for ln in lines if ln.startswith("SUITE_ENUM_AND_CALL ")), None)
        schema_line = next((ln for ln in lines if ln.startswith("SUITE_SHUFFLED_SCHEMA ")), None)
        alloc_line = next((ln for ln in lines if ln.startswith("ALLOC_DETAIL ")), None)
        pass_line = next((ln for ln in lines if ln.startswith("NOVA_HARDEN_REFLECTION_PASS ")), None)
        require(
            all([layout_line, tag_line, num_line, enum_line, schema_line, alloc_line, pass_line]),
            f"Missing output lines in {cfg_name}:\n{res.stdout}",
        )
        require(layout_line == "VARIANT_LAYOUT size=32 align=8", f"Unexpected layout in {cfg_name}: {layout_line}")

        tag_kv = parse_kv(tag_line)
        num_kv = parse_kv(num_line)
        enum_kv = parse_kv(enum_line)
        schema_kv = parse_kv(schema_line)
        alloc_kv = parse_kv(alloc_line)
        pass_kv = parse_kv(pass_line)

        require(pass_kv["failures"] == "0", f"Failures in {cfg_name}: {pass_kv}")
        require(int(pass_kv["shuffles"]) == args.shuffles, f"Shuffle count mismatch in {cfg_name}: {pass_kv}")
        require(pass_kv["alloc_balanced"] == "1", f"Allocator unbalanced in {cfg_name}: {pass_kv}")
        require(
            pass_kv["active_count"] == "0"
            and pass_kv["active_bytes"] == "0"
            and pass_kv["invalid_deallocs"] == "0"
            and pass_kv["cross_deallocs"] == "0",
            f"Leak or invalid dealloc in {cfg_name}: {pass_kv}",
        )
        require(
            alloc_kv["total_allocs"] == alloc_kv["total_frees"] and int(alloc_kv["total_allocs"]) > 0,
            f"Allocation count mismatch in {cfg_name}: {alloc_kv}",
        )

        hashes = {
            "variant_tags_hash": tag_kv["hash"],
            "numeric_bounds_hash": num_kv["hash"],
            "enum_and_call_hash": enum_kv["hash"],
            "shuffled_schema_hash": schema_kv["hash"],
            "canonical_schema_hash": schema_kv["schema_hash"],
            "overall_hash": pass_kv["overall_hash"],
        }
        normalized = [layout_line, tag_line, num_line, enum_line, schema_line, pass_line]
        if baseline_hashes is None:
            baseline_hashes = hashes
            baseline_normalized = normalized
        else:
            require(hashes == baseline_hashes, f"Cross-target hash mismatch in {cfg_name}: {hashes} vs {baseline_hashes}")
            require(
                normalized == baseline_normalized,
                f"Cross-target normalized output mismatch in {cfg_name}:\n{normalized}\nvs\n{baseline_normalized}",
            )

        results[cfg_name] = {
            "elapsed_sec": round(elapsed, 3),
            "variant_tags": tag_kv,
            "numeric_bounds": num_kv,
            "enum_and_call": enum_kv,
            "shuffled_schema": schema_kv,
            "summary": pass_kv,
            "alloc": alloc_kv,
        }
        print(
            f"[RUN] {cfg_name}: checks={pass_kv['checks']} failures={pass_kv['failures']} "
            f"allocs={alloc_kv['total_allocs']}/{alloc_kv['total_frees']} leaks=0 "
            f"overall_hash={pass_kv['overall_hash']} ({elapsed:.2f}s)",
            flush=True,
        )

    schema_check = verify_canonical_schema_json(
        out,
        base_env,
        builds["wasm"]["dir"] / "harden_reflection_runner.js",
        builds["wasm_undefined"]["dir"] / "harden_reflection_runner.js",
    )

    report = {
        "seed": args.seed,
        "shuffles": args.shuffles,
        "versions": versions,
        "sanitizer_selfcheck": san_check,
        "hashes": baseline_hashes,
        "schema_json_check": schema_check,
        "runs": results,
    }
    (out / "summary.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8", newline="\n")
    total_checks = results["wasm"]["summary"]["checks"]
    print(
        f"PASS targets={len(results)} checks={total_checks} shuffles={args.shuffles} "
        f"overall_hash={baseline_hashes['overall_hash']} schema_sha256={schema_check['sha256']} "
        f"leaks=0 identical across all targets",
        flush=True,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
