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
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
MODULE = ROOT / "engine/packaging"
BUILDER = ROOT / "tools/project_builder"
CLI = BUILDER / "nova_build.py"
DEFAULT_OUT = Path(r"C:\AA\.temp\NovaEngine\unit-harden-15")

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
    "__handle_stack_overflow",
    "emscripten_memcpy_big",
    "emscripten_resize_heap",
    "fd_write",
    "fd_close",
    "fd_seek",
}

ED25519_L = 2**252 + 27742317777372353535851937790883648493


def require(cond: bool, detail: str) -> None:
    if not cond:
        raise RuntimeError(detail)


def resolve_toolchain_env(out: Path) -> tuple[dict[str, str], Path | None]:
    tc_root_env = os.environ.get("NOVA_TOOLCHAIN_ROOT")
    tc_roots = []
    if tc_root_env:
        tc_roots.append(Path(tc_root_env))
    default_tc = Path(r"C:\AA\.temp\NovaEngine\TASK-008-03\toolchain")
    if default_tc.is_dir():
        tc_roots.append(default_tc)

    path_parts: list[str] = []
    em_toolchain: Path | None = None

    for candidate in (
        *[r / "emsdk/install/emscripten" for r in tc_roots],
        *[r / "emsdk/install/bin" for r in tc_roots],
        *[r / "emsdk/upstream/emscripten" for r in tc_roots],
        *[r / "emsdk/upstream/bin" for r in tc_roots],
        *tc_roots,
        Path("F:/emsdk/upstream/emscripten"),
        Path("F:/emsdk/upstream/bin"),
    ):
        if candidate.is_dir():
            s = str(candidate)
            if s not in path_parts:
                path_parts.append(s)

    for em_cand in (
        *[r / "emsdk/install/emscripten/cmake/Modules/Platform/Emscripten.cmake" for r in tc_roots],
        *[r / "emsdk/upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake" for r in tc_roots],
        Path("F:/emsdk/upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake"),
    ):
        if em_cand.is_file():
            em_toolchain = em_cand
            break

    existing_path = os.environ.get("PATH", "")
    full_path = os.pathsep.join([*path_parts, existing_path]) if path_parts else existing_path
    env = dict(os.environ, PATH=full_path, TEMP=str(out), TMP=str(out), PYTHONDONTWRITEBYTECODE="1")
    if not env.get("EM_CACHE"):
        em_cache = out / "em_cache"
        em_cache.mkdir(parents=True, exist_ok=True)
        env["EM_CACHE"] = str(em_cache)
    return env, em_toolchain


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
    cfg = {
        "projectName": "HardenProbe",
        "gameId": "com.novaengine.packaging",
        "channel": "web-prod",
        "uiRml": "ui/panel.rml",
        "uiRcss": "ui/panel.rcss",
        "requiredProjectFiles": ["ui/panel.rml", "ui/panel.rcss", "assets/palette.json"],
        "scenes": [{"path": "scenes/main_2d.scene", "components": ["Sprite2D", "Camera2D"]}],
        "stripPolicy": {"Sprite2D": "remove", "Camera2D": "remove"},
        "subpackages": [
            {"name": "palette", "assets": ["assets/palette.json"], "dependencies": ["bootstrap"]},
        ],
        "gpuVendorId": 4318,
        "deviceId": 9999,
        "driverVersion": "560.70.0",
        "requiredShaderVariants": ["sprite_default", "sdf_text_default"],
        "shaderVariants": [
            {"variantKey": "sprite_default", "backend": "Vulkan", "compiled": True, "binaryHash": "11" * 32, "tier": "bootstrap"},
            {"variantKey": "sdf_text_default", "backend": "Vulkan", "compiled": True, "binaryHash": "22" * 32, "tier": "bootstrap"},
            {"variantKey": "sprite_default", "backend": "WebGL2", "compiled": True, "binaryHash": "33" * 32, "tier": "bootstrap"},
            {"variantKey": "sdf_text_default", "backend": "WebGL2", "compiled": True, "binaryHash": "44" * 32, "tier": "bootstrap"},
            {"variantKey": "sprite_default", "backend": "Metal", "compiled": True, "binaryHash": "55" * 32, "tier": "bootstrap"},
            {"variantKey": "sdf_text_default", "backend": "Metal", "compiled": True, "binaryHash": "66" * 32, "tier": "bootstrap"},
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

    env, em_toolchain = resolve_toolchain_env(out)
    full_path = env["PATH"]

    def run(name: str, *args, cwd: Path | None = None, expect_fail: bool = False) -> tuple[int, str, float]:
        cmd = [str(a) for a in args]
        cmd[0] = shutil.which(cmd[0], path=full_path) or cmd[0]
        if cmd[0].lower().endswith((".bat", ".cmd")):
            cmd = ["cmd", "/c", *cmd]
        t0 = time.monotonic()
        res = subprocess.run(
            cmd,
            cwd=str(cwd or out),
            env=env,
            shell=False,
            stdin=subprocess.DEVNULL,
            timeout=240,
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
        r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|numeric_limits|is_[\w]+)\b)|"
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

    for label, sanitizer in targets_spec:
        bdir = out / f"build_{label}"
        if bdir.exists():
            shutil.rmtree(bdir)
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
        )
        run(f"cmake_build_{label}", "cmake", "--build", bdir, "--target", "harden_export_runner", "--parallel", "6")

        # Compile flag audit
        cmds = json.loads((bdir / "compile_commands.json").read_text(encoding="utf-8"))
        req_flags = REQUIRED_FLAGS_SAN if sanitizer else REQUIRED_FLAGS_RELEASE
        own_tus = [c for c in cmds if any(Path(c["file"]).resolve().is_relative_to(d) for d in (HERE, MODULE))]
        require(len(own_tus) == 6, f"expected 6 own TUs in {label}, got {len(own_tus)}")
        for tu in own_tus:
            toks = tu["command"].split()
            require(all(f in toks for f in req_flags), f"missing required compile flags in {label}/{tu['file']}")

        # Symbol & link-map audit
        nm_tool = "llvm-nm" if shutil.which("llvm-nm", path=full_path) else "emnm"
        _, lib_syms_raw, _ = run(f"syms_{label}", nm_tool, "-C", bdir / "packaging" / "libnova_packaging.a")
        lib_syms = extract_symbol_lines(lib_syms_raw)
        require(
            not any(re.search(r"std::(vector|basic_string|map|unordered_map|function|shared_ptr|unique_ptr)<", s) for s in lib_syms),
            f"forbidden STL symbol in {label}/libnova_packaging.a",
        )

        lmap = (bdir / "harden_export_runner.map").read_text(encoding="utf-8", errors="replace")
        require(not FORBIDDEN_LINK_RE.search(lmap), f"forbidden dependency in {label} link map")

        exe = bdir / "harden_export_runner.js"
        if not sanitizer:
            js = "const m=new WebAssembly.Module(require('fs').readFileSync(process.argv[1]));console.log(JSON.stringify(WebAssembly.Module.imports(m)))"
            _, wimp_raw, _ = run(f"imports_{label}", "node", "-e", js, exe.with_suffix(".wasm"))
            wimp = json.loads(wimp_raw)
            require(all(i["name"] in ALLOWED_WASM_IMPORTS for i in wimp), f"{label} unexpected wasm imports: {wimp}")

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
    for target, profile in (
        ("web", "release-2d-web-static"),
        ("android", "release-2d-mobile"),
        ("ios", "release-2d-mobile"),
        ("headless", "headless"),
    ):
        tdir = out / "exports" / target
        stage_log_dir = out / "stage_logs" / target
        _, exp_out, _ = run(
            f"cli_export_{target}",
            sys.executable, "-B", CLI, "export",
            "--project", sample_proj,
            "--target", target,
            "--profile", profile,
            "--out", tdir,
            "--signing-key", key1_file,
            "--stage-logs-dir", stage_log_dir,
        )
        exp_json = json.loads(exp_out)
        py_check(exp_json["ok"] and exp_json["stagesCompleted"] == 9, f"cli_export_{target}_9stages")
        mpath = tdir / "build-manifest.json"
        # .build_stages must never be packaged inside release dir & secret seed must NEVER leak!
        py_check(not (tdir / ".build_stages").exists(), f"cli_export_{target}_no_build_stages_in_release")
        py_check(seed1.hex() not in mpath.read_text(encoding="utf-8"), f"cli_export_{target}_no_secret_in_manifest")
        for lf in stage_log_dir.rglob("*"):
            if lf.is_file():
                py_check(seed1.hex() not in lf.read_text(encoding="utf-8"), f"cli_export_{target}_no_secret_in_{lf.name}")

        _, val_out, _ = run(f"cli_validate_{target}", sys.executable, "-B", CLI, "validate", "--manifest", mpath, "--strict-licenses")
        val_json = json.loads(val_out)
        py_check(val_json["ok"] and val_json["signatureVerified"], f"cli_validate_{target}_baseline_ok")
        exported[target] = tdir

    # ADR-0020: Retired targets and minigame profiles must be rejected explicitly by CLI and profile resolver
    for retired_target in ("windows", "minigame_wx", "minigame_tt"):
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
    for target, profile in (("ios", "release-2d-mobile"), ("web", "release-2d-web-static"), ("android", "release-2d-mobile")):
        try:
            resolve_feature_profile(target, profile, {"featureSwitches": {"enableJit": True}})
            py_check(False, f"jit_policy_reject_{target}")
        except ResolveError as exc:
            py_check(exc.code == "jit_forbidden_by_policy", f"jit_policy_reject_{target}", exc.code)

    # iOS manifest tampered with jitAllowed=True
    d = clone_pkg("ios", "tamper_ios_jit")
    m = load_m(d)
    m["capabilityTable"]["jitAllowed"] = True
    mp = save_m(d, m)
    res = validate_manifest(mp)
    py_check(not res["ok"] and any("strictly forbids JIT" in e for e in res["errors"]), "manifest_ios_jit_rejected")

    # Static profile manifest tampered with dynamicScriptAllowed=True / scriptProfile="source-hosted"
    d = clone_pkg("web", "tamper_static_caps")
    m = load_m(d)
    m["capabilityTable"]["dynamicScriptAllowed"] = True
    m["capabilityTable"]["scriptProfile"] = "source-hosted"
    mp = save_m(d, m)
    res = validate_manifest(mp)
    py_check(not res["ok"] and any("dynamicScriptAllowed disagrees" in e for e in res["errors"]) and
             any("scriptProfile=" in e for e in res["errors"]),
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

    # Android ABI swap / downgrade / truncated ELF .so
    for abi_case, rel_so, raw_so in (
        ("arm32_in_arm64", "libs/arm64-v8a/libnova_game.so", b"\x7fELF\x01\x01\x01" + b"\x00" * 9 + struct.pack("<HHI", 3, 0x28, 1) + b"\x00" * 40),
        ("x86_in_armv7", "libs/armeabi-v7a/libnova_game.so", b"\x7fELF\x01\x01\x01" + b"\x00" * 9 + struct.pack("<HHI", 3, 0x03, 1) + b"\x00" * 40),
        ("truncated_non_elf", "libs/arm64-v8a/libnova_game.so", b"NOT_AN_ELF"),
    ):
        d = clone_pkg("android", f"android_abi_{abi_case}")
        (d / rel_so).write_bytes(raw_so)
        res = validate_manifest(d / "build-manifest.json")
        py_check(not res["ok"] and any("ANDROID_ABI_ERROR" in e for e in res["errors"]), f"android_abi_{abi_case}")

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
            resolve_feature_profile(target, profile, {})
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
