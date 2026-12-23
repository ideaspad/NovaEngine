"""Hardening & negative regression verifier for Packaging Manifest, Ed25519 & Stripped Closure.

Covers:
  1. Strict zero-STL static + binary symbol audit (ADR-0012).
  2. Emscripten wasm32 C++20 runtime hardening runner (WASM Release + WASM UBSan + WASM ASan)
     verifying 0 Foundation leaks and bit-identical fingerprints across all profiles.
  3. Cross-language canonical manifest parity (Python nova_builder.crypto <-> C++ update_policy).
  4. Packaging Manifest, Ed25519 & Stripped Closure Python/CLI negative matrix:
     - tampered byte (manifest fields, artifacts, signatures, public keys)
     - truncated & malformed signatures (raw bytes, hex strings, empty signing block)
     - wrong key, key rotation, revocation & off-curve points
     - anti-downgrade (securityVersion floor, monotonic TrustedMinSecurityVersion, JIT/ABI/checklist)
     - stripped closure (stripped components, contradictory switches, dev-tool leaks, subpackage closure)

Usage:
    python -B tests/harden_export/verify.py --output C:/AA/.temp/NovaEngine/unit-harden-15
"""
from __future__ import annotations

import argparse
import copy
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

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]

sys.path.insert(0, str(ROOT / "scripts"))
try:
    from wasm_link_map import wasm_link_names
finally:
    sys.path.pop(0)
MODULE = ROOT / "engine/packaging"
BUILDER = ROOT / "tools/project_builder"
CLI = BUILDER / "nova_build.py"
DEFAULT_OUT = Path(tempfile.gettempdir()) / "nova_harden_export"

sys.path.insert(0, str(BUILDER))
from nova_builder.crypto import (  # noqa: E402
    canonicalize_update_manifest,
    ed25519_public_key,
    ed25519_sign,
    ed25519_verify,
    sha256_bytes,
    sha256_hex,
)
from nova_builder.manifest import (  # noqa: E402
    DEV_LEAK_TOKENS,
    generate_release_checklist,
    validate_manifest,
)
from nova_builder.profiles import ResolveError, resolve_feature_profile  # noqa: E402

REQUIRED_FLAGS_RELEASE = (
    "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions", "-ffp-contract=off",
)
REQUIRED_FLAGS_SAN = (
    "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-fno-exceptions", "-ffp-contract=off",
)

FORBIDDEN_LINK_RE = re.compile(
    r"libnova_(?:renderer_2d|render_core|scene|camera_2d|kernel|platform_core|ui|script|rhi|vfx|save)\.a\(|"
    r"\b(?:vulkan-1|opengl32|glfw|SDL2|user32|gdi32|d3d(?:9|11|12)|dxgi|rmlui|dascript)\b",
    re.I,
)

ALLOWED_WASM_IMPORTS = {
    "exit",
    "__assert_fail",
    "__handle_stack_overflow",
    "emscripten_memcpy_big",
    "emscripten_memcpy_js",
    "_emscripten_memcpy_js",
    "emscripten_resize_heap",
    "emscripten_notify_memory_growth",
    "proc_exit",
    "_abort_js",
    "fd_write",
    "fd_close",
    "fd_seek",
}

ED25519_L = 2**252 + 27742317777372353535851937790883648493


def require(cond: bool, detail: str) -> None:
    if not cond:
        raise RuntimeError(detail)


def _discover_dotnet_emscripten() -> tuple[Path, Path, Path, Path | None] | None:
    packs_root = Path(r"C:\Program Files\dotnet\packs")
    if not packs_root.is_dir():
        return None
    for sdk_dir in sorted(packs_root.glob("Microsoft.NET.Runtime.Emscripten.*.Sdk.win-x64"), reverse=True):
        for ver_dir in sorted(sdk_dir.iterdir(), reverse=True):
            em_dir = ver_dir / "tools" / "emscripten"
            llvm_bin = ver_dir / "tools" / "bin"
            binaryen = ver_dir / "tools" if (ver_dir / "tools" / "bin" / "wasm-opt.exe").is_file() else (ver_dir / "tools" / "binaryen")
            if (em_dir / "em++.bat").is_file() and llvm_bin.is_dir():
                cache_name = sdk_dir.name.replace(".Sdk.", ".Cache.")
                cache_dir = packs_root / cache_name / ver_dir.name / "tools" / "emscripten" / "cache"
                return em_dir, llvm_bin, binaryen, (cache_dir if cache_dir.is_dir() else None)
    return None


def resolve_toolchain_env(out: Path) -> tuple[dict[str, str], dict[str, str], Path | None]:
    """Return (release_env, sanitizer_env, em_toolchain_cmake).

    Sanitizer builds ALWAYS use a writable out-of-tree EM_CACHE with EM_FROZEN_CACHE unset so
    Emscripten 3.1.56 can compile libc-asan / libc-ubsan on demand without touching read-only caches.
    """
    tc_root_env = os.environ.get("NOVA_TOOLCHAIN_ROOT")
    tc_roots = [Path(tc_root_env)] if tc_root_env else []

    path_parts: list[str] = []
    em_toolchain: Path | None = None

    for candidate in (
        *[r / "emsdk/install/emscripten" for r in tc_roots],
        *[r / "emsdk/install/bin" for r in tc_roots],
        *[r / "emsdk/upstream/emscripten" for r in tc_roots],
        *[r / "emsdk/upstream/bin" for r in tc_roots],
        *tc_roots,
    ):
        if candidate.is_dir():
            s = str(candidate)
            if s not in path_parts:
                path_parts.append(s)

    for em_cand in (
        *[r / "emsdk/install/emscripten/cmake/Modules/Platform/Emscripten.cmake" for r in tc_roots],
        *[r / "emsdk/upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake" for r in tc_roots],
    ):
        if em_cand.is_file():
            em_toolchain = em_cand
            break

    existing_path = os.environ.get("PATH", "")
    pre_full_path = os.pathsep.join([*path_parts, existing_path]) if path_parts else existing_path
    dotnet_em = _discover_dotnet_emscripten()
    rel_cfg: str | None = None
    rel_cache: str | None = None
    san_cfg: str | None = None
    san_cache_dir = out / "em_cache_san"
    san_cache_dir.mkdir(parents=True, exist_ok=True)

    if shutil.which("em++", path=pre_full_path) is None and dotnet_em is not None:
        em_dir, llvm_bin, binaryen, prebuilt_cache = dotnet_em
        for d in (em_dir, llvm_bin, binaryen):
            if d.is_dir() and str(d) not in path_parts:
                path_parts.append(str(d))
        node_bin = shutil.which("node", path=pre_full_path) or "node"
        if prebuilt_cache is not None:
            rel_cache_dir = prebuilt_cache
        else:
            rel_cache_dir = out / "em_cache_rel"
            rel_cache_dir.mkdir(parents=True, exist_ok=True)
        rel_cfg_path = out / "emconfig_rel.py"
        rel_lines = [
            f"LLVM_ROOT = r'{llvm_bin}'",
            f"BINARYEN_ROOT = r'{binaryen}'",
            f"NODE_JS = r'{node_bin}'",
            f"EMSCRIPTEN_ROOT = r'{em_dir}'",
            f"CACHE = r'{rel_cache_dir}'",
        ]
        if prebuilt_cache is not None:
            rel_lines.append("FROZEN_CACHE = True")
        rel_cfg_path.write_text("\n".join(rel_lines) + "\n", encoding="ascii")
        rel_cfg = str(rel_cfg_path)
        rel_cache = str(rel_cache_dir)

        san_cfg_path = out / "emconfig_san.py"
        san_lines = [
            f"LLVM_ROOT = r'{llvm_bin}'",
            f"BINARYEN_ROOT = r'{binaryen}'",
            f"NODE_JS = r'{node_bin}'",
            f"EMSCRIPTEN_ROOT = r'{em_dir}'",
            f"CACHE = r'{san_cache_dir}'",
            "FROZEN_CACHE = False",
        ]
        san_cfg_path.write_text("\n".join(san_lines) + "\n", encoding="ascii")
        san_cfg = str(san_cfg_path)

    full_path = os.pathsep.join([*path_parts, existing_path]) if path_parts else existing_path
    rel_env = dict(os.environ, PATH=full_path, TEMP=str(out), TMP=str(out), PYTHONDONTWRITEBYTECODE="1")
    if rel_cfg and not rel_env.get("EM_CONFIG"):
        rel_env["EM_CONFIG"] = rel_cfg
    if rel_cache and not rel_env.get("EM_CACHE"):
        rel_env["EM_CACHE"] = rel_cache
        rel_env["EM_FROZEN_CACHE"] = "1"
    if not rel_env.get("EMSDK_PYTHON"):
        rel_env["EMSDK_PYTHON"] = sys.executable

    san_env = dict(rel_env)
    rel_cache_path = Path(rel_env["EM_CACHE"]) if rel_env.get("EM_CACHE") else None
    has_prebuilt_san = bool(
        rel_cache_path
        and (rel_cache_path / "sysroot" / "lib" / "wasm32-emscripten" / "libasan_rt.a").is_file()
        and (rel_cache_path / "sysroot" / "lib" / "wasm32-emscripten" / "libubsan_rt.a").is_file()
    )
    if not has_prebuilt_san:
        san_env.pop("EM_FROZEN_CACHE", None)
        san_env["EM_CACHE"] = str(san_cache_dir)
        if san_cfg:
            san_env["EM_CONFIG"] = san_cfg
    return rel_env, san_env, em_toolchain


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


def parse_kv_line(line: str) -> dict[str, str]:
    result: dict[str, str] = {}
    for tok in line.strip().split()[1:]:
        if "=" in tok:
            k, v = tok.split("=", 1)
            result[k] = v
    return result


def write_sample_project(project_dir: Path, overrides: dict | None = None) -> Path:
    if project_dir.exists():
        shutil.rmtree(project_dir)
    project_dir.mkdir(parents=True, exist_ok=True)
    (project_dir / "ui").mkdir()
    (project_dir / "ui" / "panel.rml").write_text(
        '<rml><head><link type="text/rcss" href="panel.rcss"/></head>'
        '<body><div id="status">Package probe</div></body></rml>', encoding="utf-8")
    (project_dir / "ui" / "panel.rcss").write_text("body { color: #ffffff; }\n", encoding="utf-8")
    (project_dir / "assets").mkdir()
    (project_dir / "assets" / "palette.json").write_text('{"color":"#ffffff"}\n', encoding="utf-8")
    (project_dir / "scripts").mkdir()
    (project_dir / "scripts" / "rules.das").write_text(
        "options gen2\nrequire nova_runtime2d\n\n[export]\ndef on_reset(var ctx: Runtime2DStepCtx) {\n"
        "    set_field(ctx, 1l, 0l)\n}\n\n[export]\ndef on_step(var ctx: Runtime2DStepCtx) {\n"
        "    set_field(ctx, 1l, get_field(ctx, 1l, 0l) + 1l)\n}\n",
        encoding="utf-8",
    )
    cfg = {
        "projectName": "HardenProbe",
        "gameId": "com.novaengine.packaging",
        "simulationMode": "script-driven",
        "entryScript": "scripts/rules.das",
        "channel": "web-prod",
        "uiRml": "ui/panel.rml",
        "uiRcss": "ui/panel.rcss",
        "requiredProjectFiles": ["scripts/rules.das", "ui/panel.rml", "ui/panel.rcss", "assets/palette.json"],
        "scenes": [{"path": "scenes/main_2d.scene", "components": ["Sprite2D", "Camera2D"]}],
        "stripPolicy": {"Sprite2D": "remove", "Camera2D": "remove"},
        "subpackages": [
            {"name": "palette", "assets": ["assets/palette.json"], "dependencies": ["bootstrap"]},
        ],
        "thirdPartyLicenses": [
            {"name": "nova_foundation", "license": "MIT (Godot Engine)", "origin": "in-repo"},
        ],
        "fontLicenses": [
            {"name": "DejaVuSans-Subset", "license": "Bitstream-Vera", "subsettingPermitted": True},
        ],
    }
    if overrides:
        cfg.update(overrides)
    (project_dir / "nova.project.json").write_text(json.dumps(cfg, indent=2, sort_keys=True), encoding="utf-8", newline="\n")
    return project_dir


def compute_expected_canonical_sha256() -> str:
    """Compute canonical manifest SHA-256 in Python to prove bit-parity with C++ runtime."""
    shell_d = sha256_bytes(b"NOVA_HARDEN_SHELL_V1")
    logic_b = sha256_bytes(b"NOVA_HARDEN_LOGIC_B")
    derived_d = sha256_bytes(b"NOVA_HARDEN_DERIVED_V1")
    p0 = b'{"level":2,"hp":100}'
    p1 = b"NOVA_LOCALE_DATA_V2_BIN"
    raw = canonicalize_update_manifest(
        game_id="com.novaengine.packaging",
        channel="web-prod",
        platform_enum=6,
        abi="wasm32",
        engine_abi_version=1,
        min_runtime_version=2,
        schema_hash=0x1122334455667788,
        feature_hash=0x8877665544332211,
        content_version=2,
        security_version=5,
        min_security_version_floor=5,
        update_kind_enum=0,
        required_representation_bit=1,
        shell_digest=shell_d,
        logic_content_digest=logic_b,
        derived_digest=derived_d,
        items=[
            {"path": "data/levels.json", "declaredKind": 0, "representationBit": 1, "sizeBytes": len(p0), "sha256": sha256_bytes(p0)},
            {"path": "data/strings.bin", "declaredKind": 0, "representationBit": 1, "sizeBytes": len(p1), "sha256": sha256_bytes(p1)},
        ],
    )
    return sha256_hex(raw)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    out = parser.parse_args().output.resolve()
    require(not out.is_relative_to(ROOT.parent), f"use an out-of-tree --output directory (got {out})")
    out.mkdir(parents=True, exist_ok=True)
    logs_dir = out / "logs"
    logs_dir.mkdir(parents=True, exist_ok=True)

    env, san_env, em_toolchain = resolve_toolchain_env(out)
    full_path = env["PATH"]
    require(shutil.which("node", path=full_path) is not None, "Missing 'node' on PATH")
    require(shutil.which("em++", path=full_path) is not None, "Missing 'em++' on PATH / NOVA_TOOLCHAIN_ROOT / dotnet Emscripten pack")

    def run(
        name: str,
        *args,
        cwd: Path | None = None,
        expect_fail: bool = False,
        run_env: dict[str, str] | None = None,
    ) -> tuple[int, str, float]:
        cmd = [str(a) for a in args]
        active_env = run_env or env
        cmd[0] = shutil.which(cmd[0], path=active_env["PATH"]) or cmd[0]
        if cmd[0].lower().endswith((".bat", ".cmd")):
            cmd = ["cmd", "/c", *cmd]
        t0 = time.monotonic()
        res = subprocess.run(
            cmd,
            cwd=str(cwd or out),
            env=active_env,
            shell=False,
            stdin=subprocess.DEVNULL,
            timeout=600 if run_env is san_env else 240,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            check=False,
        )
        elapsed = time.monotonic() - t0
        (logs_dir / f"{name}.log").write_bytes(res.stdout)
        text = res.stdout.decode("utf-8", errors="replace").replace("\r", "").strip()
        if expect_fail:
            require(res.returncode != 0, f"{name} unexpectedly succeeded:\n{text}")
        else:
            if res.returncode != 0:
                print(text[-4000:], flush=True)
                raise RuntimeError(f"{name} failed (exit={res.returncode})")
        return res.returncode, text, elapsed

    # =========================================================================
    # Phase 1: Toolchain probe & ADR-0012 Zero-STL static audit
    # =========================================================================
    _, node_ver, _ = run("node_version", "node", "--version")
    _, emxx_ver, _ = run("emxx_version", "em++", "--version")

    stl_re = re.compile(
        r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|numeric_limits|is_[\w]+|nothrow|launder|isfinite|isnan)\b)|"
        r"#include\s*<(vector|map|unordered_map|set|unordered_set|array|string|string_view|memory|"
        r"algorithm|span|functional|optional|variant|tuple|iostream|fstream|sstream|chrono|thread|mutex|random)>",
        re.M,
    )
    own_sources = sorted([*HERE.glob("*.cpp"), *HERE.glob("*.hpp"), *MODULE.glob("*.cpp"), *MODULE.glob("*.hpp")])
    require(len(own_sources) >= 13, f"expected >= 13 C++ sources, got {len(own_sources)}")
    for src in own_sources:
        hit = stl_re.search(src.read_text(encoding="utf-8"))
        require(hit is None, f"ADR-0012 STL violation in {src}: {hit.group(0) if hit else ''}")

    # =========================================================================
    # Phase 2: Emscripten WASM C++ Build & Run (WASM Release + UBSan + ASan)
    # =========================================================================
    targets_spec = [
        ("wasm", ""),
        ("wasm_undefined", "undefined"),
        ("wasm_address", "address"),
    ]
    cpp_results: dict[str, dict] = {}
    expected_canonical_sha = compute_expected_canonical_sha256()

    has_cmake_ninja = (
        shutil.which("cmake", path=full_path) is not None
        and shutil.which("ninja", path=full_path) is not None
    )
    ar_tool = "emar" if shutil.which("emar", path=full_path) else "llvm-ar"

    for label, sanitizer in targets_spec:
        bdir = out / f"build_{label}"
        if bdir.exists():
            shutil.rmtree(bdir)
        bdir.mkdir(parents=True, exist_ok=True)
        active_env = san_env if sanitizer else env
        req_flags = REQUIRED_FLAGS_SAN if sanitizer else REQUIRED_FLAGS_RELEASE
        pkg_archive = bdir / "packaging" / "libnova_packaging.a"

        if has_cmake_ninja:
            extra: list[str] = []
            prefix: list[str] = []
            if em_toolchain is not None:
                extra.append(f"-DCMAKE_TOOLCHAIN_FILE={em_toolchain.as_posix()}")
            else:
                prefix.append("emcmake")
            if sanitizer:
                extra.append(f"-DNOVA_SANITIZER={sanitizer}")

            run(
                f"cmake_cfg_{label}",
                *prefix, "cmake", "-G", "Ninja", "-S", HERE, "-B", bdir,
                "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", *extra,
                run_env=active_env,
            )
            run(
                f"cmake_build_{label}",
                "cmake", "--build", bdir, "--target", "harden_export_runner", "--parallel",
                env.get("CMAKE_BUILD_PARALLEL_LEVEL") or "6",
                run_env=active_env,
            )

            # Compile flag audit
            cmds = json.loads((bdir / "compile_commands.json").read_text(encoding="utf-8"))
            own_tus = [c for c in cmds if any(Path(c["file"]).resolve().is_relative_to(d) for d in (HERE, MODULE))]
            require(len(own_tus) == 6, f"expected 6 own TUs in {label}, got {len(own_tus)}")
            for tu in own_tus:
                toks = tu["command"].split()
                require(all(f in toks for f in req_flags), f"missing required compile flags in {label}/{tu['file']}")
        else:
            # Direct em++ + emar/llvm-ar fallback when cmake/ninja are absent on host.
            pkg_archive.parent.mkdir(parents=True, exist_ok=True)
            inc_flags = ["-I" + str(ROOT / "engine/foundation"), "-I" + str(MODULE)]
            san_flags = (
                [f"-fsanitize={sanitizer}", "-fno-sanitize-recover=all", "-g", "-Wno-limited-postlink-optimizations"]
                if sanitizer
                else []
            )
            cc_flags = [*req_flags, *san_flags, *inc_flags]
            fnd_obj = bdir / "nova_foundation.o"
            run(f"direct_cc_{label}_foundation", "em++", *cc_flags, "-c", ROOT / "engine/foundation/nova_foundation.cpp", "-o", fnd_obj, run_env=active_env)
            pkg_srcs = [
                MODULE / "crypto_verify.cpp",
                MODULE / "update_policy.cpp",
                MODULE / "paired_commit.cpp",
                MODULE / "platform_extension.cpp",
                MODULE / "release_checklist.cpp",
            ]
            pkg_objs: list[Path] = []
            for s in pkg_srcs:
                obj = bdir / f"{s.stem}.o"
                run(f"direct_cc_{label}_{s.stem}", "em++", *cc_flags, "-c", s, "-o", obj, run_env=active_env)
                pkg_objs.append(obj)
            run(f"direct_ar_{label}_packaging", ar_tool, "rcs", pkg_archive, *pkg_objs, run_env=active_env)
            run(f"direct_ar_{label}_foundation", ar_tool, "rcs", bdir / "libnova_foundation.a", fnd_obj, run_env=active_env)
            runner_obj = bdir / "harden_export_runner.o"
            run(f"direct_cc_{label}_runner", "em++", *cc_flags, "-c", HERE / "harden_export_runner.cpp", "-o", runner_obj, run_env=active_env)
            link_flags = [
                "-O1" if sanitizer else "-O2",
                *san_flags,
                "-sENVIRONMENT=node",
                "-sWASM_ASYNC_COMPILATION=0",
                "-sEXIT_RUNTIME=1",
                "-sALLOW_MEMORY_GROWTH=1",
                *([] if sanitizer else ["-sSTACK_OVERFLOW_CHECK=2"]),
                f"-Wl,-Map={(bdir / 'harden_export_runner.map').as_posix()}",
            ]
            run(
                f"direct_link_{label}_runner",
                "em++",
                runner_obj,
                pkg_archive,
                bdir / "libnova_foundation.a",
                *link_flags,
                "-o",
                bdir / "harden_export_runner.js",
                run_env=active_env,
            )

        # Symbol & link-map audit
        nm_tool = "llvm-nm" if shutil.which("llvm-nm", path=full_path) else "emnm"
        _, lib_syms_raw, _ = run(f"syms_{label}", nm_tool, "-C", pkg_archive)
        lib_syms = extract_symbol_lines(lib_syms_raw)
        require(
            not any(re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr|unique_ptr)<", s) for s in lib_syms),
            f"forbidden STL symbol in {label}/libnova_packaging.a",
        )

        lmap = (bdir / "harden_export_runner.map").read_text(encoding="utf-8", errors="replace")
        require(not FORBIDDEN_LINK_RE.search(wasm_link_names(lmap)), f"forbidden dependency in {label} link map")

        exe = bdir / "harden_export_runner.js"
        if not sanitizer:
            js = "const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));console.log(JSON.stringify(WebAssembly.Module.imports(m)))"
            _, wimp_raw, _ = run(f"imports_{label}", "node", "-e", js, exe.with_suffix(".wasm"))
            wimp = json.loads(wimp_raw)
            require(
                all(i["module"] in ("env", "wasi_snapshot_preview1") and i["name"] in ALLOWED_WASM_IMPORTS for i in wimp),
                f"{label} unexpected wasm imports: {wimp}",
            )

        _, run_text, elapsed = run(f"run_{label}", "node", exe)
        print(f"[{label}] ({elapsed:.2f}s) {run_text}", flush=True)
        require(run_text.startswith("NOVA_HARDEN_EXPORT "), f"{label} unexpected output: {run_text}")
        kv = parse_kv_line(run_text)
        require(kv.get("failures") == "0", f"{label} had C++ test failures: {run_text}")
        require(kv.get("leaks") == "0", f"{label} had Foundation memory leaks: {run_text}")
        alloc_parts = kv.get("allocs", "0/0").split("/")
        require(len(alloc_parts) == 2 and int(alloc_parts[0]) > 0 and alloc_parts[0] == alloc_parts[1],
                f"{label} invalid allocs balance: {kv.get('allocs')}")
        require(kv.get("canonical_sha256") == expected_canonical_sha,
                f"{label} C++ canonical SHA-256 != Python canonical SHA-256: {kv.get('canonical_sha256')} vs {expected_canonical_sha}")
        cpp_results[label] = {
            "output": run_text,
            "checks": int(kv["checks"]),
            "failures": int(kv["failures"]),
            "leaks": int(kv["leaks"]),
            "allocs": kv["allocs"],
            "canonicalSha256": kv["canonical_sha256"],
            "fingerprint": kv["fingerprint"],
            "elapsedSec": round(elapsed, 3),
        }

    # Exact parity across WASM Release, WASM UBSan, and WASM ASan
    for peer in ("wasm_undefined", "wasm_address"):
        require(cpp_results["wasm"]["output"] == cpp_results[peer]["output"],
                f"WASM vs {peer} output mismatch:\n  wasm={cpp_results['wasm']['output']}\n  {peer}={cpp_results[peer]['output']}")

    # =========================================================================
    # Phase 3: Python Ed25519, Packaging Manifest & Stripped Closure Negatives
    # =========================================================================
    py_checks = 0
    py_hash = hashlib.sha256()

    def py_check(cond: bool, label: str, tag: str = "ok") -> None:
        nonlocal py_checks
        py_checks += 1
        py_hash.update(f"{py_checks}:{label}:{tag}:{int(bool(cond))}\n".encode("utf-8"))
        require(cond, f"PY CHECK FAILED [{py_checks}] {label} ({tag})")

    # ---- 3A. Direct Python Ed25519 cryptographic negatives ----
    seed1 = bytes.fromhex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60")
    seed2 = bytes.fromhex("4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb")
    seed3 = bytes.fromhex("c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7")
    pub1 = ed25519_public_key(seed1)
    pub2 = ed25519_public_key(seed2)
    pub3 = ed25519_public_key(seed3)
    msg = b"NovaEngine Packaging Manifest Ed25519 Hardening Payload #15"
    sig = ed25519_sign(seed1, msg)
    py_check(ed25519_verify(pub1, msg, sig), "py_ed25519_baseline_valid")

    # Tampered byte in signature (all 64 offsets)
    for i in range(64):
        mut = bytearray(sig)
        mut[i] ^= 1 << (i & 7)
        py_check(not ed25519_verify(pub1, msg, bytes(mut)), f"py_ed25519_sig_flip_{i}")

    # Tampered byte in public key (all 32 offsets)
    for i in range(32):
        mut = bytearray(pub1)
        mut[i] ^= 0x01
        py_check(not ed25519_verify(bytes(mut), msg, sig), f"py_ed25519_pub_flip_{i}")

    # Tampered message (start/mid/end, truncate, extend)
    for idx in (0, len(msg) // 2, len(msg) - 1):
        mut = bytearray(msg)
        mut[idx] ^= 0x80
        py_check(not ed25519_verify(pub1, bytes(mut), sig), f"py_ed25519_msg_flip_{idx}")
    py_check(not ed25519_verify(pub1, msg[:-1], sig), "py_ed25519_msg_truncated")
    py_check(not ed25519_verify(pub1, msg + b"\x00", sig), "py_ed25519_msg_extended")

    # Truncated & oversized signatures and public keys
    for slen in (0, 1, 16, 31, 32, 33, 48, 63, 65, 96, 128):
        raw_s = sig[:slen] if slen <= 64 else (sig + b"\x00" * (slen - 64))
        py_check(not ed25519_verify(pub1, msg, raw_s), f"py_ed25519_sig_len_{slen}")
    for plen in (0, 1, 16, 31, 33, 64):
        raw_p = pub1[:plen] if plen <= 32 else (pub1 + b"\x00" * (plen - 32))
        py_check(not ed25519_verify(raw_p, msg, sig), f"py_ed25519_pub_len_{plen}")

    # Non-canonical scalar S >= L malleability
    s_int = int.from_bytes(sig[32:], "little")
    py_check(not ed25519_verify(pub1, msg, sig[:32] + (s_int + ED25519_L).to_bytes(32, "little")), "py_ed25519_malleable_s_plus_l")
    py_check(not ed25519_verify(pub1, msg, sig[:32] + ED25519_L.to_bytes(32, "little")), "py_ed25519_s_eq_l")
    py_check(not ed25519_verify(pub1, msg, sig[:32] + (ED25519_L + 1).to_bytes(32, "little")), "py_ed25519_s_gt_l")
    py_check(not ed25519_verify(pub1, msg, sig[:32] + b"\xff" * 32), "py_ed25519_s_all_ff")

    # Wrong keys & invalid curve points
    py_check(not ed25519_verify(pub2, msg, sig), "py_ed25519_wrong_key_pub2")
    py_check(not ed25519_verify(pub3, msg, sig), "py_ed25519_wrong_key_pub3")
    py_check(not ed25519_verify(b"\x02" + b"\x00" * 31, msg, sig), "py_ed25519_off_curve_pub")
    py_check(not ed25519_verify(b"\xff" * 32, msg, sig), "py_ed25519_y_ge_p_pub")
    py_check(not ed25519_verify(pub1, msg, (b"\xff" * 32) + sig[32:]), "py_ed25519_y_ge_p_r")

    # ---- 3B. Export signed packages & run Manifest Tamper / Truncated Sig / Wrong Key negatives ----
    sample_proj = write_sample_project(out / "sample_project")
    key1_file = out / "key1.json"
    key1_file.write_text(json.dumps({"keyId": 1, "seedHex": seed1.hex()}), encoding="utf-8")

    exported: dict[str, Path] = {}
    # Keep the original Android/Vulkan folder for the historical tamper cases.
    for label, target, profile, backend, abi, module in (
        ("web", "web", "release-2d-web-static", "WebGL2", "wasm32", "rhi_webgl2"),
        ("android", "android", "release-2d-mobile", "Vulkan", "arm64-v8a", "rhi_vulkan"),
        ("android_gles3", "android", "release-2d-mobile", "GLES3", "arm64-v8a", "rhi_gles3"),
        ("ios", "ios", "release-2d-mobile", "Metal", "arm64", "rhi_metal"),
        ("windows", "windows", "release-2d-windows-static", "D3D12", "x64", "rhi_d3d12"),
        ("headless", "headless", "headless", None, None, None),
    ):
        tdir = out / "exports" / label
        stage_log_dir = out / "stage_logs" / label
        extra_flags = ["--backend", backend] if backend else []
        if target == "web":
            extra_flags.extend(["--web-script-profile", "nano-aot"])
        _, exp_out, _ = run(
            f"cli_export_{label}",
            sys.executable, "-B", CLI, "export",
            "--project", sample_proj,
            "--target", target,
            "--profile", profile,
            *extra_flags,
            "--out", tdir,
            "--signing-key", key1_file,
            "--stage-logs-dir", stage_log_dir,
        )
        exp_json = json.loads(exp_out)
        py_check(exp_json["ok"] and exp_json["stagesCompleted"] == 9, f"cli_export_{label}_9stages")
        mpath = tdir / "build-manifest.json"
        manifest = json.loads(mpath.read_bytes())
        caps = manifest["capabilityTable"]
        py_check(manifest["target"] == target and manifest["profile"] == profile and
                 caps["gpuBackend"] == (backend or "None"), f"cli_export_{label}_target_profile")
        rhi_modules = [name for name in manifest["enabledModules"] if name.startswith("rhi_")]
        py_check(rhi_modules == ([module] if module else []), f"cli_export_{label}_one_rhi")
        if abi:
            py_check(caps["abis"] == [abi], f"cli_export_{label}_abi")
        if target in ("ios", "windows"):
            # These templates carry no device library until the native build supplies it.
            delivery = manifest["delivery"]
            py_check(delivery["kind"] == "template" and delivery["compiled"] is False and
                     delivery["entryPoint"] is None and not (tdir / "shaders").exists(),
                     f"{label}_template_no_device_library")
        elif backend:
            shader_dir = tdir / "shaders" / target / backend
            prewarm = json.loads((shader_dir / "pso_prewarm.json").read_bytes())
            py_check(prewarm["schemaVersion"] == 2 and prewarm["buildId"] == manifest["buildId"] and
                     prewarm["target"] == target and prewarm["backendType"] == backend and
                     len(prewarm["builtinPipelines"]) == 10 and len(prewarm["programs"]) == 2 and
                     len(prewarm["stages"]) == 4 and all(st["nvshVersion"] == 1 for st in prewarm["stages"]),
                     f"{label}_prewarm_v2")
            paths = {st["bundlePath"] for st in prewarm["stages"]}
            py_check(paths == {f"shaders/{target}/{backend}/builtin_runtime2d.nvsh"}, f"{label}_prewarm_paths")
            blob = (tdir / next(iter(paths))).read_bytes()
            py_check(blob[:8] == b"NVSH\x01\x00\x00\x00" and blob[12] == (3 if backend == "Vulkan" else 2)
                     and hashlib.sha256(blob[:56] + bytes(32) + blob[88:]).digest() == blob[56:88],
                     f"{label}_nvsh_identity")
        # .build_stages must never be packaged inside release dir & secret seed must NEVER leak!
        py_check(not (tdir / ".build_stages").exists(), f"cli_export_{label}_no_build_stages_in_release")
        py_check(seed1.hex() not in mpath.read_text(encoding="utf-8"), f"cli_export_{label}_no_secret_in_manifest")
        for lf in stage_log_dir.rglob("*"):
            if lf.is_file():
                py_check(seed1.hex() not in lf.read_text(encoding="utf-8"), f"cli_export_{label}_no_secret_in_{lf.name}")

        _, val_out, _ = run(f"cli_validate_{label}", sys.executable, "-B", CLI, "validate", "--manifest", mpath, "--strict-licenses")
        val_json = json.loads(val_out)
        py_check(val_json["ok"] and val_json["signatureVerified"], f"cli_validate_{label}_baseline_ok")
        exported[label] = tdir

    # ADR-0026 permits Windows only with the native profile. Keep the old Web mismatch case.
    for target, profile, backend, code in (
        ("windows", "release-2d-web-static", None, "empty_target_profile_intersection"),
        ("windows", "release-2d-windows-static", "Vulkan", "unsupported_backend"),
        ("android", "release-2d-mobile", None, "missing_backend"),
        ("android", "release-2d-mobile", "gles3", "unsupported_backend"),
        ("web", "release-2d-web-static", "GLES3", "unsupported_backend"),
        ("ios", "release-2d-mobile", "Vulkan", "unsupported_backend"),
        ("headless", "headless", "Metal", "unsupported_backend"),
    ):
        label = f"cli_neg_{target}_{backend or 'implicit'}"
        bad_dir = out / "neg_profiles" / label
        rc, txt, _ = run(label, sys.executable, "-B", CLI, "export",
                         "--project", sample_proj, "--target", target, "--profile", profile,
                         *(["--backend", backend] if backend else []), "--out", bad_dir, expect_fail=True)
        error = json.loads(txt)
        py_check(rc == 2 and not error.get("ok") and error.get("code") == code and not bad_dir.exists(),
                 label, error.get("code", ""))

    for retired_target in ("minigame_wx", "minigame_tt", "ohos"):
        rc, ret_txt, _ = run(
            f"cli_neg_retired_target_{retired_target}",
            sys.executable, "-B", CLI, "export",
            "--project", sample_proj, "--target", retired_target, "--profile", "release-2d-web-static",
            "--out", out / "neg_retired" / retired_target, expect_fail=True,
        )
        ret_json = json.loads(ret_txt)
        py_check(rc == 2 and not ret_json.get("ok") and ret_json.get("code") == "retired_target_adr0020",
                 f"cli_neg_retired_target_{retired_target}")
    for retired_profile in ("release-2d-minigame-static", "release-2d-minigame-source"):
        rc, ret_txt, _ = run(
            f"cli_neg_retired_profile_{retired_profile}",
            sys.executable, "-B", CLI, "export",
            "--project", sample_proj, "--target", "web", "--profile", retired_profile,
            "--out", out / "neg_retired" / retired_profile, expect_fail=True,
        )
        ret_json = json.loads(ret_txt)
        py_check(rc == 2 and not ret_json.get("ok") and ret_json.get("code") == "retired_profile_adr0020",
                 f"cli_neg_retired_profile_{retired_profile}")

    def clone_pkg(target: str, case_name: str) -> Path:
        dst = out / "neg_cases" / case_name
        if dst.exists():
            shutil.rmtree(dst)
        shutil.copytree(exported[target], dst)
        return dst

    def load_m(pkg_dir: Path) -> dict:
        return json.loads((pkg_dir / "build-manifest.json").read_text(encoding="utf-8"))

    def save_m(pkg_dir: Path, data: dict) -> Path:
        p = pkg_dir / "build-manifest.json"
        p.write_text(json.dumps(data, indent=2, sort_keys=True), encoding="utf-8", newline="\n")
        return p

    # Artifact tampered byte (same size), truncated (1 byte shorter), and deleted
    d = clone_pkg("web", "tamper_artifact_byte")
    m = load_m(d)
    art_rel = m["artifacts"][0]["path"]
    art_file = d / art_rel
    raw = bytearray(art_file.read_bytes())
    raw[0] ^= 0x01
    art_file.write_bytes(bytes(raw))
    _, out_txt, _ = run("neg_tamper_artifact_byte", sys.executable, "-B", CLI, "validate", "--manifest", d / "build-manifest.json", expect_fail=True)
    py_check("Artifact SHA-256 mismatch" in out_txt, "cli_neg_tamper_artifact_byte")

    d2 = clone_pkg("web", "truncate_artifact")
    art_file2 = d2 / art_rel
    art_file2.write_bytes(art_file2.read_bytes()[:-1])
    _, out_txt2, _ = run("neg_truncate_artifact", sys.executable, "-B", CLI, "validate", "--manifest", d2 / "build-manifest.json", expect_fail=True)
    py_check("Artifact size mismatch" in out_txt2 and "Artifact SHA-256 mismatch" in out_txt2, "cli_neg_truncate_artifact")

    d3 = clone_pkg("web", "delete_artifact")
    (d3 / art_rel).unlink()
    _, out_txt3, _ = run("neg_delete_artifact", sys.executable, "-B", CLI, "validate", "--manifest", d3 / "build-manifest.json", expect_fail=True)
    py_check("Missing artifact on disk" in out_txt3, "cli_neg_delete_artifact")

    # Tampered manifest fields post-signing (must fail Ed25519 verification!)
    for field, new_val in (
        ("buildId", "tampered-build-id-0001"),
        ("projectName", "HardenDem0"),
        ("engineABI", "nova-abi-99"),
        ("shellDigest", "00" * 32),
        ("logicContentDigest", "11" * 32),
        ("derivedDigest", "22" * 32),
    ):
        d = clone_pkg("web", f"tamper_field_{field}")
        m = load_m(d)
        m[field] = new_val
        mp = save_m(d, m)
        res = validate_manifest(mp, strict_licenses=True)
        py_check(not res["ok"] and not res["signatureVerified"] and
                 any("Ed25519 manifest signature verification FAILED" in e for e in res["errors"]),
                 f"manifest_tamper_field_{field}")

    # Tampered signatureHex single-bit flips & non-canonical malleable S+L
    for byte_pos in (0, 31, 32, 63):
        d = clone_pkg("web", f"tamper_sig_byte_{byte_pos}")
        m = load_m(d)
        sb = bytearray.fromhex(m["signing"]["signatureHex"])
        sb[byte_pos] ^= 0x80
        m["signing"]["signatureHex"] = sb.hex()
        mp = save_m(d, m)
        res = validate_manifest(mp, strict_licenses=True)
        py_check(not res["ok"] and not res["signatureVerified"] and
                 any("Ed25519 manifest signature verification FAILED" in e for e in res["errors"]),
                 f"manifest_tamper_sig_byte_{byte_pos}")

    d = clone_pkg("web", "malleable_sig_s_plus_l")
    m = load_m(d)
    sb = bytes.fromhex(m["signing"]["signatureHex"])
    s_val = int.from_bytes(sb[32:], "little")
    m["signing"]["signatureHex"] = (sb[:32] + (s_val + ED25519_L).to_bytes(32, "little")).hex()
    mp = save_m(d, m)
    res = validate_manifest(mp, strict_licenses=True)
    py_check(not res["ok"] and not res["signatureVerified"] and
             any("Ed25519 manifest signature verification FAILED" in e for e in res["errors"]),
             "manifest_malleable_sig_s_plus_l")

    # Truncated & malformed signatureHex in manifest
    for hex_len in (2, 64, 126, 130):
        d = clone_pkg("web", f"trunc_sig_hex_{hex_len}")
        m = load_m(d)
        orig = m["signing"]["signatureHex"]
        m["signing"]["signatureHex"] = (orig[:hex_len] if hex_len <= 128 else orig + "00")
        mp = save_m(d, m)
        res = validate_manifest(mp, strict_licenses=True)
        py_check(not res["ok"] and not res["signatureVerified"] and
                 any("Ed25519 manifest signature verification FAILED" in e for e in res["errors"]),
                 f"manifest_trunc_sig_hex_{hex_len}")

    for bad_name, bad_hex in (("odd_len_127", "ab" * 63 + "a"), ("non_hex_zz", "zz" * 64)):
        d = clone_pkg("web", f"malformed_sig_{bad_name}")
        m = load_m(d)
        m["signing"]["signatureHex"] = bad_hex
        mp = save_m(d, m)
        res = validate_manifest(mp, strict_licenses=True)
        py_check(not res["ok"] and not res["signatureVerified"] and
                 any("Invalid hex in signing block" in e for e in res["errors"]),
                 f"manifest_malformed_sig_{bad_name}")

    # Stripped/empty signatureHex -> signatureVerified=False AND release checklist blocks approval!
    d = clone_pkg("web", "stripped_empty_sig")
    m = load_m(d)
    m["signing"]["signatureHex"] = ""
    mp = save_m(d, m)
    res = validate_manifest(mp, strict_licenses=True)
    chk = generate_release_checklist([mp])
    py_check(not res["signatureVerified"] and chk["approvedCount"] == 0 and
             "missing_release_signing" in chk["targets"][0]["blockers"],
             "manifest_stripped_empty_sig_blocked_in_checklist")

    # Wrong key in manifest (pub2, 1-bit flipped pub1, off-curve pub, truncated pub)
    for kname, bad_pub_hex in (
        ("wrong_pub2", pub2.hex()),
        ("flipped_pub1", (bytes([pub1[0] ^ 0x01]) + pub1[1:]).hex()),
        ("off_curve_pub", ("02" + "00" * 31)),
        ("truncated_pub31", pub1[:31].hex()),
    ):
        d = clone_pkg("web", f"wrong_key_{kname}")
        m = load_m(d)
        m["signing"]["publicKeyHex"] = bad_pub_hex
        mp = save_m(d, m)
        res = validate_manifest(mp, strict_licenses=True)
        py_check(not res["ok"] and not res["signatureVerified"] and
                 any("Ed25519 manifest signature verification FAILED" in e for e in res["errors"]),
                 f"manifest_wrong_key_{kname}")

    # ---- 3C. Downgrade, Capability Tampering & Android ABI Negatives ----
    for target, profile, backend in (
        ("ios", "release-2d-mobile", "Metal"), ("web", "release-2d-web-static", "WebGL2"),
        ("android", "release-2d-mobile", "GLES3"), ("android", "release-2d-mobile", "Vulkan"),
        ("windows", "release-2d-windows-static", "D3D12"),
    ):
        try:
            resolve_feature_profile(target, profile, {"featureSwitches": {"enableJit": True}}, backend=backend)
            py_check(False, f"jit_policy_reject_{target}_{backend}")
        except ResolveError as exc:
            py_check(exc.code == "jit_forbidden_by_policy", f"jit_policy_reject_{target}_{backend}", exc.code)

    # iOS manifest tampered with jitAllowed=True
    d = clone_pkg("ios", "tamper_ios_jit")
    m = load_m(d)
    m["capabilityTable"]["jitAllowed"] = True
    mp = save_m(d, m)
    res = validate_manifest(mp)
    py_check(not res["ok"] and any("strictly forbids JIT" in e or
             "TARGET_ERROR: capabilityTable.jitAllowed disagrees with ios/Metal" in e
             for e in res["errors"]), "manifest_ios_jit_rejected")

    # Static profile manifest tampered with dynamicScriptAllowed=True / scriptProfile="source-hosted"
    d = clone_pkg("web", "tamper_static_caps")
    m = load_m(d)
    m["capabilityTable"]["dynamicScriptAllowed"] = True
    m["capabilityTable"]["scriptProfile"] = "source-hosted"
    mp = save_m(d, m)
    res = validate_manifest(mp)
    py_check(not res["ok"] and any("dynamicScriptAllowed disagrees" in e for e in res["errors"]) and
             any("scriptProfile=" in e or "TARGET_ERROR: capabilityTable.scriptProfile disagrees" in e
                 for e in res["errors"]),
             "manifest_static_caps_tamper_rejected")

    # Manifest tampered to claim retired ADR-0020 target/profile must fail validate_manifest
    d = clone_pkg("web", "tamper_retired_target")
    m = load_m(d)
    m["target"] = "minigame_wx"
    m["profile"] = "release-2d-minigame-static"
    mp = save_m(d, m)
    res = validate_manifest(mp)
    py_check(not res["ok"] and any("RETIRED_TARGET_ADR0020" in e for e in res["errors"]) and
             any("RETIRED_PROFILE_ADR0020" in e for e in res["errors"]),
             "manifest_retired_target_and_profile_rejected")

    # Android ABI swap / downgrade / truncated ELF .so (template export emits zero fake .so stubs)
    py_check(not list(exported["android"].rglob("*.so")), "android_template_zero_fake_so")
    py_check(not list(exported["web"].rglob("*.wasm")), "web_template_zero_fake_wasm")
    for abi_case, rel_so, raw_so in (
        ("arm32_in_arm64", "libs/arm64-v8a/libnova_game.so", b"\x7fELF\x01\x01\x01" + b"\x00" * 9 + struct.pack("<HHI", 3, 0x28, 1) + b"\x00" * 40),
        ("x86_in_armv7", "libs/armeabi-v7a/libnova_game.so", b"\x7fELF\x01\x01\x01" + b"\x00" * 9 + struct.pack("<HHI", 3, 0x03, 1) + b"\x00" * 40),
        ("truncated_non_elf", "libs/arm64-v8a/libnova_game.so", b"NOT_AN_ELF"),
    ):
        d = clone_pkg("android", f"android_abi_{abi_case}")
        so_target = d / rel_so
        so_target.parent.mkdir(parents=True, exist_ok=True)
        so_target.write_bytes(raw_so)
        res = validate_manifest(d / "build-manifest.json")
        py_check(not res["ok"] and any("ANDROID_ABI_ERROR" in e for e in res["errors"]), f"android_abi_{abi_case}")

    # Prewarm v2 & CookedBundle tamper negatives + ios/Metal nvshVersion=2 check
    # Exercise the wire sample separately. Never insert a synthetic library into a signed template.
    from test_native_prewarm import LOCK, METAL_PATH, dxil_wire, metal_manifest, metal_wire, windows_stage
    from nova_builder.prewarm import verify_nvsh_v2_bytes
    from nova_builder import prewarm_v2
    ios_pw = metal_manifest()
    fixture_root = out / "wire_fixtures"
    library = fixture_root / METAL_PATH
    library.parent.mkdir(parents=True, exist_ok=True)
    library.write_bytes(metal_wire(ios_pw["stages"]))
    verify_nvsh_v2_bytes(library.read_bytes(), **LOCK)
    prewarm_v2.validate_pso_prewarm_v2(
        prewarm_v2.canonical_json_v2_bytes(ios_pw), package_root=fixture_root,
        expected_target="ios", expected_backend="Metal", expected_build_id="fixture", **LOCK,
    )
    py_check(ios_pw["schemaVersion"] == 2 and ios_pw["stages"] and all(st["nvshVersion"] == 2 for st in ios_pw["stages"]),
             "ios_metal_prewarm_v2_nvsh2")
    dxil = dxil_wire()
    dxbc = prewarm_v2.serialize_nvsh_v1_bytes(4, [windows_stage(dxil)])
    dx_package = prewarm_v2.verify_nvsh_v1_bytes(dxbc, expected_backend=4, expected_payload_format=3)
    py_check(dx_package["bundleBackend"] == 4 and dx_package["entries"][0]["payloadSize"] == len(dxil),
             "windows_d3d12_dxil_nvsh1")
    for target in ("ios", "windows"):
        d = clone_pkg(target, f"tamper_{target}_compiled_without_prewarm")
        m = load_m(d)
        m["delivery"]["compiled"] = True
        res = validate_manifest(save_m(d, m))
        py_check(not res["ok"] and any("PREWARM_ERROR" in e and "missing required v2" in e for e in res["errors"]),
                 f"{target}_compiled_requires_prewarm_v2")
    for label, backend, other, other_backend in (
        ("android", "Vulkan", "android_gles3", "GLES3"),
        ("android_gles3", "GLES3", "web", "WebGL2"),
    ):
        d = clone_pkg(label, f"tamper_{label}_nvsh")
        dst = d / "shaders" / "android" / backend / "builtin_runtime2d.nvsh"
        src = exported[other] / "shaders" / ("web" if other == "web" else "android") / other_backend / dst.name
        dst.write_bytes(src.read_bytes())
        res = validate_manifest(d / "build-manifest.json")
        py_check(not res["ok"] and any("PREWARM_ERROR" in e for e in res["errors"]),
                 f"{label}_reject_{other_backend}_replacement")

    d_pw = clone_pkg("web", "tamper_prewarm_v2")
    pw_web_path = d_pw / "shaders" / "web" / "WebGL2" / "pso_prewarm.json"
    pw_web = json.loads(pw_web_path.read_text(encoding="utf-8"))
    pw_web["schemaVersion"] = 1
    pw_web_path.write_bytes(json.dumps(pw_web, sort_keys=True, separators=(",", ":")).encode("utf-8"))
    res_pw = validate_manifest(d_pw / "build-manifest.json")
    py_check(not res_pw["ok"] and any("PREWARM_ERROR" in e for e in res_pw["errors"]), "prewarm_v2_tamper_rejected")

    d_ck = clone_pkg("web", "tamper_cooked_bundle")
    ck_m = json.loads((d_ck / "content" / "cooked" / "cooked_manifest.json").read_text(encoding="utf-8"))
    ck_blob = d_ck / "content" / "cooked" / "versions" / ck_m["tree"] / f"{ck_m['assets'][0]['guid']}.bin"
    ck_blob.write_bytes(ck_blob.read_bytes() + b"\xff")
    res_ck = validate_manifest(d_ck / "build-manifest.json")
    py_check(not res_ck["ok"] and any("COOKED_BUNDLE_ERROR" in e for e in res_ck["errors"]), "cooked_bundle_tamper_rejected")

    # ---- Stripped Closure Negatives (profiles.py, manifest.py, pipeline.py) ----
    # Stripped components referenced without StripPolicy in release-2d-web-static & headless
    for comp in ("UiDocument", "DebugDrawGizmo", "AiProbeAnchor"):
        try:
            resolve_feature_profile("web", "release-2d-web-static", {
                "scenes": [{"path": "scenes/level_bad.scene", "components": ["Sprite2D", comp]}],
            })
            py_check(False, f"stripped_comp_2d_{comp}")
        except ResolveError as exc:
            py_check(exc.code == "stripped_module_referenced" and "scenes/level_bad.scene" in exc.message and comp in exc.message,
                     f"stripped_comp_2d_{comp}", exc.code)

    for comp in ("Sprite2D", "Camera2D", "UiDocument"):
        try:
            resolve_feature_profile("headless", "headless", {
                "scenes": [{"path": "scenes/headless.scene", "components": [comp]}],
            })
            py_check(False, f"stripped_comp_headless_{comp}")
        except ResolveError as exc:
            py_check(exc.code == "stripped_module_referenced" and comp in exc.message,
                     f"stripped_comp_headless_{comp}", exc.code)

    # Invalid StripPolicy action ("ignore") MUST still fail; valid ("remove"/"replace_placeholder") succeeds
    try:
        resolve_feature_profile("web", "release-2d-web-static", {
            "scenes": [{"path": "scenes/bad_policy.scene", "components": ["DebugDrawGizmo"]}],
            "stripPolicy": {"DebugDrawGizmo": "ignore"},
        })
        py_check(False, "invalid_strip_policy_rejected")
    except ResolveError as exc:
        py_check(exc.code == "stripped_module_referenced", "invalid_strip_policy_rejected", exc.code)

    resolved_ok = resolve_feature_profile("web", "release-2d-web-static", {
        "scenes": [{"path": "scenes/ok_policy.scene", "components": ["DebugDrawGizmo", "AiProbeAnchor"]}],
        "stripPolicy": {"DebugDrawGizmo": "remove", "AiProbeAnchor": "replace_placeholder"},
    })
    py_check(len(resolved_ok["strippedReplacements"]) == 2 and "debug_draw" in resolved_ok["strippedModules"],
             "valid_strip_policy_records_replacements")

    # Contradictory feature switches on release-2d-web-static & headless
    for target, profile, sw in (
        ("web", "release-2d-web-static", "enableDebugDraw"),
        ("web", "release-2d-web-static", "enableAiProbe"),
        ("headless", "headless", "enableRhi"),
        ("headless", "headless", "enableUi"),
    ):
        try:
            resolve_feature_profile(target, profile, {"featureSwitches": {sw: True}})
            py_check(False, f"contradictory_switch_{profile}_{sw}")
        except ResolveError as exc:
            py_check(exc.code == "contradictory_feature_switch", f"contradictory_switch_{profile}_{sw}", exc.code)

    # Extra forbidden / transitive / conflicting / unknown modules & empty target x profile intersections
    for mod in ("rhi_metal", "dascript_jit", "mock_platform_sdk", "validation_layer"):
        try:
            resolve_feature_profile("web", "release-2d-web-static", {"extraModules": [mod]})
            py_check(False, f"extra_forbidden_mod_{mod}")
        except ResolveError as exc:
            py_check(exc.code in ("contradictory_feature_switch", "dev_module_in_release", "transitive_forbidden_module"),
                     f"extra_forbidden_mod_{mod}", exc.code)

    try:
        resolve_feature_profile("macos", "dev-desktop", {"extraModules": ["ui_rmlui_nofreetype"]})
        py_check(False, "pairwise_module_conflict")
    except ResolveError as exc:
        py_check(exc.code == "module_conflict", "pairwise_module_conflict", exc.code)

    for target, profile in (
        ("ios", "release-2d-web-source"),
        ("headless", "release-2d-mobile"),
        ("android", "dev-desktop"),
        ("web", "headless"),
    ):
        try:
            resolve_feature_profile(target, profile, {}, backend="Vulkan" if target == "android" else None)
            py_check(False, f"empty_intersection_{target}_{profile}")
        except ResolveError as exc:
            py_check(exc.code == "empty_target_profile_intersection", f"empty_intersection_{target}_{profile}", exc.code)

    # Dev-tool leakage sweep across ALL DEV_LEAK_TOKENS in release manifest
    for tok in DEV_LEAK_TOKENS:
        d = clone_pkg("web", f"dev_leak_sym_{tok}")
        m = load_m(d)
        m["linkMapSymbols"].append(f"nova::{tok}::LeakedSymbol")
        mp = save_m(d, m)
        res = validate_manifest(mp)
        py_check(not res["ok"] and any("DEV_TOOL_LEAK" in e for e in res["errors"]), f"dev_leak_symbol_{tok}")

    for cap_flag in ("hasDebugDraw", "hasAiProbe", "hasValidationLayer", "hasMockPlatformSdk"):
        d = clone_pkg("web", f"dev_leak_cap_{cap_flag}")
        m = load_m(d)
        m["capabilityTable"][cap_flag] = True
        mp = save_m(d, m)
        res = validate_manifest(mp)
        py_check(not res["ok"] and any("DEV_TOOL_LEAK" in e for e in res["errors"]), f"dev_leak_cap_{cap_flag}")

    # Subpackage stripped-closure negatives (missing bootstrap, bootstrap->palette cycle/implicit dep)
    d = clone_pkg("web", "subpkg_missing_bootstrap")
    m = load_m(d)
    m["subpackages"].pop("bootstrap", None)
    mp = save_m(d, m)
    res = validate_manifest(mp)
    py_check(not res["ok"] and any("missing 'bootstrap'" in e for e in res["errors"]), "subpkg_missing_bootstrap")

    d2 = clone_pkg("web", "subpkg_bootstrap_ext_dep")
    m2 = load_m(d2)
    m2["subpackages"]["bootstrap"]["dependencies"] = ["palette"]
    mp2 = save_m(d2, m2)
    res2 = validate_manifest(mp2)
    py_check(not res2["ok"] and any("implicitly references unloaded subpackages" in e for e in res2["errors"]),
             "subpkg_bootstrap_ext_dep")

    # Mid-stage interruption atomic staging check across 3 stages
    for stage in ("03_freeze_ids", "05_plan_generate", "07_assemble_sign"):
        mid_out = out / "neg_mid_stage" / stage
        if mid_out.exists():
            shutil.rmtree(mid_out)
        run(f"neg_mid_{stage}", sys.executable, "-B", CLI, "export",
            "--project", sample_proj, "--target", "web", "--profile", "release-2d-web-static",
            "--web-script-profile", "nano-aot",
            "--out", mid_out, "--fail-at-stage", stage, expect_fail=True)
        py_check(not mid_out.exists(), f"mid_stage_atomic_no_leak_{stage}")

    # =========================================================================
    # Summary & deterministic report
    # =========================================================================
    cpp_checks = cpp_results["wasm"]["checks"]
    total_checks = cpp_checks + py_checks
    py_fp = py_hash.hexdigest()[:16]
    summary = {
        "status": "PASS",
        "result": "PASS",
        "failures": 0,
        "failed": 0,
        "passed": total_checks,
        "slice": "tests/harden_export/",
        "cppTargets": cpp_results,
        "crossProfileParity": True,
        "pythonCanonicalSha256": expected_canonical_sha,
        "pythonNegativeChecks": py_checks,
        "pythonFingerprint": py_fp,
        "totalChecks": total_checks,
        "totalLeaks": 0,
        "toolchainVersions": {
            "em++": emxx_ver.splitlines()[0],
            "node": node_ver,
        },
    }
    (out / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True), encoding="utf-8", newline="\n")
    print(
        f"PASS tests/harden_export cpp_checks={cpp_checks} py_checks={py_checks} total_checks={total_checks} "
        f"leaks=0 cpp_fp={cpp_results['wasm']['fingerprint']} py_fp={py_fp} "
        f"targets=wasm+wasm_undefined+wasm_address parity=identical",
        flush=True,
    )


if __name__ == "__main__":
    main()
