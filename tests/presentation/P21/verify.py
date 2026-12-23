#!/usr/bin/env python3
"""P21 & TD-017 Dual-Bridge Verifier (Real daScript Interpreter vs Real daScript NanoAOT).

Runs completely out-of-tree (default: $env:TEMP/nova-swarm-p21):
  1. Verifies single-source-of-truth presentation_ops.py parity & unit tests.
  2. Runs ADR-0012 zero-STL scan across all P21 owned C++ files & tests.
  3. AOT-compiles p21_dual_bridge_rules.das via real nova_daslang_host.exe against
     templates/web/runtime2d_nano_aot_module.das.
  4. Compiles & executes BOTH real WASM binaries in Node:
       - Interpreter: script_bridge_das.cpp + libnova_das_full.a + test_p21_dual_bridge.cpp
       - NanoAOT:     nova_project_rules.das.cpp + runtime2d_nano_aot_host.cpp + libnova_das_nano.a + test_p21_dual_bridge.cpp
  5. Asserts exact 1:1 parity across Interpreter and NanoAOT for:
       - TD-017 0/16/17(rollback+retry)/32/33(32+1 drain) inbound UI actions with CJK UTF-8 & OOB rejection
       - V17 batch limits: Scene 1024/1025, UI 256/257, VFX 64/65, Total 2048/2049
       - First-error precedence (scale=0 at op #3 never overwritten by tail overflow)
       - All 5 Presentation Families (identical canonical LE wire SHA-256 across both bridges!)
       - Zero AssetGUID, forward localRef, FixedUpdate clock write, 16-field overwrite + 17th reject
       - Hot-reload generation checks (Interpreter gen 1->2 invalidates gen-1 tickets; NanoAOT rejects reload)
"""

from __future__ import annotations

import argparse
import json
import os
import re
import runpy
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
RUNTIME2D = ROOT / "engine/runtime_2d"
TEMPLATES = ROOT / "templates/web"
BINDING_GEN = ROOT / "tools/binding_generator"


def require(cond: bool, msg: str) -> None:
    if not cond:
        raise RuntimeError(str(msg))


def run_cmd(label: str, cmd: list[str], env: dict[str, str], log_dir: Path, cwd: Path | None = None, timeout: int = 300) -> str:
    argv = [str(x) for x in cmd]
    if argv[0].lower().endswith((".bat", ".cmd")):
        argv = ["cmd.exe", "/c", *argv]
    print(f"[p21] {label}", flush=True)
    proc = subprocess.run(argv, cwd=cwd or log_dir, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
    (log_dir / f"{label}.log").write_bytes(proc.stdout)
    text = proc.stdout.decode("utf-8", errors="replace").replace("\r", "").strip()
    if proc.returncode != 0:
        raise RuntimeError(f"{label} failed (rc={proc.returncode}):\n{text[-4000:]}")
    return text


def discover_sdk(out: Path) -> dict[str, Path]:
    sdk_root = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT", r"C:\nv41sdk"))
    em_dir = sdk_root / "emsdk/install/emscripten"
    emxx = em_dir / "em++.bat"
    emcc = em_dir / "emcc.bat"
    em_cfg = sdk_root / "emsdk/.emscripten"
    das_dir = Path(os.environ.get("DASCRIPT_DIR", r"C:\nr1217\vendor\das"))
    das_host = Path(os.environ.get("NOVA_DASLANG_HOST", str(sdk_root / "vendor/native/nova_daslang_host.exe")))
    das_nano_a = Path(os.environ.get("NOVA_DAS_NANO_ARCHIVE", str(sdk_root / "vendor/wasm/libnova_das_nano.a")))

    # Locate libnova_das_full.a, libnova_das_uriparser.a & nova_embedded_builtin_das.h in vendor cache
    das_full_a = None
    das_uriparser_a = None
    builtin_inc = None
    for base in (sdk_root / "vendor/restore", sdk_root / "vendor/wasm", sdk_root / "vendor"):
        if base.is_dir():
            if das_full_a is None:
                for p in base.rglob("libnova_das_full.a"):
                    das_full_a = p
                    break
            if das_uriparser_a is None:
                for p in base.rglob("libnova_das_uriparser.a"):
                    das_uriparser_a = p
                    break
            if builtin_inc is None:
                for p in base.rglob("nova_embedded_builtin_das.h"):
                    builtin_inc = p.parent
                    break

    node = shutil.which("node")
    require(emxx.is_file(), f"em++ not found at {emxx} (set NOVA_TOOLCHAIN_ROOT or load C:\\nv41sdk\\env.ps1)")
    require(bool(node), "node not found on PATH")
    require(das_dir.is_dir(), f"DASCRIPT_DIR not found at {das_dir}")
    require(das_host.is_file(), f"nova_daslang_host.exe not found at {das_host}")
    require(das_nano_a.is_file(), f"libnova_das_nano.a not found at {das_nano_a}")
    require(das_full_a is not None and das_full_a.is_file(), f"libnova_das_full.a not found under {sdk_root / 'vendor'}")

    # Generate nova_embedded_builtin_das.h if not already cached
    if builtin_inc is None:
        gen_inc = out / "gen_builtin_inc"
        gen_inc.mkdir(parents=True, exist_ok=True)
        builtin_das = das_dir / "daslib/builtin.das"
        require(builtin_das.is_file(), f"missing {builtin_das}")
        data = builtin_das.read_bytes()
        rows = [",".join(str(b) for b in data[i : i + 32]) for i in range(0, len(data), 32)]
        joined_rows = ",\n".join(rows)
        hdr = (
            "#pragma once\n#include <stddef.h>\n#include <stdint.h>\n"
            f"inline constexpr unsigned char kNovaBuiltinDasBytes[] = {{\n{joined_rows}\n}};\n"
            f"inline constexpr size_t kNovaBuiltinDasLen = {len(data)}u;\n"
        )
        (gen_inc / "nova_embedded_builtin_das.h").write_text(hdr, encoding="utf-8", newline="\n")
        builtin_inc = gen_inc

    return {
        "sdk_root": sdk_root,
        "emxx": emxx,
        "emcc": emcc,
        "em_cfg": em_cfg,
        "cache_seed": em_dir / "cache",
        "das_dir": das_dir,
        "das_host": das_host,
        "das_nano_a": das_nano_a,
        "das_full_a": das_full_a,
        "das_uriparser_a": das_uriparser_a,
        "builtin_inc": builtin_inc,
        "node": Path(node),
    }


def extract_parity_map(stdout: str, tag: str) -> dict[str, str]:
    prefix = f"PARITY[{tag}] "
    out: dict[str, str] = {}
    for line in stdout.splitlines():
        if line.startswith(prefix):
            body = line[len(prefix) :].strip()
            key, _, rest = body.partition("=")
            out[key] = rest
    return out


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=Path(tempfile.gettempdir()) / "nova-swarm-p21")
    args = parser.parse_args()
    out = args.output.resolve()
    require(not out.is_relative_to(ROOT), f"output must be out-of-tree: {out}")
    out.mkdir(parents=True, exist_ok=True)

    # 1. Presentation op table single-source-of-truth parity check
    parity_out = run_cmd(
        "presentation_ops_parity",
        [sys.executable, "-B", str(BINDING_GEN / "presentation_ops.py"), "--verify-repo", str(ROOT)],
        os.environ.copy(),
        out,
        cwd=ROOT,
    )
    print(parity_out, flush=True)

    # 2. ADR-0012 zero-STL scan on all P21 owned C++ files
    scan = runpy.run_path(str(ROOT / "scripts/check_docs.py"))["cpp_violations"]
    own_files = [
        RUNTIME2D / "script_world_api.hpp",
        RUNTIME2D / "script_host_2d.hpp",
        RUNTIME2D / "script_bridge_das.cpp",
        TEMPLATES / "runtime2d_nano_aot_host.cpp.tmpl",
        HERE / "test_p21_dual_bridge.cpp",
    ]
    for p in own_files:
        rel = p.relative_to(ROOT).as_posix()
        issues = list(scan(rel, p.read_text(encoding="utf-8")))
        require(not issues, f"ADR-0012 violation in {rel}: {issues}")
    print(f"PASS P21-ADR0012-SCAN files={len(own_files)}", flush=True)

    # 3. Discover isolated Emscripten + daScript SDK
    sdk = discover_sdk(out)
    em_cache = out / "em_cache"
    if not (em_cache / "sysroot_install.stamp").is_file():
        em_cache.mkdir(parents=True, exist_ok=True)
        shutil.copytree(sdk["cache_seed"], em_cache, dirs_exist_ok=True)

    env = os.environ.copy()
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    env["EM_CONFIG"] = str(sdk["em_cfg"])
    env["EM_CACHE"] = str(em_cache)
    env["EMSDK_PYTHON"] = sys.executable
    env["TMP"] = str(out)
    env["TEMP"] = str(out)
    env["TMPDIR"] = str(out)
    env.pop("EM_FROZEN_CACHE", None)

    # 4. Run real daScript Nano AOT compiler (nova_daslang_host.exe) on p21_dual_bridge_rules.das
    aot_stage = out / "aot_stage"
    aot_gen = out / "aot_gen"
    for d in (aot_stage, aot_gen):
        if d.exists():
            shutil.rmtree(d)
        d.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(TEMPLATES / "runtime2d_nano_aot_module.das", aot_stage / "nova_runtime2d.das")
    rules_das = aot_stage / "nova_project_rules.das"
    shutil.copyfile(HERE / "p21_dual_bridge_rules.das", rules_das)

    run_cmd(
        "nano_aot_codegen",
        [
            str(sdk["das_host"]),
            "utils/aot/main.das",
            "--",
            "-cross_platform",
            "-ctx",
            rules_das.as_posix(),
            f"{aot_gen.as_posix()}/",
        ],
        env,
        out,
        cwd=sdk["das_dir"],
    )
    gen_h = aot_gen / "nova_project_rules.das.h"
    gen_cpp = aot_gen / "nova_project_rules.das.cpp"
    require(gen_h.is_file() and gen_cpp.is_file(), "Nano AOT codegen did not produce nova_project_rules.das.{h,cpp}")
    runpy.run_path(str(ROOT / "engine/modules/dascript/standalone_cpp.py"))["select_cpp_api"](gen_h, gen_cpp, sdk["das_dir"])

    # Render Nano host templates
    subs = {
        "{{AOT_PROGRAM_ID}}": "p21_dual_bridge_v1",
        "{{API_SCHEMA_SHA256}}": "a" * 64,
        "{{AOT_PROGRAM_HASH}}": "b" * 64,
        "{{FROZEN_LOCALE_KEYS_INIT}}": '"title.p21",',
        "{{FROZEN_LOCALE_BUFFER_BYTES}}": "64",
    }
    for src_name, dst_name in (
        ("runtime2d_nano_aot_host.hpp.tmpl", "runtime2d_nano_aot_host.hpp"),
        ("runtime2d_nano_aot_host.cpp.tmpl", "runtime2d_nano_aot_host.cpp"),
    ):
        txt = (TEMPLATES / src_name).read_text(encoding="utf-8")
        for k, v in subs.items():
            txt = txt.replace(k, v)
        require(not re.findall(r"\{\{[A-Z0-9_]+\}\}", txt), f"unresolved placeholders in {src_name}")
        (aot_gen / dst_name).write_text(txt, encoding="utf-8", newline="\n")

    common_inc = [
        f"-I{(ROOT / 'engine/foundation').as_posix()}",
        f"-I{RUNTIME2D.as_posix()}",
        f"-I{(ROOT / 'engine/input').as_posix()}",
        f"-I{(ROOT / 'engine/camera/2d').as_posix()}",
        f"-I{(ROOT / 'engine/rendering/rhi').as_posix()}",
        f"-I{(ROOT / 'engine/modules/dascript').as_posix()}",
    ]

    # 5. Build & run REAL NanoAOT WASM binary
    nano_exe = out / "p21_nano_aot.js"
    run_cmd(
        "build_nano_aot",
        [
            str(sdk["emxx"]),
            "-std=c++20",
            "-O2",
            "-Wall",
            "-Wextra",
            "-fno-exceptions",
            "-fno-rtti",
            "-fno-strict-aliasing",
            "-fwrapv",
            "-msimd128",
            "-mnontrapping-fptoint",
            "-DNOVA_P21_TEST_NANO_AOT=1",
            "-DDAS_NO_ASSERTIONS=1",
            "-DSIZE_OF_VOID_P=4",
            "-D_EMSCRIPTEN_VER=1",
            f"-isystem{(sdk['das_dir'] / 'nano/include').as_posix()}",
            f"-isystem{(sdk['das_dir'] / 'include').as_posix()}",
            f"-I{aot_gen.as_posix()}",
            *common_inc,
            str(ROOT / "engine/foundation/nova_foundation.cpp"),
            str(gen_cpp),
            str(aot_gen / "runtime2d_nano_aot_host.cpp"),
            str(HERE / "test_p21_dual_bridge.cpp"),
            str(sdk["das_nano_a"]),
            "-sENVIRONMENT=node",
            "-sWASM_ASYNC_COMPILATION=0",
            "-sEXIT_RUNTIME=1",
            "-sALLOW_MEMORY_GROWTH=1",
            "-sSTACK_SIZE=262144",
            "-o",
            str(nano_exe),
        ],
        env,
        out,
    )
    nano_out = run_cmd("run_nano_aot", [str(sdk["node"]), str(nano_exe)], env, out)
    print(nano_out, flush=True)
    require("PASS NANO_STATIC_RELOAD_REJECT=1 SNAPSHOT_33_REJECT=1" in nano_out, f"NanoAOT missing pass marker:\n{nano_out}")
    require("active=0 bytes=0 clean=1" in nano_out, f"NanoAOT memory leak:\n{nano_out}")

    # 6. Build & run REAL Interpreter WASM binary (script_bridge_das.cpp + libnova_das_full.a)
    interp_exe = out / "p21_interpreter.js"
    run_cmd(
        "build_interpreter",
        [
            str(sdk["emxx"]),
            "-std=c++20",
            "-O2",
            "-Wall",
            "-Wextra",
            "-fexceptions",
            "-fwasm-exceptions",
            "-fno-rtti",
            "-msimd128",
            "-mnontrapping-fptoint",
            "-DNOVA_P21_TEST_INTERPRETER=1",
            "-DDAS_ENABLE_EXCEPTIONS=1",
            "-DDAS_ENABLE_SMART_PTR_TRACKING=0",
            "-DDAS_SMART_PTR_DEBUG=0",
            "-DDAS_FUSION=1",
            "-DDAS_NO_ASSERT=1",
            f"-isystem{(sdk['das_dir'] / 'include').as_posix()}",
            f"-I{sdk['builtin_inc'].as_posix()}",
            *common_inc,
            str(ROOT / "engine/foundation/nova_foundation.cpp"),
            str(RUNTIME2D / "script_bridge_das.cpp"),
            str(HERE / "test_p21_dual_bridge.cpp"),
            str(sdk["das_full_a"]),
            *([str(sdk["das_uriparser_a"])] if sdk["das_uriparser_a"] is not None else []),
            "-fwasm-exceptions",
            "-sENVIRONMENT=node",
            "-sWASM_ASYNC_COMPILATION=0",
            "-sEXIT_RUNTIME=1",
            "-sINITIAL_MEMORY=33554432",
            "-sALLOW_MEMORY_GROWTH=1",
            "-sSTACK_SIZE=524288",
            "-sNODERAWFS=1",
            "-o",
            str(interp_exe),
        ],
        env,
        out,
    )
    interp_out = run_cmd(
        "run_interpreter",
        [str(sdk["node"]), str(interp_exe), (HERE / "p21_dual_bridge_rules.das").as_posix()],
        env,
        out,
    )
    print(interp_out, flush=True)
    require("PASS INTERP_HOT_RELOAD_GEN old_rejected=1 new_accepted=1" in interp_out, f"Interpreter missing pass marker:\n{interp_out}")
    require("active=0 bytes=0 clean=1" in interp_out, f"Interpreter memory leak:\n{interp_out}")

    # 7. Exact 1:1 parity comparison between REAL Interpreter and REAL NanoAOT!
    interp_parity = extract_parity_map(interp_out, "INTERP")
    nano_parity = extract_parity_map(nano_out, "NANO")
    require(len(interp_parity) == 21, f"unexpected interpreter parity keys: {sorted(interp_parity)}")
    require("DECLARED_VISUAL" in interp_parity, "missing declared visual checks")
    require("TWEEN_HANDLE" in interp_parity, "missing receipt-based Tween control checks")
    require("EFFECT_HANDLE" in interp_parity, "missing receipt-based effect control checks")
    require("TD027_RECEIPTS" in interp_parity, f"missing TD027_RECEIPTS parity key: {sorted(interp_parity)}")
    require(
        interp_parity == nano_parity,
        f"Interpreter vs NanoAOT parity mismatch!\nINTERP={interp_parity}\nNANO={nano_parity}",
    )
    print(f"PASS DUAL-BRIDGE-EXACT-PARITY keys={len(interp_parity)} pres_sha256={interp_parity['PRES_5_FAMILIES']}", flush=True)

    summary = {
        "result": "PASS",
        "parityKeys": len(interp_parity),
        "parity": interp_parity,
        "nanoOutput": nano_out.splitlines(),
        "interpreterOutput": interp_out.splitlines(),
    }
    (out / "p21_summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
