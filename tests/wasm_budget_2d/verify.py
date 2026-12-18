"""P0-5 Web 2D WASM renderer and script budget (<= 1.2 MB Brotli q=11, lgwin=22).

Builds and verifies two release-grade full 2D WebGL2 + Chinese RmlUi 6.1 + VFX2D
WASM artifacts under strict ADR-0012 zero-STL rules (post-ADR-0020, zero custom animation):
  - Tier A (Standalone Nano AOT): real daScript 0.6.6 AOT (`rules_a.das.cpp` + `libnova_das_nano.a`, 0 compiler symbols)
  - Tier B (C40-NoFusion-Oz .nvprog): zero-compiler-frontend `.nvprog` restore (`libnova_das_isolated_oz.a`,
    supports zero-recompile dynamic `A -> B` rule hot-swap)

Audits Brotli (quality=11, lgwin=22) sizes against the 1,200,000 B budget and a 2,005,863 B historical
baseline, audits linker `.map` files for 0 compiler frontend, 0 animation, and 0 Shipping-forbidden symbols, and executes both tiers in real
Headless Chrome WebGL2 (Chinese UI, fixed-step clock, VFX2D, GPU pixel readback, cross-tier determinism,
and Tier B dynamic A -> B hot-swap).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import sys
import tempfile
import time
from typing import Any

try:
    import brotli as _brotli_mod
except ModuleNotFoundError:
    _brotli_mod = None

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
TEMP_BASE = Path("C:/AA/.temp/NovaEngine")
DEFAULT_OUT = (TEMP_BASE / "wasm_budget_2d/runtime2d") if TEMP_BASE.is_dir() else (Path(tempfile.gettempdir()) / "nova-wasm-budget-2d")
DEFAULT_TC = TEMP_BASE / "TASK-008-03/toolchain"
DAS_DIR = Path(os.environ.get("DASCRIPT_DIR") or (TEMP_BASE / "deps/dascript-886801f9"))
RML_DIR = Path(os.environ.get("RMLUI_SOURCE_DIR") or (TEMP_BASE / "deps/rmlui-58c75153"))
DAS_CACHE = Path(os.environ.get("NOVA_DAS_CACHE_DIR") or (TEMP_BASE / "TASK-001-01/run-20261215"))
RESTORE_CACHE = Path(os.environ.get("NOVA_RESTORE_CACHE_DIR") or (TEMP_BASE / "M0-WEBGL-COMBINED/restore"))
CHROME = Path(os.environ.get("NOVA_CHROME") or r"C:\Program Files\Google\Chrome\Application\chrome.exe")
NODE = Path(os.environ.get("NOVA_NODE") or shutil.which("node") or r"C:\nvm4w\nodejs\node.exe")

DAS_REV = "886801f9d006a878deb83de86f73f02545459338"
RML_REV = "58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad"
# Rebuilt 2026-12-16 from the exact same locked daScript 0.6.6 commit 886801f9d006a878deb83de86f73f02545459338
# (previous 2026-12-15 PE build SHA-256: 15ed4241dd2033381556b09e4969fb4e081272677ca8eaafaa8e1e4856506f72;
# synchronized with tests/dascript_aot/verify.py:45).
LOCKED_DASLANG_HOST_SHA = "0661d628a41436886120e30ddbd075ceb633a1bc150a4ef671615e16068f493a"
LOCKED_NANO_WASM_SHA = "8fe8b66fc6c6c87db5d571ffdf97e450d012abb91a12a19e6b55744befd06016"

BASELINE_FULL2D_RAW_BYTES = 22_047_712
BASELINE_FULL2D_BROTLI_BYTES = 2_005_863
BUDGET_BROTLI_BYTES = 1_200_000

FORBIDDEN_TIER_A_SYMBOLS = (
    "das_yyparse",
    "das2_yyparse",
    "das_yylex",
    "compileDaScript",
    "Module_BuiltIn",
    "simulateProgram",
    "nova_animation",
)
FORBIDDEN_TIER_B_SYMBOLS = (
    "das_yyparse",
    "das2_yyparse",
    "das_yylex",
    "compileDaScript",
    "simulateProgram",
    "nova_animation",
)
# RFC-0012 §5.1 #10: Shipping WASM symbol tables must contain zero dev/test/desktop/null symbols
# (matching both demangled C++ signatures and Itanium-mangled wasm-ld entries).
FORBIDDEN_SHIPPING_PATTERNS: tuple[tuple[str, str], ...] = (
    ("DesktopGlyphRasterizer", r"DesktopGlyphRasterizer"),
    ("NullDevice", r"(?:nova::rhi::|\b|(?<=\d))NullDevice(?:\b|[0-9A-Z_])|null_device\.cpp"),
    ("ForTest", r"\w+ForTest(?:\b|E)"),
    ("ai_probe", r"(?i)nova::probe::|LocalProbe|libnova_ai_probe|\bai_probe\b"),
    ("DebugDraw", r"nova::diag::DebugDraw|nova::render::DebugDraw2D|\bDebugDraw(?:2D)?\b|9DebugDraw|11DebugDraw2D"),
    ("ScopedCpuZone", r"nova::diag::ScopedCpuZone|\bScopedCpuZone\b|13ScopedCpuZone"),
    ("DefaultSandboxSimulation", r"DefaultSandboxSimulation"),
    ("nova_r2d_probe_wasm_ready", r"nova_r2d_probe_wasm_ready"),
)

DOCS_CHECK = runpy.run_path(str(ROOT / "scripts/check_docs.py"))


def require(cond: Any, msg: str) -> None:
    if not cond:
        raise RuntimeError(str(msg))


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    return sha256_bytes(path.read_bytes())


def _find_brotli_cli() -> str | None:
    explicit = os.environ.get("NOVA_BROTLI_EXE", "").strip()
    if explicit and Path(explicit).is_file():
        return explicit
    return shutil.which("brotli") or shutil.which("brotli.exe")


def brotli_backend_info() -> dict[str, Any]:
    if _brotli_mod is not None:
        return {
            "quality": 11,
            "lgwin": 22,
            "brotliVersion": getattr(_brotli_mod, "__version__", "unknown"),
            "brotliBackend": "python-brotli",
        }
    cli = _find_brotli_cli()
    require(cli is not None, "Missing Python 'brotli' package and no 'brotli' CLI found (set NOVA_BROTLI_EXE or install brotli)")
    ver = subprocess.run([cli, "--version"], capture_output=True, text=True, check=False)
    ver_str = (ver.stdout or ver.stderr or "").strip().splitlines()[0] if (ver.stdout or ver.stderr) else "cli"
    return {
        "quality": 11,
        "lgwin": 22,
        "brotliVersion": ver_str,
        "brotliBackend": "brotli-cli",
    }


def brotli_q11(data: bytes) -> bytes:
    if _brotli_mod is not None:
        compressed = _brotli_mod.compress(data, quality=11, lgwin=22)
        require(_brotli_mod.decompress(compressed) == data, "Brotli q=11 lgwin=22 round-trip mismatch")
        return compressed
    cli = _find_brotli_cli()
    require(cli is not None, "Missing Python 'brotli' package and no 'brotli' CLI found (set NOVA_BROTLI_EXE or install brotli)")
    enc = subprocess.run([cli, "-q", "11", "-w", "22", "-c"], input=data, capture_output=True, check=False)
    require(enc.returncode == 0, f"brotli CLI compress failed (rc={enc.returncode}): {enc.stderr.decode('utf-8', errors='replace')}")
    compressed = enc.stdout
    dec = subprocess.run([cli, "-d", "-c"], input=compressed, capture_output=True, check=False)
    require(dec.returncode == 0 and dec.stdout == data, "Brotli CLI q=11 lgwin=22 round-trip mismatch")
    return compressed


def measure_file(path: Path) -> dict[str, Any]:
    raw = path.read_bytes()
    br = brotli_q11(raw)
    return {
        "file": path.name,
        "rawBytes": len(raw),
        "brotliBytes": len(br),
        "sha256": sha256_bytes(raw),
    }


def write_json(path: Path, obj: Any) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(obj, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def _resolve_emscripten_dir(tc_root: Path | None) -> Path:
    if tc_root is not None:
        for rel in ("emsdk/install/emscripten", "emsdk/upstream/emscripten", "emscripten"):
            cand = tc_root / rel
            if (cand / "em++.py").is_file():
                return cand
    found = shutil.which("em++") or shutil.which("em++.bat") or shutil.which("em++.py")
    if found:
        cand = Path(found).resolve().parent
        if (cand / "em++.py").is_file():
            return cand
    hint = f" (checked NOVA_TOOLCHAIN_ROOT={tc_root})" if tc_root is not None else ""
    raise RuntimeError(f"Missing Emscripten toolchain (em++.py not found in NOVA_TOOLCHAIN_ROOT or PATH){hint}")


def prepare_env(out_dir: Path) -> tuple[dict[str, str], Path | None, Path]:
    tc_env = os.environ.get("NOVA_TOOLCHAIN_ROOT", "").strip()
    if tc_env:
        tc: Path | None = Path(tc_env).resolve()
        require(tc.is_dir(), f"Missing NOVA_TOOLCHAIN_ROOT directory: {tc}")
    elif DEFAULT_TC.is_dir():
        tc = DEFAULT_TC
    else:
        tc = None

    em = _resolve_emscripten_dir(tc)
    require((em / "em++.py").is_file(), f"Missing Emscripten in {em}")

    tmp_dir = out_dir / "tmp"
    tmp_dir.mkdir(parents=True, exist_ok=True)
    em_cache_env = os.environ.get("EM_CACHE", "").strip()
    if em_cache_env:
        em_cache = Path(em_cache_env)
    else:
        em_cache = out_dir / "em_cache"
        if not (em_cache / "sysroot_install.stamp").is_file():
            seed = em / "cache"
            if not seed.is_dir() and tc is not None and (tc / "emsdk/cache").is_dir():
                seed = tc / "emsdk/cache"
            if seed.is_dir():
                shutil.copytree(seed, em_cache, dirs_exist_ok=True, ignore=shutil.ignore_patterns("build", "*.lock"))
        em_cache.mkdir(parents=True, exist_ok=True)

    paths: list[str] = [str(em)]
    if (em.parent / "bin").is_dir():
        paths.append(str(em.parent / "bin"))
    if tc is not None:
        paths.append(str(tc))
    paths += [p for p in os.environ.get("PATH", "").split(os.pathsep) if p and not p.strip(' "').upper().startswith("F:")]
    env = os.environ.copy()
    env.update(
        PATH=os.pathsep.join(paths),
        EM_CACHE=str(em_cache),
        TEMP=str(tmp_dir),
        TMP=str(tmp_dir),
        TMPDIR=str(tmp_dir),
        PYTHONDONTWRITEBYTECODE="1",
        EMCC_CORES="2",
        BINARYEN_CORES="2",
    )
    if tc is not None:
        env["NOVA_TOOLCHAIN_ROOT"] = str(tc)
        em_cfg = tc / "emsdk/.emscripten"
        if em_cfg.is_file():
            env["EM_CONFIG"] = str(em_cfg)
    return env, tc, em


def run_logged(log_dir: Path, name: str, argv: list[Any], env: dict[str, str], cwd: Path, timeout: int = 900) -> str:
    log_dir.mkdir(parents=True, exist_ok=True)
    cmd = [str(a) for a in argv]
    resolved = shutil.which(cmd[0], path=env.get("PATH"))
    if resolved:
        cmd[0] = resolved
    if cmd[0].lower().endswith((".bat", ".cmd")):
        cmd = ["cmd.exe", "/c", *cmd]
    t0 = time.monotonic()
    proc = subprocess.run(cmd, cwd=str(cwd), env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
    elapsed = round(time.monotonic() - t0, 3)
    (log_dir / f"{name}.log").write_bytes(proc.stdout)
    with (log_dir / "commands.jsonl").open("a", encoding="utf-8") as f:
        print(json.dumps({"name": name, "argv": cmd, "rc": proc.returncode, "elapsedSec": elapsed}), file=f)
    out_text = proc.stdout.decode("utf-8", errors="replace")
    require(proc.returncode == 0, f"[{name}] failed (rc={proc.returncode}):\n{out_text[-3500:]}")
    return out_text.strip()


def audit_adr0012_and_public_header(out_dir: Path, em: Path, env: dict[str, str]) -> dict[str, Any]:
    checked: list[str] = []
    private_bridges = {"bridge_nano_aot.cpp", "bridge_nvprog_restore.cpp", "nvprog_host_module.hpp", "nvprog_writer.cpp"}
    for p in sorted(HERE.rglob("*")):
        if not p.is_file() or p.suffix not in {".hpp", ".h", ".cpp", ".c"}:
            continue
        rel = p.relative_to(ROOT).as_posix()
        txt = p.read_text(encoding="utf-8")
        issues = list(DOCS_CHECK["cpp_violations"](rel, txt))
        require(not issues, f"ADR-0012 violation in {rel}: {issues}")
        require(not re.search(r"\bstd\s*::", txt), f"Explicit std:: in {rel}")
        if p.name not in private_bridges:
            require(not re.search(r'#\s*include\s*[<"]daScript/|\bdas::', txt), f"daScript leak in {rel}")
        checked.append(rel)
    require(len(checked) > 0, "No C++ files found for ADR-0012 audit")

    # Standalone public header compilation check (zero STL, zero daScript transitive includes).
    probe_cpp = out_dir / "tmp/public_header_check.cpp"
    probe_cpp.write_text('#include "world_contract.hpp"\nint main() { return 0; }\n', encoding="utf-8")
    hdr_out = run_logged(
        out_dir / "logs",
        "public_header_check",
        [
            sys.executable, "-B", em / "em++.py",
            "-std=c++20", "-Oz", "-Wall", "-Wextra", "-Werror",
            "-fno-exceptions", "-fno-rtti", "-H", "-fsyntax-only",
            "-I", HERE.as_posix(),
            probe_cpp.as_posix(),
        ],
        env,
        out_dir,
    )
    for forbidden in ("daScript", "vector", "string>", "unordered_map", "RmlUi"):
        require(forbidden not in hdr_out, f"Forbidden transitive include '{forbidden}' in world_contract.hpp")
    return {"passed": True, "checkedFiles": checked, "publicHeaderClean": True}


def probe_emscripten_version(em: Path, env: dict[str, str]) -> str:
    proc = subprocess.run(
        [sys.executable, "-B", str(em / "em++.py"), "--version"],
        env=env,
        capture_output=True,
        text=True,
        check=False,
    )
    for line in (proc.stdout + "\n" + proc.stderr).splitlines():
        s = line.strip()
        if s:
            return s
    return "unknown"


def load_vendor_lock(lock_path: Path) -> dict[str, str]:
    require(lock_path.is_file(), f"Missing vendor lock file: {lock_path}")
    data = json.loads(lock_path.read_text(encoding="utf-8"))
    require(isinstance(data, dict), f"Vendor lock must be a JSON object: {lock_path}")
    allowed = {
        "daslangHostSha256",
        "libNanoWasmSha256",
        "libIsolatedOzWasmSha256",
        "libFullWasmSha256",
        "libUriparserWasmSha256",
    }
    pins: dict[str, str] = {}
    for k, v in data.items():
        if k in allowed and v is not None:
            require(isinstance(v, str) and len(v) == 64, f"Invalid SHA-256 for {k} in {lock_path}")
            pins[k] = v.lower()
    require(bool(pins), f"Vendor lock file defines no recognized archive SHA-256 keys: {lock_path}")
    return pins


def verify_locked_deps(
    out_dir: Path,
    env: dict[str, str],
    em: Path,
    *,
    das_dir: Path = DAS_DIR,
    rml_dir: Path = RML_DIR,
    das_cache: Path = DAS_CACHE,
    restore_cache: Path = RESTORE_CACHE,
    rebuild_vendor: bool = False,
    vendor_lock: Path | None = None,
) -> dict[str, Any]:
    das_rev = run_logged(out_dir / "logs", "das_rev", ["git", "rev-parse", "HEAD"], env, das_dir)
    das_dirty = run_logged(out_dir / "logs", "das_status", ["git", "status", "--porcelain"], env, das_dir)
    require(das_rev == DAS_REV and das_dirty == "", f"daScript checkout invalid: rev={das_rev}, dirty={das_dirty}")

    rml_rev = run_logged(out_dir / "logs", "rml_rev", ["git", "rev-parse", "HEAD"], env, rml_dir)
    rml_dirty = run_logged(out_dir / "logs", "rml_status", ["git", "status", "--porcelain"], env, rml_dir)
    require(rml_rev == RML_REV and rml_dirty == "", f"RmlUi checkout invalid: rev={rml_rev}, dirty={rml_dirty}")

    host_exe = das_cache / "native/nova_daslang_host.exe"
    nano_lib = das_cache / "wasm/libnova_das_nano.a"
    iso_lib = restore_cache / "libnova_das_isolated_oz.a"
    full_lib = restore_cache / "libnova_das_full.a"
    uri_lib = restore_cache / "libnova_das_uriparser.a"

    em_version = probe_emscripten_version(em, env)
    if vendor_lock is not None:
        lock_pins = load_vendor_lock(vendor_lock)
        pin_mode = f"vendor-lock:{vendor_lock.name}"
    elif rebuild_vendor:
        lock_pins = {}
        pin_mode = "rebuilt-host-toolchain"
    else:
        lock_pins = {
            "daslangHostSha256": LOCKED_DASLANG_HOST_SHA,
            "libNanoWasmSha256": LOCKED_NANO_WASM_SHA,
        }
        pin_mode = "historical-3.1.41-pin"

    artifact_map = {
        "daslangHostSha256": host_exe,
        "libNanoWasmSha256": nano_lib,
        "libIsolatedOzWasmSha256": iso_lib,
        "libFullWasmSha256": full_lib,
        "libUriparserWasmSha256": uri_lib,
    }
    failures: list[str] = []
    actual_hashes: dict[str, str] = {}
    for key, p in artifact_map.items():
        if not p.is_file():
            failures.append(f"Missing required prebuilt artifact: {p}")
            continue
        actual = sha256_file(p)
        actual_hashes[key] = actual
        expected = lock_pins.get(key)
        if expected is not None and actual != expected:
            failures.append(f"{p} SHA-256 mismatch ({pin_mode}): expected {expected}, got {actual}")
    require(not failures, "\n".join(failures))

    return {
        "dascriptCommit": das_rev,
        "rmluiCommit": rml_rev,
        "emscriptenVersion": em_version,
        "archivePinMode": pin_mode,
        "daslangHostSha256": actual_hashes["daslangHostSha256"],
        "libNanoWasmSha256": actual_hashes["libNanoWasmSha256"],
        "libIsolatedOzWasmSha256": actual_hashes["libIsolatedOzWasmSha256"],
        "libFullWasmSha256": actual_hashes["libFullWasmSha256"],
        "libUriparserWasmSha256": actual_hashes["libUriparserWasmSha256"],
    }


def generate_aot_cpp(
    out_dir: Path,
    env: dict[str, str],
    *,
    das_dir: Path = DAS_DIR,
    das_cache: Path = DAS_CACHE,
) -> dict[str, Any]:
    host_exe = das_cache / "native/nova_daslang_host.exe"
    rules_a = HERE / "rules_a.das"
    gen_dir = out_dir / "aot_gen"
    tmp_gen = out_dir / "aot_gen_tmp"
    if tmp_gen.exists():
        shutil.rmtree(tmp_gen)
    tmp_gen.mkdir(parents=True, exist_ok=True)
    gen_dir.mkdir(parents=True, exist_ok=True)

    run_logged(
        out_dir / "logs",
        "aot_codegen",
        [host_exe, "utils/aot/main.das", "--", "-ctx", rules_a.as_posix(), f"{tmp_gen.as_posix()}/", "-cross_platform"],
        env,
        das_dir,
    )
    for fname in ("rules_a.das.h", "rules_a.das.cpp"):
        src = tmp_gen / fname
        dst = gen_dir / fname
        require(src.is_file(), f"Standalone AOT codegen did not emit {fname}")
        raw = src.read_bytes()
        if not dst.exists() or dst.read_bytes() != raw:
            dst.write_bytes(raw)
    return {
        "rulesADasSha256": sha256_file(rules_a),
        "generatedHBytes": (gen_dir / "rules_a.das.h").stat().st_size,
        "generatedCppBytes": (gen_dir / "rules_a.das.cpp").stat().st_size,
        "generatedCppSha256": sha256_file(gen_dir / "rules_a.das.cpp"),
    }


def build_offline_nvprog_bundles(
    out_dir: Path,
    em: Path,
    env: dict[str, str],
    *,
    das_dir: Path = DAS_DIR,
    restore_cache: Path = RESTORE_CACHE,
) -> dict[str, Any]:
    writer_dir = out_dir / "nvprog_writer"
    writer_dir.mkdir(parents=True, exist_ok=True)
    writer_js = writer_dir / "nova_budget_nvprog_writer.js"
    writer_wasm = writer_dir / "nova_budget_nvprog_writer.wasm"
    stamp_path = writer_dir / "stamp.json"

    stamp = {
        "writer": sha256_file(HERE / "nvprog_writer.cpp"),
        "hostMod": sha256_file(HERE / "nvprog_host_module.hpp"),
        "env": sha256_file(HERE / "nvprog_envelope.hpp"),
        "contract": sha256_file(HERE / "world_contract.hpp"),
        "full": sha256_file(restore_cache / "libnova_das_full.a"),
    }
    if not (writer_js.is_file() and writer_wasm.is_file() and stamp_path.is_file()
            and json.loads(stamp_path.read_text(encoding="utf-8")) == stamp):
        exports = (
            "['_nova_writer_alloc','_nova_writer_free','_nova_writer_serialize',"
            "'_nova_writer_get_ptr','_nova_writer_get_len','_nova_writer_get_payload_len',"
            "'_nova_writer_get_error','_nova_writer_release']"
        )
        run_logged(
            out_dir / "logs",
            "build_nvprog_writer",
            [
                sys.executable, "-B", em / "em++.py",
                "-O1", "-DNDEBUG", "-std=c++17", "-Wall", "-Wextra",
                "-fno-rtti", "-fwasm-exceptions", "-msimd128", "-mnontrapping-fptoint",
                "-DDAS_ENABLE_EXCEPTIONS=1", "-DDAS_NO_ASSERTIONS=1", "-DDAS_FUSION=2",
                "-DDAS_ENABLE_DYN_INCLUDES=1", "-DSIZE_OF_VOID_P=4", "-D_EMSCRIPTEN_VER=1",
                "-I", HERE.as_posix(),
                "-I", (das_dir / "include").as_posix(),
                "-I", (das_dir / "3rdparty/fmt/include").as_posix(),
                "-I", (das_dir / "3rdparty/uriparser/include").as_posix(),
                "-I", (restore_cache / "das_gen/include").as_posix(),
                (HERE / "nvprog_writer.cpp").as_posix(),
                (restore_cache / "libnova_das_full.a").as_posix(),
                (restore_cache / "libnova_das_uriparser.a").as_posix(),
                "-sMODULARIZE=1", "-sEXPORT_NAME=createNovaBudgetWriter",
                "-sENVIRONMENT=node", "-sINVOKE_RUN=0",
                "-sALLOW_MEMORY_GROWTH=1", "-sINITIAL_MEMORY=33554432", "-sSTACK_SIZE=2097152",
                f"-sEXPORTED_FUNCTIONS={exports}",
                "-Wl,--gc-sections",
                "-o", writer_js.as_posix(),
            ],
            env,
            writer_dir,
        )
        write_json(stamp_path, stamp)

    bundles_dir = out_dir / "bundles"
    if bundles_dir.exists():
        shutil.rmtree(bundles_dir)
    bundles_dir.mkdir(parents=True, exist_ok=True)
    raw_out = run_logged(
        out_dir / "logs",
        "serialize_nvprog",
        [
            NODE.as_posix(),
            (HERE / "build_nvprog.cjs").as_posix(),
            writer_js.as_posix(),
            writer_wasm.as_posix(),
            (HERE / "rules_a_dyn.das").as_posix(),
            (HERE / "rules_b_dyn.das").as_posix(),
            bundles_dir.as_posix(),
        ],
        env,
        out_dir,
    )
    meta = json.loads(raw_out)
    require(meta.get("status") == "ok", f"Unexpected serialize output: {meta}")
    for fname in ("A.nvprog", "B.nvprog"):
        p = bundles_dir / fname
        m = measure_file(p)
        meta["files"][fname]["brotliBytes"] = m["brotliBytes"]
    return meta


_WASM_MAP_ROW_RE = re.compile(
    r"^\s*(?P<addr>-|[0-9a-fA-F]+)\s+(?P<off>[0-9a-fA-F]+)\s+(?P<size>[0-9a-fA-F]+)(?P<indent> +)(?P<rest>.+?)\s*$"
)


def _classify_map_input(in_entry: str) -> tuple[str, str]:
    """Split a wasm-ld map 'In' column entry into (archive_or_group, object_label)."""
    raw = in_entry
    # Strip trailing ':(section)' or ':(.text...)' while preserving Windows drive colons like 'C:\...'.
    colon_idx = raw.rfind(":(")
    if colon_idx != -1:
        raw = raw[:colon_idx]
    norm = raw.replace("\\", "/")
    if norm.startswith("<") and norm.endswith(">"):
        return norm, norm
    arc_match = re.search(r"([^/]+\.a)\(([^)]+)\)$", norm)
    if arc_match:
        arc = arc_match.group(1)
        obj = arc_match.group(2)
        return arc, f"{arc}({obj})"
    base = norm.rsplit("/", 1)[-1]
    return "<object>", base


def parse_wasm_ld_map_attribution(map_path: Path, top_n: int = 25) -> dict[str, Any]:
    """Parse LLVM wasm-ld -Map= output (hex sizes) into per-section, per-archive, per-object, and top-symbol bytes."""
    require(map_path.is_file(), f"Missing linker map: {map_path}")
    text = map_path.read_text(encoding="utf-8", errors="replace")

    sections: dict[str, int] = {}
    data_subsections: dict[str, int] = {}
    archive_stats: dict[str, dict[str, Any]] = {}
    object_stats: dict[str, dict[str, Any]] = {}
    symbol_rows: list[dict[str, Any]] = []

    current_section: str | None = None
    current_input: tuple[str, str, int, str] | None = None  # (archive, obj, size, section)
    current_input_attributed = False

    def _is_data_section(sec: str | None) -> bool:
        return sec in ("DATA", ".rodata", ".data") or (
            bool(sec) and sec.startswith((".rodata.", ".data."))
        )

    for line in text.splitlines():
        if not line.strip() or line.lstrip().startswith("Addr"):
            continue
        m = _WASM_MAP_ROW_RE.match(line)
        if not m:
            continue
        size = int(m.group("size"), 16)
        indent_len = len(m.group("indent"))
        rest = m.group("rest")

        if indent_len <= 4:
            current_section = rest
            # wasm-ld emits .rodata/.data/.bss sub-segments at indent 1 directly under DATA;
            # keep them separate from top-level sections so totalMappedBytes never double-counts DATA.
            if rest.startswith("."):
                data_subsections[rest] = data_subsections.get(rest, 0) + size
            else:
                sections[rest] = sections.get(rest, 0) + size
            current_input = None
            current_input_attributed = False
        elif indent_len <= 12:
            if current_section is None:
                continue
            arc, obj = _classify_map_input(rest)
            current_input = (arc, obj, size, current_section)
            current_input_attributed = False
            is_code = current_section == "CODE"
            is_data = _is_data_section(current_section)
            if is_code or is_data:
                a_rec = archive_stats.setdefault(arc, {"archive": arc, "bytes": 0, "codeBytes": 0, "dataBytes": 0, "objects": set()})
                a_rec["bytes"] += size
                a_rec["codeBytes" if is_code else "dataBytes"] += size
                a_rec["objects"].add(obj)

                o_rec = object_stats.setdefault(obj, {"object": obj, "archive": arc, "bytes": 0, "codeBytes": 0, "dataBytes": 0})
                o_rec["bytes"] += size
                o_rec["codeBytes" if is_code else "dataBytes"] += size
        else:
            # Attribute each 'In' entry once to its primary symbol to prevent alias double-counting.
            if current_input is not None and not current_input_attributed:
                arc, obj, in_size, sec = current_input
                if (sec == "CODE" or _is_data_section(sec)) and size > 0:
                    symbol_rows.append({
                        "symbol": rest,
                        "section": sec,
                        "bytes": size,
                        "archive": arc,
                        "object": obj,
                    })
                    current_input_attributed = True

    by_archive = sorted(
        (
            {
                "archive": rec["archive"],
                "bytes": rec["bytes"],
                "codeBytes": rec["codeBytes"],
                "dataBytes": rec["dataBytes"],
                "objectCount": len(rec["objects"]),
            }
            for rec in archive_stats.values()
        ),
        key=lambda r: (-r["bytes"], r["archive"]),
    )
    by_object = sorted(object_stats.values(), key=lambda r: (-r["bytes"], r["object"]))[:top_n]
    top_symbols = sorted(symbol_rows, key=lambda r: (-r["bytes"], r["symbol"]))[:top_n]
    total_code = sections.get("CODE", 0)
    total_data = sections.get("DATA", 0) or sum(data_subsections.values())
    return {
        "mapFile": map_path.name,
        "sections": sections,
        "dataSubsections": data_subsections,
        "totalCodeBytes": total_code,
        "totalDataBytes": total_data,
        "totalMappedBytes": sum(sections.values()),
        "byArchive": by_archive,
        "byObject": by_object,
        "topSymbols": top_symbols,
    }


def analyze_linker_map(
    map_path: Path,
    forbidden: tuple[str, ...],
    *,
    shipping_patterns: tuple[tuple[str, str], ...] = FORBIDDEN_SHIPPING_PATTERNS,
    top_n: int = 25,
) -> dict[str, Any]:
    """Audit forbidden symbols AND compute attribution without raising, for CLI reporting and callers."""
    require(map_path.is_file(), f"Missing linker map: {map_path}")
    text = map_path.read_text(encoding="utf-8", errors="replace")
    hits = {sym: len(re.findall(rf"\b{re.escape(sym)}\b", text)) for sym in forbidden}
    shipping_hits = {name: len(re.findall(pat, text)) for name, pat in shipping_patterns}
    total_hits = sum(hits.values()) + sum(shipping_hits.values())
    return {
        "ok": total_hits == 0,
        "mapFile": map_path.name,
        "mapBytes": map_path.stat().st_size,
        "forbiddenHits": hits,
        "shippingForbiddenHits": shipping_hits,
        "totalHits": total_hits,
        "attribution": parse_wasm_ld_map_attribution(map_path, top_n=top_n),
    }


def audit_linker_map(
    map_path: Path,
    forbidden: tuple[str, ...],
    *,
    shipping_patterns: tuple[tuple[str, str], ...] = FORBIDDEN_SHIPPING_PATTERNS,
    top_n: int = 25,
) -> dict[str, Any]:
    result = analyze_linker_map(map_path, forbidden, shipping_patterns=shipping_patterns, top_n=top_n)
    require(
        result["totalHits"] == 0,
        f"Forbidden symbols found in {map_path.name}: compiler={result['forbiddenHits']}, shipping={result['shippingForbiddenHits']}",
    )
    return result


def convert_rgba_frames_to_png(frames_dir: Path) -> list[str]:
    pngs: list[str] = []
    try:
        from PIL import Image
    except ImportError:
        return pngs
    for rgba_path in sorted(frames_dir.glob("*.rgba")):
        raw = rgba_path.read_bytes()
        if len(raw) == 640 * 384 * 4:
            img = Image.frombytes("RGBA", (640, 384), raw)
            png_path = rgba_path.with_suffix(".png")
            img.save(png_path)
            pngs.append(png_path.name)
    return pngs


def check_prerequisites(
    env: dict[str, str],
    tc: Path | None,
    *,
    core_only: bool,
    skip_chrome: bool,
    rml_dir: Path = RML_DIR,
    das_dir: Path = DAS_DIR,
) -> list[str]:
    """Return a list of missing prerequisite diagnostics (empty if host is ready)."""
    missing: list[str] = []
    if not shutil.which("cmake", path=env.get("PATH")):
        missing.append("cmake (not in PATH)")
    has_ninja = (tc is not None and (tc / "ninja.exe").is_file()) or bool(shutil.which("ninja", path=env.get("PATH")))
    if not has_ninja:
        missing.append("ninja (not in PATH or NOVA_TOOLCHAIN_ROOT)")
    if not (rml_dir / "CMakeLists.txt").is_file():
        missing.append(f"RmlUi 6.1 checkout (pass --rmlui-dir or set RMLUI_SOURCE_DIR; checked {rml_dir})")
    if not core_only:
        if _brotli_mod is None and _find_brotli_cli() is None:
            missing.append("brotli (install Python 'brotli' package or set NOVA_BROTLI_EXE)")
        if not NODE.is_file():
            missing.append(f"node executable (set NOVA_NODE or add node to PATH; checked {NODE})")
        if not (das_dir / "CMakeLists.txt").is_file():
            missing.append(f"daScript 0.6.6 checkout (pass --dascript-dir or set DASCRIPT_DIR; checked {das_dir})")
        if not skip_chrome and not CHROME.is_file():
            missing.append(f"Chrome executable (set NOVA_CHROME; checked {CHROME})")
    return missing


def main() -> int:
    parser = argparse.ArgumentParser(description="P0-5 Web 2D WASM <=1.2 MB Brotli verifier")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--jobs", type=int, default=2, help="Parallel CMake build jobs (default: 2)")
    parser.add_argument("--lto", action="store_true", help="Extend engine LTO to the AOT bridge and Emscripten sysroot")
    parser.add_argument("--skip-chrome", action="store_true", help="Only build & audit sizes/symbols")
    parser.add_argument("--core-only", action="store_true", help="Compile the shared objects without script archives or budget results")
    parser.add_argument("--dascript-dir", type=Path, default=DAS_DIR, help="Path to locked daScript 0.6.6 checkout")
    parser.add_argument("--rmlui-dir", type=Path, default=RML_DIR, help="Path to locked RmlUi 6.1 checkout")
    parser.add_argument("--das-cache-dir", type=Path, default=DAS_CACHE, help="Directory with native/nova_daslang_host.exe and wasm/libnova_das_nano.a")
    parser.add_argument("--restore-cache-dir", type=Path, default=RESTORE_CACHE, help="Directory with libnova_das_{isolated_oz,full,uriparser}.a")
    parser.add_argument("--rebuild-vendor", action="store_true", help="Accept host-rebuilt locked daScript 0.6.6 archives and record actual Emscripten version & SHA-256s")
    parser.add_argument("--vendor-lock", type=Path, default=None, help="Optional JSON lock file pinning vendor archive SHA-256s (fail-closed)")
    parser.add_argument("--analyze-map", type=Path, default=None, help="Audit and print size attribution JSON for a wasm-ld .map file")
    parser.add_argument("--attribution-out", type=Path, default=None, help="Optional path to write attribution JSON in --analyze-map mode")
    parser.add_argument("--map-tier", choices=("tier_a", "tier_b"), default="tier_a", help="Forbidden symbol profile for --analyze-map")
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    jobs = str(args.jobs)

    if args.analyze_map is not None:
        forbidden = FORBIDDEN_TIER_A_SYMBOLS if args.map_tier == "tier_a" else FORBIDDEN_TIER_B_SYMBOLS
        result = analyze_linker_map(args.analyze_map.resolve(), forbidden)
        if args.attribution_out is not None:
            write_json(args.attribution_out.resolve(), result)
        print(json.dumps(result, indent=2, ensure_ascii=False))
        return 0 if result["ok"] else 1

    das_dir = args.dascript_dir.resolve()
    rml_dir = args.rmlui_dir.resolve()
    das_cache = args.das_cache_dir.resolve()
    restore_cache = args.restore_cache_dir.resolve()

    out_dir = args.output.resolve()
    require(not out_dir.is_relative_to(ROOT), f"Output dir must be outside repository: {out_dir}")
    out_dir.mkdir(parents=True, exist_ok=True)
    log_dir = out_dir / "logs"

    env, tc, em = prepare_env(out_dir)

    missing_prereqs = check_prerequisites(
        env, tc, core_only=args.core_only, skip_chrome=args.skip_chrome, rml_dir=rml_dir, das_dir=das_dir
    )
    require(not missing_prereqs, "Missing wasm_budget_2d prerequisites:\n  - " + "\n  - ".join(missing_prereqs))

    print("[1/6] Auditing ADR-0012 zero-STL & standalone public header...", flush=True)
    adr_audit = audit_adr0012_and_public_header(out_dir, em, env)

    ninja_exe = (tc / "ninja.exe").as_posix() if (tc is not None and (tc / "ninja.exe").is_file()) else shutil.which("ninja", path=env.get("PATH"))
    build_dir = out_dir / ("core" if args.core_only else "build_wasm")
    configure = [
        "cmake", "-G", "Ninja", "-S", HERE.as_posix(), "-B", build_dir.as_posix(),
        *([f"-DCMAKE_MAKE_PROGRAM={Path(ninja_exe).as_posix()}"] if ninja_exe else []),
        f"-DCMAKE_TOOLCHAIN_FILE={(em / 'cmake/Modules/Platform/Emscripten.cmake').as_posix()}",
        "-DCMAKE_BUILD_TYPE=MinSizeRel",
        f"-DRMLUI_SOURCE_DIR={rml_dir.as_posix()}",
        f"-DNOVA_BUDGET_USE_LTO={'ON' if args.lto else 'OFF'}",
        f"-DNOVA_BUDGET_CORE_ONLY={'ON' if args.core_only else 'OFF'}",
    ]
    if args.core_only:
        run_logged(log_dir, "core_configure", configure, env, out_dir)
        run_logged(
            log_dir, "core_compile",
            ["cmake", "--build", build_dir.as_posix(), "--target", "nova_budget_core_obj", "--parallel", jobs],
            env, out_dir,
        )
        print("Compiled nova_budget_core_obj only. No linked WASM, size measurements or Chrome results.")
        return 0

    print("[2/6] Verifying locked upstream daScript 0.6.6 & RmlUi 6.1 dependencies...", flush=True)
    deps_info = verify_locked_deps(
        out_dir,
        env,
        em,
        das_dir=das_dir,
        rml_dir=rml_dir,
        das_cache=das_cache,
        restore_cache=restore_cache,
        rebuild_vendor=args.rebuild_vendor,
        vendor_lock=args.vendor_lock.resolve() if args.vendor_lock else None,
    )

    print("[3/6] Running real daScript 0.6.6 Standalone AOT codegen (rules_a.das -> rules_a.das.cpp)...", flush=True)
    aot_gen_info = generate_aot_cpp(out_dir, env, das_dir=das_dir, das_cache=das_cache)

    print("[4/6] Configuring & building Tier A (Nano AOT) & Tier B (C40-NoFusion-Oz) release WASM...", flush=True)
    run_logged(
        log_dir,
        "cmake_configure",
        configure + [
            f"-DDASCRIPT_DIR={das_dir.as_posix()}",
            f"-DNOVA_AOT_GEN_DIR={(out_dir / 'aot_gen').as_posix()}",
            f"-DNOVA_DAS_NANO_ARCHIVE={(das_cache / 'wasm/libnova_das_nano.a').as_posix()}",
            f"-DNOVA_DAS_ISOLATED_OZ_ARCHIVE={(restore_cache / 'libnova_das_isolated_oz.a').as_posix()}",
        ],
        env,
        out_dir,
    )
    if args.lto:
        # Link sequentially under LTO so two em++ processes never contend on LTO sysroot locks.
        run_logged(
            log_dir,
            "cmake_build_aot",
            ["cmake", "--build", build_dir.as_posix(), "--target", "nova_budget_2d_aot", "--parallel", jobs],
            env,
            out_dir,
            timeout=3600,
        )
        run_logged(
            log_dir,
            "cmake_build_nvprog",
            ["cmake", "--build", build_dir.as_posix(), "--target", "nova_budget_2d_nvprog", "--parallel", jobs],
            env,
            out_dir,
            timeout=3600,
        )
    else:
        run_logged(
            log_dir,
            "cmake_build",
            ["cmake", "--build", build_dir.as_posix(), "--target", "nova_budget_2d_aot", "nova_budget_2d_nvprog", "--parallel", jobs],
            env,
            out_dir,
            timeout=1800,
        )

    print("[5/6] Building offline .nvprog bundles (A.nvprog, B.nvprog + 4 negative fixtures)...", flush=True)
    nvprog_meta = build_offline_nvprog_bundles(out_dir, em, env, das_dir=das_dir, restore_cache=restore_cache)

    # Linker map & Brotli (q=11, lgwin=22) budget accounting
    bin_dir = build_dir / "bin"
    bundles_dir = out_dir / "bundles"

    tier_a_wasm = measure_file(bin_dir / "nova_budget_2d_aot.wasm")
    tier_a_js = measure_file(bin_dir / "nova_budget_2d_aot.js")
    tier_b_wasm = measure_file(bin_dir / "nova_budget_2d_nvprog.wasm")
    tier_b_js = measure_file(bin_dir / "nova_budget_2d_nvprog.js")
    host_js_m = measure_file(HERE / "host_runtime.js")
    host_html_m = measure_file(HERE / "host.html")
    a_nvprog_m = measure_file(bundles_dir / "A.nvprog")
    b_nvprog_m = measure_file(bundles_dir / "B.nvprog")

    map_a = audit_linker_map(build_dir / "nova_budget_2d_aot.map", FORBIDDEN_TIER_A_SYMBOLS)
    map_b = audit_linker_map(build_dir / "nova_budget_2d_nvprog.map", FORBIDDEN_TIER_B_SYMBOLS)

    first_a = (tier_a_wasm, tier_a_js, host_js_m, host_html_m)
    first_b = (tier_b_wasm, tier_b_js, a_nvprog_m, host_js_m, host_html_m)
    tier_a_first_raw = sum(m["rawBytes"] for m in first_a)
    tier_a_first_br = sum(m["brotliBytes"] for m in first_a)
    tier_b_first_raw = sum(m["rawBytes"] for m in first_b)
    tier_b_first_br = sum(m["brotliBytes"] for m in first_b)

    tier_a_reduction_pct = round((1.0 - tier_a_wasm["brotliBytes"] / BASELINE_FULL2D_BROTLI_BYTES) * 100.0, 2)
    tier_b_reduction_pct = round((1.0 - tier_b_wasm["brotliBytes"] / BASELINE_FULL2D_BROTLI_BYTES) * 100.0, 2)

    print(
        f"  Tier A (Nano AOT)    : wasm raw={tier_a_wasm['rawBytes']:,} B | br={tier_a_wasm['brotliBytes']:,} B "
        f"(-{tier_a_reduction_pct}%) | js br={tier_a_js['brotliBytes']:,} B | first-load br={tier_a_first_br:,} B",
        flush=True,
    )
    print(
        f"  Tier B (C40-NoFus-Oz): wasm raw={tier_b_wasm['rawBytes']:,} B | br={tier_b_wasm['brotliBytes']:,} B "
        f"(-{tier_b_reduction_pct}%) | js br={tier_b_js['brotliBytes']:,} B | A.nvprog br={a_nvprog_m['brotliBytes']:,} B "
        f"| first-load br={tier_b_first_br:,} B",
        flush=True,
    )

    require(tier_a_wasm["brotliBytes"] <= BUDGET_BROTLI_BYTES, f"Tier A WASM Brotli exceeds 1.2 MB: {tier_a_wasm['brotliBytes']}")
    require(tier_a_first_br <= BUDGET_BROTLI_BYTES, f"Tier A first-load Brotli exceeds 1.2 MB: {tier_a_first_br}")
    require(tier_b_wasm["brotliBytes"] <= BUDGET_BROTLI_BYTES, f"Tier B WASM Brotli exceeds 1.2 MB: {tier_b_wasm['brotliBytes']}")
    require(tier_b_first_br <= BUDGET_BROTLI_BYTES, f"Tier B first-load Brotli exceeds 1.2 MB: {tier_b_first_br}")

    # Stage HTTP site directory
    site_dir = out_dir / "site"
    if site_dir.exists():
        shutil.rmtree(site_dir)
    site_dir.mkdir(parents=True, exist_ok=True)
    for src in (
        HERE / "host.html",
        HERE / "host_runtime.js",
        bin_dir / "nova_budget_2d_aot.js",
        bin_dir / "nova_budget_2d_aot.wasm",
        bin_dir / "nova_budget_2d_nvprog.js",
        bin_dir / "nova_budget_2d_nvprog.wasm",
    ):
        shutil.copyfile(src, site_dir / src.name)
    shutil.copyfile(ROOT / "tests/fixtures/pixijs/LICENSE", site_dir / "PixiJS-LICENSE.txt")
    for p in bundles_dir.glob("*.nvprog"):
        shutil.copyfile(p, site_dir / p.name)

    chrome_reports: dict[str, Any] = {}
    frames_dir = out_dir / "frames"
    if not args.skip_chrome:
        require(CHROME.is_file(), f"Missing Chrome executable: {CHROME}")
        print("[6/6] Running Headless Chrome WebGL2 verification for Tier A & Tier B...", flush=True)
        for tier in ("tier_a", "tier_b"):
            rep_path = out_dir / f"chrome_{tier}.json"
            prof_dir = out_dir / "chrome_profiles" / tier
            if prof_dir.exists():
                shutil.rmtree(prof_dir)
            run_logged(
                log_dir,
                f"chrome_{tier}",
                [
                    NODE.as_posix(),
                    (HERE / "chrome_verify.mjs").as_posix(),
                    "--chrome", CHROME.as_posix(),
                    "--site-dir", site_dir.as_posix(),
                    "--tier", tier,
                    "--profile-dir", prof_dir.as_posix(),
                    "--report-json", rep_path.as_posix(),
                    "--frames-dir", frames_dir.as_posix(),
                ],
                env,
                out_dir,
                timeout=300,
            )
            chrome_reports[tier] = json.loads(rep_path.read_text(encoding="utf-8"))
            require(chrome_reports[tier].get("ok") is True, f"Chrome verification failed for {tier}")

        # Cross-tier determinism: Tier A (Nano AOT) Rule A and Tier B (C40-NoFusion-Oz A.nvprog) Rule A
        # must produce identical world checksums at tick 12 and tick 16!
        require(
            chrome_reports["tier_a"]["worldDeterminism"]["tick12Checksum"]
            == chrome_reports["tier_b"]["worldDeterminism"]["tick12Checksum"],
            "Cross-tier Rule A tick12Checksum mismatch between Tier A (AOT) and Tier B (.nvprog)",
        )
        require(
            chrome_reports["tier_a"]["worldDeterminism"]["tick16Checksum"]
            == chrome_reports["tier_b"]["worldDeterminism"]["tick16Checksum"],
            "Cross-tier Rule A tick16Checksum mismatch between Tier A (AOT) and Tier B (.nvprog)",
        )
        for key in ("initialSha256", "activeSha256", "restartedSha256"):
            require(
                chrome_reports["tier_a"]["gpuReadback"][key] == chrome_reports["tier_b"]["gpuReadback"][key],
                f"Cross-tier GPU readback mismatch: {key}",
            )
        convert_rgba_frames_to_png(frames_dir)

    summary = {
        "ok": True,
        "brotliParams": brotli_backend_info(),
        "ltoEnabled": True,
        "ltoScope": "engine+RmlUi+app+AOT+sysroot" if args.lto else "engine+RmlUi+app",
        "budgetBrotliBytes": BUDGET_BROTLI_BYTES,
        "baselineFull2D": {
            "rawBytes": BASELINE_FULL2D_RAW_BYTES,
            "brotliBytes": BASELINE_FULL2D_BROTLI_BYTES,
        },
        "adr0012Audit": adr_audit,
        "dependencies": deps_info,
        "aotCodegen": aot_gen_info,
        "nvprogBundles": nvprog_meta,
        "linkerMaps": {"tier_a": map_a, "tier_b": map_b},
        "sizes": {
            "tier_a": {
                "wasm": tier_a_wasm,
                "js": tier_a_js,
                "hostHtml": host_html_m,
                "hostRuntimeJs": host_js_m,
                "firstLoadRawBytes": tier_a_first_raw,
                "firstLoadBrotliBytes": tier_a_first_br,
                "wasmReductionPctVsFull2D": tier_a_reduction_pct,
                "wasmBudgetMarginBytes": BUDGET_BROTLI_BYTES - tier_a_wasm["brotliBytes"],
                "firstLoadBudgetMarginBytes": BUDGET_BROTLI_BYTES - tier_a_first_br,
                "withinBudget": tier_a_first_br <= BUDGET_BROTLI_BYTES,
            },
            "tier_b": {
                "wasm": tier_b_wasm,
                "js": tier_b_js,
                "hostHtml": host_html_m,
                "aNvprog": a_nvprog_m,
                "bNvprog": b_nvprog_m,
                "hostRuntimeJs": host_js_m,
                "firstLoadRawBytes": tier_b_first_raw,
                "firstLoadBrotliBytes": tier_b_first_br,
                "wasmReductionPctVsFull2D": tier_b_reduction_pct,
                "wasmBudgetMarginBytes": BUDGET_BROTLI_BYTES - tier_b_wasm["brotliBytes"],
                "firstLoadBudgetMarginBytes": BUDGET_BROTLI_BYTES - tier_b_first_br,
                "withinBudget": tier_b_first_br <= BUDGET_BROTLI_BYTES,
            },
        },
        "chrome": chrome_reports,
        "scopeHonesty": {
            "desktopChromeWebGL2Verified": not args.skip_chrome,
            "mobileBrowserWebGL2Verified": False,
        },
    }
    write_json(out_dir / "summary.json", summary)
    write_json(
        out_dir / "symbol_attribution.json",
        {
            "tier_a": map_a["attribution"],
            "tier_b": map_b["attribution"],
        },
    )
    print(
        f"PASS P0_5_WASM_BUDGET_2D "
        f"tier_a_wasm_br={tier_a_wasm['brotliBytes']} tier_a_first_br={tier_a_first_br} "
        f"tier_b_wasm_br={tier_b_wasm['brotliBytes']} tier_b_first_br={tier_b_first_br}",
        flush=True,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
