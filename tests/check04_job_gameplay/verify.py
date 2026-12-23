"""M5 CHECK-04: Real gameplay multi-threaded JobSystem determinism & cancel/drain verifier.

Run from GameEngine root with Python 3.11+:
    python -B tests/check04_job_gameplay/verify.py

All build trees, isolated EM_CACHE, link maps, logs, and summary JSON are written under
C:/AA/.temp/NovaEngine/m5_check04/ (or --output).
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
from typing import Any

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]

sys.path.insert(0, str(REPO_ROOT / "scripts"))
try:
    from wasm_link_map import wasm_link_names
finally:
    sys.path.pop(0)
DEFAULT_OUT = Path("C:/AA/.temp/NovaEngine/m5_check04")
DEFAULT_TOOLCHAIN = Path("C:/AA/.temp/NovaEngine/TASK-008-03/toolchain")

ALLOWED_ANGLE_HEADERS = {
    "foundation.hpp",
    "jobs.hpp",
    "graph.hpp",
    "world/world.hpp",
    "tick/timeline.hpp",
    "snapshot/snapshot.hpp",
    "atomic",
    "thread",
    "utility",
    "type_traits",
    "stddef.h",
    "stdint.h",
    "stdio.h",
    "stdlib.h",
    "string.h",
    "time.h",
    "math.h",
}

FORBIDDEN_STL_SYMBOL = re.compile(
    r"\bstd::(?:vector|basic_string|string|string_view|map|unordered_map|set|unordered_set|"
    r"deque|list|queue|stack|array|function|shared_ptr|unique_ptr|weak_ptr|optional|variant|"
    r"any|tuple|pair|span|sort|stable_sort|find|for_each|transform|accumulate|chrono|cout|cerr|cin|"
    r"stringstream|fstream|regex|mt19937|random_device)\b"
)

FORBIDDEN_LINK = re.compile(
    r"\b(?:user32|gdi32|vulkan|opengl|webgl|rmlui|d3d(?:9|11|12)|dxgi|"
    r"winmm|xaudio|dsound|wasapi|webaudio|openal|miniaudio|mmdevapi|glfw|sdl2|"
    r"dascript|luajit|quickjs|box2d|jolt|bulletphysics|physx|rapier|liblua|libv8|"
    r"libgl|nova_(?:physics|render|rhi|script|ui|audio|networking|save|asset)|"
    r"godot|webgpu|metal\.framework)\b",
    re.I,
)

FORBIDDEN_NM_STL = re.compile(
    r"std::(?:vector|basic_string|map|unordered_map|set|unordered_set|deque|list|function|shared_ptr)<"
    r"|std::unique_ptr<(?!std::thread::_State\b)"
)

REQUIRED_WASM_MODES = ("no_scheduler", "sched_w0")
EXPECTED_TICKS = 60


def require(cond: Any, msg: str) -> None:
    if not cond:
        raise RuntimeError(msg)


def scan_zero_stl() -> int:
    files = sorted(
        f
        for f in HERE.rglob("*")
        if f.is_file() and f.suffix in {".hpp", ".cpp", ".h", ".cc", ".cxx", ".inl", ".ipp"}
    )
    require(len(files) >= 2, f"Expected >=2 C++ files under {HERE}")
    for path in files:
        code = path.read_text(encoding="utf-8")
        hit = FORBIDDEN_STL_SYMBOL.search(code)
        require(hit is None, f"Forbidden STL symbol in {path}: {hit.group(0) if hit else ''}")
        for header in re.findall(r"^\s*#\s*include\s*<([^>]+)>", code, re.M):
            require(header in ALLOWED_ANGLE_HEADERS, f"Disallowed angle header <{header}> in {path}")
    print(f"[ADR-0012] zero-STL scan OK ({len(files)} files)", flush=True)
    return len(files)


def make_env(out: Path) -> dict[str, str]:
    env = dict(os.environ)
    env["TEMP"] = str(out)
    env["TMP"] = str(out)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    tc = Path(env["NOVA_TOOLCHAIN_ROOT"]) if env.get("NOVA_TOOLCHAIN_ROOT") else DEFAULT_TOOLCHAIN
    require(tc.is_dir(), f"NOVA_TOOLCHAIN_ROOT directory not found: {tc}")
    env["NOVA_TOOLCHAIN_ROOT"] = str(tc)

    sdk = tc / "emsdk"
    env_em_cache = env.get("EM_CACHE", "").strip()
    if env_em_cache:
        em_cache = Path(env_em_cache).resolve()
        require(not em_cache.is_relative_to(REPO_ROOT), f"EM_CACHE must be outside repo: {em_cache}")
    else:
        em_cache = out / "em_cache"
    seed_cache = sdk / "install/emscripten/cache"
    if not (em_cache / "sysroot_install.stamp").is_file() and seed_cache.is_dir():
        em_cache.mkdir(parents=True, exist_ok=True)
        shutil.copytree(
            seed_cache,
            em_cache,
            dirs_exist_ok=True,
            ignore=shutil.ignore_patterns("*.lock"),
        )
    em_cache.mkdir(parents=True, exist_ok=True)

    extra_paths = [
        tc,
        sdk / "install/emscripten",
        sdk / "install/bin",
        tc / "ninja-win",
    ]
    env["PATH"] = os.pathsep.join([*(str(p) for p in extra_paths if p.is_dir()), env.get("PATH", "")])
    if (sdk / ".emscripten").is_file():
        env["EM_CONFIG"] = str(sdk / ".emscripten")
    env["EM_CACHE"] = str(em_cache)
    env["EMCC_CORES"] = "2"
    return env


def run_cmd(out: Path, env: dict[str, str], label: str, *args: Any, timeout: int = 300) -> tuple[str, float]:
    cmd = [str(a) for a in args]
    resolved = shutil.which(cmd[0], path=env["PATH"]) or cmd[0]
    cmd[0] = resolved
    if cmd[0].lower().endswith((".cmd", ".bat")):
        cmd = ["cmd", "/c", *cmd]
    t0 = time.monotonic()
    res = subprocess.run(
        cmd,
        cwd=out,
        env=env,
        capture_output=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout,
    )
    elapsed = time.monotonic() - t0
    with (out / "commands.log").open("a", encoding="utf-8") as log:
        log.write(f"> [{label} {elapsed:.3f}s] {subprocess.list2cmdline(cmd)}\n")
        log.write(f"exit={res.returncode}\n")
        if res.stdout:
            log.write("STDOUT:\n" + res.stdout.rstrip() + "\n")
        if res.stderr:
            log.write("STDERR:\n" + res.stderr.rstrip() + "\n")
        log.write("\n")
    (out / f"{label}.log").write_text(
        (res.stdout or "") + ("\n--- STDERR ---\n" + res.stderr if res.stderr else ""),
        encoding="utf-8",
    )
    if res.returncode != 0:
        raise RuntimeError(
            f"[{label}] failed (exit {res.returncode}): {subprocess.list2cmdline(cmd)}\n"
            f"STDOUT:\n{res.stdout[-3000:]}\nSTDERR:\n{res.stderr[-3000:]}"
        )
    return res.stdout.replace("\r\n", "\n"), elapsed


def parse_kv(line: str) -> dict[str, str]:
    out: dict[str, str] = {}
    for token in line.strip().split()[1:]:
        if "=" in token:
            k, v = token.split("=", 1)
            out[k] = v
    return out


def check_standalone_header(out: Path, env: dict[str, str]) -> None:
    probe_cpp = out / "header_probe.cpp"
    probe_cpp.write_text('#include "gameplay_sim.hpp"\nint main() { return 0; }\n', encoding="utf-8")
    run_cmd(
        out,
        env,
        "header_standalone_check",
        "em++",
        "-std=c++20",
        "-fsyntax-only",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-fno-rtti",
        "-fno-exceptions",
        "-ffp-contract=off",
        f"-I{HERE}",
        f"-I{REPO_ROOT / 'engine/foundation'}",
        f"-I{REPO_ROOT / 'engine/platform/core'}",
        f"-I{REPO_ROOT / 'engine/kernel/jobs'}",
        f"-I{REPO_ROOT / 'engine/kernel/core'}",
        f"-I{REPO_ROOT / 'engine/scene'}",
        probe_cpp,
    )
    print("[HEADER] gameplay_sim.hpp standalone compile OK", flush=True)


def build_target(out: Path, env: dict[str, str], name: str) -> Path:
    bdir = out / f"build_{name}"
    bdir.mkdir(parents=True, exist_ok=True)
    cfg_cmd: list[Any] = [
        "emcmake",
        "cmake",
        "-G",
        "Ninja",
        "-S",
        HERE,
        "-B",
        bdir,
        f"-DNOVA_ROOT={REPO_ROOT}",
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
    ]
    run_cmd(out, env, f"{name}_configure", *cfg_cmd)
    run_cmd(out, env, f"{name}_build", "cmake", "--build", bdir, "--target", "nova_check04_job_gameplay", "-j", "4")

    links_lines = [ln.strip() for ln in (bdir / "links.txt").read_text(encoding="utf-8").splitlines() if ln.strip()]
    require(len(links_lines) == 3, f"[{name}] unexpected links.txt: {links_lines}")
    direct_links = set(links_lines[0].split(";"))
    require(
        {"nova_scene", "nova_jobs", "nova_foundation"} <= direct_links,
        f"[{name}] missing required direct links in links.txt: {links_lines}",
    )

    compile_db = json.loads((bdir / "compile_commands.json").read_text(encoding="utf-8"))
    own_entries = [e for e in compile_db if Path(e["file"]).resolve().is_relative_to(HERE)]
    require(len(own_entries) >= 1, f"[{name}] missing own TU in compile_commands.json")
    flags = set(own_entries[0]["command"].split())
    for req_flag in ("-std=c++20", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions", "-ffp-contract=off"):
        require(req_flag in flags, f"[{name}] missing compile flag {req_flag}")

    map_text = (bdir / "nova_check04_job_gameplay.map").read_text(encoding="utf-8", errors="replace")
    hit = FORBIDDEN_LINK.search(wasm_link_names(map_text))
    require(
        hit is None,
        f"[{name}] forbidden dependency in link map: "
        f"{map_text[max(0, hit.start() - 60) : hit.end() + 60] if hit else ''}",
    )

    exe = bdir / "nova_check04_job_gameplay.js"
    require(exe.is_file(), f"[{name}] missing executable {exe}")

    nm_obj, _ = run_cmd(
        out,
        env,
        f"{name}_nm_main_obj",
        "llvm-nm",
        "-C",
        bdir / "CMakeFiles/nova_check04_job_gameplay.dir/main.cpp.o",
    )
    nm_jobs, _ = run_cmd(out, env, f"{name}_nm_jobs", "llvm-nm", "-C", bdir / "kernel/libnova_jobs.a")
    for sym_label, sym_text in (("main.cpp.o", nm_obj), ("libnova_jobs.a", nm_jobs)):
        sym_hit = FORBIDDEN_NM_STL.search(sym_text)
        require(
            sym_hit is None,
            f"[{name}] forbidden STL symbol in {sym_label}: {sym_hit.group(0) if sym_hit else ''}",
        )
    script = (
        "const fs=require('fs');"
        "const m=new WebAssembly.Module(fs.readFileSync(process.argv[1]));"
        "console.log(JSON.stringify(WebAssembly.Module.imports(m)));"
    )
    imp_out, _ = run_cmd(out, env, f"{name}_wasm_imports", "node", "-e", script, exe.with_suffix(".wasm"))
    require(not re.search(r"(?:webgl|audio|window|canvas|glfw|sdl)", imp_out, re.I), f"[{name}] bad wasm imports")

    print(f"[BUILD] {name}: OK (nova_scene+nova_jobs+nova_foundation, flags, map, symbols, imports clean)", flush=True)
    return bdir


def parse_and_verify_run(name: str, wasm: bool, stdout: str, elapsed: float) -> dict[str, Any]:
    lines = [ln.strip() for ln in stdout.splitlines() if ln.strip()]
    env_line = next((ln for ln in lines if ln.startswith("CHECK04_ENV ")), None)
    require(env_line is not None, f"[{name}] missing CHECK04_ENV")
    env_info = parse_kv(env_line)

    pass_line = next((ln for ln in lines if ln.startswith("CHECK04_ALL_PASS ")), None)
    require(pass_line is not None and "leaks=0" in pass_line, f"[{name}] missing CHECK04_ALL_PASS leaks=0")

    modes: dict[str, dict[str, Any]] = {}
    for ln in lines:
        if ln.startswith("MODE_SUMMARY "):
            kv = parse_kv(ln)
            mode = kv["mode"]
            modes[mode] = kv

    expected_modes = REQUIRED_WASM_MODES
    require(set(modes.keys()) == set(expected_modes), f"[{name}] modes mismatch: got {modes.keys()} vs {expected_modes}")

    # Validate non-scheduler baseline is strictly isolated (dispatches == 0).
    base = modes["no_scheduler"]
    require(base["scheduled"] == "0" and base["dispatches"] == "0", f"[{name}] no_scheduler touched scheduler: {base}")
    require(base["leaks"] == "0" and base["leak_bytes"] == "0", f"[{name}] no_scheduler leaked: {base}")
    require(base["allocs"] == base["frees"] and int(base["allocs"]) > 0, f"[{name}] no_scheduler alloc mismatch: {base}")

    traj_hashes = set()
    final_scores = set()
    final_alives = set()
    for mode, kv in modes.items():
        require(kv["leaks"] == "0" and kv["leak_bytes"] == "0", f"[{name}] mode {mode} leaked: {kv}")
        require(kv["allocs"] == kv["frees"], f"[{name}] mode {mode} alloc/free mismatch: {kv}")
        require(kv["pumps"] == "66" and kv["confirmed"] == "48", f"[{name}] mode {mode} pause/input mismatch: {kv}")
        require(kv["destroys"] == "2" and kv["reparents"] == "4", f"[{name}] mode {mode} structural mismatch: {kv}")
        traj_hashes.add(kv["traj_hash"])
        final_scores.add(kv["final_score"])
        final_alives.add(kv["final_alive"])
        if mode != "no_scheduler":
            require(kv["scheduled"] == "1" and int(kv["dispatches"]) == 120, f"[{name}] mode {mode} bad dispatches: {kv}")
            require(kv["claimed"] == kv["returned"] and int(kv["claimed"]) == 1500, f"[{name}] mode {mode} bad claims: {kv}")
            workers = int(kv["workers"])
            if workers >= 2:
                require(int(kv["stolen"]) > 0, f"[{name}] mode {mode} expected stolen > 0: {kv}")
                require(int(kv["sleeps"]) > 0, f"[{name}] mode {mode} expected sleeps > 0: {kv}")

    require(len(traj_hashes) == 1, f"[{name}] traj_hash diverged across modes: {traj_hashes}")
    require(len(final_scores) == 1, f"[{name}] final_score diverged across modes: {final_scores}")
    require(len(final_alives) == 1, f"[{name}] final_alive diverged across modes: {final_alives}")

    # Collect all 60 step digests from sched_w0.
    steps: list[dict[str, str]] = []
    for ln in lines:
        if ln.startswith("STEP_DIGEST "):
            kv = parse_kv(ln)
            if kv.get("mode") == "sched_w0":
                steps.append(kv)
    require(len(steps) == EXPECTED_TICKS, f"[{name}] expected {EXPECTED_TICKS} STEP_DIGEST rows, got {len(steps)}")
    for idx, sd in enumerate(steps, 1):
        require(int(sd["tick"]) == idx, f"[{name}] out-of-sequence step digest at {idx}: {sd}")

    # Parse and verify negative / counterexample suites.
    neg_b1 = [parse_kv(ln) for ln in lines if ln.startswith("NEG_B1_BATCH_CANCEL ")]
    neg_b2 = [parse_kv(ln) for ln in lines if ln.startswith("NEG_B2_WORLD_STOP ")]
    neg_b3 = [parse_kv(ln) for ln in lines if ln.startswith("NEG_B3_MID_FAIL ")]
    neg_b4 = [parse_kv(ln) for ln in lines if ln.startswith("NEG_B4_DAG_ASSEMBLY ")]
    neg_b5 = [parse_kv(ln) for ln in lines if ln.startswith("NEG_B5_RECLAIM ")]

    expected_neg_count = 1 if wasm else 5
    require(len(neg_b1) == expected_neg_count, f"[{name}] expected {expected_neg_count} NEG_B1 rows, got {len(neg_b1)}")
    require(len(neg_b2) == expected_neg_count, f"[{name}] expected {expected_neg_count} NEG_B2 rows, got {len(neg_b2)}")
    require(len(neg_b3) == expected_neg_count, f"[{name}] expected {expected_neg_count} NEG_B3 rows, got {len(neg_b3)}")
    require(len(neg_b4) == 1, f"[{name}] expected 1 NEG_B4 row, got {len(neg_b4)}")
    require(len(neg_b5) == 1, f"[{name}] expected 1 NEG_B5 row, got {len(neg_b5)}")

    for r in neg_b1:
        require(r["claimed"] == r["returned"] and r["side_effects"] == "0" and r["leaks"] == "0", f"[{name}] bad B1: {r}")
    for r in neg_b2:
        require(
            r["cancel_claimed"] == r["cancel_returned"] and r["w2_polluted"] == "0" and r["leaks"] == "0",
            f"[{name}] bad B2: {r}",
        )
    for r in neg_b3:
        require(r["claimed"] == r["returned"] and r["half_commit"] == "0" and r["leaks"] == "0", f"[{name}] bad B3: {r}")
        if int(r["workers"]) >= 3:
            require(r["first_err_pos"] == "1", f"[{name}] B3 expected input-order error pos=1 on >=3 workers: {r}")
    require(neg_b4[0]["conflict_order"] == "1->0", f"[{name}] bad B4: {neg_b4[0]}")
    require(neg_b5[0]["leaks"] == "0" and neg_b5[0]["allocs"] == neg_b5[0]["frees"], f"[{name}] bad B5: {neg_b5[0]}")

    step_digest_sha256 = hashlib.sha256(
        json.dumps(steps, sort_keys=True, separators=(",", ":")).encode("utf-8")
    ).hexdigest()

    print(
        f"[RUN] {name}: PASS ({len(modes)} modes, {len(steps)} step digests, "
        f"traj_hash={next(iter(traj_hashes))}, score={next(iter(final_scores))}, leaks=0, {elapsed:.2f}s)",
        flush=True,
    )
    return {
        "env": env_info,
        "elapsed_sec": round(elapsed, 3),
        "unscheduled_baseline": modes["no_scheduler"],
        "scheduled_modes": {k: v for k, v in modes.items() if k != "no_scheduler"},
        "traj_hash": next(iter(traj_hashes)),
        "final_score": int(next(iter(final_scores))),
        "final_alive": int(next(iter(final_alives))),
        "step_digest_count": len(steps),
        "step_digest_sha256": step_digest_sha256,
        "key_steps": {
            "tick_1": steps[0],
            "tick_30_pre_pause": steps[29],
            "tick_31_first_resume": steps[30],
            "tick_60_final": steps[59],
        },
        "steps": steps,
        "negatives": {
            "b1_batch_cancel": neg_b1,
            "b2_world_stop": neg_b2,
            "b3_mid_fail": neg_b3,
            "b4_dag_assembly": neg_b4[0],
            "b5_reclaim": neg_b5[0],
        },
    }


def main() -> None:
    parser = argparse.ArgumentParser(description="M5 CHECK-04 real gameplay JobSystem verifier")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    args = parser.parse_args()
    out = args.output.resolve()
    if out.is_relative_to(REPO_ROOT):
        parser.error("Output directory must be outside the GameEngine repository")
    out.mkdir(parents=True, exist_ok=True)
    cmd_log = out / "commands.log"
    if cmd_log.exists():
        cmd_log.unlink()

    env = make_env(out)
    scanned = scan_zero_stl()

    versions: dict[str, str] = {}
    for tool in ("em++", "cmake", "ninja", "node", "python"):
        ver_out, _ = run_cmd(out, env, f"ver_{tool.replace('+', 'p')}", tool, "--version")
        versions[tool] = ver_out.splitlines()[0].strip() if ver_out else ""

    check_standalone_header(out, env)

    wasm_dir = build_target(out, env, "wasm32_inline")
    wasm_stdout, wasm_elapsed = run_cmd(
        out, env, "run_wasm32_inline", "node", wasm_dir / "nova_check04_job_gameplay.js", timeout=240
    )
    wasm_res = parse_and_verify_run("wasm32_inline", wasm=True, stdout=wasm_stdout, elapsed=wasm_elapsed)
    wasm_stdout_r2, wasm_elapsed_r2 = run_cmd(
        out, env, "run_wasm32_inline_r2", "node", wasm_dir / "nova_check04_job_gameplay.js", timeout=240
    )
    wasm_res_r2 = parse_and_verify_run("wasm32_inline_r2", wasm=True, stdout=wasm_stdout_r2, elapsed=wasm_elapsed_r2)

    # Bit-for-bit repeat determinism check across all 60 ticks!
    require(
        wasm_res["steps"] == wasm_res_r2["steps"],
        "Repeat step-by-step canonical digest mismatch on wasm32_inline!",
    )
    require(
        wasm_res["traj_hash"] == wasm_res_r2["traj_hash"],
        f"Repeat traj_hash mismatch: {wasm_res['traj_hash']} vs {wasm_res_r2['traj_hash']}",
    )
    require(
        wasm_res["step_digest_sha256"] == wasm_res_r2["step_digest_sha256"],
        "Repeat step_digest_sha256 mismatch!",
    )

    summary = {
        "check_id": "CHECK-04",
        "adr": "ADR-0021",
        "scanned_cpp_files": scanned,
        "toolchain_root": env["NOVA_TOOLCHAIN_ROOT"],
        "em_cache": env["EM_CACHE"],
        "versions": versions,
        "repeat_parity": {
            "bit_identical_all_60_ticks": True,
            "traj_hash": wasm_res["traj_hash"],
            "step_digest_sha256": wasm_res["step_digest_sha256"],
            "final_score": wasm_res["final_score"],
            "final_alive": wasm_res["final_alive"],
        },
        "wasm32_inline": {k: v for k, v in wasm_res.items() if k != "steps"},
    }
    (out / "summary.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
    print(
        f"CHECK04 VERIFY PASS: step_sha256={wasm_res['step_digest_sha256']} "
        f"traj_hash={wasm_res['traj_hash']} summary={out / 'summary.json'}",
        flush=True,
    )


if __name__ == "__main__":
    main()
