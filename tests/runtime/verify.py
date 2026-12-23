"""TASK-002-05 Wave 1 verification driver (FUZZ-01, FUZZ-02, FUZZ-03).

Run from any directory with Python 3.11+:
    python tests/runtime/verify.py
All build trees, binaries, saved seeds, minimized inputs, and logs are placed
under C:\\AA\\.temp\\NovaEngine\\TASK-002-05\\fuzz-20261215\\ (or --output).
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]

sys.path.insert(0, str(ROOT / "scripts"))
try:
    from wasm_link_map import wasm_link_names
finally:
    sys.path.pop(0)
DEFAULT_OUT = Path(os.environ.get("TEMP", tempfile.gettempdir())) / "nova-runtime-fuzz"

PROBE_FLAGS = "-std=c++20 -O1 -Wall -Wextra -Werror -fno-rtti -fno-exceptions".split()
NODE_FLAGS = "-sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1".split()

SCENE_SOURCES = (
    "engine/foundation/nova_foundation.cpp",
    "engine/scene/world/entity.cpp",
    "engine/scene/world/world.cpp",
    "engine/scene/world/world_sync.cpp",
    "engine/scene/hierarchy/hierarchy.cpp",
    "engine/scene/tick/timeline.cpp",
    "engine/scene/snapshot/json.cpp",
    "engine/scene/snapshot/binary.cpp",
    "engine/scene/prefab/prefab.cpp",
)
LIFECYCLE_EXTRA_SOURCES = (
    "engine/platform/core/host.cpp",
    "engine/kernel/jobs/graph.cpp",
    "engine/kernel/jobs/jobs.cpp",
    "engine/kernel/core/kernel.cpp",
    "engine/camera/2d/screen_adapter.cpp",
    "engine/camera/2d/camera2d_controller.cpp",
    "engine/camera/2d/camera2d_system.cpp",
    "engine/input/key_codes.cpp",
    "engine/input/raw_events.cpp",
    "engine/input/action_map.cpp",
    "engine/input/input_router.cpp",
    "shells/headless/runner.cpp",
)
SCENE_INCLUDES = ("engine/foundation", "engine/scene")
LIFECYCLE_INCLUDES = (
    "engine/foundation",
    "engine/scene",
    "engine/platform/core",
    "engine/kernel/jobs",
    "engine/kernel/core",
    "engine/camera/2d",
    "engine/input",
    "shells/headless",
)
FORBIDDEN_SCENE_KERNEL = re.compile(r"\b(?:nova_kernel|nova_jobs|EngineApp|JobSystem)\b")

SANITIZER_EXPECT = {
    "undefined": ("-DNOVA_CHECK_UNDEFINED", "runtime error: signed integer overflow"),
    "address": ("-DNOVA_CHECK_ADDRESS", "ERROR: AddressSanitizer: heap-buffer-overflow"),
}

FORBIDDEN_LINK = re.compile(
    r"\b(?:user32|gdi32|vulkan|opengl|webgl|rmlui|d3d(?:9|11|12)|dxgi|"
    r"winmm|xaudio|dsound|wasapi|webaudio|openal|miniaudio|mmdevapi|glfw|sdl2|"
    r"dascript|luajit|quickjs|box2d|jolt|bulletphysics|physx|rapier|liblua|libv8|"
    r"libgl|nova_(?:physics|render|script|ui)|godot|webgpu|metal\.framework)\b",
    re.I,
)

SEEDS = [
    {"name": "primary", "seed": "0x2026121500020501", "stream": 54, "ops": 52000},
    {"name": "secondary", "seed": "0xDEADBEEF13370002", "stream": 77, "ops": 52000},
]


def invoke(log_dir: Path, *args, check=True, stdin_text=None, timeout=900, cwd=None):
    exe = shutil.which(str(args[0])) or str(args[0])
    cmd = [exe, *[str(a) for a in args[1:]]]
    run_cwd = cwd if cwd is not None else log_dir
    t0 = time.monotonic()
    run = subprocess.run(
        cmd,
        cwd=run_cwd,
        capture_output=True,
        input=stdin_text,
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
            f"STDOUT:\n{run.stdout[-2000:]}\nSTDERR:\n{run.stderr[-2000:]}"
        )
    return run, elapsed


def parse_kv(line: str) -> dict:
    out = {}
    for token in line.strip().split()[1:]:
        if "=" in token:
            k, v = token.split("=", 1)
            out[k] = v
    return out


def exe_cmd(build_dir: Path, name: str) -> list:
    return ["node", build_dir / f"{name}.js"]


def check_link_map(build_dir: Path, name: str):
    map_path = build_dir / f"{name}.map"
    text = map_path.read_text(encoding="utf-8", errors="replace")
    hit = FORBIDDEN_LINK.search(wasm_link_names(text))
    if hit:
        snippet = text[max(0, hit.start() - 80) : hit.end() + 80]
        raise RuntimeError(f"Forbidden dependency in {map_path}: {snippet}")
    if name == "scene_property":
        khit = FORBIDDEN_SCENE_KERNEL.search(text)
        if khit:
            snippet = text[max(0, khit.start() - 80) : khit.end() + 80]
            raise RuntimeError(f"WP-04 regression: nova_scene/scene_property linked kernel symbol in {map_path}: {snippet}")


def run_fuzz01_selfcheck(out: Path) -> dict:
    probe_dir = out / "fuzz01_selfcheck"
    probe_dir.mkdir(parents=True, exist_ok=True)
    target = "emscripten_wasm32"
    results = {target: {}}

    for mode, (define_flag, expected_msg) in SANITIZER_EXPECT.items():
        extra_flags = [f"-fsanitize={mode}", "-fno-sanitize-recover=all", "-g", "-Wno-limited-postlink-optimizations"]

        # 1) Defect binary
        defect_out = probe_dir / f"{target}_{mode}_defect.js"
        comp, _ = invoke(
            probe_dir,
            "em++",
            *PROBE_FLAGS,
            *extra_flags,
            define_flag,
            HERE / "sanitizer_probe.cpp",
            *NODE_FLAGS,
            "-o",
            defect_out,
            check=False,
            cwd=ROOT,
        )
        if comp.returncode != 0:
            err = (comp.stderr or comp.stdout).strip()
            raise RuntimeError(f"Unexpected compile failure for {target} {mode}:\n{err}")

        run_defect, _ = invoke(
            probe_dir,
            "node",
            defect_out,
            check=False,
        )
        combined = run_defect.stdout + "\n" + run_defect.stderr
        if run_defect.returncode == 0 or expected_msg not in combined:
            raise RuntimeError(
                f"[FUZZ-01] Detector FAILED to catch {mode} on {target} "
                f"(exit={run_defect.returncode}):\n{combined}"
            )

        # 2) Clean negative control binary (must exit 0)
        clean_out = probe_dir / f"{target}_{mode}_clean.js"
        invoke(
            probe_dir,
            "em++",
            *PROBE_FLAGS,
            *extra_flags,
            "-DNOVA_CHECK_CLEAN",
            HERE / "sanitizer_probe.cpp",
            *NODE_FLAGS,
            "-o",
            clean_out,
            cwd=ROOT,
        )
        run_clean, _ = invoke(
            probe_dir,
            "node",
            clean_out,
            check=True,
        )

        matched_line = next(
            (ln.strip() for ln in combined.splitlines() if expected_msg in ln),
            expected_msg,
        )
        results[target][mode] = {
            "status": "LIVE",
            "defect_exit_code": run_defect.returncode,
            "matched_diagnostic": matched_line,
            "clean_exit_code": run_clean.returncode,
        }
        print(
            f"[FUZZ-01] {target} {mode}: LIVE (defect exit={run_defect.returncode}, "
            f"clean exit={run_clean.returncode}, diag={matched_line})",
            flush=True,
        )

    (out / "fuzz01_selfcheck.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
    return results


def build_config_direct(build_dir: Path, sanitizer: str = "") -> Path:
    obj_dir = build_dir / "obj"
    obj_dir.mkdir(parents=True, exist_ok=True)
    opt = "-O1" if sanitizer else "-O2"
    base_cflags = ["-std=c++20", opt, "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions", "-ffp-contract=off"]
    san_flags = (
        [f"-fsanitize={sanitizer}", "-fno-sanitize-recover=all", "-g", "-Wno-limited-postlink-optimizations"]
        if sanitizer
        else []
    )
    link_flags = [opt, *san_flags, *NODE_FLAGS]
    if not sanitizer:
        link_flags.append("-sSTACK_OVERFLOW_CHECK=2")

    scene_inc = [f"-I{ROOT / d}" for d in SCENE_INCLUDES]
    life_inc = [f"-I{ROOT / d}" for d in LIFECYCLE_INCLUDES]

    scene_objs = []
    for rel in SCENE_SOURCES:
        obj = obj_dir / (rel.replace("/", "_") + ".o")
        invoke(build_dir, "em++", *base_cflags, *san_flags, *scene_inc, "-c", ROOT / rel, "-o", obj, cwd=ROOT)
        scene_objs.append(obj)

    prop_obj = obj_dir / "scene_property.o"
    invoke(build_dir, "em++", *base_cflags, *san_flags, *scene_inc, "-c", HERE / "scene_property.cpp", "-o", prop_obj, cwd=ROOT)
    invoke(
        build_dir,
        "em++",
        *scene_objs,
        prop_obj,
        *link_flags,
        f"-Wl,-Map={build_dir / 'scene_property.map'}",
        "-o",
        build_dir / "scene_property.js",
        cwd=ROOT,
    )

    extra_objs = []
    for rel in LIFECYCLE_EXTRA_SOURCES:
        obj = obj_dir / (rel.replace("/", "_") + ".o")
        invoke(
            build_dir,
            "em++",
            *base_cflags,
            *san_flags,
            "-DNOVA_SINGLE_THREADED=1",
            *life_inc,
            "-c",
            ROOT / rel,
            "-o",
            obj,
            cwd=ROOT,
        )
        extra_objs.append(obj)

    life_obj = obj_dir / "lifecycle_stress.o"
    invoke(
        build_dir,
        "em++",
        *base_cflags,
        *san_flags,
        "-DNOVA_SINGLE_THREADED=1",
        *life_inc,
        "-c",
        HERE / "lifecycle_stress.cpp",
        "-o",
        life_obj,
        cwd=ROOT,
    )
    invoke(
        build_dir,
        "em++",
        *scene_objs,
        *extra_objs,
        life_obj,
        *link_flags,
        f"-Wl,-Map={build_dir / 'lifecycle_stress.map'}",
        "-o",
        build_dir / "lifecycle_stress.js",
        cwd=ROOT,
    )
    return build_dir


def build_config(out: Path, name: str, sanitizer: str = "", use_direct: bool = False) -> Path:
    build_dir = out / f"build_{name}"
    build_dir.mkdir(parents=True, exist_ok=True)
    if use_direct:
        build_config_direct(build_dir, sanitizer=sanitizer)
    else:
        cmake_cmd = ["emcmake", "cmake", "-G", "Ninja", "-S", HERE, "-B", build_dir]
        cmake_cmd.append(f"-DCMAKE_BUILD_TYPE={'RelWithDebInfo' if sanitizer else 'Release'}")
        if sanitizer:
            cmake_cmd.append(f"-DNOVA_SANITIZER={sanitizer}")
        invoke(build_dir, *cmake_cmd)
        invoke(build_dir, "cmake", "--build", build_dir, "-j", "4")
    check_link_map(build_dir, "scene_property")
    check_link_map(build_dir, "lifecycle_stress")
    print(f"[BUILD] {name}: OK (link maps clean, scene_property zero nova_kernel)", flush=True)
    return build_dir


def run_fuzz02(out: Path, builds: dict) -> dict:
    run_dir = out / "fuzz02_runs"
    run_dir.mkdir(parents=True, exist_ok=True)
    (out / "saved_seeds.json").write_text(json.dumps(SEEDS, indent=2), encoding="utf-8")

    summary = {"seeds": {}, "reducer": {}}
    fingerprints_by_seed = {}

    # Execute property fuzzing across all built configurations.
    for cfg_name, info in builds.items():
        bdir = info["dir"]
        is_san = bool(info["sanitizer"])
        # Run both 52k seeds on Release WASM (104k ops) and the primary 52k seed on
        # both live sanitizer targets (ASan & UBSan).
        cfg_seeds = [SEEDS[0]] if is_san else SEEDS
        for s in cfg_seeds:
            cmd = [
                *exe_cmd(bdir, "scene_property"),
                "--seed",
                s["seed"],
                "--stream",
                str(s["stream"]),
                "--ops",
                str(s["ops"]),
            ]
            res, elapsed = invoke(run_dir, *cmd, timeout=600)
            pass_line = next(
                (ln for ln in res.stdout.splitlines() if ln.startswith("FUZZ02_PASS ")),
                None,
            )
            if not pass_line:
                raise RuntimeError(f"Missing FUZZ02_PASS in {cfg_name} {s['name']}:\n{res.stdout}")
            kv = parse_kv(pass_line)
            if int(kv["ops"]) < 50000:
                raise RuntimeError(f"Expected >= 50000 ops, got {kv['ops']}")
            if kv["allocs"] != kv["frees"] or int(kv["allocs"]) <= 0:
                raise RuntimeError(f"Allocator count mismatch in FUZZ-02 {cfg_name}: {kv}")
            kv["elapsed_sec"] = round(elapsed, 3)
            summary["seeds"].setdefault(s["name"], {})[cfg_name] = kv
            fp = kv["fingerprint"]
            prev = fingerprints_by_seed.setdefault(s["name"], fp)
            if fp != prev:
                raise RuntimeError(
                    f"Cross-config fingerprint mismatch for seed {s['name']}: {cfg_name}={fp} vs {prev}"
                )
            print(
                f"[FUZZ-02] {cfg_name} seed={s['name']} ops={kv['ops']} fp={fp} "
                f"cycles_rej={kv['cycles_rej']} stale_rej={kv['stale_rej']} "
                f"recycles={kv['recycles']} allocs={kv['allocs']}/{kv['frees']} ({elapsed:.2f}s)",
                flush=True,
            )

    # Reducer self-test on wasm + cross-config replay of saved minimal input!
    minimized_text = None
    minimized_sha = None
    for cfg_name in ("wasm",):
        info = builds[cfg_name]
        cmd = [
            *exe_cmd(info["dir"], "scene_property"),
            "--seed",
            SEEDS[0]["seed"],
            "--stream",
            str(SEEDS[0]["stream"]),
            "--self-test-reducer",
        ]
        res, elapsed = invoke(run_dir, *cmd, timeout=180)
        red_line = next((ln for ln in res.stdout.splitlines() if ln.startswith("REDUCER_PASS ")), None)
        if not red_line:
            raise RuntimeError(f"Missing REDUCER_PASS on {cfg_name}:\n{res.stdout}")
        kv = parse_kv(red_line)
        kv["elapsed_sec"] = round(elapsed, 3)
        ops_lines = [ln for ln in res.stdout.splitlines() if ln.startswith("OP ")]
        ops_blob = "\n".join(ops_lines) + "\n"
        blob_sha = hashlib.sha256(ops_blob.encode("utf-8")).hexdigest()
        kv["minimized_sha256"] = blob_sha
        summary["reducer"][cfg_name] = kv
        if minimized_text is None:
            minimized_text = ops_blob
            minimized_sha = blob_sha
            (out / "minimized_fault.ops").write_text(minimized_text, encoding="utf-8")
        elif blob_sha != minimized_sha:
            raise RuntimeError(f"Reducer output differed for {cfg_name}")
        print(
            f"[FUZZ-02 REDUCER] {cfg_name}: {kv['prefix_len']} -> {kv['minimized_len']} ops "
            f"(evals={kv['evals']}, reason={kv['reason']}, sha256={blob_sha[:12]})",
            flush=True,
        )

    # Replay saved minimized_fault.ops in fresh processes across ALL built configs!
    summary["reducer"]["replays"] = {}
    for cfg_name, info in builds.items():
        cmd = [*exe_cmd(info["dir"], "scene_property"), "--replay-stdin", "--inject-fault"]
        res, elapsed = invoke(run_dir, *cmd, stdin_text=minimized_text, timeout=120)
        rep_line = next((ln for ln in res.stdout.splitlines() if ln.startswith("REPLAY ")), None)
        if not rep_line:
            raise RuntimeError(f"Missing REPLAY line on {cfg_name}:\n{res.stdout}")
        kv = parse_kv(rep_line)
        if kv.get("failed") != "1":
            raise RuntimeError(f"Minimized replay did not reproduce fault on {cfg_name}: {kv}")
        kv["elapsed_sec"] = round(elapsed, 3)
        summary["reducer"]["replays"][cfg_name] = kv
        print(
            f"[FUZZ-02 REPLAY] {cfg_name}: ops={kv['ops']} failed={kv['failed']} "
            f"step={kv['step']} reason={kv['reason']}",
            flush=True,
        )

    return summary


def run_fuzz03(out: Path, builds: dict) -> dict:
    run_dir = out / "fuzz03_runs"
    run_dir.mkdir(parents=True, exist_ok=True)
    summary = {}
    for cfg_name, info in builds.items():
        cmd = exe_cmd(info["dir"], "lifecycle_stress")
        res, elapsed = invoke(run_dir, *cmd, timeout=600)
        pass_line = next((ln for ln in res.stdout.splitlines() if ln.startswith("FUZZ03_PASS ")), None)
        if not pass_line:
            raise RuntimeError(f"Missing FUZZ03_PASS on {cfg_name}:\n{res.stdout}")
        kv = parse_kv(pass_line)
        if (
            kv["active_bytes"] != "0"
            or kv["reserved_bytes"] != "0"
            or kv["world_allocs"] != kv["world_frees"]
            or kv["plugin_allocs"] != kv["plugin_frees"]
            or kv.get("input_allocs", "1") != kv.get("input_frees", "1")
            or int(kv["world_allocs"]) <= 0
            or int(kv["plugin_allocs"]) <= 0
            or int(kv.get("input_allocs", "1")) <= 0
        ):
            raise RuntimeError(f"Leak or zero-alloc check failed in FUZZ-03 {cfg_name}: {kv}")
        kv["elapsed_sec"] = round(elapsed, 3)
        summary[cfg_name] = kv
        print(
            f"[FUZZ-03] {cfg_name}: deferred_cycles={kv['deferred_cycles']} "
            f"deferred_overflows={kv['deferred_overflows']} event_overflows={kv['event_overflows']} "
            f"lifecycle_cycles={kv['lifecycle_cycles']} unload_guards={kv['unload_guards']} "
            f"failstop={kv.get('failstop_recovered', '0')} clocks={kv.get('clock_checks', '0')} "
            f"input={kv.get('input_checks', '0')} "
            f"world_allocs={kv['world_allocs']}/{kv['world_frees']} "
            f"plugin_allocs={kv['plugin_allocs']}/{kv['plugin_frees']} "
            f"input_allocs={kv.get('input_allocs', '0')}/{kv.get('input_frees', '0')} "
            f"active_bytes={kv['active_bytes']} ({elapsed:.2f}s)",
            flush=True,
        )
    return summary


def prepare_sanitizer_emscripten_env(out: Path) -> None:
    """Ensure Emscripten has a writable cache for ASan/UBSan sysroot libs without polluting the repo."""
    em_config = os.environ.get("EM_CONFIG", "")
    frozen = os.environ.get("EM_FROZEN_CACHE", "") not in ("", "0")
    cfg_text = ""
    if em_config and Path(em_config).is_file():
        cfg_text = Path(em_config).read_text(encoding="utf-8", errors="replace")
        if re.search(r"^\s*FROZEN_CACHE\s*=\s*True\b", cfg_text, re.M):
            frozen = True

    # Only emcc owns sanity.txt. Preserve its exact contents so the SDK can
    # reuse a matching cache and invalidate incompatible toolchain inputs.
    if not frozen:
        return
    writable_cache = out / "em_cache"
    src_cache = os.environ.get("EM_CACHE", "")
    if src_cache and Path(src_cache).is_dir() and not writable_cache.exists():
        shutil.copytree(src_cache, writable_cache)
    else:
        writable_cache.mkdir(parents=True, exist_ok=True)
    if cfg_text:
        new_lines = []
        for line in cfg_text.splitlines():
            if re.match(r"^\s*FROZEN_CACHE\s*=", line):
                continue
            if re.match(r"^\s*CACHE\s*=", line):
                new_lines.append(f"CACHE = r'{writable_cache}'")
                continue
            new_lines.append(line)
        if not any(re.match(r"^\s*CACHE\s*=", ln) for ln in new_lines):
            new_lines.append(f"CACHE = r'{writable_cache}'")
        new_cfg = out / "emconfig_san.py"
        new_cfg.write_text("\n".join(new_lines) + "\n", encoding="utf-8")
        os.environ["EM_CONFIG"] = str(new_cfg)
    os.environ["EM_CACHE"] = str(writable_cache)
    os.environ.pop("EM_FROZEN_CACHE", None)


def main():
    parser = argparse.ArgumentParser(description="NovaEngine M1 TASK-002-05 Wave 1 QA driver (Emscripten WASM, ADR-0021)")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--direct", action="store_true", help="Compile directly with em++ without cmake/ninja")
    args = parser.parse_args()
    out = args.output.resolve()
    if out.is_relative_to(ROOT):
        parser.error("Output directory must be outside the GameEngine repository")
    out.mkdir(parents=True, exist_ok=True)
    os.environ["TEMP"] = os.environ["TMP"] = str(out)
    os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
    prepare_sanitizer_emscripten_env(out)

    use_direct = args.direct or not (shutil.which("cmake") and shutil.which("ninja") and shutil.which("emcmake"))

    # Record tool versions.
    versions = {"build_mode": "direct-em++" if use_direct else "cmake-ninja"}
    tools = ("em++", "node", "python") if use_direct else ("em++", "cmake", "ninja", "node", "python")
    for tool in tools:
        r, _ = invoke(out, tool, "--version")
        versions[tool] = r.stdout.splitlines()[0].strip() if r.stdout else ""

    # FUZZ-01: Sanitizer detector self-check.
    fuzz01 = run_fuzz01_selfcheck(out)

    # Build configurations: Emscripten WASM Release, plus every LIVE sanitizer mode!
    builds = {
        "wasm": {"dir": build_config(out, "wasm", use_direct=use_direct), "sanitizer": ""},
    }
    for mode in ("undefined", "address"):
        if fuzz01["emscripten_wasm32"][mode]["status"] == "LIVE":
            builds[f"wasm_{mode}"] = {
                "dir": build_config(out, f"wasm_{mode}", sanitizer=mode, use_direct=use_direct),
                "sanitizer": mode,
            }

    if not any(b["sanitizer"] for b in builds.values()):
        raise RuntimeError("No live sanitizer available on any target; refusing to report 0 errors")

    # FUZZ-02 & FUZZ-03
    fuzz02 = run_fuzz02(out, builds)
    fuzz03 = run_fuzz03(out, builds)

    report = {
        "versions": versions,
        "fuzz01": fuzz01,
        "fuzz02": fuzz02,
        "fuzz03": fuzz03,
    }
    (out / "summary.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(f"ALL PASS: summary written to {out / 'summary.json'}", flush=True)


if __name__ == "__main__":
    main()
