#!/usr/bin/env python3
"""SPEC-009 DATA-01 End-to-End Asset Cook -> Runtime Consumption & REC-07/REC-08 Recovery Suite.

Run from GameEngine root with Python 3.11+:
    python -B tests/data01_cook_runtime/verify.py

All temporary builds, cooked workspaces, isolated EM_CACHE, and logs live in
$TEMP/nova-data01-cook-runtime/ (or --output).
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
import tempfile
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]

sys.path.insert(0, str(ROOT / "scripts"))
try:
    from wasm_link_map import wasm_link_names
finally:
    sys.path.pop(0)
BAKER = ROOT / "tools" / "asset_baker" / "baker.py"
PIXIS = ROOT / "tests" / "fixtures" / "pixijs"
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova-data01-cook-runtime"
DEFAULT_TOOLCHAIN = Path(r"C:\AA\.temp\NovaEngine\TASK-008-03\toolchain")

OWN_FLAGS_RELEASE = ("-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions")
OWN_FLAGS_SAN = ("-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions")
PROBE_FLAGS = ("-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions")
NODE_FLAGS = (
    "-sENVIRONMENT=node",
    "-sWASM_ASYNC_COMPILATION=0",
    "-sEXIT_RUNTIME=1",
    "-sALLOW_MEMORY_GROWTH=1",
    "-sABORTING_MALLOC=0",
)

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
    r"\bstd::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|numeric_limits|is_\w+)\b)"
    r"|#\s*include\s*<\s*(?:vector|map|unordered_map|set|unordered_set|array|string|string_view|"
    r"memory|algorithm|span|list|deque|queue|stack|functional|optional|variant|tuple|iostream|fstream|sstream)\s*>"
)


def require(cond: bool, msg: str) -> None:
    if not cond:
        raise RuntimeError(msg)


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def guid_hex(n: int) -> str:
    return f"{n:016x}"


def dir_tree_hash(directory: Path) -> str:
    h = hashlib.sha256()
    for path in sorted(directory.rglob("*")):
        if path.is_file():
            h.update(path.relative_to(directory).as_posix().encode("utf-8") + b"\0")
            h.update(path.stat().st_size.to_bytes(8, "little"))
            with path.open("rb") as stream:
                while chunk := stream.read(65536):
                    h.update(chunk)
    return h.hexdigest()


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


def build_env(out: Path) -> dict[str, str]:
    env = dict(os.environ)
    dotnet_sdk = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Sdk.win-x64\10.0.14\tools")
    dotnet_cache = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Cache.win-x64\10.0.14\tools\emscripten\cache")
    dotnet_py = Path(r"C:\Program Files\dotnet\packs\Microsoft.NET.Runtime.Emscripten.3.1.56.Python.win-x64\10.0.14\tools\python.exe")
    seed_cache: Path | None = None
    using_dotnet = False

    if os.name == "nt":
        tc_raw = env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
        tc_root = Path(tc_raw) if tc_raw else (DEFAULT_TOOLCHAIN if DEFAULT_TOOLCHAIN.is_dir() else None)
        existing_parts = [p for p in env.get("PATH", "").split(os.pathsep) if p]
        extra_bins: list[str] = []
        if tc_root and tc_root.is_dir():
            env["NOVA_TOOLCHAIN_ROOT"] = str(tc_root)
            candidates = [
                tc_root / "emsdk" / "install" / "emscripten",
                tc_root / "emsdk" / "install" / "bin",
                tc_root / "emsdk" / "upstream" / "emscripten",
                tc_root / "emsdk" / "upstream" / "bin",
                tc_root,
            ]
            em_cfg = tc_root / "emsdk" / ".emscripten"
            if em_cfg.is_file():
                env["EM_CONFIG"] = str(em_cfg)
            extra_bins.extend(str(p) for p in candidates if p.is_dir())
            cand_cache = tc_root / "emsdk" / "install" / "emscripten" / "cache"
            if cand_cache.is_dir():
                seed_cache = cand_cache
            filtered_existing = [p for p in existing_parts if not p.strip(' "').upper().startswith("F:")]
            ordered = [*extra_bins, *filtered_existing]
        else:
            ordered = existing_parts

        # Fallback to host dotnet Emscripten 3.1.56 pack if em++ is not already on PATH.
        temp_path = os.pathsep.join(ordered)
        if not shutil.which("em++", path=temp_path) and (dotnet_sdk / "emscripten" / "em++.bat").is_file():
            ordered = [str(dotnet_sdk / "emscripten"), str(dotnet_sdk / "bin"), *ordered]
            using_dotnet = True
            if dotnet_cache.is_dir():
                seed_cache = dotnet_cache
            if dotnet_py.is_file():
                env["EMSDK_PYTHON"] = str(dotnet_py)

        # Also include ~/.nova_toolchains/bin if present on PATH discovery.
        nova_tc_bin = Path.home() / ".nova_toolchains" / "bin"
        if nova_tc_bin.is_dir():
            ordered.append(str(nova_tc_bin))

        seen = set()
        deduped = []
        for entry in ordered:
            key = os.path.normcase(os.path.normpath(entry))
            if key not in seen:
                seen.add(key)
                deduped.append(entry)
        env["PATH"] = os.pathsep.join(deduped)

    # Reuse prebuilt EM_CACHE with ASan/UBSan sysroot libs intact when available (e.g. env3.ps1),
    # otherwise isolate a writable EM_CACHE and strip FROZEN_CACHE so ASan/UBSan can build sysroot libs.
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

    tmp_dir = out / "tmp"
    tmp_dir.mkdir(parents=True, exist_ok=True)
    env["EM_CACHE"] = str(em_cache)
    env["EMCC_CORES"] = env["BINARYEN_CORES"] = "2"
    env["TEMP"] = env["TMP"] = env["TMPDIR"] = str(tmp_dir)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def which_tool(name: str, env: dict[str, str]) -> str:
    return shutil.which(name, path=env.get("PATH")) or name


def invoke(
    log_dir: Path,
    label: str,
    *args,
    cwd: Path | None = None,
    check: bool = True,
    expected_code: int = 0,
    timeout: int = 300,
    env: dict[str, str] | None = None,
):
    log_dir.mkdir(parents=True, exist_ok=True)
    first = str(args[0])
    exe = first if Path(first).is_file() else which_tool(first, env or os.environ)
    cmd = [exe, *[str(a) for a in args[1:]]]
    if os.name == "nt" and exe.lower().endswith((".bat", ".cmd")):
        cmd = ["cmd", "/c", *cmd]
    t0 = time.monotonic()
    res = subprocess.run(
        cmd,
        cwd=str(cwd or log_dir),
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
        newline="\n",
    )
    if check and res.returncode != expected_code:
        raise RuntimeError(
            f"[{label}] expected exit {expected_code}, got {res.returncode}: {subprocess.list2cmdline(cmd)}\n"
            f"STDOUT:\n{res.stdout[-2000:]}\nSTDERR:\n{res.stderr[-2000:]}"
        )
    return res, elapsed


def parse_kv(line: str) -> dict[str, str]:
    out: dict[str, str] = {}
    for tok in line.strip().split()[1:]:
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def check_stl_purity() -> list[str]:
    for bad_sample in ("#include <vector>", "std::string name;", "std::unordered_map<int, int> m;"):
        require(FORBIDDEN_STL_SRC.search(bad_sample) is not None, f"STL regex self-check missed: {bad_sample}")

    sources = sorted([*HERE.glob("*.hpp"), *HERE.glob("*.cpp")])
    require(len(sources) >= 3, f"expected >= 3 C++ sources in {HERE}, found {len(sources)}")
    for src in sources:
        text = src.read_text(encoding="utf-8")
        hit = FORBIDDEN_STL_SRC.search(text)
        require(hit is None, f"ADR-0012 STL violation in {src.name}: {hit.group(0) if hit else ''}")
    return [s.name for s in sources]


def canonical_json(obj: dict) -> bytes:
    return json.dumps(obj, sort_keys=True, separators=(",", ":")).encode("utf-8")


def copy_bundle_snapshot(out_live: Path, dest: Path, tree: str) -> None:
    if dest.exists():
        shutil.rmtree(dest)
    (dest / "versions").mkdir(parents=True, exist_ok=True)
    shutil.copy2(out_live / "cooked_manifest.json", dest / "cooked_manifest.json")
    shutil.copytree(out_live / "versions" / tree, dest / "versions" / tree)


def run_baker_pipeline(out: Path, env: dict[str, str]) -> dict:
    """Cook MIT PNGs plus an independent fixed-size RGBA8 budget probe."""
    work_root = out / "cook_work"
    if work_root.exists():
        shutil.rmtree(work_root)
    work_root.mkdir(parents=True, exist_ok=True)
    log_dir = out / "logs" / "baker"

    src_bunny = PIXIS / "bunny.png"
    src_bunny_sat = PIXIS / "bunny_saturated.png"
    src_circle = PIXIS / "circle.png"
    for p in (src_bunny, src_bunny_sat, src_circle):
        require(p.is_file(), f"Missing real external fixture: {p}")

    bunny_bytes = src_bunny.read_bytes()
    bunny_sat_bytes = src_bunny_sat.read_bytes()
    circle_bytes = src_circle.read_bytes()
    # Preserve the 58,328-byte cooked texture used by the lease and OOM checks.
    sys.path.insert(0, str(BAKER.parent))
    try:
        from fixtures.demo import image
        background_bytes = image([90, 60, 30, 128], width=108, height=135)
    finally:
        sys.path.pop(0)

    # Construct real missing-IEND truncated PNG from bunny_saturated.png (strip trailing 12-byte IEND chunk)
    require(bunny_sat_bytes[-12:] == b"\x00\x00\x00\x00IEND\xaeB`\x82", "Unexpected PNG IEND trailer in bunny_saturated.png")
    truncated_png_bytes = bunny_sat_bytes[:-12]
    require(b"IEND" not in truncated_png_bytes, "Truncated PNG still contains IEND")
    truncated_png_path = work_root / "truncated_hero.png"
    truncated_png_path.write_bytes(truncated_png_bytes)

    expected_rebuilt_b = {guid_hex(i) for i in (1, 3, 4, 5, 6, 8)}
    expected_hits_b = {guid_hex(i) for i in (2, 7, 9)}
    all_nine = {guid_hex(i) for i in range(1, 10)}

    profiles_report: dict = {}

    profile = "web_webgl2"
    pdir = work_root / profile
    src = pdir / "src"
    out_live = pdir / "out_live"
    out_clean = pdir / "out_clean"
    cache_dir = pdir / "cache"
    clean_cache = pdir / "clean_cache"
    bundle_a_dir = pdir / "bundle_a"
    bundle_b_dir = pdir / "bundle_b"
    src.mkdir(parents=True, exist_ok=True)

    # Populate source tree with MIT and generated PNGs + structured Atlas/Material/Prefab/Scene DAG
    (src / "hero.png").write_bytes(bunny_bytes)
    (src / "badge.png").write_bytes(circle_bytes)
    (src / "background.png").write_bytes(background_bytes)
    (src / "sprites.atlas").write_bytes(canonical_json({"maxSize": 128, "premultiply": True}))
    (src / "hero.material").write_bytes(canonical_json({"shader": "sprite_unlit", "blend": "premultiplied"}))
    (src / "hero_base.prefab").write_bytes(
        canonical_json({"version": 1, "fields": {"101": 10, "102": "bunny_v1", "103": 1.5, "104": True}})
    )
    (src / "hero_variant.prefab").write_bytes(
        canonical_json({"base": guid_hex(5), "overrides": {"101": 42}})
    )
    (src / "arena.scene").write_bytes(canonical_json({"name": "arena_main", "ambient": 1}))
    (src / "bg_props.material").write_bytes(canonical_json({"shader": "bg_card", "layer": 0}))

    # Register all 9 assets via real baker.py CLI
    registrations = (
        ("hero.png", "Texture", 1, ()),
        ("badge.png", "Texture", 2, ()),
        ("sprites.atlas", "Atlas", 3, (1, 2)),
        ("hero.material", "Material", 4, (3,)),
        ("hero_base.prefab", "Prefab", 5, (3,)),
        ("hero_variant.prefab", "Prefab", 6, (5,)),
        ("background.png", "Texture", 7, ()),
        ("arena.scene", "Scene", 8, (4, 6)),
        ("bg_props.material", "Material", 9, (7,)),
    )
    for rel, kind, num, deps in registrations:
        reg_args = [sys.executable, "-B", BAKER, "register", src, rel, kind, "--guid", guid_hex(num)]
        for dep in deps:
            reg_args.extend(["--dep", guid_hex(dep)])
        r, _ = invoke(log_dir, f"{profile}_reg_{num}", *reg_args, cwd=ROOT, env=env)
        reply = json.loads(r.stdout)
        require(reply["guid"] == guid_hex(num), f"register guid mismatch for {rel}: {reply}")

    cook_base = [sys.executable, "-B", BAKER, "cook", src, "--output", out_live, "--cache", cache_dir, "--profile", profile]

    # 1) Cold full cook -> Bundle A
    cold_res, _ = invoke(log_dir, f"{profile}_cook_a_cold", *cook_base, cwd=ROOT, env=env)
    cold = json.loads(cold_res.stdout)
    require(set(cold["rebuilt"]) == all_nine and cold["hits"] == [], f"{profile} cold cook mismatch: {cold}")
    tree_a = cold["tree"]
    manifest_a_bytes = (out_live / "cooked_manifest.json").read_bytes()
    manifest_a = json.loads(manifest_a_bytes)
    live_hash_a = dir_tree_hash(out_live)
    copy_bundle_snapshot(out_live, bundle_a_dir, tree_a)

    # Warm no-op cook -> 9/9 cache hits
    warm_res, _ = invoke(log_dir, f"{profile}_cook_a_warm", *cook_base, cwd=ROOT, env=env)
    warm = json.loads(warm_res.stdout)
    require(warm["rebuilt"] == [] and set(warm["hits"]) == all_nine and warm["tree"] == tree_a, f"{profile} warm mismatch: {warm}")

    # 2) REC-07a: Missing-IEND truncated PNG -> baker rejects, Bundle A untouched!
    (src / "hero.png").write_bytes(truncated_png_bytes)
    trunc_res, _ = invoke(log_dir, f"{profile}_rec07_missing_iend", *cook_base, cwd=ROOT, expected_code=2, env=env)
    trunc_diag = json.loads(trunc_res.stderr)
    require(
        trunc_diag.get("code") == "invalid_png_chunk" and trunc_diag.get("path") == "hero.png",
        f"{profile} REC-07 missing-IEND unexpected diagnostic: {trunc_diag}",
    )
    require(dir_tree_hash(out_live) == live_hash_a, f"{profile} REC-07 missing-IEND mutated published Bundle A!")
    require((out_live / "cooked_manifest.json").read_bytes() == manifest_a_bytes, f"{profile} manifest A overwritten!")
    require(not list(out_live.glob(".staging-*")), f"{profile} leaked .staging-* directory after failure!")

    # 3) REC-07b: Corrupted incremental cook cache (both with broken source AND recovery with valid source)
    key_by_guid = {row["guid"]: row["key"] for row in manifest_a["assets"]}
    cache_hero = cache_dir / (key_by_guid[guid_hex(1)] + ".cache")
    cache_badge = cache_dir / (key_by_guid[guid_hex(2)] + ".cache")
    require(cache_hero.is_file() and cache_badge.is_file(), "Expected cache files missing")

    # 3a) Corrupt hero cache + keep truncated PNG -> still fails & preserves Bundle A
    cache_hero.write_bytes(b"CORRUPT_CACHE_GARBAGE" * 16)
    corrupt_fail_res, _ = invoke(
        log_dir, f"{profile}_rec07_corrupt_cache_bad_src", *cook_base, cwd=ROOT, expected_code=2, env=env
    )
    corrupt_fail_diag = json.loads(corrupt_fail_res.stderr)
    require(corrupt_fail_diag.get("code") == "invalid_png_chunk", f"Unexpected diag: {corrupt_fail_diag}")
    require(dir_tree_hash(out_live) == live_hash_a, f"{profile} corrupt cache + bad src mutated Bundle A!")

    # 3b) Restore valid bunny.png while hero cache is truncated (10 B) and badge cache has flipped payload byte
    (src / "hero.png").write_bytes(bunny_bytes)
    cache_hero.write_bytes(b"short_bad!")
    badge_cache_raw = bytearray(cache_badge.read_bytes())
    badge_cache_raw[-1] ^= 0xFF
    cache_badge.write_bytes(bytes(badge_cache_raw))

    cache_rec_res, _ = invoke(log_dir, f"{profile}_rec07_corrupt_cache_recover", *cook_base, cwd=ROOT, env=env)
    cache_rec = json.loads(cache_rec_res.stdout)
    require(
        set(cache_rec["rebuilt"]) == {guid_hex(1), guid_hex(2)}
        and set(cache_rec["hits"]) == (all_nine - {guid_hex(1), guid_hex(2)})
        and cache_rec["tree"] == tree_a
        and (out_live / "cooked_manifest.json").read_bytes() == manifest_a_bytes,
        f"{profile} corrupt cache recovery mismatch: {cache_rec}",
    )
    # Verify repaired caches hit cleanly on next cook
    repaired_warm_res, _ = invoke(log_dir, f"{profile}_rec07_cache_repaired_warm", *cook_base, cwd=ROOT, env=env)
    repaired_warm = json.loads(repaired_warm_res.stdout)
    require(repaired_warm["rebuilt"] == [] and set(repaired_warm["hits"]) == all_nine, f"Cache repair failed: {repaired_warm}")

    # 4) Incremental cook after modifying single PNG (bunny.png -> bunny_saturated.png) -> Bundle B
    (src / "hero.png").write_bytes(bunny_sat_bytes)
    inc_b_res, _ = invoke(log_dir, f"{profile}_cook_b_incremental", *cook_base, cwd=ROOT, env=env)
    inc_b = json.loads(inc_b_res.stdout)
    require(
        set(inc_b["rebuilt"]) == expected_rebuilt_b and set(inc_b["hits"]) == expected_hits_b,
        f"{profile} incremental dependency closure mismatch: {inc_b}",
    )
    tree_b = inc_b["tree"]
    require(tree_b != tree_a, f"{profile} Bundle B tree must differ from Bundle A")
    manifest_b_bytes = (out_live / "cooked_manifest.json").read_bytes()
    live_hash_b = dir_tree_hash(out_live)
    copy_bundle_snapshot(out_live, bundle_b_dir, tree_b)

    # Clean-build equivalence for Bundle B
    clean_res, _ = invoke(
        log_dir,
        f"{profile}_cook_b_clean",
        sys.executable,
        "-B",
        BAKER,
        "cook",
        src,
        "--output",
        out_clean,
        "--cache",
        clean_cache,
        "--profile",
        profile,
        "--clean",
        cwd=ROOT,
        env=env,
    )
    clean_b = json.loads(clean_res.stdout)
    require(
        clean_b["tree"] == tree_b
        and (out_clean / "cooked_manifest.json").read_bytes() == manifest_b_bytes
        and dir_tree_hash(out_clean / "versions" / tree_b) == dir_tree_hash(out_live / "versions" / tree_b) == tree_b,
        f"{profile} incremental vs clean equivalence mismatch!",
    )

    # 5) Pre-commit NOVA_BAKER_TEST_FAIL_LAST=1 interruption preserves published Bundle B
    #    and removed CLI flag --fail-last is rejected without mutating Bundle B.
    (src / "hero.png").write_bytes(bunny_bytes)
    cli_reject_res, _ = invoke(
        log_dir, f"{profile}_rec07_fail_last_cli_rejected", *cook_base, "--fail-last", cwd=ROOT, expected_code=2, env=env
    )
    require(
        "unrecognized arguments: --fail-last" in cli_reject_res.stderr or "--fail-last" in cli_reject_res.stderr,
        f"{profile} removed --fail-last flag should be rejected by argparse: {cli_reject_res.stderr}",
    )
    require(dir_tree_hash(out_live) == live_hash_b, f"{profile} rejected --fail-last mutated Bundle B!")

    fail_last_env = {**env, "NOVA_BAKER_TEST_FAIL_LAST": "1"}
    fail_last_res, _ = invoke(
        log_dir, f"{profile}_rec07_fail_last", *cook_base, cwd=ROOT, expected_code=2, env=fail_last_env
    )
    fail_last_diag = json.loads(fail_last_res.stderr)
    require(
        fail_last_diag.get("code") == "interrupted_before_commit" and fail_last_diag.get("guid") == guid_hex(9),
        f"{profile} NOVA_BAKER_TEST_FAIL_LAST=1 unexpected diagnostic: {fail_last_diag}",
    )
    require(dir_tree_hash(out_live) == live_hash_b, f"{profile} NOVA_BAKER_TEST_FAIL_LAST=1 mutated Bundle B!")
    require((out_live / "cooked_manifest.json").read_bytes() == manifest_b_bytes, f"{profile} manifest B overwritten!")

    profiles_report[profile] = {
        "bundle_a_dir": str(bundle_a_dir),
        "bundle_b_dir": str(bundle_b_dir),
        "tree_a": tree_a,
        "tree_b": tree_b,
        "manifest_a_sha256": sha256_bytes(manifest_a_bytes),
        "manifest_b_sha256": sha256_bytes(manifest_b_bytes),
        "cold_a_rebuilt": len(cold["rebuilt"]),
        "warm_a_hits": len(warm["hits"]),
        "inc_b_rebuilt": sorted(inc_b["rebuilt"]),
        "inc_b_hits": sorted(inc_b["hits"]),
        "clean_b_equivalent": True,
        "rec07_missing_iend_code": trunc_diag["code"],
        "rec07_missing_iend_preserved_a": True,
        "rec07_corrupt_cache_rebuilt": sorted(cache_rec["rebuilt"]),
        "rec07_corrupt_cache_preserved_a": True,
        "rec07_fail_last_preserved_b": True,
    }
    print(
        f"[BAKER] {profile}: PASS cold=9/9 inc_B_rebuilt=6/9 inc_B_hits=3/9 clean_eq=1 "
        f"rec07_iend=blocked rec07_cache=repaired treeA={tree_a[:12]}.. treeB={tree_b[:12]}..",
        flush=True,
    )

    return {
        "fixtures": {
            "hero_a_bunny_sha256": sha256_bytes(bunny_bytes),
            "hero_b_bunny_saturated_sha256": sha256_bytes(bunny_sat_bytes),
            "badge_circle_sha256": sha256_bytes(circle_bytes),
            "background_sha256": sha256_bytes(background_bytes),
            "truncated_png_bytes": len(truncated_png_bytes),
            "truncated_png_path": str(truncated_png_path),
        },
        "profiles": profiles_report,
    }


def run_sanitizer_selfcheck(out: Path, env: dict[str, str]) -> dict:
    probe_dir = out / "sanitizer_selfcheck"
    if probe_dir.exists():
        shutil.rmtree(probe_dir)
    probe_dir.mkdir(parents=True, exist_ok=True)
    results: dict = {}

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
            "node", defect_bin,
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
            "node", clean_bin,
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

    leak_bin = probe_dir / "emscripten_wasm32_lsan_defect.js"
    invoke(
        probe_dir,
        "compile_emscripten_wasm32_lsan_defect",
        "em++",
        *PROBE_FLAGS,
        "-fsanitize=address",
        "-fno-sanitize-recover=all",
        "-g",
        "-Wno-limited-postlink-optimizations",
        "-DNOVA_CHECK_LEAK",
        HERE / "sanitizer_probe.cpp",
        *NODE_FLAGS,
        "-o",
        leak_bin,
        env=env,
    )
    run_leak, _ = invoke(
        probe_dir,
        "run_emscripten_wasm32_lsan_defect",
        "node",
        leak_bin,
        check=False,
        env=env,
    )
    leak_text = run_leak.stdout + "\n" + run_leak.stderr
    require(
        run_leak.returncode != 0 and "LeakSanitizer: detected memory leaks" in leak_text,
        f"[SAN-CHECK] emscripten_wasm32 lsan failed to catch 128B leak (exit={run_leak.returncode}):\n{leak_text}",
    )
    diag = next(
        (ln.strip() for ln in leak_text.splitlines() if "LeakSanitizer: detected memory leaks" in ln),
        "LeakSanitizer: detected memory leaks",
    )
    results[target]["leak"] = {"status": "LIVE", "defect_exit": run_leak.returncode, "diagnostic": diag}
    print(f"[SAN-CHECK] emscripten_wasm32 leak (LSan): LIVE (defect_exit={run_leak.returncode})", flush=True)

    return results


def build_config(out: Path, name: str, sanitizer: str, env: dict[str, str]) -> dict:
    bdir = out / f"build_{name}"
    if bdir.exists():
        shutil.rmtree(bdir)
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
    invoke(log_dir, "build", "cmake", "--build", bdir, "--parallel", "2", cwd=bdir, env=env, timeout=900)
    return audit_build(bdir, log_dir, name, sanitizer, env)


def audit_build(bdir: Path, log_dir: Path, name: str, sanitizer: str, env: dict[str, str]) -> dict:
    db = json.loads((bdir / "compile_commands.json").read_text(encoding="utf-8"))
    expected_flags = set(OWN_FLAGS_SAN if sanitizer else OWN_FLAGS_RELEASE)
    own_rows = [row for row in db if Path(row["file"]).resolve().is_relative_to(HERE.resolve())]
    require(len(own_rows) == 1, f"{name}: expected 1 own TU in compile_commands, found {len(own_rows)}")
    tokens = set(own_rows[0]["command"].split())
    missing = expected_flags - tokens
    require(not missing, f"{name}: missing compile flags {missing}")

    map_text = (bdir / "data01_cook_runtime.map").read_text(encoding="utf-8", errors="replace")
    hit = FORBIDDEN_LINK.search(wasm_link_names(map_text))
    require(hit is None, f"{name}: forbidden dependency in link map: {hit.group(0) if hit else ''}")

    for expected_lib in ("libnova_asset.a", "libnova_cook_reader.a", "libnova_rhi.a", "libnova_scene.a"):
        require(expected_lib in map_text, f"{name}: link map missing required engine archive {expected_lib}")

    asset_links = (bdir / "asset" / "asset_links.txt").read_text(encoding="utf-8").strip()
    require(
        asset_links == "nova_foundation",
        f"{name}: nova_asset core dependency inversion regression (expected 'nova_foundation', got {asset_links!r})",
    )

    for lib_rel in (
        "libnova_foundation.a",
        "rhi/libnova_rhi.a",
        "scene/libnova_scene.a",
        "asset/libnova_asset.a",
        "cook/libnova_cook_reader.a",
    ):
        lib_path = bdir / lib_rel
        require(lib_path.is_file(), f"{name}: missing built archive {lib_path}")
        syms, _ = invoke(log_dir, Path(lib_rel).stem + "_nm", "llvm-nm", "-C", lib_path, env=env)
        require(
            not re.search(r"std::(?:__\w+::)?(?:vector|basic_string|map|unordered_map|set|function|shared_ptr)<", syms.stdout),
            f"{name}: STL symbol leaked into {lib_rel}",
        )

    print(f"[BUILD] {name}: OK (flags, link map and archive symbols verified)", flush=True)
    return {"dir": bdir, "wasm": True, "sanitizer": sanitizer}


def exe_cmd(info: dict) -> list:
    bdir = info["dir"]
    return ["node", bdir / "data01_cook_runtime.js"]


def run_runtime_suite(out: Path, builds: dict, baker_report: dict, env: dict[str, str]) -> dict:
    log_dir = out / "logs" / "runs"
    trunc_png = baker_report["fixtures"]["truncated_png_path"]
    web_prof = baker_report["profiles"]["web_webgl2"]

    required_prefixes = (
        "DATA01-R1 PASS ",
        "DATA01-R2 PASS ",
        "DATA01-R3 PASS ",
        "DATA01-R4 PASS ",
        "DATA01_SUMMARY ",
    )

    baseline_bytes: bytes | None = None
    baseline_sha: str | None = None
    baseline_digest: str | None = None
    run_reports: dict = {}

    for cfg_name, info in builds.items():
        res, elapsed = invoke(
            log_dir,
            f"run_{cfg_name}_web_webgl2",
            *exe_cmd(info),
            web_prof["bundle_a_dir"],
            web_prof["bundle_b_dir"],
            trunc_png,
            "web_webgl2",
            env=env,
        )
        norm_text = res.stdout.replace("\r\n", "\n").replace("\r", "\n").strip() + "\n"
        norm_bytes = norm_text.encode("utf-8")
        out_sha = sha256_bytes(norm_bytes)
        lines = norm_text.strip().splitlines()
        require(len(lines) == 5, f"{cfg_name}: expected 5 output lines, got {len(lines)}:\n{norm_text}")
        for idx, prefix in enumerate(required_prefixes):
            require(lines[idx].startswith(prefix), f"{cfg_name}: line {idx} mismatch: {lines[idx]}")

        summary_kv = parse_kv(lines[-1])
        require(
            summary_kv.get("status") == "PASS"
            and summary_kv.get("failures") == "0"
            and summary_kv.get("leaks") == "0",
            f"{cfg_name}: summary failure: {summary_kv}",
        )

        if baseline_bytes is None:
            baseline_bytes = norm_bytes
            baseline_sha = out_sha
            baseline_digest = summary_kv["digest"]
        else:
            require(
                norm_bytes == baseline_bytes and out_sha == baseline_sha,
                f"WASM configuration byte-for-byte parity mismatch in {cfg_name}!\n"
                f"Expected sha={baseline_sha}\nGot sha={out_sha}\n"
                f"--- BASELINE ---\n{baseline_bytes.decode('utf-8')}\n--- {cfg_name} ---\n{norm_text}",
            )

        run_reports[cfg_name] = {
            "elapsed_sec": round(elapsed, 3),
            "stdout_sha256": out_sha,
            "checks": int(summary_kv["checks"]),
            "failures": int(summary_kv["failures"]),
            "leaks": int(summary_kv["leaks"]),
            "digest": summary_kv["digest"],
            "r1": parse_kv(lines[0]),
            "r2": parse_kv(lines[1]),
            "r3": parse_kv(lines[2]),
            "r4": parse_kv(lines[3]),
        }
        print(
            f"[RUN] {cfg_name} (web_webgl2): PASS checks={summary_kv['checks']} leaks=0 "
            f"digest={summary_kv['digest']} sha256={out_sha[:16]}.. ({elapsed:.2f}s)",
            flush=True,
        )

    # Architecture-specific MemoryAccounting byte telemetry (--arch-metrics)
    arch_metrics: dict = {}
    for cfg_name in builds:
        res, _ = invoke(
            log_dir,
            f"arch_metrics_{cfg_name}",
            *exe_cmd(builds[cfg_name]),
            web_prof["bundle_a_dir"],
            web_prof["bundle_b_dir"],
            trunc_png,
            "web_webgl2",
            "--arch-metrics",
            env=env,
        )
        norm = res.stdout.replace("\r\n", "\n").replace("\r", "\n")
        r2_ln = next((ln for ln in norm.splitlines() if ln.startswith("ARCH_R2 ")), None)
        r4_ln = next((ln for ln in norm.splitlines() if ln.startswith("ARCH_R4 ")), None)
        require(r2_ln is not None and r4_ln is not None, f"{cfg_name}: missing ARCH_R2/ARCH_R4 lines")
        r2_m = {k: int(v) for k, v in parse_kv(r2_ln).items()}
        r4_m = {k: int(v) for k, v in parse_kv(r4_ln).items()}

        require(
            r2_m["after_dup"] == r2_m["retained"]
            and r2_m["after_hero"] <= r2_m["retained"] - 3856
            and r2_m["after_background"] <= r2_m["after_hero"] - 58328
            and r2_m["after_atlas"] < r2_m["after_background"]
            and r2_m["after_snap"] == 0,
            f"{cfg_name}: R2 staged lease reclaim invariant mismatch: {r2_m}",
        )
        require(r4_m["oom_sweep_points"] >= 40 and r4_m["failure_records"] >= r4_m["oom_sweep_points"] + 3, f"{cfg_name}: R4 metrics mismatch: {r4_m}")
        arch_metrics[cfg_name] = {"r2": r2_m, "r4": r4_m}

    for sanitized in ("wasm_address", "wasm_undefined"):
        require(
            arch_metrics["wasm"] == arch_metrics[sanitized],
            f"wasm vs {sanitized} MemoryAccounting byte metrics diverged!\n"
            f"wasm={arch_metrics['wasm']}\n{sanitized}={arch_metrics[sanitized]}",
        )

    return {
        "parity_byte_identical": True,
        "parity_stdout_sha256": baseline_sha,
        "parity_digest": baseline_digest,
        "canonical_stdout": baseline_bytes.decode("utf-8") if baseline_bytes else "",
        "configs": run_reports,
        "web_webgl2_parity_sha256": {key: value["stdout_sha256"] for key, value in run_reports.items()},
        "arch_metrics": arch_metrics,
    }


def run_repo_gates(out: Path, env: dict[str, str]) -> dict:
    log_dir = out / "logs" / "repo_gates"
    docs_res, _ = invoke(log_dir, "check_docs", sys.executable, "-B", "scripts/check_docs.py", cwd=ROOT, env=env)
    docs_line = docs_res.stdout.strip().splitlines()[-1] if docs_res.stdout.strip() else ""
    require(docs_line.startswith("OK "), f"check_docs unexpected output: {docs_res.stdout}")

    unit_res, _ = invoke(
        log_dir,
        "scripts_unittest",
        sys.executable,
        "-B",
        "-m",
        "unittest",
        "discover",
        "-s",
        "scripts",
        "-p",
        "test_*.py",
        cwd=ROOT,
        timeout=600,
        env=env,
    )
    unit_text = (unit_res.stdout + "\n" + unit_res.stderr).strip()
    m = re.search(r"Ran (\d+) tests?", unit_text)
    ran = int(m.group(1)) if m else 0
    last_line = unit_text.splitlines()[-1].strip() if unit_text else ""
    require(ran > 0 and (last_line == "OK" or last_line.startswith("OK (")), f"scripts unittest failed:\n{unit_text}")
    print(f"[GATES] check_docs: {docs_line} | scripts unittest: {ran}/{ran} {last_line}", flush=True)
    return {"check_docs": docs_line, "scripts_unittest_ran": ran, "scripts_unittest_ok": True, "scripts_unittest_status": last_line}


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--skip-repo-checks", action="store_true")
    args = parser.parse_args()

    out = args.output.resolve()
    require(not out.is_relative_to(ROOT), "--output must be outside the GameEngine repository")
    out.mkdir(parents=True, exist_ok=True)
    env = build_env(out)

    required_tools = ("em++", "emcmake", "llvm-nm", "cmake", "ninja", "node", "python")
    missing_tools = [t for t in required_tools if shutil.which(t, path=env.get("PATH")) is None]
    require(
        not missing_tools,
        f"Missing required host tools on PATH: {', '.join(missing_tools)} (set NOVA_TOOLCHAIN_ROOT or install tools)",
    )

    versions = {}
    for tool in ("em++", "llvm-nm", "cmake", "ninja", "node", "python"):
        r, _ = invoke(out / "logs", f"ver_{tool.replace('+', 'p')}", tool, "--version", env=env)
        versions[tool] = r.stdout.splitlines()[0].strip() if r.stdout else ""

    stl_checked = check_stl_purity()
    print(f"[STL] ADR-0012 static source scan clean: {stl_checked}", flush=True)

    baker_report = run_baker_pipeline(out, env)
    san = run_sanitizer_selfcheck(out, env)

    builds = {
        "wasm": build_config(out, "wasm", sanitizer="", env=env),
    }
    for mode in ("address", "undefined"):
        if san["emscripten_wasm32"][mode]["status"] == "LIVE":
            builds[f"wasm_{mode}"] = build_config(out, f"wasm_{mode}", sanitizer=mode, env=env)

    require(
        "wasm_address" in builds and "wasm_undefined" in builds and san["emscripten_wasm32"]["leak"]["status"] == "LIVE",
        "Emscripten ASan, UBSan, and LSan must all be LIVE",
    )

    suite_report = run_runtime_suite(out, builds, baker_report, env)
    gates_report = None if args.skip_repo_checks else run_repo_gates(out, env)

    summary = {
        "versions": versions,
        "toolchain_root": env.get("NOVA_TOOLCHAIN_ROOT", ""),
        "em_cache": env.get("EM_CACHE", ""),
        "stl_checked_sources": stl_checked,
        "baker": baker_report,
        "sanitizer_selfcheck": san,
        "builds": {k: {"wasm": v["wasm"], "sanitizer": v["sanitizer"]} for k, v in builds.items()},
        "suite": suite_report,
        "repo_gates": gates_report,
    }
    (out / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n", encoding="utf-8", newline="\n")
    print(f"ALL PASS: summary written to {out / 'summary.json'}", flush=True)


if __name__ == "__main__":
    main()
