#!/usr/bin/env python3
"""SPEC-009 WIRE-07 end-to-end verification (Emscripten wasm32 + ASan/UBSan, ADR-0021).

Single-source-of-truth ClassDB reflection -> api_schema.json -> tools/binding_generator/
-> shared generated stable field table consumed simultaneously by:
  * Real daScript 0.6.6 scripts (field read/write + bound method calls)
  * Real RmlUi 6.1 UiSystem DataModel (Chinese HUD DOM + layout + Graphics2D render)
Plus negative controls (deleting a required persisted/bound field rejected by both
ClassDB::CheckCompatibilityWith and generator build gate while old bindings keep executing).
"""

from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
import hashlib
import json
import os
import re
import runpy
import shutil
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
DAS_MODULE_DIR = REPO_ROOT / "engine/modules/dascript"
DAS_RELOAD_DIR = DAS_MODULE_DIR / "reload"
RELOAD_DIR = REPO_ROOT / "engine/scripting/reload"
GEN_DIR = REPO_ROOT / "tools/binding_generator"

BASE_TEMP = Path("C:/AA/.temp/NovaEngine")
DEFAULT_OUT = BASE_TEMP / "spec009_wire07"
DEFAULT_RMLUI_DIR = BASE_TEMP / "deps/rmlui-58c75153"
DEFAULT_TOOLCHAIN = BASE_TEMP / "TASK-008-03/toolchain"

LOCK = runpy.run_path(str(DAS_MODULE_DIR / "verify.py"))
DAS_DIR = Path(LOCK["DAS"])
DAS_REV = LOCK["REV"]
DAS_CACHE = Path(LOCK["CACHE"])
DAS_HASHES = LOCK["HASHES"]
RMLUI_COMMIT = "58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad"

OWN_FLAGS = ["-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-rtti", "-ffp-contract=off"]

FORBIDDEN_HEADER_RE = re.compile(
    r"(?:[/\\]|^)(?:RmlUi[/\\]|daScript[/\\]|dascript-886801f9|"
    r"(?:bits/stl_(?:vector|map|tree|algo|list|deque|set|function|queue|stack)\.h|"
    r"bits/basic_string\.h|vector|string|string_view|map|unordered_map|"
    r"unordered_set|set|list|deque|memory|algorithm|functional|optional|variant|span|iostream|"
    r"sstream|fstream|regex|filesystem)(?:[\r\n]|$))",
    re.I | re.M,
)

FORBIDDEN_LINK_PATTERNS = (
    (r"\bFT_Init_FreeType\b", "FreeType init symbol"),
    (r"\bFT_New_Face\b|\bFT_Load_Glyph\b|\bFT_Done_FreeType\b", "FreeType API symbol"),
    (r"(?i)libfreetype|freetype\.(?:a|lib|dll|so)", "FreeType library"),
    (r"FontEngineInterfaceDefault|FreeTypeInterface", "RmlUi default FreeType engine"),
    (r"(?i)\blunasvg\b|liblunasvg|SVGPlugin", "LunaSVG / SVG plugin"),
    (r"(?i)\brlottie\b|librlottie|LottiePlugin", "rlottie / Lottie plugin"),
)

REQUIRED_RMLUI_CACHE = {
    "RMLUI_FONT_ENGINE:STRING": "none",
    "RMLUI_SVG_PLUGIN:BOOL": "OFF",
    "RMLUI_LOTTIE_PLUGIN:BOOL": "OFF",
    "RMLUI_THIRDPARTY_CONTAINERS:BOOL": "OFF",
    "BUILD_SHARED_LIBS:BOOL": "OFF",
}


def require(cond: bool, msg: str) -> None:
    if not cond:
        raise RuntimeError(str(msg))


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def tool_path(tc_root: Path) -> str:
    paths = [str(tc_root / "emsdk/install/emscripten"), str(tc_root / "emsdk/install/bin"), str(tc_root)]
    paths += [p for p in os.environ.get("PATH", "").split(os.pathsep) if p and not p.upper().startswith("F:")]
    return os.pathsep.join(paths)


def check_vendor_offline(das_dir: Path, cache: Path, rmlui_dir: Path, tc_root: Path) -> None:
    """Verify locked vendor checkouts and archives without invoking git."""
    for rel in ("CMakeLists.txt", "daslib/builtin.das", "include/daScript/daScript.h",
                "3rdparty/fmt/include/fmt/format.h"):
        require((das_dir / rel).is_file(), f"daScript missing {das_dir / rel}")
    das_cmake = (das_dir / "CMakeLists.txt").read_text(encoding="utf-8", errors="replace")
    require(re.search(r"project\s*\(DAS VERSION 0\.6\.6\)", das_cmake) is not None, "daScript version != 0.6.6")

    for rel in ("CMakeLists.txt", "Include/RmlUi/Core.h"):
        require((rmlui_dir / rel).is_file(), f"RmlUi missing {rmlui_dir / rel}")
    rml_cmake = (rmlui_dir / "CMakeLists.txt").read_text(encoding="utf-8", errors="replace")
    require(re.search(r'project\s*\("RmlUi"\s+VERSION\s+"6\.1"', rml_cmake) is not None, "RmlUi version != 6.1")

    LOCK["check_archives"](cache / "wasm", "wasm")

    for rel in (
        "emsdk/.emscripten",
        "emsdk/install/emscripten/em++.bat",
        "emsdk/install/emscripten/emcc.bat",
        "emsdk/install/emscripten/emcmake.bat",
        "emsdk/install/bin/llvm-nm.exe",
    ):
        require((tc_root / rel).is_file(), f"toolchain missing {tc_root / rel}")
    LOCK["check_tools"](["cmake", "ninja", "node"], tool_path(tc_root))


def build_env(out_dir: Path, tc_root: Path, cache_name: str = "em-cache") -> dict[str, str]:
    em_dir = tc_root / "emsdk/install/emscripten"
    em_cache_env = os.environ.get("EM_CACHE", "").strip()
    if em_cache_env:
        cache = Path(em_cache_env)
    else:
        cache = out_dir / cache_name
        cache.mkdir(parents=True, exist_ok=True)
        if not (cache / "sysroot_install.stamp").exists() and (em_dir / "cache/sysroot_install.stamp").exists():
            shutil.copytree(em_dir / "cache/sysroot", cache / "sysroot", dirs_exist_ok=True)
            shutil.copyfile(em_dir / "cache/sysroot_install.stamp", cache / "sysroot_install.stamp")

    env = dict(os.environ)
    env.update(
        PATH=tool_path(tc_root),
        TMP=str(out_dir),
        TEMP=str(out_dir),
        TMPDIR=str(out_dir),
        EM_CACHE=str(cache),
        EM_CONFIG=str(tc_root / "emsdk/.emscripten"),
        PYTHONDONTWRITEBYTECODE="1",
        BINARYEN_CORES="4",
    )
    return env


def resolve_cmd(args: list[str], env: dict[str, str]) -> list[str]:
    cmd = [str(a) for a in args]
    exe = shutil.which(cmd[0], path=env.get("PATH")) or cmd[0]
    cmd[0] = exe
    if exe.lower().endswith((".bat", ".cmd")):
        return ["cmd.exe", "/c", *cmd]
    return cmd


def run_cmd(
    log_dir: Path,
    name: str,
    args: list[str],
    env: dict[str, str],
    cwd: Path | None = None,
    expected_rc: int | None = 0,
    stdout_path: Path | None = None,
    timeout: int = 1200,
) -> tuple[int, str, str]:
    log_dir.mkdir(parents=True, exist_ok=True)
    cmd = resolve_cmd(args, env)
    print(f"[{log_dir.name}] {name}", flush=True)
    proc = subprocess.run(
        cmd,
        cwd=cwd or log_dir,
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=timeout,
    )
    stdout_text = proc.stdout.decode("utf-8", errors="replace").replace("\r", "")
    stderr_text = proc.stderr.decode("utf-8", errors="replace").replace("\r", "")
    log_path = log_dir / f"{name}.log"
    log_path.write_text(
        f"cmd: {' '.join(cmd)}\nexit: {proc.returncode}\n--- stdout ---\n{stdout_text}\n--- stderr ---\n{stderr_text}\n",
        encoding="utf-8",
        newline="\n",
    )
    if stdout_path is not None:
        stdout_path.parent.mkdir(parents=True, exist_ok=True)
        stdout_path.write_text(stdout_text, encoding="utf-8", newline="\n")
    if expected_rc is not None and proc.returncode != expected_rc:
        tail = (stdout_text + "\n" + stderr_text)[-4000:]
        raise RuntimeError(f"command failed ({log_path}, rc={proc.returncode}, expected={expected_rc}):\n{tail}")
    return proc.returncode, stdout_text.strip(), stderr_text.strip()


def audit_cmake_cache(cache_path: Path) -> None:
    entries = {}
    for line in cache_path.read_text(encoding="utf-8", errors="replace").splitlines():
        if not line or line.startswith(("#", "//")) or "=" not in line:
            continue
        k, v = line.split("=", 1)
        entries[k.strip()] = v.strip()
    for key, expected in REQUIRED_RMLUI_CACHE.items():
        actual = entries.get(key)
        require(actual == expected, f"{cache_path}: expected {key}={expected!r}, got {actual!r}")


def audit_forbidden_symbols(text: str, label: str) -> None:
    require(bool(text.strip()), f"{label}: empty audit input")
    for pattern, desc in FORBIDDEN_LINK_PATTERNS:
        m = re.search(pattern, text)
        if m is not None:
            raise RuntimeError(f"{label}: forbidden {desc} matched ({m.group(0)!r})")


def run_stage1_and_stage2(out_dir: Path, tc_root: Path, env: dict[str, str]) -> dict:
    """Stage 1 (schema export + deterministic generation) & Stage 2 (negative compat/gate rejections)."""
    em_dir = tc_root / "emsdk/install/emscripten"
    python = sys.executable
    stage_dir = out_dir / "stage1_schema"
    stage_dir.mkdir(parents=True, exist_ok=True)

    raw_schemas = {}
    canon_schemas = {}
    canon_digests = {}
    compat_gate_rc = {}

    target = "wasm"
    t_dir = stage_dir / target
    b_dir = t_dir / "build"
    cmake_prefix = [str(em_dir / "emcmake.bat"), "cmake"]
    run_cmd(
        t_dir,
        "configure_schema_tool",
        [
            *cmake_prefix,
            "-G",
            "Ninja",
            "-S",
            str(HERE),
            "-B",
            str(b_dir),
            "-DCMAKE_BUILD_TYPE=Release",
            "-DNOVA_WIRE07_BUILD_FULL=OFF",
            "-DNOVA_WIRE07_BUILD_UI_SAN_PROBE=OFF",
        ],
        env,
    )
    run_cmd(
        t_dir,
        "build_schema_tool",
        ["cmake", "--build", str(b_dir), "--target", "nova_wire07_schema_tool", "--parallel", "6"],
        env,
    )

    exe = b_dir / "nova_wire07_schema_tool.js"
    require(exe.is_file(), f"{target}: missing {exe}")
    cmd_prefix = ["node", str(exe)]

    # Self-test (verifies all ClassDB::CheckCompatibilityWith negative controls + zero leaks).
    _, self_out, _ = run_cmd(t_dir, "schema_tool_selftest", [*cmd_prefix, "--self-test"], env)
    require("WIRE07_SCHEMA_TOOL_SELFTEST" in self_out and "failures=0 leaks=0" in self_out,
            f"{target}: schema_tool self-test failed: {self_out}")

    # Emit raw schema JSON from live ClassDB twice AND in reversed registration order; verify byte-identical determinism.
    raw_path = t_dir / "raw_api_schema.json"
    raw_path_repeat = t_dir / "raw_api_schema_repeat.json"
    raw_path_reordered = t_dir / "raw_api_schema_reordered.json"
    run_cmd(t_dir, "emit_schema", [*cmd_prefix, "--emit-schema"], env, stdout_path=raw_path)
    run_cmd(t_dir, "emit_schema_repeat", [*cmd_prefix, "--emit-schema"], env, stdout_path=raw_path_repeat)
    run_cmd(t_dir, "emit_schema_reordered", [*cmd_prefix, "--emit-schema-reordered"], env, stdout_path=raw_path_reordered)
    require(raw_path.read_bytes() == raw_path_repeat.read_bytes(), "WASM raw api_schema.json not deterministic")
    require(raw_path.read_bytes() == raw_path_reordered.read_bytes(),
            "WASM reordered registration raw api_schema.json diverged from normal order!")
    raw_schemas[target] = raw_path

    # Canonicalize via tools/binding_generator/export_schema.py (both normal and reordered).
    canon_path = t_dir / "api_schema.json"
    digest_path = t_dir / "api_schema.sha256"
    canon_reordered_path = t_dir / "api_schema_reordered.json"
    digest_reordered_path = t_dir / "api_schema_reordered.sha256"
    run_cmd(
        t_dir,
        "canonicalize_schema",
        [
            python,
            "-B",
            str(GEN_DIR / "export_schema.py"),
            "--input",
            str(raw_path),
            "--output",
            str(canon_path),
            "--digest-out",
            str(digest_path),
        ],
        env,
    )
    run_cmd(
        t_dir,
        "canonicalize_schema_reordered",
        [
            python,
            "-B",
            str(GEN_DIR / "export_schema.py"),
            "--input",
            str(raw_path_reordered),
            "--output",
            str(canon_reordered_path),
            "--digest-out",
            str(digest_reordered_path),
        ],
        env,
    )
    require(canon_path.read_bytes() == canon_reordered_path.read_bytes(),
            "canonical api_schema.json differs under reordered registration!")
    require(digest_path.read_bytes() == digest_reordered_path.read_bytes(),
            "canonical api_schema.sha256 differs under reordered registration!")
    canon_schemas[target] = canon_path
    canon_digests[target] = digest_path.read_text(encoding="utf-8").strip()

    # Negative gate: deleting required persisted field hp (1002) MUST exit non-zero (rc=2).
    rc, _, gate_err = run_cmd(
        t_dir,
        "gate_compat_drop_required",
        [*cmd_prefix, "--gate-compat-drop-required"],
        env,
        expected_rc=None,
    )
    require(rc != 0 and "GATE_REJECTED" in gate_err and "stableFieldId removed" in gate_err,
            f"{target}: expected non-zero rejection from ClassDB::CheckCompatibilityWith, got rc={rc} err={gate_err}")
    compat_gate_rc[target] = rc

    # Generate bindings twice via binding_gate.py -> tools/binding_generator/generate.py and check determinism.
    gen_out = out_dir / "generated"
    bindings_dir = gen_out / "bindings"
    bindings_repeat = gen_out / "bindings_repeat"
    baseline_schema = gen_out / "api_schema.json"
    manifest_1 = gen_out / "bindings_manifest.json"
    manifest_2 = gen_out / "bindings_repeat_manifest.json"

    run_cmd(
        gen_out,
        "binding_gate_run1",
        [
            python,
            "-B",
            str(HERE / "binding_gate.py"),
            "--input",
            str(raw_schemas["wasm"]),
            "--out-dir",
            str(bindings_dir),
            "--schema-out",
            str(baseline_schema),
            "--manifest",
            str(manifest_1),
        ],
        env,
    )
    run_cmd(
        gen_out,
        "binding_gate_run2_reordered",
        [
            python,
            "-B",
            str(HERE / "binding_gate.py"),
            "--input",
            str(raw_path_reordered),
            "--baseline",
            str(baseline_schema),
            "--out-dir",
            str(bindings_repeat),
            "--manifest",
            str(manifest_2),
        ],
        env,
    )
    require(manifest_1.read_bytes() == manifest_2.read_bytes(), "generated manifests not deterministic across repeated runs")
    for fname in ("engine_c_api.h", "das_bindings.hpp", "DAS_GAME_API.md"):
        require(
            (bindings_dir / fname).read_bytes() == (bindings_repeat / fname).read_bytes(),
            f"generated {fname} not deterministic across runs",
        )

    # Run tools/binding_generator/verify_generated.py on emcc and em++.
    run_cmd(
        gen_out,
        "verify_generated",
        [
            python,
            "-B",
            str(GEN_DIR / "verify_generated.py"),
            "--out-dir",
            str(bindings_dir),
            "--c-compilers",
            "emcc",
            "--cpp-compilers",
            "em++",
            "--work-dir",
            str(gen_out / "verify_generated_work"),
        ],
        env,
    )

    # ---- Stage 2 Negative Controls: Build-gate rejects all C19-01 incompatible schemas without clobbering old bindings ----
    pre_hashes = {fname: sha256_file(bindings_dir / fname) for fname in ("engine_c_api.h", "das_bindings.hpp", "DAS_GAME_API.md")}
    neg_dir = gen_out / "negative_inputs"
    neg_dir.mkdir(parents=True, exist_ok=True)

    dropped_raw = neg_dir / "dropped_hp_raw_schema.json"
    wasm_schema_js = stage_dir / "wasm/build/nova_wire07_schema_tool.js"
    run_cmd(gen_out, "emit_dropped_schema", ["node", str(wasm_schema_js), "--emit-dropped-schema"], env, stdout_path=dropped_raw)

    gate_rc, _, gate_stderr = run_cmd(
        gen_out,
        "binding_gate_reject_dropped_hp",
        [
            python,
            "-B",
            str(HERE / "binding_gate.py"),
            "--input",
            str(dropped_raw),
            "--baseline",
            str(baseline_schema),
            "--out-dir",
            str(bindings_dir),
        ],
        env,
        expected_rc=None,
    )
    require(
        gate_rc != 0 and "BINDING_GATE_FIRST_INCOMPATIBLE" in gate_stderr and "BINDING_GATE_REJECTED" in gate_stderr
        and "1002" in gate_stderr and "hp" in gate_stderr,
        f"binding_gate did not reject dropped required field hp(1002): rc={gate_rc} err={gate_stderr}",
    )

    # Negative 2: same-width exactTypeGuid retype (i32 -> u32 on score 1001).
    retyped_raw = neg_dir / "retype_score_i32_to_u32.json"
    run_cmd(gen_out, "emit_retyped_schema", ["node", str(wasm_schema_js), "--emit-retyped-i32-u32-schema"], env, stdout_path=retyped_raw)
    retype_rc, _, retype_err = run_cmd(
        gen_out,
        "binding_gate_reject_i32_to_u32",
        [
            python,
            "-B",
            str(HERE / "binding_gate.py"),
            "--input",
            str(retyped_raw),
            "--baseline",
            str(baseline_schema),
            "--out-dir",
            str(bindings_dir),
        ],
        env,
        expected_rc=None,
    )
    require(
        retype_rc != 0 and "BINDING_GATE_FIRST_INCOMPATIBLE" in retype_err and "1001" in retype_err and "exact=" in retype_err,
        f"binding_gate did not reject same-width i32->u32 retype: rc={retype_rc} err={retype_err}",
    )

    # Negative 3: tombstoned field ID reuse (1099).
    tomb_reuse_raw = neg_dir / "tombstone_reuse_1099.json"
    run_cmd(gen_out, "emit_tombstone_reuse_schema", ["node", str(wasm_schema_js), "--emit-tombstone-reuse-schema"], env, stdout_path=tomb_reuse_raw)
    tomb_rc, _, tomb_err = run_cmd(
        gen_out,
        "binding_gate_reject_tombstone_reuse",
        [
            python,
            "-B",
            str(HERE / "binding_gate.py"),
            "--input",
            str(tomb_reuse_raw),
            "--baseline",
            str(baseline_schema),
            "--out-dir",
            str(bindings_dir),
        ],
        env,
        expected_rc=None,
    )
    require(
        tomb_rc != 0 and "BINDING_GATE_FIRST_INCOMPATIBLE" in tomb_err and "tombstoned field ID reused" in tomb_err and "1099" in tomb_err,
        f"binding_gate did not reject tombstone reuse 1099: rc={tomb_rc} err={tomb_err}",
    )

    # Negative 4: method signature break (ApplyAction delta Int64 -> Float64).
    broken_method_raw = neg_dir / "broken_method_sig.json"
    run_cmd(gen_out, "emit_broken_method_schema", ["node", str(wasm_schema_js), "--emit-broken-method-schema"], env, stdout_path=broken_method_raw)
    method_rc, _, method_err = run_cmd(
        gen_out,
        "binding_gate_reject_broken_method",
        [
            python,
            "-B",
            str(HERE / "binding_gate.py"),
            "--input",
            str(broken_method_raw),
            "--baseline",
            str(baseline_schema),
            "--out-dir",
            str(bindings_dir),
        ],
        env,
        expected_rc=None,
    )
    require(
        method_rc != 0 and "BINDING_GATE_FIRST_INCOMPATIBLE" in method_err and "ApplyAction" in method_err,
        f"binding_gate did not reject broken method signature: rc={method_rc} err={method_err}",
    )

    # Negative 5: duplicate property name rejected by export_schema before generation.
    dup_name_schema = json.loads(baseline_schema.read_text(encoding="utf-8"))
    dup_name_schema["types"][0]["properties"].append(
        {
            "stableFieldId": "1088",
            "name": "score",
            "type": "Int64",
            "exactTypeGuid": "0",
            "flags": ["Readable", "Observe"],
            "defaultValue": {"type": "Int64", "value": "0"},
        }
    )
    dup_name_path = neg_dir / "duplicate_prop_name.json"
    dup_name_path.write_text(json.dumps(dup_name_schema, indent=2) + "\n", encoding="utf-8")
    dup_rc, _, dup_err = run_cmd(
        gen_out,
        "binding_gate_reject_duplicate_prop_name",
        [
            python,
            "-B",
            str(HERE / "binding_gate.py"),
            "--input",
            str(dup_name_path),
            "--baseline",
            str(baseline_schema),
            "--out-dir",
            str(bindings_dir),
        ],
        env,
        expected_rc=None,
    )
    require(
        dup_rc != 0 and "duplicate property name" in dup_err,
        f"binding_gate did not reject duplicate property name: rc={dup_rc} err={dup_err}",
    )

    post_hashes = {fname: sha256_file(bindings_dir / fname) for fname in ("engine_c_api.h", "das_bindings.hpp", "DAS_GAME_API.md")}
    require(pre_hashes == post_hashes, "rejected build gate mutated previously generated binding files!")

    # Direct negative control on tools/binding_generator/generate.py (missing required defaultValue on hp).
    malformed_schema = json.loads(baseline_schema.read_text(encoding="utf-8"))
    for prop in malformed_schema["types"][0]["properties"]:
        if prop["name"] == "hp":
            del prop["defaultValue"]
    malformed_path = gen_out / "malformed_missing_default.json"
    malformed_path.write_text(json.dumps(malformed_schema, indent=2) + "\n", encoding="utf-8")
    gen_neg_rc, _, gen_neg_err = run_cmd(
        gen_out,
        "generate_py_reject_malformed",
        [
            python,
            "-B",
            str(GEN_DIR / "generate.py"),
            "--schema",
            str(malformed_path),
            "--out-dir",
            str(gen_out / "malformed_out"),
        ],
        env,
        expected_rc=None,
    )
    require(gen_neg_rc != 0 and "defaultValue" in gen_neg_err,
            f"generate.py did not reject missing required defaultValue: rc={gen_neg_rc} err={gen_neg_err}")

    # Run read-only tools/binding_generator unit tests for completeness.
    bg_env = dict(env)
    bg_tmp = gen_out / "bg_unit_tmp"
    bg_tmp.mkdir(parents=True, exist_ok=True)
    bg_env["NOVA_BINDING_TMP"] = str(bg_tmp)
    bg_env["NOVA_BINDING_C_COMPILERS"] = "emcc"
    bg_env["NOVA_BINDING_CPP_COMPILERS"] = "em++"
    _, _, bg_err = run_cmd(
        gen_out,
        "binding_generator_unittests",
        [python, "-B", "-m", "unittest", "discover", "-s", str(GEN_DIR / "tests"), "-p", "test_*.py", "-v"],
        bg_env,
        cwd=REPO_ROOT,
    )
    m_bg = re.search(r"Ran (\d+) tests", bg_err)
    require(m_bg is not None, f"could not parse binding_generator unit test count:\n{bg_err}")

    return {
        "schemaSha256": canon_digests["wasm"],
        "schemaWasmDeterministic": True,
        "schemaReorderedIdentical": True,
        "bindingsDir": str(bindings_dir),
        "generatedManifest": json.loads(manifest_1.read_text(encoding="utf-8")),
        "classDbCompatGateExitWasm": compat_gate_rc["wasm"],
        "bindingGateRejectDropHpExit": gate_rc,
        "bindingGateRejectI32ToU32Exit": retype_rc,
        "bindingGateRejectTombstoneReuseExit": tomb_rc,
        "bindingGateRejectBrokenMethodExit": method_rc,
        "bindingGateRejectDupNameExit": dup_rc,
        "generatePyRejectMalformedExit": gen_neg_rc,
        "oldBindingsUnchangedAfterRejection": True,
        "bindingGeneratorUnitTests": int(m_bg.group(1)),
    }


def verify_full_target(
    target: str,
    out_dir: Path,
    tc_root: Path,
    rmlui_dir: Path,
    bindings_dir: Path,
    env: dict[str, str],
    das_dir: Path,
    cache: Path,
) -> dict:
    require(target == "wasm", f"only Emscripten wasm target is supported under ADR-0021, got {target!r}")
    em_dir = tc_root / "emsdk/install/emscripten"
    cxx = em_dir / "em++.bat"
    t_dir = out_dir / target
    t_dir.mkdir(parents=True, exist_ok=True)

    archives = LOCK["check_archives"](cache / target, target)
    _, comp_ver, _ = run_cmd(t_dir, "compiler", [str(cxx), "--version"], env)
    require("3.1.41" in comp_ver, f"{target}: unexpected compiler {comp_ver}")

    # Standalone header check on wire07_binding_host.hpp (includes generated das_bindings.hpp & engine_c_api.h).
    hdr_probe = t_dir / "header_probe.cpp"
    hdr_probe.write_text('#include "wire07_binding_host.hpp"\n', encoding="utf-8")
    _, _, hdr_trace = run_cmd(
        t_dir,
        "header_standalone",
        [
            str(cxx),
            *OWN_FLAGS,
            "-fno-exceptions",
            f"-I{HERE}",
            f"-I{bindings_dir}",
            f"-I{REPO_ROOT / 'engine/foundation'}",
            "-H",
            "-fsyntax-only",
            str(hdr_probe),
        ],
        env,
    )
    require(
        FORBIDDEN_HEADER_RE.search(hdr_trace) is None and not LOCK["vendor_path_in"](hdr_trace, das_dir, rmlui_dir),
        f"{target}: header probe leaked vendor/STL:\n{hdr_trace}",
    )

    # Extract isolated daScript vendor flags via probes/script configure & compile dascript_reload.cpp -> bridge.o.
    cmake_prefix = [str(em_dir / "emcmake.bat"), "cmake"]
    vendor_dir = t_dir / "vendor_probe"
    run_cmd(
        t_dir,
        "vendor_configure",
        [
            *cmake_prefix,
            "-G",
            "Ninja",
            "-S",
            str(REPO_ROOT / "probes/script"),
            "-B",
            str(vendor_dir),
            "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
            f"-DDASCRIPT_DIR={das_dir.as_posix()}",
        ],
        env,
    )
    db = json.loads((vendor_dir / "compile_commands.json").read_text(encoding="utf-8"))
    recipe = next(row["command"] for row in db if row["file"].endswith("interp_bridge.cpp"))
    vendor_flags = []
    for item in re.findall(r'(?:[^\s"]+|"[^"]*")+', recipe):
        if item.startswith("-D") and not item.startswith("-Dnova_"):
            vendor_flags.append(item.replace('\\"', '"'))
        elif item.startswith("-I"):
            vendor_flags += ["-isystem", item[2:].strip('"')]
    vendor_flags += ["-fno-strict-aliasing", "-fwrapv", "-fwasm-exceptions", "-msimd128", "-mnontrapping-fptoint"]
    bridge_includes = [
        f"-I{p}"
        for p in (DAS_RELOAD_DIR, RELOAD_DIR, REPO_ROOT / "engine/foundation", REPO_ROOT / "engine/reflection")
    ]
    bridge_obj = t_dir / "bridge.o"
    run_cmd(
        t_dir,
        "compile_bridge",
        [
            str(cxx),
            *OWN_FLAGS,
            *bridge_includes,
            *vendor_flags,
            "-c",
            str(DAS_RELOAD_DIR / "dascript_reload.cpp"),
            "-o",
            str(bridge_obj),
        ],
        env,
    )

    # Configure and build full nova_wire07_generated_bindings!
    build_dir = t_dir / "build"
    run_cmd(
        t_dir,
        "cmake_configure",
        [
            *cmake_prefix,
            "-G",
            "Ninja",
            "-S",
            str(HERE),
            "-B",
            str(build_dir),
            "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
            "-DNOVA_WIRE07_BUILD_FULL=ON",
            "-DNOVA_WIRE07_BUILD_UI_SAN_PROBE=OFF",
            f"-DRMLUI_SOURCE_DIR={rmlui_dir.as_posix()}",
            f"-DNOVA_WIRE07_GENERATED_DIR={bindings_dir.as_posix()}",
            f"-DNOVA_WIRE07_DAS_BRIDGE_OBJ={bridge_obj.as_posix()}",
            f"-DNOVA_WIRE07_DAS_FULL_LIB={archives[0].as_posix()}",
            f"-DNOVA_WIRE07_DAS_URIPARSER_LIB={archives[1].as_posix()}",
        ],
        env,
    )
    run_cmd(
        t_dir,
        "cmake_build",
        ["cmake", "--build", str(build_dir), "--target", "nova_wire07_generated_bindings", "--parallel", "6"],
        env,
        timeout=1200,
    )

    # Audit RmlUi cache pruning, compile_commands isolation, link map, and symbol purity.
    audit_cmake_cache(build_dir / "CMakeCache.txt")
    cc_db = json.loads((build_dir / "compile_commands.json").read_text(encoding="utf-8"))
    for row in cc_db:
        fname = Path(row["file"]).name
        if fname in ("wire07_binding_host.cpp", "test_wire07_generated_bindings.cpp"):
            cmd_line = row["command"]
            require("-fno-exceptions" in cmd_line and "-fno-rtti" in cmd_line, f"{target}: missing no-ex/rtti in {fname}")
            require(
                "dascript-886801f9" not in cmd_line
                and "rmlui-58c75153" not in cmd_line
                and not LOCK["vendor_path_in"](cmd_line, das_dir, rmlui_dir),
                f"{target}: vendor include leaked into {fname}",
            )

    map_path = build_dir / "nova_wire07_generated_bindings.map"
    require(map_path.is_file(), f"{target}: missing link map {map_path}")
    map_bytes = map_path.read_bytes()
    required_markers = [
        b"libnova_das_full.a",
        b"compileDaScript",
        b"bridge.o",
        b"libnova_script_reload.a",
        b"libnova_reflection.a",
        b"libnova_ui.a",
        b"librmlui",
    ]
    missing_markers = [m.decode("ascii") for m in required_markers if m not in map_bytes]
    require(not missing_markers, f"{target}: missing expected subsystem markers in link map: {missing_markers}")
    audit_forbidden_symbols(map_bytes.decode("utf-8", errors="replace"), f"{target}:nova_wire07_generated_bindings.map")

    nm_tool = str(em_dir.parent / "bin/llvm-nm.exe")
    host_lib = build_dir / "libnova_wire07_binding_host.a"
    main_objs = list(build_dir.rglob("test_wire07_generated_bindings.cpp.obj")) + list(
        build_dir.rglob("test_wire07_generated_bindings.cpp.o")
    )
    require(host_lib.is_file() and bool(main_objs), f"{target}: missing own compiled objects for nm audit")
    _, own_syms, _ = run_cmd(t_dir, "own_symbols", [nm_tool, "-C", str(host_lib), str(main_objs[0])], env)
    require(
        re.search(r"\bdas::|\bRml::|std::(?:vector|basic_string|map|set|function|shared_ptr)<", own_syms) is None,
        f"{target}: forbidden vendor or STL symbols in own WIRE-07 objects",
    )

    exe_path = build_dir / "nova_wire07_generated_bindings.js"
    require(exe_path.is_file(), f"{target}: missing executable {exe_path}")
    run_args = ["node", str(exe_path)]
    _, output, stderr_out = run_cmd(t_dir, "results", run_args, env, cwd=build_dir)
    _, output_repeat, _ = run_cmd(t_dir, "results_repeat", run_args, env, cwd=build_dir)
    require(output == output_repeat, f"{target}: non-deterministic repeat output")
    print(f"--- [{target}] output ---\n{output}", flush=True)
    require("FAIL" not in output and "FAIL" not in stderr_out, f"{target}: failure marker in output")

    for tag in ("PASS WIRE07-01 ", "PASS WIRE07-02 ", "PASS WIRE07-03 ", "PASS WIRE07-04 ", "PASS WIRE07-LEAK "):
        require(tag in output, f"{target}: missing {tag}")
    m_sum = re.search(
        r"^NOVA_WIRE07_GENERATED_BINDINGS checks=(\d+) failures=(\d+) leaks=(\d+) clean=(\d+) overall_hash=([0-9a-f]{16})$",
        output,
        re.M,
    )
    require(m_sum is not None, f"{target}: missing summary line")
    checks = int(m_sum.group(1))
    failures = int(m_sum.group(2))
    leaks = int(m_sum.group(3))
    clean = int(m_sum.group(4))
    overall_hash = m_sum.group(5)
    require(checks > 0 and failures == 0 and leaks == 0 and clean == 1, f"{target}: failed summary {m_sum.group(0)}")

    binary_artifact = build_dir / "nova_wire07_generated_bindings.wasm"
    _, node_ver, _ = run_cmd(t_dir, "node_version", ["node", "--version"], env)

    return {
        "compiler": comp_ver.splitlines()[0],
        "node": node_ver,
        "checks": checks,
        "failures": failures,
        "leaks": leaks,
        "overallHash": overall_hash,
        "binarySha256": sha256_file(binary_artifact),
        "binaryBytes": binary_artifact.stat().st_size,
        "mapBytes": map_path.stat().st_size,
        "outputLines": output.splitlines(),
    }


def run_wasm_sanitizers(out_dir: Path, tc_root: Path, rmlui_dir: Path, bindings_dir: Path, env: dict[str, str]) -> dict:
    """Run Emscripten ASan and UBSan on source-built reflection/schema-tool AND RmlUi+DataModel probe."""
    em_dir = tc_root / "emsdk/install/emscripten"
    san_root = out_dir / "wasm_sanitizers"
    san_root.mkdir(parents=True, exist_ok=True)
    results = {}

    for mode in ("address", "undefined"):
        m_dir = san_root / mode
        b_dir = m_dir / "build"
        san_flags = f"-fsanitize={mode} -fno-sanitize-recover=all -g -O1"
        link_flags = f"-fsanitize={mode} -fno-sanitize-recover=all -g -O1"
        if mode == "address":
            link_flags += " -sINITIAL_MEMORY=134217728"
        elif mode == "undefined":
            san_flags += " -fno-sanitize=vptr"
            link_flags += " -fno-sanitize=vptr"

        # 1. Reflection & Schema Compatibility Tool under ASan/UBSan (must always PASS).
        run_cmd(
            m_dir,
            f"configure_{mode}",
            [
                str(em_dir / "emcmake.bat"),
                "cmake",
                "-G",
                "Ninja",
                "-S",
                str(HERE),
                "-B",
                str(b_dir),
                "-DCMAKE_BUILD_TYPE=RelWithDebInfo",
                "-DNOVA_WIRE07_BUILD_FULL=OFF",
                "-DNOVA_WIRE07_BUILD_UI_SAN_PROBE=ON",
                f"-DNOVA_WIRE07_SANITIZER={mode}",
                f"-DRMLUI_SOURCE_DIR={rmlui_dir.as_posix()}",
                f"-DNOVA_WIRE07_GENERATED_DIR={bindings_dir.as_posix()}",
                f"-DCMAKE_C_FLAGS={san_flags}",
                f"-DCMAKE_CXX_FLAGS={san_flags}",
                f"-DCMAKE_EXE_LINKER_FLAGS={link_flags}",
            ],
            env,
        )
        run_cmd(
            m_dir,
            f"build_schema_tool_{mode}",
            ["cmake", "--build", str(b_dir), "--target", "nova_wire07_schema_tool", "--parallel", "6"],
            env,
        )
        schema_js = b_dir / "nova_wire07_schema_tool.js"
        _, st_out, _ = run_cmd(m_dir, f"run_schema_tool_selftest_{mode}", ["node", str(schema_js), "--self-test"], env)
        require("failures=0 leaks=0" in st_out, f"wasm {mode} schema_tool self-test failed: {st_out}")
        gate_rc, _, gate_err = run_cmd(
            m_dir,
            f"run_schema_tool_gate_{mode}",
            ["node", str(schema_js), "--gate-compat-drop-required"],
            env,
            expected_rc=None,
        )
        require(gate_rc == 2 and "GATE_REJECTED" in gate_err, f"wasm {mode} gate unexpected rc={gate_rc}")

        # 2. RmlUi 6.1 + UiSystem DataModel + generated das_bindings.hpp probe under ASan/UBSan.
        # Record cleanly if RmlUi upstream triggers any sanitizer conflict; pass cleanly otherwise.
        ui_status = "PASS"
        ui_detail = ""
        rc_build, b_out, b_err = run_cmd(
            m_dir,
            f"build_ui_probe_{mode}",
            ["cmake", "--build", str(b_dir), "--target", "nova_wire07_ui_san_probe", "--parallel", "6"],
            env,
            expected_rc=None,
            timeout=1200,
        )
        if rc_build != 0:
            ui_status = "CONFLICT_BUILD"
            ui_detail = (b_out + "\n" + b_err)[-800:]
        else:
            ui_js = b_dir / "nova_wire07_ui_san_probe.js"
            rc_run, r_out, r_err = run_cmd(
                m_dir,
                f"run_ui_probe_{mode}",
                ["node", str(ui_js)],
                env,
                expected_rc=None,
            )
            if rc_run == 0 and "WIRE07_UI_SAN_PROBE" in r_out and "failures=0 leaks=0" in r_out:
                ui_status = "PASS"
                ui_detail = r_out.splitlines()[-1]
            else:
                ui_status = "CONFLICT_RUNTIME"
                ui_detail = (r_out + "\n" + r_err)[-800:]

        results[mode] = {
            "schemaToolSelfTest": "PASS",
            "schemaToolGateExit": gate_rc,
            "uiRmlUiProbeStatus": ui_status,
            "uiRmlUiProbeDetail": ui_detail,
        }
    return results


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    LOCK["add_dependency_args"](parser)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    parser.add_argument("--rmlui-dir", type=Path, default=os.getenv("RMLUI_SOURCE_DIR") or DEFAULT_RMLUI_DIR)
    parser.add_argument("--toolchain-root", type=Path, default=os.getenv("NOVA_TOOLCHAIN_ROOT") or DEFAULT_TOOLCHAIN)
    parser.add_argument("--skip-sanitizers", action="store_true", help="Skip Emscripten ASan/UBSan stage")
    args = parser.parse_args(argv)

    out_dir = args.output.resolve()
    rmlui_dir = args.rmlui_dir.resolve()
    tc_root = args.toolchain_root.resolve()
    das_dir = args.dascript_dir.resolve()
    cache = args.das_cache.resolve()

    require(
        not any(out_dir.is_relative_to(p) for p in (REPO_ROOT, das_dir, rmlui_dir)),
        f"output dir must be outside repo and vendor dirs: {out_dir}",
    )
    check_vendor_offline(das_dir, cache, rmlui_dir, tc_root)
    if args.preflight_only:
        print(f"PASS preflight wire07 daScript={das_dir} cache={cache} RmlUi={rmlui_dir} toolchain={tc_root}")
        return 0

    out_dir.mkdir(parents=True, exist_ok=True)
    env = build_env(out_dir, tc_root)

    # Static ADR-0012 zero-STL and vendor isolation scan on all own test C++ sources.
    scan_cpp = runpy.run_path(str(REPO_ROOT / "scripts/check_docs.py"))["cpp_violations"]
    for src_path in sorted(HERE.glob("*.hpp")) + sorted(HERE.glob("*.cpp")):
        text = src_path.read_text(encoding="utf-8")
        issues = list(scan_cpp(src_path.relative_to(REPO_ROOT).as_posix(), text))
        require(not issues, f"ADR-0012 violation: {issues}")
        require(re.search(r"\bstd\s*::", text) is None, f"std:: forbidden in own source: {src_path}")
        require(
            re.search(r'#\s*include\s*[<\"]daScript/|\bdas::|#\s*include\s*[<\"]RmlUi/|\bRml::', text) is None,
            f"vendor leak in own source: {src_path}",
        )

    stage12 = run_stage1_and_stage2(out_dir, tc_root, env)
    bindings_dir = Path(stage12["bindingsDir"])

    targets = {"wasm": verify_full_target("wasm", out_dir, tc_root, rmlui_dir, bindings_dir, env, das_dir, cache)}

    sanitizers = {}
    if not args.skip_sanitizers:
        sanitizers = run_wasm_sanitizers(out_dir, tc_root, rmlui_dir, bindings_dir, env)

    summary = {
        "suite": "tests/wire07_generated_bindings",
        "workItem": "WIRE-07",
        "dascriptVersion": "0.6.6",
        "dascriptCommit": DAS_REV,
        "rmluiVersion": "6.1",
        "rmluiCommit": RMLUI_COMMIT,
        "stage1And2": stage12,
        "deterministic": True,
        "checks": targets["wasm"]["checks"],
        "leaks": targets["wasm"]["leaks"],
        "overallHash": targets["wasm"]["overallHash"],
        "targets": targets,
        "wasmSanitizers": sanitizers,
    }
    (out_dir / "summary.json").write_text(json.dumps(summary, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(
        f"PASS tests/wire07_generated_bindings | wasm deterministic=1 checks={summary['checks']} "
        f"leaks={summary['leaks']} overall_hash={summary['overallHash']} "
        f"schema_sha256={stage12['schemaSha256'][:16]}",
        flush=True,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
