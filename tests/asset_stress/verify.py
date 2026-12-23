"""M3/M4 Asset Concurrency, Hydration Isolation & Incremental Baker Stress Suite.

Run from GameEngine root with Python 3.11+:
    python -B tests/asset_stress/verify.py
Temporary builds, cooked publications, and logs are placed in
$TEMP/nova-asset-stress/ (or --output).
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zlib

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]

sys.path.insert(0, str(ROOT / "scripts"))
try:
    from wasm_link_map import wasm_link_names
finally:
    sys.path.pop(0)
BAKER = ROOT / "tools/asset_baker/baker.py"
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova-asset-stress"

PROFILES = ("web_webgl2",)
OWN_FLAGS_RELEASE = ("-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions")
OWN_FLAGS_SAN = ("-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions")
PROBE_FLAGS = ("-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions")
NODE_FLAGS = ("-sENVIRONMENT=node", "-sWASM_ASYNC_COMPILATION=0", "-sEXIT_RUNTIME=1", "-sALLOW_MEMORY_GROWTH=1")

SANITIZER_EXPECT = {
    "undefined": ("-DNOVA_CHECK_UNDEFINED", "runtime error: signed integer overflow"),
    "address": ("-DNOVA_CHECK_ADDRESS", "ERROR: AddressSanitizer: heap-buffer-overflow"),
}

FORBIDDEN_LINK = re.compile(
    r"\b(?:user32|gdi32|vulkan|opengl|webgl|rmlui|d3d(?:9|11|12)|dxgi|"
    r"winmm|xaudio|dsound|wasapi|webaudio|openal|miniaudio|mmdevapi|glfw|sdl2|"
    r"dascript|luajit|quickjs|box2d|jolt|bulletphysics|physx|rapier|"
    r"nova_(?:physics|render|script|ui))\b",
    re.I,
)

FORBIDDEN_STL_SRC = re.compile(
    r"\bstd::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|thread|mutex|unique_lock|condition_variable)\b)"
    r"|#\s*include\s*<\s*(?:vector|map|unordered_map|set|unordered_set|array|string|string_view|"
    r"memory|algorithm|span|list|deque|queue|stack|functional|optional|variant|tuple|iostream|fstream|sstream)\s*>"
)


def require(cond, msg):
    if not cond:
        raise RuntimeError(msg)


def fmt_guid(n: int) -> str:
    return f"{n:016x}"


def canonical_json(obj) -> bytes:
    return json.dumps(obj, sort_keys=True, allow_nan=False, ensure_ascii=False, separators=(",", ":")).encode("utf-8")


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def tree_hash(directory: Path) -> str:
    h = hashlib.sha256()
    for path in sorted(directory.rglob("*")):
        if path.is_file():
            h.update(path.relative_to(directory).as_posix().encode("utf-8") + b"\0")
            h.update(path.stat().st_size.to_bytes(8, "little"))
            h.update(path.read_bytes())
    return h.hexdigest()


def make_png(rgba, width: int, height: int) -> bytes:
    def chunk(name: bytes, payload: bytes) -> bytes:
        return struct.pack(">I", len(payload)) + name + payload + struct.pack(">I", zlib.crc32(name + payload))

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    rows = (b"\x00" + bytes(rgba) * width) * height
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", zlib.compress(rows, 0))
        + chunk(b"IEND", b"")
    )


def invoke(log_dir: Path, label: str, *args, cwd=None, check=True, expected_code=0, timeout=300, env=None):
    log_dir.mkdir(parents=True, exist_ok=True)
    exe = shutil.which(str(args[0]), path=(env or os.environ).get("PATH")) or str(args[0])
    cmd = [exe, *[str(a) for a in args[1:]]]
    if exe.lower().endswith((".bat", ".cmd")):
        cmd = ["cmd", "/c", *cmd]
    t0 = time.monotonic()
    res = subprocess.run(
        cmd,
        cwd=cwd or log_dir,
        env=env,
        capture_output=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout,
    )
    elapsed = time.monotonic() - t0
    (log_dir / f"{label}.log").write_text(
        f"$ {subprocess.list2cmdline(cmd)}\nexit={res.returncode} elapsed={elapsed:.3f}s\n"
        f"--- STDOUT ---\n{res.stdout}\n--- STDERR ---\n{res.stderr}\n",
        encoding="utf-8",
    )
    if check and res.returncode != expected_code:
        raise RuntimeError(
            f"[{label}] expected exit {expected_code}, got {res.returncode}: {subprocess.list2cmdline(cmd)}\n"
            f"STDOUT:\n{res.stdout[-2000:]}\nSTDERR:\n{res.stderr[-2000:]}"
        )
    return res, elapsed


def parse_kv(line: str) -> dict:
    out = {}
    for tok in line.strip().split()[1:]:
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def check_stl_purity():
    sources = sorted([*HERE.glob("*.hpp"), *HERE.glob("*.cpp")])
    require(len(sources) >= 3, "expected stress C++ sources")
    for src in sources:
        text = src.read_text(encoding="utf-8")
        hit = FORBIDDEN_STL_SRC.search(text)
        require(hit is None, f"ADR-0012 STL violation in {src.name}: {hit.group(0) if hit else ''}")
    return [s.name for s in sources]


def run_sanitizer_selfcheck(out: Path, env: dict) -> dict:
    probe_dir = out / "sanitizer_selfcheck"
    probe_dir.mkdir(parents=True, exist_ok=True)
    results = {}
    target = "emscripten_wasm32"
    results[target] = {}
    for mode, (define_flag, expected_msg) in SANITIZER_EXPECT.items():
        san_flags = [f"-fsanitize={mode}", "-fno-sanitize-recover=all", "-g", "-Wno-limited-postlink-optimizations"]

        defect_bin = probe_dir / f"{target}_{mode}_defect.js"
        invoke(
            probe_dir,
            f"compile_{target}_{mode}_defect",
            "em++",
            *PROBE_FLAGS,
            *san_flags,
            define_flag,
            HERE / "sanitizer_probe.cpp",
            *NODE_FLAGS,
            "-o",
            defect_bin,
            env=env,
        )

        run_def, _ = invoke(
            probe_dir,
            f"run_{target}_{mode}_defect",
            "node",
            defect_bin,
            check=False,
            env=env,
        )
        combined = run_def.stdout + "\n" + run_def.stderr
        require(
            run_def.returncode != 0 and expected_msg in combined,
            f"[SAN-CHECK] {target} {mode} failed to catch defect (exit={run_def.returncode}):\n{combined}",
        )

        clean_bin = probe_dir / f"{target}_{mode}_clean.js"
        invoke(
            probe_dir,
            f"compile_{target}_{mode}_clean",
            "em++",
            *PROBE_FLAGS,
            *san_flags,
            "-DNOVA_CHECK_CLEAN",
            HERE / "sanitizer_probe.cpp",
            *NODE_FLAGS,
            "-o",
            clean_bin,
            env=env,
        )
        run_clean, _ = invoke(
            probe_dir,
            f"run_{target}_{mode}_clean",
            "node",
            clean_bin,
            env=env,
        )
        diag = next((ln.strip() for ln in combined.splitlines() if expected_msg in ln), expected_msg)
        results[target][mode] = {
            "status": "LIVE",
            "defect_exit": run_def.returncode,
            "clean_exit": run_clean.returncode,
            "diagnostic": diag,
        }
        print(f"[SAN-CHECK] {target} {mode}: LIVE (defect_exit={run_def.returncode}, clean_exit=0)", flush=True)
    return results


def build_config(out: Path, name: str, sanitizer: str, env: dict) -> dict:
    bdir = out / f"build_{name}"
    bdir.mkdir(parents=True, exist_ok=True)
    log_dir = out / "logs" / name
    cmake_cmd = [
        "emcmake",
        "cmake",
        "-G",
        "Ninja",
        "-S",
        HERE,
        "-B",
        bdir,
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
        f"-DCMAKE_BUILD_TYPE={'RelWithDebInfo' if sanitizer else 'Release'}",
    ]
    if sanitizer:
        cmake_cmd.append(f"-DNOVA_SANITIZER={sanitizer}")
    invoke(log_dir, "configure", *cmake_cmd, cwd=bdir, env=env)
    invoke(log_dir, "build", "cmake", "--build", bdir, "--parallel", env.get("CMAKE_BUILD_PARALLEL_LEVEL", "6"), cwd=bdir, env=env)

    # Verify compile_commands flags on our own stress translation units.
    db = json.loads((bdir / "compile_commands.json").read_text(encoding="utf-8"))
    expected_flags = set(OWN_FLAGS_SAN if sanitizer else OWN_FLAGS_RELEASE)
    own_rows = [row for row in db if Path(row["file"]).resolve().is_relative_to(HERE)]
    require(len(own_rows) == 2, f"{name}: expected 2 own TUs in compile_commands, found {len(own_rows)}")
    for row in own_rows:
        tokens = set(row["command"].split())
        missing = expected_flags - tokens
        require(not missing, f"{name}: missing flags {missing} in {row['file']}")

    # Verify link maps and static library symbols.
    for target in ("asset_stress_runtime", "asset_stress_cook_reader"):
        map_text = (bdir / f"{target}.map").read_text(encoding="utf-8", errors="replace")
        hit = FORBIDDEN_LINK.search(wasm_link_names(map_text))
        require(hit is None, f"{name} {target}.map forbidden dependency: {hit.group(0) if hit else ''}")

    for lib_rel in ("asset/libnova_asset.a", "asset_cook/libnova_cook_reader.a"):
        syms, _ = invoke(log_dir, Path(lib_rel).stem + "_nm", "llvm-nm", "-C", bdir / lib_rel, env=env)
        require(
            not re.search(r"std::(?:__\w+::)?(vector|basic_string|map|unordered_map|set|function|shared_ptr)<", syms.stdout),
            f"{name}: STL symbol leaked into {lib_rel}",
        )

    asset_links = (bdir / "asset" / "asset_links.txt").read_text(encoding="utf-8").strip()
    require(
        asset_links == "nova_foundation",
        f"{name}: nova_asset core dependency inversion regression (expected 'nova_foundation', got {asset_links!r})",
    )

    print(f"[BUILD] {name}: OK (flags, maps, symbols verified)", flush=True)
    return {"dir": bdir, "wasm": True, "sanitizer": sanitizer}


def exe_cmd(info: dict, target: str) -> list:
    bdir = info["dir"]
    return ["node", bdir / f"{target}.js"]


def run_runtime_stress(out: Path, builds: dict, env: dict) -> dict:
    log_dir = out / "logs" / "runtime_stress"
    summary = {}
    baseline_norm = None
    baseline_fp = None

    for cfg_name, info in builds.items():
        cmd = exe_cmd(info, "asset_stress_runtime")
        res, elapsed = invoke(log_dir, cfg_name, *cmd, env=env)
        norm = res.stdout.replace("\r", "").strip()
        pass_line = next((ln for ln in norm.splitlines() if ln.startswith("ASSET_STRESS_PASS ")), None)
        require(pass_line is not None, f"Missing ASSET_STRESS_PASS in {cfg_name}:\n{norm}")
        kv = parse_kv(pass_line)
        require(
            kv.get("leaks") == "0" and kv.get("active_count") == "0" and kv.get("active_bytes") == "0",
            f"Leak detected in {cfg_name}: {kv}",
        )
        s1 = parse_kv(next(ln for ln in norm.splitlines() if ln.startswith("S1_CONCURRENCY ")))
        s2 = parse_kv(next(ln for ln in norm.splitlines() if ln.startswith("S2_WORLD_SWITCH ")))
        s3 = parse_kv(next(ln for ln in norm.splitlines() if ln.startswith("S3_CORRUPTION ")))

        if baseline_norm is None:
            baseline_norm = norm
            baseline_fp = kv["fingerprint"]
        else:
            require(
                norm == baseline_norm and kv["fingerprint"] == baseline_fp,
                f"Cross-target mismatch in {cfg_name}: fp={kv['fingerprint']} vs {baseline_fp}",
            )
        summary[cfg_name] = {
            "elapsed_sec": round(elapsed, 3),
            "pass": kv,
            "s1": s1,
            "s2": s2,
            "s3": s3,
        }
        print(
            f"[RUNTIME] {cfg_name}: checks={kv['checks']} fp={kv['fingerprint']} leaks=0 ({elapsed:.2f}s)",
            flush=True,
        )

    # Extra Emscripten WASM 5x repeat to verify deterministic identical output.
    wasm_repeats = []
    for rep_idx in range(5):
        res, elapsed = invoke(log_dir, f"wasm_repeat_{rep_idx}", *exe_cmd(builds["wasm"], "asset_stress_runtime"), env=env)
        norm = res.stdout.replace("\r", "").strip()
        require(norm == baseline_norm, f"WASM repeat {rep_idx} diverged from baseline!")
        wasm_repeats.append(round(elapsed, 3))
    summary["wasm_repeat_5x_sec"] = wasm_repeats
    print(f"[RUNTIME] wasm 5x repeat: IDENTICAL fp={baseline_fp} times={wasm_repeats}", flush=True)
    return summary


# ---------------------------------------------------------------------------
# Scenario 4: Complex 21-asset DAG incremental vs independent full cold bake
#             + exact cycle path reporting + C++ CookedBundle verification
# ---------------------------------------------------------------------------
def run_baker(log_dir: Path, label: str, env: dict, *args, expected_code=0) -> dict:
    res, _ = invoke(
        log_dir,
        label,
        sys.executable,
        "-B",
        BAKER,
        *args,
        expected_code=expected_code,
        env=env,
    )
    stream = res.stdout if expected_code == 0 else res.stderr
    return json.loads(stream.strip())


def populate_dag(src: Path, log_dir: Path, env: dict):
    """Build a 21-asset diamond DAG via baker.py CLI (zero direct import of baker internals)."""
    src.mkdir(parents=True, exist_ok=True)
    actor_base_v1 = {
        "version": 1,
        "fields": {"101": 100, "102": "idle", "103": 2.5, "104": True},
    }
    hud_widget_v1 = {
        "version": 1,
        "fields": {"201": 16, "202": "score", "203": 0.75, "204": False},
    }
    specs = [
        # Shared & independent leaf textures
        ("tex/hero.png", "Texture", 0x0001, make_png([220, 40, 40, 255], 4, 4), [], {}),
        ("tex/enemy.png", "Texture", 0x0002, make_png([40, 220, 40, 255], 3, 2), [], {}),
        ("tex/tile_grass.png", "Texture", 0x0003, make_png([60, 180, 60, 255], 2, 2), [], {}),
        ("tex/tile_stone.png", "Texture", 0x0004, make_png([120, 120, 130, 255], 2, 3), [], {}),
        ("tex/ui_icon.png", "Texture", 0x0005, make_png([240, 200, 30, 128], 2, 2), [], {}),
        ("tex/independent_logo.png", "Texture", 0x0006, make_png([80, 90, 240, 255], 2, 2), [], {}),
        # Atlases (tile_grass shared by world + minimap!)
        ("atlases/chars.atlas", "Atlas", 0x0010, {"maxSize": 16, "premultiply": True}, [0x0001, 0x0002], {}),
        ("atlases/world.atlas", "Atlas", 0x0011, {"maxSize": 16, "premultiply": True}, [0x0003, 0x0004], {}),
        ("atlases/minimap.atlas", "Atlas", 0x0012, {"maxSize": 8, "premultiply": False}, [0x0003], {}),
        ("atlases/ui.atlas", "Atlas", 0x0013, {"maxSize": 8, "premultiply": True}, [0x0005], {}),
        # Materials (hero.material has diamond dependency on hero.png AND chars.atlas!)
        ("materials/hero.material", "Material", 0x0020, {"shader": "lit_sprite", "blend": "alpha"}, [0x0001, 0x0010], {}),
        ("materials/world.material", "Material", 0x0021, {"shader": "sprite", "blend": "opaque"}, [0x0011], {}),
        ("materials/minimap.material", "Material", 0x0022, {"shader": "unlit", "blend": "opaque"}, [0x0012], {}),
        ("materials/ui.material", "Material", 0x0023, {"shader": "ui_quad", "blend": "premul"}, [0x0013], {}),
        # Prefabs (shared base actor_base + two variants)
        ("prefabs/actor_base.prefab", "Prefab", 0x0030, actor_base_v1, [0x0010], {}),
        (
            "prefabs/hero_variant.prefab",
            "Prefab",
            0x0031,
            {"base": "0x30", "overrides": {"101": 999}},
            [0x0030, 0x0020],
            {},
        ),
        (
            "prefabs/enemy_variant.prefab",
            "Prefab",
            0x0032,
            {"base": "0x30", "overrides": {"102": "patrol"}},
            [0x0030],
            {},
        ),
        ("prefabs/hud_widget.prefab", "Prefab", 0x0033, hud_widget_v1, [0x0023], {}),
        # Scenes (two shared-world scenes + one independent menu scene)
        ("scenes/level_main.scene", "Scene", 0x0040, {"name": "level_main", "gravity": 9.8}, [0x0031, 0x0032, 0x0021, 0x0033], {}),
        ("scenes/level_map.scene", "Scene", 0x0041, {"name": "level_map", "zoom": 2}, [0x0021, 0x0022], {}),
        ("scenes/independent_menu.scene", "Scene", 0x0042, {"name": "menu"}, [0x0006], {}),
    ]
    for rel, kind, asset_id, payload, deps, _ in specs:
        fpath = src / rel
        fpath.parent.mkdir(parents=True, exist_ok=True)
        fpath.write_bytes(payload if isinstance(payload, bytes) else canonical_json(payload))
        cmd = ["register", src, rel, kind, "--guid", hex(asset_id)]
        for d in deps:
            cmd.extend(["--dep", hex(d)])
        reply = run_baker(log_dir, f"reg_{asset_id:04x}", env, *cmd)
        require(reply["guid"] == fmt_guid(asset_id), f"unexpected guid for {rel}")


def assert_byte_identical_publications(inc_dir: Path, cold_dir: Path, label: str) -> dict:
    inc_manifest = (inc_dir / "cooked_manifest.json").read_bytes()
    cold_manifest = (cold_dir / "cooked_manifest.json").read_bytes()
    inc_m_sha = sha256_bytes(inc_manifest)
    cold_m_sha = sha256_bytes(cold_manifest)
    require(
        inc_manifest == cold_manifest and inc_m_sha == cold_m_sha,
        f"[{label}] cooked_manifest.json mismatch: inc={inc_m_sha} vs cold={cold_m_sha}",
    )
    meta = json.loads(inc_manifest.decode("utf-8"))
    tree = meta["tree"]
    inc_ver = inc_dir / "versions" / tree
    cold_ver = cold_dir / "versions" / tree
    inc_t_sha = tree_hash(inc_ver)
    cold_t_sha = tree_hash(cold_ver)
    require(
        inc_t_sha == cold_t_sha == tree,
        f"[{label}] tree hash mismatch: inc={inc_t_sha}, cold={cold_t_sha}, manifest={tree}",
    )
    inc_files = sorted(p.name for p in inc_ver.iterdir() if p.is_file())
    cold_files = sorted(p.name for p in cold_ver.iterdir() if p.is_file())
    require(inc_files == cold_files and len(inc_files) == 21, f"[{label}] artifact file list mismatch")
    for fname in inc_files:
        b_inc = (inc_ver / fname).read_bytes()
        b_cold = (cold_ver / fname).read_bytes()
        require(
            b_inc == b_cold and sha256_bytes(b_inc) == sha256_bytes(b_cold),
            f"[{label}] artifact {fname} differs between incremental and cold bake",
        )
    return {"manifest_sha256": inc_m_sha, "tree_sha256": tree, "artifact_count": len(inc_files)}


def patch_meta(src: Path, rel: str, **updates):
    meta_path = src / (rel + ".meta")
    data = json.loads(meta_path.read_text(encoding="utf-8"))
    data.update(updates)
    meta_path.write_bytes(canonical_json(data) + b"\n")


def run_baker_stress(out: Path, builds: dict, env: dict) -> dict:
    baker_root = out / "baker_stress"
    if baker_root.exists():
        shutil.rmtree(baker_root)
    baker_root.mkdir(parents=True, exist_ok=True)
    log_dir = out / "logs" / "baker"

    profile_reports = {}
    shared_cache = baker_root / "shared_cache"

    for profile in PROFILES:
        pdir = baker_root / profile
        src = pdir / "source"
        inc_out = pdir / "incremental_out"
        populate_dag(src, log_dir, env)

        # 0) Initial cold cook + no-op re-cook
        init_rep = run_baker(log_dir, f"{profile}_0_init", env, "cook", src, "--profile", profile, "--output", inc_out, "--cache", shared_cache)
        require(len(init_rep["rebuilt"]) == 21 and len(init_rep["hits"]) == 0, f"{profile} init rebuilt={len(init_rep['rebuilt'])}")
        noop_rep = run_baker(log_dir, f"{profile}_0_noop", env, "cook", src, "--profile", profile, "--output", inc_out, "--cache", shared_cache)
        require(len(noop_rep["rebuilt"]) == 0 and len(noop_rep["hits"]) == 21, f"{profile} noop hits={len(noop_rep['hits'])}")

        # 4A) Single-source leaf change: tex/ui_icon.png (0x0005)
        (src / "tex/ui_icon.png").write_bytes(make_png([120, 240, 200, 128], 2, 2))
        rep_4a = run_baker(log_dir, f"{profile}_4a_inc", env, "cook", src, "--profile", profile, "--output", inc_out, "--cache", shared_cache)
        expect_4a = {fmt_guid(x) for x in (0x0005, 0x0013, 0x0023, 0x0033, 0x0040)}
        require(set(rep_4a["rebuilt"]) == expect_4a and len(rep_4a["hits"]) == 16, f"{profile} 4A closure mismatch: {rep_4a}")
        cold_4a = pdir / "cold_4a"
        run_baker(log_dir, f"{profile}_4a_cold", env, "cook", src, "--profile", profile, "--output", cold_4a, "--cache", pdir / "cold_cache_4a", "--clean")
        eq_4a = assert_byte_identical_publications(inc_out, cold_4a, f"{profile}_4A_single_leaf")

        # 4B) Shared diamond dependency change: tex/tile_grass.png (0x0003) -> world.atlas + minimap.atlas -> both scenes
        (src / "tex/tile_grass.png").write_bytes(make_png([30, 210, 90, 255], 2, 2))
        rep_4b = run_baker(log_dir, f"{profile}_4b_inc", env, "cook", src, "--profile", profile, "--output", inc_out, "--cache", shared_cache)
        expect_4b = {fmt_guid(x) for x in (0x0003, 0x0011, 0x0012, 0x0021, 0x0022, 0x0040, 0x0041)}
        require(set(rep_4b["rebuilt"]) == expect_4b and len(rep_4b["hits"]) == 14, f"{profile} 4B closure mismatch: {rep_4b}")
        cold_4b = pdir / "cold_4b"
        run_baker(log_dir, f"{profile}_4b_cold", env, "cook", src, "--profile", profile, "--output", cold_4b, "--cache", pdir / "cold_cache_4b", "--clean")
        eq_4b = assert_byte_identical_publications(inc_out, cold_4b, f"{profile}_4B_shared_diamond")

        # 4C) Shared texture + base prefab v1->v2 rebase (0x0001 + 0x0030)
        (src / "tex/hero.png").write_bytes(make_png([200, 100, 50, 128], 4, 4))
        actor_base_v2 = {"version": 2, "fields": {"101": 150, "102": "sprint", "103": 3.75, "104": True}}
        (src / "prefabs/actor_base.prefab").write_bytes(canonical_json(actor_base_v2))
        rep_4c = run_baker(log_dir, f"{profile}_4c_inc", env, "cook", src, "--profile", profile, "--output", inc_out, "--cache", shared_cache)
        expect_4c = {fmt_guid(x) for x in (0x0001, 0x0010, 0x0020, 0x0030, 0x0031, 0x0032, 0x0040)}
        require(set(rep_4c["rebuilt"]) == expect_4c and len(rep_4c["hits"]) == 14, f"{profile} 4C closure mismatch: {rep_4c}")
        cold_4c = pdir / "cold_4c"
        run_baker(log_dir, f"{profile}_4c_cold", env, "cook", src, "--profile", profile, "--output", cold_4c, "--cache", pdir / "cold_cache_4c", "--clean")
        eq_4c = assert_byte_identical_publications(inc_out, cold_4c, f"{profile}_4C_shared_prefab_tex")

        # 4D) Move (zero rebuild) + corrupt cache recovery (1 rebuild) + interrupted pre-commit rollback (--fail-last)
        mv_reply = run_baker(log_dir, f"{profile}_4d_move", env, "move", src, "tex/independent_logo.png", "tex/branding/logo_moved.png")
        require(mv_reply["guid"] == fmt_guid(0x0006), "move guid mismatch")
        rep_mv = run_baker(log_dir, f"{profile}_4d_after_move", env, "cook", src, "--profile", profile, "--output", inc_out, "--cache", shared_cache)
        require(len(rep_mv["hits"]) == 21 and len(rep_mv["rebuilt"]) == 0, "move should hit 21/21")
        require(sha256_bytes((inc_out / "cooked_manifest.json").read_bytes()) == eq_4c["manifest_sha256"], "move changed manifest")

        # Corrupt cache entry for 0x0006 -> only 0x0006 rebuilds, output identical!
        manifest_obj = json.loads((inc_out / "cooked_manifest.json").read_text(encoding="utf-8"))
        logo_key = next(row["key"] for row in manifest_obj["assets"] if row["guid"] == fmt_guid(0x0006))
        (shared_cache / (logo_key + ".cache")).write_bytes(b"CORRUPT_CACHE" * 16)
        rep_corrupt = run_baker(log_dir, f"{profile}_4d_cache_corrupt", env, "cook", src, "--profile", profile, "--output", inc_out, "--cache", shared_cache)
        require(rep_corrupt["rebuilt"] == [fmt_guid(0x0006)] and len(rep_corrupt["hits"]) == 20, f"corrupt cache rebuild: {rep_corrupt}")
        assert_byte_identical_publications(inc_out, cold_4c, f"{profile}_4D_cache_corrupt")

        # Interrupt pre-commit (NOVA_BAKER_TEST_FAIL_LAST=1) after mutating tex/enemy.png
        # and verify removed CLI flag --fail-last is rejected without mutating output.
        before_root_hash = tree_hash(inc_out)
        before_manifest_bytes = (inc_out / "cooked_manifest.json").read_bytes()
        (src / "tex/enemy.png").write_bytes(make_png([180, 30, 220, 255], 3, 2))
        cli_reject_res, _ = invoke(
            log_dir,
            f"{profile}_4d_fail_last_cli_rejected",
            sys.executable,
            "-B",
            BAKER,
            "cook",
            src,
            "--profile",
            profile,
            "--output",
            inc_out,
            "--cache",
            shared_cache,
            "--fail-last",
            expected_code=2,
            env=env,
        )
        require("--fail-last" in cli_reject_res.stderr, f"removed --fail-last should be rejected: {cli_reject_res.stderr}")
        require(tree_hash(inc_out) == before_root_hash, "rejected --fail-last mutated output!")

        fail_env = {**env, "NOVA_BAKER_TEST_FAIL_LAST": "1"}
        fail_diag = run_baker(log_dir, f"{profile}_4d_fail_last", fail_env, "cook", src, "--profile", profile, "--output", inc_out, "--cache", shared_cache, expected_code=2)
        require(fail_diag["code"] == "interrupted_before_commit", f"unexpected fail_last diag: {fail_diag}")
        require(tree_hash(inc_out) == before_root_hash and (inc_out / "cooked_manifest.json").read_bytes() == before_manifest_bytes, "interrupted cook mutated output!")

        # Final clean incremental cook vs independent cold full bake
        rep_final = run_baker(log_dir, f"{profile}_4d_final_inc", env, "cook", src, "--profile", profile, "--output", inc_out, "--cache", shared_cache)
        cold_final = pdir / "cold_final"
        run_baker(log_dir, f"{profile}_4d_final_cold", env, "cook", src, "--profile", profile, "--output", cold_final, "--cache", pdir / "cold_cache_final", "--clean")
        eq_final = assert_byte_identical_publications(inc_out, cold_final, f"{profile}_4D_final")

        # 4F) Run C++ asset_stress_cook_reader across ALL WASM configs on BOTH inc_out AND cold_final!
        reader_fps = {}
        expected_fp = None
        for cfg_name, info in builds.items():
            for mode_name, pub_dir in (("incremental", inc_out), ("cold_full", cold_final)):
                res, elapsed = invoke(
                    log_dir,
                    f"reader_{profile}_{cfg_name}_{mode_name}",
                    *exe_cmd(info, "asset_stress_cook_reader"),
                    profile,
                    "21",
                    cwd=pub_dir,
                    env=env,
                )
                norm = res.stdout.replace("\r", "").strip()
                pass_ln = next((ln for ln in norm.splitlines() if ln.startswith("COOK_STRESS_PASS ")), None)
                require(pass_ln is not None, f"Missing COOK_STRESS_PASS for {profile} {cfg_name} {mode_name}")
                kv = parse_kv(pass_ln)
                require(kv.get("leaks") == "0" and kv.get("assets") == "21", f"Cook reader fail: {kv}")
                if expected_fp is None:
                    expected_fp = kv["fingerprint"]
                else:
                    require(
                        kv["fingerprint"] == expected_fp,
                        f"Cook reader fingerprint mismatch {profile} {cfg_name} {mode_name}: {kv['fingerprint']} vs {expected_fp}",
                    )
                reader_fps[f"{cfg_name}_{mode_name}"] = {"fp": kv["fingerprint"], "tamper_rejects": int(kv["tamper_rejects"]), "sec": round(elapsed, 3)}

        profile_reports[profile] = {
            "4a_single_leaf": {"rebuilt": len(rep_4a["rebuilt"]), "hits": len(rep_4a["hits"]), **eq_4a},
            "4b_shared_diamond": {"rebuilt": len(rep_4b["rebuilt"]), "hits": len(rep_4b["hits"]), **eq_4b},
            "4c_shared_prefab_tex": {"rebuilt": len(rep_4c["rebuilt"]), "hits": len(rep_4c["hits"]), **eq_4c},
            "4d_final": {"rebuilt": len(rep_final["rebuilt"]), "hits": len(rep_final["hits"]), **eq_final},
            "reader_fingerprint": expected_fp,
            "reader_runs": len(reader_fps),
        }
        print(
            f"[BAKER] {profile}: 4A..4D inc==cold SHA-256 MATCH (final_manifest={eq_final['manifest_sha256'][:16]}.., "
            f"reader_fp={expected_fp}, {len(reader_fps)}/{len(reader_fps)} C++ runs match)",
            flush=True,
        )

    # 4E) Exact cyclic dependency path error reporting (5 distinct topologies)
    cycle_cases = []
    cycle_specs = [
        (
            "self_cycle",
            [("tex/independent_logo.png", [fmt_guid(0x0006)])],
            "tex/independent_logo.png -> tex/independent_logo.png",
            [fmt_guid(0x0006), fmt_guid(0x0006)],
        ),
        (
            "direct_2node",
            [
                ("atlases/world.atlas", [fmt_guid(0x0003), fmt_guid(0x0004), fmt_guid(0x0021)]),
                ("materials/world.material", [fmt_guid(0x0011)]),
            ],
            "atlases/world.atlas -> materials/world.material -> atlases/world.atlas",
            [fmt_guid(0x0011), fmt_guid(0x0021), fmt_guid(0x0011)],
        ),
        (
            "cross_layer_3node",
            [
                ("atlases/chars.atlas", [fmt_guid(0x0001), fmt_guid(0x0002), fmt_guid(0x0020)]),
                ("materials/hero.material", [fmt_guid(0x0001), fmt_guid(0x0031)]),
                ("prefabs/hero_variant.prefab", [fmt_guid(0x0030), fmt_guid(0x0010)]),
            ],
            "atlases/chars.atlas -> materials/hero.material -> prefabs/hero_variant.prefab -> atlases/chars.atlas",
            [fmt_guid(0x0010), fmt_guid(0x0020), fmt_guid(0x0031), fmt_guid(0x0010)],
        ),
        (
            "deep_5node",
            [
                ("atlases/world.atlas", [fmt_guid(0x0003), fmt_guid(0x0004), fmt_guid(0x0021)]),
                ("materials/world.material", [fmt_guid(0x0030)]),
                ("prefabs/actor_base.prefab", [fmt_guid(0x0010), fmt_guid(0x0031)]),
                ("prefabs/hero_variant.prefab", [fmt_guid(0x0020), fmt_guid(0x0040)]),
                ("scenes/level_main.scene", [fmt_guid(0x0032), fmt_guid(0x0033), fmt_guid(0x0011)]),
            ],
            "atlases/world.atlas -> materials/world.material -> prefabs/actor_base.prefab -> prefabs/hero_variant.prefab -> scenes/level_main.scene -> atlases/world.atlas",
            [fmt_guid(0x0011), fmt_guid(0x0021), fmt_guid(0x0030), fmt_guid(0x0031), fmt_guid(0x0040), fmt_guid(0x0011)],
        ),
    ]

    for cname, mutations, expected_chain, expected_guids in cycle_specs:
        cdir = baker_root / f"cycle_{cname}"
        csrc = cdir / "source"
        cout = cdir / "out"
        ccache = cdir / "cache"
        populate_dag(csrc, log_dir, env)
        run_baker(log_dir, f"cycle_{cname}_base", env, "cook", csrc, "--profile", "web_webgl2", "--output", cout, "--cache", ccache)
        pub_before = tree_hash(cout)
        for rel, deps in mutations:
            patch_meta(csrc, rel, dependencies=deps)
        diag = run_baker(log_dir, f"cycle_{cname}_err", env, "cook", csrc, "--profile", "web_webgl2", "--output", cout, "--cache", ccache, expected_code=2)
        require(diag.get("code") == "dependency_cycle", f"{cname}: expected dependency_cycle, got {diag}")
        require(diag.get("chain") == expected_chain, f"{cname}: chain mismatch:\n  got:  {diag.get('chain')}\n  want: {expected_chain}")
        require(diag.get("guids") == expected_guids, f"{cname}: guids mismatch:\n  got:  {diag.get('guids')}\n  want: {expected_guids}")
        require(diag.get("cycle") == expected_chain.split(" -> "), f"{cname}: cycle list mismatch")
        require(tree_hash(cout) == pub_before, f"{cname}: cycle error mutated prior publication!")
        cycle_cases.append({"case": cname, "chain": diag["chain"], "guids": diag["guids"], "preserved_output": True})
        print(f"[CYCLE] {cname}: EXACT MATCH -> {diag['chain']}", flush=True)

    # 5th cycle case: disconnected unused subgraph cycle
    cdir = baker_root / "cycle_disconnected"
    csrc = cdir / "source"
    cout = cdir / "out"
    ccache = cdir / "cache"
    populate_dag(csrc, log_dir, env)
    run_baker(log_dir, "cycle_disc_base", env, "cook", csrc, "--profile", "web_webgl2", "--output", cout, "--cache", ccache)
    pub_before = tree_hash(cout)
    (csrc / "extra").mkdir(parents=True, exist_ok=True)
    (csrc / "extra/orphan_a.material").write_bytes(canonical_json({"shader": "a"}))
    (csrc / "extra/orphan_b.material").write_bytes(canonical_json({"shader": "b"}))
    run_baker(log_dir, "cycle_disc_reg_a", env, "register", csrc, "extra/orphan_a.material", "Material", "--guid", "0x0100", "--dep", "0x0101")
    run_baker(log_dir, "cycle_disc_reg_b", env, "register", csrc, "extra/orphan_b.material", "Material", "--guid", "0x0101", "--dep", "0x0100")
    diag = run_baker(log_dir, "cycle_disc_err", env, "cook", csrc, "--profile", "web_webgl2", "--output", cout, "--cache", ccache, expected_code=2)
    want_chain = "extra/orphan_a.material -> extra/orphan_b.material -> extra/orphan_a.material"
    want_guids = [fmt_guid(0x0100), fmt_guid(0x0101), fmt_guid(0x0100)]
    require(diag.get("code") == "dependency_cycle" and diag.get("chain") == want_chain and diag.get("guids") == want_guids, f"disconnected cycle mismatch: {diag}")
    require(tree_hash(cout) == pub_before, "disconnected cycle mutated prior publication!")
    cycle_cases.append({"case": "disconnected_subgraph", "chain": diag["chain"], "guids": diag["guids"], "preserved_output": True})
    print(f"[CYCLE] disconnected_subgraph: EXACT MATCH -> {diag['chain']}", flush=True)

    return {"profiles": profile_reports, "cycles": cycle_cases}


def _seed_em_cache(src_cache: Path, dst_cache: Path) -> None:
    if not src_cache.is_dir() or (dst_cache / "sysroot_install.stamp").is_file():
        return
    dst_cache.mkdir(parents=True, exist_ok=True)
    for item_name in ("sysroot", "symbol_lists", "sanity.txt", "sysroot_install.stamp"):
        src_item = src_cache / item_name
        dst_item = dst_cache / item_name
        if src_item.is_dir():
            shutil.copytree(src_item, dst_item, dirs_exist_ok=True, ignore=shutil.ignore_patterns("*.lock", "cache.lock"))
        elif src_item.is_file():
            shutil.copy2(src_item, dst_item)


def prepare_env(out: Path) -> dict:
    env = dict(os.environ, TEMP=str(out), TMP=str(out), TMPDIR=str(out), PYTHONDONTWRITEBYTECODE="1")
    dotnet_sdk = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64\10.0.14\tools")
    dotnet_cache = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Cache.win-x64\10.0.14\tools\emscripten\cache")
    dotnet_py = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Python.win-x64\10.0.14\tools\python.exe")
    seed_cache: Path | None = None
    using_dotnet = False

    if os.name == "nt":
        parts = [p for p in env.get("PATH", "").split(os.pathsep) if p]
        nova_tc_bin = Path.home() / ".nova_toolchains" / "bin"
        if nova_tc_bin.is_dir():
            parts.append(str(nova_tc_bin))
        if not shutil.which("em++", path=os.pathsep.join(parts)) and (dotnet_sdk / "emscripten" / "em++.bat").is_file():
            parts = [str(dotnet_sdk / "emscripten"), str(dotnet_sdk / "bin"), *parts]
            using_dotnet = True
            if dotnet_cache.is_dir():
                seed_cache = dotnet_cache
            if dotnet_py.is_file():
                env["EMSDK_PYTHON"] = str(dotnet_py)
        env["PATH"] = os.pathsep.join(parts)

    em_cache_raw = env.get("EM_CACHE", "").strip()
    em_cache_prebuilt_san = bool(
        em_cache_raw
        and all(
            (Path(em_cache_raw) / "sysroot" / "lib" / "wasm32-emscripten" / lib).is_file()
            for lib in ("libasan_rt.a", "libubsan_rt.a", "libc-asan.a")
        )
    )
    if em_cache_prebuilt_san:
        em_cache = Path(em_cache_raw)
    else:
        frozen = env.pop("EM_FROZEN_CACHE", None)
        readonly_hint = em_cache_raw and (
            frozen == "1" or "program files" in em_cache_raw.lower() or not os.access(em_cache_raw, os.W_OK)
        )
        if em_cache_raw and not readonly_hint:
            em_cache = Path(em_cache_raw)
        else:
            if em_cache_raw and Path(em_cache_raw).is_dir() and seed_cache is None:
                seed_cache = Path(em_cache_raw)
            em_cache = out / "em_cache"
        em_cache.mkdir(parents=True, exist_ok=True)
        if seed_cache is not None:
            _seed_em_cache(seed_cache, em_cache)

        em_cfg_raw = env.get("EM_CONFIG", "").strip()
        if using_dotnet:
            node_js = shutil.which("node", path=env.get("PATH")) or "node"
            cfg_path = out / "emconfig_writable.py"
            cfg_path.write_text(
                f"LLVM_ROOT = r'{dotnet_sdk / 'bin'}'\n"
                f"BINARYEN_ROOT = r'{dotnet_sdk}'\n"
                f"NODE_JS = r'{node_js}'\n"
                f"CACHE = r'{em_cache}'\n",
                encoding="ascii",
            )
            env["EM_CONFIG"] = str(cfg_path)
        elif em_cfg_raw and Path(em_cfg_raw).is_file():
            cfg_text = Path(em_cfg_raw).read_text(encoding="utf-8", errors="replace")
            if "FROZEN_CACHE" in cfg_text or readonly_hint:
                lines = [ln for ln in cfg_text.splitlines() if "FROZEN_CACHE" not in ln and not ln.strip().startswith("CACHE")]
                lines.append(f"CACHE = r'{em_cache}'")
                cfg_path = out / "emconfig_writable.py"
                cfg_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
                env["EM_CONFIG"] = str(cfg_path)

    env["EM_CACHE"] = str(em_cache)
    return env


def main():
    parser = argparse.ArgumentParser(description="NovaEngine M3/M4 Asset Concurrency & Baker Stress Suite")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    args = parser.parse_args()
    out = args.output.resolve()
    require(not out.is_relative_to(ROOT), "Output directory must be outside repository")
    out.mkdir(parents=True, exist_ok=True)
    env = prepare_env(out)

    required_tools = ("em++", "emcmake", "llvm-nm", "cmake", "ninja", "node", "python")
    missing_tools = [t for t in required_tools if shutil.which(t, path=env.get("PATH")) is None]
    require(
        not missing_tools,
        f"Missing required host tools on PATH: {', '.join(missing_tools)} (set NOVA_TOOLCHAIN_ROOT or install tools)",
    )

    # Tool versions
    versions = {}
    for tool in ("em++", "llvm-nm", "cmake", "ninja", "node", "python"):
        r, _ = invoke(out / "logs", f"ver_{tool.replace('+', 'p')}", tool, "--version", env=env)
        versions[tool] = r.stdout.splitlines()[0].strip() if r.stdout else ""

    stl_checked = check_stl_purity()
    print(f"[STL] ADR-0012 static source scan clean: {stl_checked}", flush=True)

    san = run_sanitizer_selfcheck(out, env)

    builds = {
        "wasm": build_config(out, "wasm", sanitizer="", env=env),
    }
    for mode in ("undefined", "address"):
        if san["emscripten_wasm32"][mode]["status"] == "LIVE":
            builds[f"wasm_{mode}"] = build_config(out, f"wasm_{mode}", sanitizer=mode, env=env)

    require(
        "wasm_address" in builds and "wasm_undefined" in builds,
        "Emscripten ASan and UBSan must both be LIVE",
    )

    runtime_report = run_runtime_stress(out, builds, env)
    baker_report = run_baker_stress(out, builds, env)

    summary = {
        "versions": versions,
        "em_cache": env["EM_CACHE"],
        "stl_checked_sources": stl_checked,
        "sanitizer_selfcheck": san,
        "builds": {k: {"wasm": v["wasm"], "sanitizer": v["sanitizer"]} for k, v in builds.items()},
        "runtime_stress": runtime_report,
        "baker_stress": baker_report,
    }
    (out / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print(f"ALL PASS: summary written to {out / 'summary.json'}", flush=True)


if __name__ == "__main__":
    main()
