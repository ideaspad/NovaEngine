"""End-to-End Authoring Pipeline Integration & Verification Suite (tests/e2e_asset_bake/).

Chains four real subsystems with ZERO mocks:
  2. tools/shader_compiler/compile.py     (Slang -> SPIR-V 1.3 + GLSL ES 300 + reflection + bind)
  3. tools/asset_baker/baker.py           (NRG1 / NAT1 / NPF1 / Material / Scene + incremental vs cold + recovery)
  4. tools/project_builder/nova_build.py  (9-stage export + Ed25519 signing + validate + diff-build + negative gates)
  5. C++ Zero-STL runtime loader          (nova_packaging + nova_cook_reader + nova_asset + rhi::NullDevice)
     compiled and executed on Emscripten wasm32 Release, wasm32 UBSan, and wasm32 ASan (0 leaks, identical output, ADR-0021).

Usage (from GameEngine root):
    python -B tests/e2e_asset_bake/verify.py --output C:/AA/.temp/NovaEngine/e2e-suite-5
"""
from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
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

SHADER_COMPILE = ROOT / "tools/shader_compiler/compile.py"
ASSET_BAKER = ROOT / "tools/asset_baker/baker.py"
PROJECT_BUILDER = ROOT / "tools/project_builder/nova_build.py"
BUILDER_DIR = ROOT / "tools/project_builder"

DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova_e2e_asset_bake"
DEFAULT_TOOLCHAIN = Path("C:/AA/.temp/NovaEngine/TASK-008-03/toolchain")

OWN_FLAGS_RELEASE = ("-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions", "-ffp-contract=off")
OWN_FLAGS_SAN = ("-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions", "-ffp-contract=off")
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
    r"\bstd::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|numeric_limits|is_[\w]+)\b)"
    r"|#\s*include\s*<\s*(?:vector|map|unordered_map|set|unordered_set|array|string|string_view|"
    r"memory|algorithm|span|list|deque|queue|stack|functional|optional|variant|tuple|iostream|fstream|sstream)\s*>"
)

g_py_checks = 0


def require(cond: bool, msg: str) -> None:
    global g_py_checks
    g_py_checks += 1
    if not cond:
        raise RuntimeError(msg)


def sha256_bytes(data: bytes) -> bytes:
    return hashlib.sha256(data).digest()


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def canonical_json(obj) -> bytes:
    return json.dumps(obj, sort_keys=True, allow_nan=False, ensure_ascii=False, separators=(",", ":")).encode("utf-8")


def tree_hash(directory: Path) -> str:
    h = hashlib.sha256()
    for path in sorted(directory.rglob("*")):
        if path.is_file():
            h.update(path.relative_to(directory).as_posix().encode("utf-8") + b"\0")
            h.update(path.stat().st_size.to_bytes(8, "little"))
            h.update(path.read_bytes())
    return h.hexdigest()


def make_png(rgba: list[int], width: int = 2, height: int = 2) -> bytes:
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


def build_env(out: Path) -> dict[str, str]:
    env = dict(os.environ, TEMP=str(out), TMP=str(out), TMPDIR=str(out), PYTHONDONTWRITEBYTECODE="1")
    tc_root = env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
    if not tc_root and DEFAULT_TOOLCHAIN.is_dir():
        tc_root = str(DEFAULT_TOOLCHAIN)
    if tc_root:
        root_path = Path(tc_root)
        em_candidates = [
            str(root_path / "emsdk/install/emscripten"),
            str(root_path / "emsdk/install/bin"),
            str(root_path / "emsdk/upstream/emscripten"),
            str(root_path / "emsdk/upstream/bin"),
            str(root_path / "ninja"),
            str(root_path),
        ]
        em_cfg = root_path / "emsdk/.emscripten"
        if em_cfg.is_file() and not env.get("EM_CONFIG"):
            env["EM_CONFIG"] = str(em_cfg)
        extra = [p for p in em_candidates if Path(p).is_dir()]
        if extra:
            env["PATH"] = os.pathsep.join([*extra, env.get("PATH", "")])
    else:
        emscripten = env.get("NOVA_EMSCRIPTEN_BIN", "F:/emsdk/upstream/emscripten")
        em_bin = "F:/emsdk/upstream/bin"
        extra = [p for p in (emscripten, em_bin, "F:/ninja-win") if Path(p).is_dir()]
        env["PATH"] = os.pathsep.join([*extra, env.get("PATH", "")]) if extra else env.get("PATH", "")
    if env.get("EM_FROZEN_CACHE"):
        cur_cache = Path(env["EM_CACHE"]) if env.get("EM_CACHE") else None
        san_dir = cur_cache / "sysroot" / "lib" / "wasm32-emscripten" if cur_cache else None
        has_prebuilt_san = (
            san_dir is not None
            and (san_dir / "libasan_rt.a").is_file()
            and (san_dir / "libubsan_rt.a").is_file()
            and (san_dir / "libc-asan.a").is_file()
        )
        if not has_prebuilt_san:
            seed_raw = env.get("NOVA_EM_CACHE_SEED") or env.get("EM_CACHE")
            env.pop("EM_FROZEN_CACHE", None)
            san_cache = out / "em_cache_san"
            san_cache.mkdir(parents=True, exist_ok=True)
            if seed_raw and Path(seed_raw).is_dir():
                shutil.copytree(Path(seed_raw), san_cache, dirs_exist_ok=True)
            env["EM_CACHE"] = str(san_cache)
    return env


def invoke(
    log_dir: Path,
    label: str,
    *args,
    cwd: Path | None = None,
    check: bool = True,
    expected_code: int | None = 0,
    expect_nonzero: bool = False,
    timeout: int = 300,
    env: dict[str, str],
) -> tuple[subprocess.CompletedProcess[str], float]:
    log_dir.mkdir(parents=True, exist_ok=True)
    exe = shutil.which(str(args[0]), path=env.get("PATH")) or str(args[0])
    cmd = [exe, *[str(a) for a in args[1:]]]
    if exe.lower().endswith((".bat", ".cmd")):
        cmd = ["cmd", "/c", *cmd]
    t0 = time.monotonic()
    res = subprocess.run(
        cmd,
        cwd=str(cwd or log_dir),
        env=env,
        shell=False,
        stdin=subprocess.DEVNULL,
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
    if check:
        if expect_nonzero:
            require(
                res.returncode != 0,
                f"[{label}] unexpectedly succeeded (exit 0):\nSTDOUT:\n{res.stdout[-1500:]}\nSTDERR:\n{res.stderr[-1500:]}",
            )
        elif expected_code is not None:
            require(
                res.returncode == expected_code,
                f"[{label}] expected exit {expected_code}, got {res.returncode}:\n"
                f"CMD: {subprocess.list2cmdline(cmd)}\n"
                f"STDOUT:\n{res.stdout[-2000:]}\nSTDERR:\n{res.stderr[-2000:]}",
            )
    return res, elapsed


def check_stl_purity() -> list[str]:
    sources = sorted([*HERE.glob("*.hpp"), *HERE.glob("*.cpp")])
    require(len(sources) >= 2, "expected C++ sources in tests/e2e_asset_bake/")
    for src in sources:
        text = src.read_text(encoding="utf-8")
        hit = FORBIDDEN_STL_SRC.search(text)
        require(hit is None, f"ADR-0012 STL violation in {src.name}: {hit.group(0) if hit else ''}")
    return [s.name for s in sources]


def run_sanitizer_selfcheck(out: Path, env: dict[str, str]) -> dict:
    probe_dir = out / "sanitizer_selfcheck"
    probe_dir.mkdir(parents=True, exist_ok=True)
    target = "emscripten_wasm32"
    results: dict = {target: {}}
    for mode, (define_flag, expected_msg) in SANITIZER_EXPECT.items():
        san_flags = [f"-fsanitize={mode}", "-fno-sanitize-recover=all", "-g", "-Wno-limited-postlink-optimizations"]

        defect_bin = probe_dir / f"{target}_{mode}_defect.js"
        comp, _ = invoke(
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
            check=False,
            env=env,
        )
        if comp.returncode != 0:
            err = (comp.stderr or comp.stdout).strip()
            raise RuntimeError(f"Unexpected compile failure for {target} {mode}:\n{err}")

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


# ---------------------------------------------------------------------------
# Stage 2: Shader Compiler (Slang -> SPIR-V 1.3 + GLSL ES 300 + reflection)
# ---------------------------------------------------------------------------
def run_stage2_shader_compiler(out: Path, log_dir: Path, env: dict[str, str]) -> dict:
    sdir = out / "stage2_shaders"
    if sdir.exists():
        shutil.rmtree(sdir)
    sdir.mkdir(parents=True)

    builds = [
        ("sprite_vert", "sprite", "tools/shader_compiler/fixtures/sprite.slang", "vertexMain", "vertex", []),
        ("sprite_frag", "sprite", "tools/shader_compiler/fixtures/sprite.slang", "fragmentMain", "fragment", []),
        ("sprite_frag_bright", "sprite", "tools/shader_compiler/fixtures/sprite.slang", "fragmentMain", "fragment", ["-D", "BRIGHT=2"]),
        ("sdf_vert", "sdf_text", "tools/shader_compiler/fixtures/sdf_text.slang", "vertexMain", "vertex", []),
        ("sdf_frag", "sdf_text", "tools/shader_compiler/fixtures/sdf_text.slang", "fragmentMain", "fragment", []),
    ]
    records: dict[str, dict] = {}
    for label, sid, src, entry, stage, extra in builds:
        res, _ = invoke(
            log_dir,
            f"shader_{label}",
            sys.executable,
            "-B",
            SHADER_COMPILE,
            "--output",
            sdir,
            "build",
            "--shader-id",
            sid,
            "--source",
            src,
            "--entry",
            entry,
            "--stage",
            stage,
            *extra,
            cwd=ROOT,
            env=env,
        )
        rows = json.loads(res.stdout)
        require(len(rows) == 1 and not rows[0]["cacheHit"], f"expected cold compile for {label}")
        rec = rows[0]
        require(rec["spirvSha256"] and rec["glslEs300Sha256"] and rec["reflectionSha256"], f"incomplete shader record {label}")
        records[label] = rec

    # Repeat build -> must be 100% cache hit & identical variant_index.json
    idx_before = (sdir / "variant_index.json").read_bytes()
    res_hit, _ = invoke(
        log_dir,
        "shader_sprite_frag_hit",
        sys.executable,
        "-B",
        SHADER_COMPILE,
        "--output",
        sdir,
        "build",
        "--shader-id",
        "sprite",
        "--source",
        "tools/shader_compiler/fixtures/sprite.slang",
        "--entry",
        "fragmentMain",
        "--stage",
        "fragment",
        cwd=ROOT,
        env=env,
    )
    hit_rows = json.loads(res_hit.stdout)
    require(len(hit_rows) == 1 and hit_rows[0]["cacheHit"] is True, "expected shader cache hit on repeat build")
    require((sdir / "variant_index.json").read_bytes() == idx_before, "cache hit mutated variant_index.json")

    # Verified bind with exact reflection SHA-256
    sf = records["sprite_frag"]
    invoke(
        log_dir,
        "shader_bind_ok",
        sys.executable,
        "-B",
        SHADER_COMPILE,
        "--output",
        sdir,
        "bind",
        sf["shaderId"],
        sf["variantKey"],
        sf["reflectionSha256"],
        cwd=ROOT,
        env=env,
    )

    # Negative 1: bind with wrong reflection SHA-256 rejected
    invoke(
        log_dir,
        "shader_bind_bad_refl",
        sys.executable,
        "-B",
        SHADER_COMPILE,
        "--output",
        sdir,
        "bind",
        sf["shaderId"],
        sf["variantKey"],
        "00" * 32,
        cwd=ROOT,
        expect_nonzero=True,
        env=env,
    )

    # Negative 2: broken Slang shader fails compile AND leaves variant_index.json untouched!
    invoke(
        log_dir,
        "shader_neg_broken",
        sys.executable,
        "-B",
        SHADER_COMPILE,
        "--output",
        sdir,
        "build",
        "--shader-id",
        "broken",
        "--source",
        "tools/shader_compiler/fixtures/negative/broken.slang",
        "--entry",
        "fragmentMain",
        "--stage",
        "fragment",
        cwd=ROOT,
        expect_nonzero=True,
        env=env,
    )
    require((sdir / "variant_index.json").read_bytes() == idx_before, "broken shader mutated variant_index.json")

    def obj_file(label: str, fname: str) -> Path:
        return sdir / "objects" / records[label]["cacheKey"] / fname

    info = {
        "dir": sdir,
        "records": records,
        "index_sha256": sha256_hex(idx_before),
        "sprite_vert_spv": obj_file("sprite_vert", "module.spv"),
        "sprite_frag_spv": obj_file("sprite_frag", "module.spv"),
        "sprite_frag_es": obj_file("sprite_frag", "module.es"),
        "sprite_frag_refl": obj_file("sprite_frag", "reflection.json"),
        "sdf_frag_spv": obj_file("sdf_frag", "module.spv"),
        "sdf_frag_es": obj_file("sdf_frag", "module.es"),
    }
    print(
        f"[STAGE-2 SHADER_COMPILER] PASS 5 Slang modules -> SPIR-V 1.3 + ES300 + bind verified "
        f"(sprite_frag spv={sf['spirvSha256'][:12]}.. es={sf['glslEs300Sha256'][:12]}..)",
        flush=True,
    )
    return info


# ---------------------------------------------------------------------------
# Stage 3: Asset Baker (register, cook, move, v1->v2 incremental==cold, faults)
# ---------------------------------------------------------------------------
def run_stage3_asset_baker(out: Path, log_dir: Path, env: dict[str, str], shader_info: dict) -> dict:
    bdir = out / "stage3_baker"
    if bdir.exists():
        shutil.rmtree(bdir)
    bdir.mkdir(parents=True)

    src = bdir / "source"
    src.mkdir()
    cache = bdir / "cache"

    def baker_cli(label: str, *args, expected_code: int = 0, extra_env: dict[str, str] | None = None) -> dict:
        run_env = dict(env, **extra_env) if extra_env else env
        res, _ = invoke(log_dir, f"baker_{label}", sys.executable, "-B", ASSET_BAKER, *args, cwd=ROOT, expected_code=expected_code, env=run_env)
        stream = res.stdout if expected_code == 0 else res.stderr
        return json.loads(stream.strip())

    def base_prefab(version: int) -> dict:
        return {
            "version": version,
            "fields": {"101": 10 * version, "102": "run" if version == 1 else "jump", "103": 1.25, "104": True},
        }

    sf = shader_info["records"]["sprite_frag"]
    sdf = shader_info["records"]["sdf_frag"]

    rows = (
        ("hero.png", "Texture", make_png([255, 0, 0, 255], 2, 2), []),
        ("star.png", "Texture", make_png([0, 255, 255, 255], 1, 2), []),
        ("world_sprites.atlas", "Atlas", {"maxSize": 8, "premultiply": True}, ["2", "1"]),
        (
            "sprite.material",
            "Material",
            {
                "shader": "sprite",
                "variantKey": sf["variantKey"],
                "spirvSha256": sf["spirvSha256"],
                "glslEs300Sha256": sf["glslEs300Sha256"],
                "reflectionSha256": sf["reflectionSha256"],
            },
            ["3"],
        ),
        ("actor_base.prefab", "Prefab", base_prefab(1), ["3"]),
        ("player.prefab", "Prefab", {"base": "5", "overrides": {"101": 42}}, ["5"]),
        (
            "sdf_text.material",
            "Material",
            {
                "shader": "sdf_text",
                "variantKey": sdf["variantKey"],
                "spirvSha256": sdf["spirvSha256"],
                "glslEs300Sha256": sdf["glslEs300Sha256"],
                "reflectionSha256": sdf["reflectionSha256"],
            },
            [],
        ),
        (
            "arena.scene",
            "Scene",
            {
                "name": "arena",
                "spriteReflection": sf["reflectionSha256"],
            },
            ["6", "4"],
        ),
    )
    for idx, (rel, kind, payload, deps) in enumerate(rows, 1):
        (src / rel).write_bytes(payload if isinstance(payload, bytes) else canonical_json(payload))
        cmd = ["register", src, rel, kind, "--guid", str(idx)]
        for d in deps:
            cmd.extend(["--dep", d])
        rep = baker_cli(f"reg_{idx}", *cmd)
        require(rep["guid"] == f"{idx:016x}", f"unexpected guid for {rel}")

    profiles_out: dict[str, dict] = {}
    for profile in ("web_webgl2",):
        inc_out = bdir / f"inc_{profile}"
        # Initial cold cook (8 rebuilt, 0 hits)
        r0 = baker_cli(f"{profile}_init", "cook", src, "--profile", profile, "--output", inc_out, "--cache", cache)
        require(len(r0["rebuilt"]) == 8 and len(r0["hits"]) == 0, f"{profile} init mismatch: {r0}")
        # Repeat cook (0 rebuilt, 8 hits)
        r1 = baker_cli(f"{profile}_noop", "cook", src, "--profile", profile, "--output", inc_out, "--cache", cache)
        require(len(r1["rebuilt"]) == 0 and len(r1["hits"]) == 8, f"{profile} noop mismatch: {r1}")
        profiles_out[profile] = {"inc_out": inc_out}

    # Move hero.png -> art/hero.png (preserves GUID, 8/8 cache hits!)
    mv = baker_cli("move_hero", "move", src, "hero.png", "art/hero.png")
    require(mv["guid"] == f"{1:016x}", f"move guid mismatch: {mv}")
    r_mv = baker_cli("after_move", "cook", src, "--profile", "web_webgl2", "--output", profiles_out["web_webgl2"]["inc_out"], "--cache", cache)
    require(len(r_mv["rebuilt"]) == 0 and len(r_mv["hits"]) == 8, f"move triggered rebuild: {r_mv}")

    # Update art/hero.png (for premul pixel 200,100,50,128 -> 100,50,25,128) & actor_base.prefab v1->v2
    (src / "art/hero.png").write_bytes(make_png([200, 100, 50, 128], 2, 2))
    (src / "actor_base.prefab").write_bytes(canonical_json(base_prefab(2)))

    # Confirm --fail-last is rejected in production CLI, and exercise test-only pre-commit interruption hook.
    web_inc = profiles_out["web_webgl2"]["inc_out"]
    before_hash = tree_hash(web_inc)
    before_manifest = (web_inc / "cooked_manifest.json").read_bytes()
    invoke(log_dir, "baker_reject_prod_fail_last", sys.executable, "-B", ASSET_BAKER,
           "cook", src, "--profile", "web_webgl2", "--output", web_inc, "--cache", cache, "--fail-last",
           cwd=ROOT, expected_code=2, env=env)
    fail_diag = baker_cli("fail_last", "cook", src, "--profile", "web_webgl2", "--output", web_inc, "--cache", cache,
                          expected_code=2, extra_env={"NOVA_BAKER_TEST_FAIL_LAST": "1"})
    require(fail_diag.get("code") == "interrupted_before_commit", f"unexpected fail_last diag: {fail_diag}")
    require(tree_hash(web_inc) == before_hash and (web_inc / "cooked_manifest.json").read_bytes() == before_manifest, "interrupted cook mutated output")

    # Commit v2 incremental cook & compare byte-for-byte against independent --clean cold cook for web_webgl2!
    for profile in ("web_webgl2",):
        inc_out = profiles_out[profile]["inc_out"]
        cold_out = bdir / f"cold_{profile}"
        cold_cache = bdir / f"cold_cache_{profile}"
        r_inc = baker_cli(f"{profile}_v2_inc", "cook", src, "--profile", profile, "--output", inc_out, "--cache", cache)
        r_cold = baker_cli(f"{profile}_v2_cold", "cook", src, "--profile", profile, "--output", cold_out, "--cache", cold_cache, "--clean")
        require(r_inc["tree"] == r_cold["tree"], f"{profile} incremental vs cold tree mismatch")
        inc_m = (inc_out / "cooked_manifest.json").read_bytes()
        cold_m = (cold_out / "cooked_manifest.json").read_bytes()
        require(inc_m == cold_m, f"{profile} incremental vs cold cooked_manifest.json mismatch")
        profiles_out[profile]["tree"] = r_inc["tree"]
        profiles_out[profile]["manifest_sha256"] = sha256_hex(inc_m)

    # Negative: cyclic dependency detection on isolated copy
    cyc_dir = bdir / "cycle_test"
    shutil.copytree(src, cyc_dir / "source")
    meta_path = cyc_dir / "source/world_sprites.atlas.meta"
    meta_obj = json.loads(meta_path.read_text(encoding="utf-8"))
    meta_obj["dependencies"] = [f"{2:016x}", f"{1:016x}", f"{4:016x}"]  # atlas -> sprite.material -> atlas
    meta_path.write_bytes(canonical_json(meta_obj) + b"\n")
    cyc_diag = baker_cli(
        "cycle_neg",
        "cook",
        cyc_dir / "source",
        "--profile",
        "web_webgl2",
        "--output",
        cyc_dir / "out",
        "--cache",
        cyc_dir / "cache",
        expected_code=2,
    )
    require(cyc_diag.get("code") == "dependency_cycle" and "sprite.material" in cyc_diag.get("chain", ""), f"cycle diag mismatch: {cyc_diag}")

    web_tree = profiles_out["web_webgl2"]["tree"]
    print(
        f"[STAGE-3 ASSET_BAKER] PASS 8 assets inc==cold (web_webgl2) tree={web_tree[:16]}.. "
        f"fail_last=rolled_back cycle=rejected",
        flush=True,
    )
    return {
        "dir": bdir,
        "web_webgl2_dir": profiles_out["web_webgl2"]["inc_out"],
        "web_webgl2_tree": web_tree,
        "web_webgl2_manifest_sha256": profiles_out["web_webgl2"]["manifest_sha256"],
        "asset_count": 8,
    }


# ---------------------------------------------------------------------------
# Stage 4: Project Builder (9-stage export + Ed25519 sign + validate + diff)
# ---------------------------------------------------------------------------
def run_stage4_project_builder(
    out: Path,
    log_dir: Path,
    env: dict[str, str],
    shader_info: dict,
    baker_info: dict,
) -> dict:
    pdir = out / "stage4_package"
    if pdir.exists():
        shutil.rmtree(pdir)
    pdir.mkdir(parents=True)

    # Assemble real Nova project directory consuming REAL Stage 2, 3 artifacts!
    proj = pdir / "project"
    (proj / "scripts").mkdir(parents=True)
    (proj / "shaders").mkdir(parents=True)
    (proj / "cooked").mkdir(parents=True)

    (proj / "scripts/main.das").write_text(
        "options gen2\nrequire nova_runtime2d\n\n"
        "[export]\ndef on_step(var world : Runtime2DWorldCtx) {\n"
        "    let typeGuid = script_type_guid(world)\n"
        "    let score = read_field_i64(world, typeGuid, 1ul, 0l)\n"
        "    write_field_i64(world, typeGuid, 1ul, score + 10l)\n}\n",
        encoding="utf-8",
    )
    (proj / "ui").mkdir()
    (proj / "ui/panel.rml").write_text("<rml><body>Asset bake</body></rml>\n", encoding="utf-8")
    (proj / "ui/panel.rcss").write_text("body { opacity: 1; }\n", encoding="utf-8")
    shutil.copy2(shader_info["sprite_frag_spv"], proj / "shaders/sprite_frag.spv")
    shutil.copy2(shader_info["sprite_frag_es"], proj / "shaders/sprite_frag.es")
    shutil.copy2(shader_info["sprite_frag_refl"], proj / "shaders/sprite_frag_reflection.json")
    shutil.copy2(baker_info["web_webgl2_dir"] / "cooked_manifest.json", proj / "cooked/cooked_manifest.json")

    sf = shader_info["records"]["sprite_frag"]
    sdf = shader_info["records"]["sdf_frag"]

    proj_cfg = {
        "projectName": "E2EBakeDemo",
        "gameId": "nova_e2ebake",
        "channel": "e2e-release",
        "simulationMode": "script-driven",
        "entryScript": "scripts/main.das",
        "requiredProjectFiles": [
            "scripts/main.das",
            "ui/panel.rml",
            "ui/panel.rcss",
            "shaders/sprite_frag.spv",
            "shaders/sprite_frag.es",
            "shaders/sprite_frag_reflection.json",
            "cooked/cooked_manifest.json",
        ],
        "scenes": [{"path": "scenes/arena.scene", "components": ["Sprite2D", "Camera2D"]}],
        "stripPolicy": {"Sprite2D": "remove", "Camera2D": "remove"},
        "subpackages": [
            {
                "name": "arena_content",
                "assets": [
                    "shaders/sprite_frag_reflection.json",
                    "cooked/cooked_manifest.json",
                    "shaders/sprite_frag.spv",
                    "shaders/sprite_frag.es",
                ],
                "dependencies": ["bootstrap"],
            },
        ],
        "gpuVendorId": 4318,
        "deviceId": 9999,
        "driverVersion": "560.70.0",
        "requiredShaderVariants": ["sprite_fragment", "sdf_text_fragment"],
        "shaderVariants": [
            {
                "variantKey": "sprite_fragment",
                "backend": "Vulkan",
                "compiled": True,
                "binaryHash": sf["spirvSha256"],
                "tier": "bootstrap",
            },
            {
                "variantKey": "sdf_text_fragment",
                "backend": "Vulkan",
                "compiled": True,
                "binaryHash": sdf["spirvSha256"],
                "tier": "bootstrap",
            },
            {
                "variantKey": "sprite_fragment",
                "backend": "WebGL2",
                "compiled": True,
                "binaryHash": sf["glslEs300Sha256"],
                "tier": "bootstrap",
            },
            {
                "variantKey": "sdf_text_fragment",
                "backend": "WebGL2",
                "compiled": True,
                "binaryHash": sdf["glslEs300Sha256"],
                "tier": "bootstrap",
            },
        ],
        "thirdPartyLicenses": [{"name": "nova_foundation", "license": "MIT (Godot Engine)", "origin": "in-repo"}],
        "fontLicenses": [{"name": "DejaVuSans-Subset", "license": "Bitstream-Vera", "subsettingPermitted": True}],
    }
    config = proj / "nova.project.json"
    config.write_text(json.dumps(proj_cfg, indent=2, sort_keys=True), encoding="utf-8", newline="\n")
    # Preserve the historical variant input as a rejection case. The real
    # export must compile each source pair into the v2 prewarm manifest.
    legacy, _ = invoke(
        log_dir, "builder_neg_legacy_shaders", sys.executable, "-B", PROJECT_BUILDER,
        "export", "--project", proj, "--target", "web", "--profile", "release-2d-web-static",
        "--web-script-profile", "nano-aot", "--out", pdir / "neg_legacy_shaders",
        cwd=ROOT, expect_nonzero=True, env=env,
    )
    require("shader_schema" in legacy.stdout + legacy.stderr, "legacy shader table accepted")
    del proj_cfg["shaderVariants"], proj_cfg["requiredShaderVariants"]
    fixtures = SHADER_COMPILE.parent / "fixtures"
    shutil.copytree(fixtures / "shared", proj / "shaders/shared")
    passes = []
    for material in ("sprite", "sdf_text"):
        rel = f"shaders/{material}.slang"
        shutil.copy2(fixtures / f"{material}.slang", proj / rel)
        passes.append({
            "materialId": material, "passId": "main",
            "vertex": [f"{material}.vertex", rel, "vertexMain"],
            "fragment": [f"{material}.fragment", rel, "fragmentMain"],
            "defines": [], "slotCounts": [0], "orientations": ["Direct"], "usage": [["bootstrap", ""]],
            "state": {
                "vertexLayout": {
                    "buffers": [[0, 36, False]],
                    "attributes": [[0, 0, "Float32x3", 0], [1, 0, "Float32x2", 12], [2, 0, "Float32x4", 20]],
                },
                "primitive": ["TriangleList", "None", "CounterClockwise"],
                "depthStencil": ["Undefined", False, "Always", False],
                "colorTargets": [["RGBA8Unorm", 15, True, ["SrcAlpha", "OneMinusSrcAlpha", "Add"],
                                  ["One", "OneMinusSrcAlpha", "Add"]]],
                "sampleCount": 1,
            },
        })
    proj_cfg["shaderPasses"] = passes
    config.write_text(json.dumps(proj_cfg, indent=2, sort_keys=True), encoding="utf-8", newline="\n")

    # Ephemeral Ed25519 key (keyId=7)
    key_id = 7
    secret_seed_hex = "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb"
    signing_key = pdir / "signing_key.json"
    signing_key.write_text(json.dumps({"keyId": key_id, "seedHex": secret_seed_hex}), encoding="utf-8")

    # Export 1: Web target (signed)
    web_out = pdir / "export_web"
    web_stage_logs = pdir / "export_web_stage_logs"
    res_web, _ = invoke(
        log_dir,
        "builder_export_web",
        sys.executable,
        "-B",
        PROJECT_BUILDER,
        "export",
        "--project",
        proj,
        "--target",
        "web",
        "--profile",
        "release-2d-web-static",
        "--web-script-profile", "nano-aot",
        "--out",
        web_out,
        "--signing-key",
        signing_key,
        "--stage-logs-dir",
        web_stage_logs,
        cwd=ROOT,
        env=env,
    )
    web_res = json.loads(res_web.stdout)
    require(web_res["ok"] and web_res["stagesCompleted"] == 9, f"web export failed: {web_res}")

    # Validate web manifest strictly
    res_val, _ = invoke(
        log_dir,
        "builder_validate_web",
        sys.executable,
        "-B",
        PROJECT_BUILDER,
        "validate",
        "--manifest",
        web_out / "build-manifest.json",
        "--strict-licenses",
        cwd=ROOT,
        env=env,
    )
    val_json = json.loads(res_val.stdout)
    require(val_json["ok"] and val_json["signatureVerified"], f"web validate failed: {val_json}")

    # Verify .build_stages stays out of release dir & secret seed never leaked into build-manifest.json or stage logs!
    require(not (web_out / ".build_stages").exists(), ".build_stages leaked into web release output")
    require(secret_seed_hex not in (web_out / "build-manifest.json").read_text(encoding="utf-8"), "signing seed leaked in manifest")
    for lf in web_stage_logs.rglob("*"):
        if lf.is_file():
            require(secret_seed_hex not in lf.read_text(encoding="utf-8"), f"signing seed leaked in {lf}")

    # Export 2: Second isolated Web build -> diff-build must report identical=True!
    web_out_repro = pdir / "export_web_repro"
    invoke(
        log_dir,
        "builder_export_web_repro",
        sys.executable,
        "-B",
        PROJECT_BUILDER,
        "export",
        "--project",
        proj,
        "--target",
        "web",
        "--profile",
        "release-2d-web-static",
        "--web-script-profile", "nano-aot",
        "--out",
        web_out_repro,
        "--signing-key",
        signing_key,
        cwd=ROOT,
        env=env,
    )
    res_diff, _ = invoke(
        log_dir,
        "builder_diff_web",
        sys.executable,
        "-B",
        PROJECT_BUILDER,
        "diff-build",
        "--base",
        web_out / "build-manifest.json",
        "--new",
        web_out_repro / "build-manifest.json",
        cwd=ROOT,
        env=env,
    )
    diff_json = json.loads(res_diff.stdout)
    require(diff_json["identical"] is True, f"reproducibility diff failed: {diff_json}")

    # Export 3: Compiled Web WASM delivery (signed + validated + Node WASM smoke)
    web_wasm_out = pdir / "export_web_compiled"
    # TD-019 allows valid project shaderPasses in compiled Web Runtime2D; invalid specs must fail before publication.
    compiled_proj = pdir / "compiled_project"
    shutil.copytree(proj, compiled_proj)
    compiled_config = compiled_proj / config.name
    compiled_args = [
        sys.executable, "-B", PROJECT_BUILDER, "export", "--project", compiled_proj, "--target", "web",
        "--profile", "release-2d-web-static", "--web-script-profile", "nano-aot",
        "--signing-key", signing_key, "--compile-native",
    ]
    invalid_shader_passes = [{
        **passes[0],
        "vertex": ["missing.vertex", "shaders/missing_pass.slang", "vertexMain"],
    }]
    compiled_cfg = dict(proj_cfg)
    del compiled_cfg["shaderPasses"]
    for field, value, stage, code, expected_field in (
        ("gameId", "com.novaengine.e2ebake", "01_validate_config", "invalid_project_config", "gameId"),
        ("shaderPasses", invalid_shader_passes, "04_cook_assets", "shader_artifact", "shaderPasses[0].vertex[1]"),
    ):
        bad_out = pdir / f"neg_compiled_{field}"
        compiled_config.write_text(json.dumps({**compiled_cfg, field: value}), encoding="utf-8")
        rejected, _ = invoke(
            log_dir, f"builder_neg_compiled_{field}", *compiled_args, "--out", bad_out,
            expected_code=2, cwd=ROOT, env=env,
        )
        error = json.loads(rejected.stderr)
        require(error["stage"] == stage and error["code"] == code
                and error["details"]["field"] == expected_field and not bad_out.exists(),
                f"expected compiled Web {field} rejection before publication: {error}")
    compiled_config.write_text(json.dumps(compiled_cfg), encoding="utf-8")
    res_wasm, _ = invoke(
        log_dir, "builder_export_web_compiled", *compiled_args, "--out", web_wasm_out,
        timeout=1200, cwd=ROOT, env=env,
    )
    wasm_res = json.loads(res_wasm.stdout)
    require(wasm_res["ok"] and wasm_res["stagesCompleted"] == 9, f"compiled web export failed: {wasm_res}")
    require(wasm_res["smokeResult"]["status"] == "passed_node_wasm", f"web wasm smoke failed: {wasm_res}")

    res_wasm_val, _ = invoke(
        log_dir,
        "builder_validate_web_compiled",
        sys.executable,
        "-B",
        PROJECT_BUILDER,
        "validate",
        "--manifest",
        web_wasm_out / "build-manifest.json",
        "--strict-licenses",
        cwd=ROOT,
        env=env,
    )
    require(json.loads(res_wasm_val.stdout)["signatureVerified"] is True, "compiled web manifest signature not verified")

    # ADR-0020 / ADR-0024 Negative: retired minigame targets & minigame profile must be rejected
    for retired_target in ("minigame_wx", "minigame_tt"):
        res_ret, _ = invoke(
            log_dir,
            f"builder_neg_retired_{retired_target}",
            sys.executable,
            "-B",
            PROJECT_BUILDER,
            "export",
            "--project",
            proj,
            "--target",
            retired_target,
            "--profile",
            "release-2d-web-static",
            "--out",
            pdir / f"neg_retired_{retired_target}",
            cwd=ROOT,
            expect_nonzero=True,
            env=env,
        )
        require("retired_target_adr0020" in (res_ret.stdout + res_ret.stderr),
                f"expected retired_target_adr0020 for {retired_target}")
    res_ret_prof, _ = invoke(
        log_dir,
        "builder_neg_retired_profile",
        sys.executable,
        "-B",
        PROJECT_BUILDER,
        "export",
        "--project",
        proj,
        "--target",
        "web",
        "--profile",
        "release-2d-minigame-static",
        "--out",
        pdir / "neg_retired_profile",
        cwd=ROOT,
        expect_nonzero=True,
        env=env,
    )
    require("retired_profile_adr0020" in (res_ret_prof.stdout + res_ret_prof.stderr),
            "expected retired_profile_adr0020 for release-2d-minigame-static")

    # Negative 1: Mid-stage failure never publishes output dir
    mid_fail_out = pdir / "neg_mid_fail"
    mid_failure, _ = invoke(
        log_dir,
        "builder_neg_mid_stage",
        sys.executable,
        "-B",
        PROJECT_BUILDER,
        "export",
        "--project",
        proj,
        "--target",
        "web",
        "--profile",
        "release-2d-web-static",
        "--web-script-profile", "nano-aot",
        "--out",
        mid_fail_out,
        "--fail-at-stage",
        "05_plan_generate",
        cwd=ROOT,
        expect_nonzero=True,
        env=env,
    )
    require("injected_mid_stage_failure" in (mid_failure.stdout + mid_failure.stderr),
            "expected an injected failure at stage 05")
    require(not mid_fail_out.exists(), "mid-stage failure leaked output directory")

    # Negative 2: Tampered build-manifest.json rejected by validate
    tamper_dir = pdir / "neg_tamper"
    shutil.copytree(web_out, tamper_dir)
    tm_path = tamper_dir / "build-manifest.json"
    tm_obj = json.loads(tm_path.read_text(encoding="utf-8"))
    tm_obj["channel"] = "tampered-channel"
    tm_path.write_text(json.dumps(tm_obj, indent=2, sort_keys=True), encoding="utf-8")
    invoke(
        log_dir,
        "builder_neg_tamper",
        sys.executable,
        "-B",
        PROJECT_BUILDER,
        "validate",
        "--manifest",
        tm_path,
        cwd=ROOT,
        expect_nonzero=True,
        env=env,
    )

    print(
        f"[STAGE-4 PROJECT_BUILDER] PASS web template+compiled signed & validated (repro_sha={diff_json['baseNormalizedSha256'][:16]}.., "
        f"web_smoke=passed_node_wasm, retired_targets & mid_fail & tamper rejected)",
        flush=True,
    )
    return {
        "dir": pdir,
        "web_out": web_out,
        "web_wasm_out": web_wasm_out,
        "key_id": key_id,
        "seed_bytes": bytes.fromhex(secret_seed_hex),
        "repro_sha256": diff_json["baseNormalizedSha256"],
    }


# ---------------------------------------------------------------------------
# Assemble runtime payload directory + pipeline_bundle.bin for C++ loader
# ---------------------------------------------------------------------------
def assemble_runtime_payload(
    out: Path,
    shader_info: dict,
    baker_info: dict,
    pkg_info: dict,
) -> Path:
    if str(BUILDER_DIR) not in sys.path:
        sys.path.insert(0, str(BUILDER_DIR))
    from nova_builder.crypto import canonicalize_update_manifest, ed25519_public_key, ed25519_sign
    from nova_builder.manifest import canonical_json_bytes

    rdir = out / "runtime_payload"
    if rdir.exists():
        shutil.rmtree(rdir)
    (rdir / "shaders").mkdir(parents=True)
    (rdir / "package").mkdir(parents=True)

    # Copy real Stage 2, 3, 4 outputs into runtime_payload/

    shutil.copy2(shader_info["sprite_vert_spv"], rdir / "shaders/sprite_vert.spv")
    shutil.copy2(shader_info["sprite_frag_spv"], rdir / "shaders/sprite_frag.spv")
    shutil.copy2(shader_info["sprite_frag_es"], rdir / "shaders/sprite_frag.es")
    shutil.copy2(shader_info["sdf_frag_spv"], rdir / "shaders/sdf_frag.spv")
    shutil.copy2(shader_info["sdf_frag_es"], rdir / "shaders/sdf_frag.es")
    shutil.copy2(shader_info["sprite_frag_refl"], rdir / "shaders/sprite_frag_reflection.json")

    shutil.copytree(baker_info["web_webgl2_dir"], rdir / "cooked")

    web_out = pkg_info["web_out"]
    shutil.copy2(web_out / "content/bootstrap.pak", rdir / "package/bootstrap.pak")
    build_manifest = json.loads((web_out / "build-manifest.json").read_text(encoding="utf-8"))
    build_manifest_sig = bytes.fromhex(build_manifest["signing"]["signatureHex"])
    unsigned_manifest = json.loads(json.dumps(build_manifest))
    unsigned_manifest["signing"].pop("signatureHex", None)
    unsigned_bytes = canonical_json_bytes(unsigned_manifest)
    (rdir / "package/build_manifest_unsigned.json").write_bytes(unsigned_bytes)

    seed = pkg_info["seed_bytes"]
    pub_key = ed25519_public_key(seed)
    require(pub_key.hex() == build_manifest["signing"]["publicKeyHex"], "Ed25519 pubkey mismatch")

    shell_digest = bytes.fromhex(build_manifest["shellDigest"])
    logic_digest = bytes.fromhex(build_manifest["logicContentDigest"])
    derived_digest = bytes.fromhex(build_manifest["derivedDigest"])
    schema_hash_64 = int.from_bytes(bytes.fromhex(build_manifest["schemaHash"])[:8], "little")
    feature_hash_64 = int.from_bytes(bytes.fromhex(build_manifest["featureHash"])[:8], "little")
    game_id = build_manifest["gameId"]
    channel = build_manifest["channel"]

    tree = baker_info["web_webgl2_tree"]
    update_rel_paths = [
        "shaders/sprite_frag_reflection.json",
        "shaders/sprite_frag.spv",
        "shaders/sprite_frag.es",
        "cooked/cooked_manifest.json",
        f"cooked/versions/{tree}/{3:016x}.bin",  # NAT1 atlas
        f"cooked/versions/{tree}/{6:016x}.bin",  # NPF1 prefab
        "package/bootstrap.pak",
    ]
    items_for_sig = []
    for rel in update_rel_paths:
        raw = (rdir / rel).read_bytes()
        items_for_sig.append(
            {
                "path": rel,
                "declaredKind": 0,  # UpdateKind::DataContent
                "representationBit": 1,  # kRepDataOnly
                "sizeBytes": len(raw),
                "sha256": sha256_bytes(raw),
            }
        )

    def sign_update(*, chan: str, sec_ver: int, sec_floor: int, items: list[dict]) -> bytes:
        msg = canonicalize_update_manifest(
            game_id=game_id,
            channel=chan,
            platform_enum=6,  # PlatformTarget::Web
            abi="wasm32",
            engine_abi_version=1,
            min_runtime_version=1,
            schema_hash=schema_hash_64,
            feature_hash=feature_hash_64,
            content_version=2,
            security_version=sec_ver,
            min_security_version_floor=sec_floor,
            update_kind_enum=0,
            required_representation_bit=1,
            shell_digest=shell_digest,
            logic_content_digest=logic_digest,
            derived_digest=derived_digest,
            items=items,
        )
        return ed25519_sign(seed, msg)

    sig_v1 = sign_update(chan=channel, sec_ver=2, sec_floor=2, items=items_for_sig)
    sig_bad_chan = sign_update(chan="staging-only", sec_ver=2, sec_floor=2, items=items_for_sig)
    sig_downgrade = sign_update(chan=channel, sec_ver=1, sec_floor=1, items=items_for_sig)

    spoofed_elf = bytes([
        0x7F, ord("E"), ord("L"), ord("F"), 2, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        3, 0, 0xB7, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    ])
    sig_spoof = sign_update(
        chan=channel,
        sec_ver=2,
        sec_floor=2,
        items=[
            {
                "path": "data/fake_level.bin",
                "declaredKind": 0,
                "representationBit": 1,
                "sizeBytes": len(spoofed_elf),
                "sha256": sha256_bytes(spoofed_elf),
            }
        ],
    )

    def pack_str(s: str) -> bytes:
        b = s.encode("utf-8")
        return struct.pack("<I", len(b)) + b

    buf = bytearray()
    buf.extend(b"NE2E")
    buf.extend(struct.pack("<I", 2))
    buf.extend(struct.pack("<I", pkg_info["key_id"]))
    buf.extend(pub_key)
    buf.extend(build_manifest_sig)
    buf.extend(sig_v1)
    buf.extend(sig_bad_chan)
    buf.extend(sig_downgrade)
    buf.extend(sig_spoof)
    buf.extend(shell_digest)
    buf.extend(logic_digest)
    buf.extend(derived_digest)
    buf.extend(struct.pack("<QQ", schema_hash_64, feature_hash_64))
    buf.extend(sha256_bytes((rdir / "shaders/sprite_vert.spv").read_bytes()))
    buf.extend(sha256_bytes((rdir / "shaders/sprite_frag.spv").read_bytes()))
    buf.extend(sha256_bytes((rdir / "shaders/sprite_frag.es").read_bytes()))
    buf.extend(sha256_bytes((rdir / "shaders/sdf_frag.spv").read_bytes()))
    buf.extend(sha256_bytes((rdir / "shaders/sdf_frag.es").read_bytes()))
    buf.extend(sha256_bytes((rdir / "shaders/sprite_frag_reflection.json").read_bytes()))
    buf.extend(struct.pack("<I", baker_info["asset_count"]))
    buf.extend(pack_str("web_webgl2"))
    buf.extend(pack_str(game_id))
    buf.extend(pack_str(channel))
    buf.extend(struct.pack("<I", len(items_for_sig)))
    for item in items_for_sig:
        buf.extend(pack_str(item["path"]))
        buf.extend(item["sha256"])
        buf.extend(struct.pack("<Q", item["sizeBytes"]))

    (rdir / "pipeline_bundle.bin").write_bytes(bytes(buf))
    return rdir


# ---------------------------------------------------------------------------
# Stage 5: Emscripten WASM Release + Sanitizer C++ Build & Runtime Loader Execution
# ---------------------------------------------------------------------------
def build_cpp_config(out: Path, name: str, sanitizer: str, env: dict[str, str]) -> dict:
    bdir = out / f"build_{name}"
    if bdir.exists():
        shutil.rmtree(bdir)
    bdir.mkdir(parents=True)
    log_dir = out / "logs" / f"build_{name}"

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
    invoke(log_dir, "build", "cmake", "--build", bdir, "--parallel",
           env.get("CMAKE_BUILD_PARALLEL_LEVEL") or "6", cwd=bdir, env=env)

    # Verify compile_commands flags on our own TU
    db = json.loads((bdir / "compile_commands.json").read_text(encoding="utf-8"))
    expected_flags = set(OWN_FLAGS_SAN if sanitizer else OWN_FLAGS_RELEASE)
    own_rows = [row for row in db if Path(row["file"]).resolve().is_relative_to(HERE)]
    require(len(own_rows) == 1, f"{name}: expected 1 own TU in compile_commands, found {len(own_rows)}")
    for row in own_rows:
        tokens = set(row["command"].split())
        missing = expected_flags - tokens
        require(not missing, f"{name}: missing compile flags {missing} in {row['file']}")

    # Link map audit
    map_text = (bdir / "e2e_asset_bake_runtime.map").read_text(encoding="utf-8", errors="replace")
    hit = FORBIDDEN_LINK.search(wasm_link_names(map_text))
    require(hit is None, f"{name}: forbidden dependency in link map: {hit.group(0) if hit else ''}")

    llvm_nm = shutil.which("llvm-nm", path=env.get("PATH"))
    if llvm_nm:
        for lib_rel in (
            "asset/libnova_asset.a",
            "asset_cook/libnova_cook_reader.a",
            "packaging/libnova_packaging.a",
        ):
            syms, _ = invoke(log_dir, Path(lib_rel).stem + "_nm", llvm_nm, "-C", bdir / lib_rel, env=env)
            require(
                not re.search(r"std::(?:__\w+::)?(vector|basic_string|map|unordered_map|set|function|shared_ptr|unique_ptr)<", syms.stdout),
                f"{name}: forbidden STL symbol leaked into {lib_rel}",
            )

    print(f"[BUILD] {name}: OK (flags, map, symbols verified)", flush=True)
    return {"dir": bdir, "sanitizer": sanitizer}


def parse_kv(line: str) -> dict[str, str]:
    out: dict[str, str] = {}
    for tok in line.strip().split()[1:]:
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def run_cpp_runtime_suite(out: Path, builds: dict[str, dict], payload_dir: Path, env: dict[str, str]) -> dict:
    log_dir = out / "logs/runtime"
    results: dict[str, dict] = {}
    baseline_stdout: str | None = None
    baseline_fp: str | None = None
    cpp_checks = 0

    for cfg_name, info in builds.items():
        bdir = info["dir"]
        cmd = ["node", bdir / "e2e_asset_bake_runtime.js", payload_dir]
        res, elapsed = invoke(log_dir, f"run_{cfg_name}", *cmd, cwd=out, env=env)
        norm = res.stdout.replace("\r", "").strip()
        pass_line = next((ln for ln in norm.splitlines() if ln.startswith("E2E_ASSET_BAKE_PASS ")), None)
        require(pass_line is not None, f"Missing E2E_ASSET_BAKE_PASS in {cfg_name}:\n{norm}")
        kv = parse_kv(pass_line)
        require(
            kv.get("leaks") == "0" and kv.get("active_count") == "0" and kv.get("active_bytes") == "0",
            f"Foundation memory leak detected in {cfg_name}: {kv}",
        )
        if baseline_stdout is None:
            baseline_stdout = norm
            baseline_fp = kv["fingerprint"]
            cpp_checks = int(kv["checks"])
        else:
            require(
                norm == baseline_stdout and kv["fingerprint"] == baseline_fp,
                f"Cross-config determinism mismatch in {cfg_name}:\nGOT:\n{norm}\nWANT:\n{baseline_stdout}",
            )
        results[cfg_name] = {
            "checks": int(kv["checks"]),
            "leaks": int(kv["leaks"]),
            "fingerprint": kv["fingerprint"],
            "elapsed_sec": round(elapsed, 3),
        }
        print(
            f"[STAGE-5 RUNTIME] {cfg_name}: checks={kv['checks']} leaks=0 fp={kv['fingerprint']} ({elapsed:.2f}s)",
            flush=True,
        )

    return {
        "configs": results,
        "cpp_checks_per_config": cpp_checks,
        "fingerprint": baseline_fp,
        "all_configs_identical": True,
        "stdout": baseline_stdout,
    }


def main() -> None:
    parser = argparse.ArgumentParser(description="NovaEngine Full Authoring Pipeline E2E Verification Suite")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT, help="Isolated out-of-tree output directory")
    args = parser.parse_args()

    out = args.output.resolve()
    require(not out.is_relative_to(ROOT) and not ROOT.is_relative_to(out),
            f"Output directory must be disjoint from the repository: {out}")
    out.mkdir(parents=True, exist_ok=True)
    log_dir = out / "logs"
    env = build_env(out)

    # Tool versions
    versions: dict[str, str] = {"python": sys.version.splitlines()[0]}
    for tool in ("em++", "cmake", "ninja", "node"):
        r, _ = invoke(log_dir, f"ver_{tool.replace('+', 'p')}", tool, "--version", env=env)
        versions[tool] = r.stdout.splitlines()[0].strip() if r.stdout else ""

    stl_sources = check_stl_purity()
    print(f"[STL] ADR-0012 static source scan clean: {stl_sources}", flush=True)

    san = run_sanitizer_selfcheck(out, env)

    # Real authoring pipeline Stages 2..4
    shader_info = run_stage2_shader_compiler(out, log_dir, env)
    baker_info = run_stage3_asset_baker(out, log_dir, env, shader_info)
    pkg_info = run_stage4_project_builder(out, log_dir, env, shader_info, baker_info)
    payload_dir = assemble_runtime_payload(out, shader_info, baker_info, pkg_info)

    # Real C++ runtime loader builds (Emscripten wasm32 Release + wasm32 UBSan + wasm32 ASan)
    builds: dict[str, dict] = {
        "wasm": build_cpp_config(out, "wasm", sanitizer="", env=env),
    }
    for mode in ("undefined", "address"):
        if san["emscripten_wasm32"][mode]["status"] == "LIVE":
            builds[f"wasm_{mode}"] = build_cpp_config(out, f"wasm_{mode}", sanitizer=mode, env=env)

    require("wasm_undefined" in builds and "wasm_address" in builds, "Emscripten UBSan and ASan must both be LIVE")

    runtime_report = run_cpp_runtime_suite(out, builds, payload_dir, env)

    total_checks = g_py_checks + runtime_report["cpp_checks_per_config"] * len(builds)
    summary = {
        "status": "PASS",
        "total_checks": total_checks,
        "python_pipeline_checks": g_py_checks,
        "cpp_checks_per_config": runtime_report["cpp_checks_per_config"],
        "cpp_configs_count": len(builds),
        "leaks": 0,
        "versions": versions,
        "stl_checked_sources": stl_sources,
        "sanitizer_selfcheck": san,
        "stage2_shader_compiler": {
            "index_sha256": shader_info["index_sha256"],
            "sprite_frag_spirv_sha256": shader_info["records"]["sprite_frag"]["spirvSha256"],
            "sprite_frag_es300_sha256": shader_info["records"]["sprite_frag"]["glslEs300Sha256"],
            "sprite_frag_refl_sha256": shader_info["records"]["sprite_frag"]["reflectionSha256"],
            "sdf_frag_spirv_sha256": shader_info["records"]["sdf_frag"]["spirvSha256"],
            "sdf_frag_es300_sha256": shader_info["records"]["sdf_frag"]["glslEs300Sha256"],
        },
        "stage3_asset_baker": {
            "asset_count": baker_info["asset_count"],
            "web_webgl2_tree": baker_info["web_webgl2_tree"],
            "web_webgl2_manifest_sha256": baker_info["web_webgl2_manifest_sha256"],
        },
        "stage4_project_builder": {
            "repro_sha256": pkg_info["repro_sha256"],
            "key_id": pkg_info["key_id"],
        },
        "stage5_runtime": runtime_report,
    }
    (out / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print(
        f"PASS E2E_ASSET_BAKE checks={total_checks} (py={g_py_checks}, cpp={runtime_report['cpp_checks_per_config']}x{len(builds)}) "
        f"leaks=0 fp={runtime_report['fingerprint']} summary={out / 'summary.json'}",
        flush=True,
    )


if __name__ == "__main__":
    main()
