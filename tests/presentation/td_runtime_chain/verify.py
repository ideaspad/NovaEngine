#!/usr/bin/env python3
"""Standalone verification suite for Runtime2D formal execution chain fixes
(TD-014, TD-015, TD-016, TD-020).

Runs entirely out-of-tree (`--out`), checks ADR-0012 zero-STL compliance on owned
Runtime2D C++ files, executes repo doc & script checks, and runs the built
`nova_runtime_2d_tests` + `nova_runtime_2d_external_view_lifetime` binaries via
Node.js (WASM) or native executable.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]

OWNED_CPP_FILES = [
    "engine/runtime_2d/renderer_2d.cpp",
    "engine/runtime_2d/runtime_app_sim.cpp",
    "engine/runtime_2d/runtime_script_world.cpp",
    "engine/runtime_2d/runtime_presentation_commands.cpp",
    "engine/runtime_2d/runtime_ui_transaction.cpp",
    "engine/runtime_2d/runtime_vfx_transaction.cpp",
    "engine/runtime_2d/runtime_project_textures.cpp",
    "engine/runtime_2d/runtime_transform.hpp",
    "engine/runtime_2d/runtime_app_internal.hpp",
    "engine/runtime_2d/tests/test_runtime_2d.cpp",
]

FORBIDDEN_STL_HEADERS = re.compile(
    r"^\s*#\s*include\s*<\s*(?:"
    r"vector|string|string_view|map|unordered_map|set|unordered_set|"
    r"list|deque|queue|stack|forward_list|array|span|"
    r"memory|functional|algorithm|numeric|iterator|"
    r"iostream|sstream|fstream|iomanip|regex|optional|variant|any|tuple|"
    r"chrono|thread|mutex|shared_mutex|condition_variable|future"
    r")\s*>",
    re.MULTILINE,
)

REQUIRED_TEST_MARKERS = [
    "[Test 21]",
    "[Test 29] TD-015",
    "[Test 30] TD-014",
    "[Test 31] TD-016",
    "[Test 32] TD-020",
    "PASS: engine/runtime_2d test suite (0 failures)",
]


def run_cmd(cmd: list[str], cwd: Path, env: dict[str, str] | None = None) -> tuple[int, str, str]:
    proc = subprocess.run(
        cmd,
        cwd=str(cwd),
        env=env,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    return proc.returncode, proc.stdout, proc.stderr


def audit_zero_stl() -> list[dict[str, str]]:
    violations: list[dict[str, str]] = []
    for rel in OWNED_CPP_FILES:
        p = REPO_ROOT / rel
        if not p.is_file():
            violations.append({"file": rel, "issue": "missing file"})
            continue
        text = p.read_text(encoding="utf-8", errors="replace")
        for m in FORBIDDEN_STL_HEADERS.finditer(text):
            line_no = text.count("\n", 0, m.start()) + 1
            violations.append({"file": f"{rel}:{line_no}", "issue": m.group(0).strip()})
    return violations


def find_node(sdk_root: Path) -> str | None:
    env_node = os.environ.get("NOVA_NODE")
    if env_node and Path(env_node).is_file():
        return env_node
    emsdk_node = sdk_root / "emsdk" / "node"
    if emsdk_node.is_dir():
        for cand in sorted(emsdk_node.glob("*/bin/node.exe")):
            if cand.is_file():
                return str(cand)
        for cand in sorted(emsdk_node.glob("*/bin/node")):
            if cand.is_file():
                return str(cand)
    return shutil.which("node")


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify TD-014, TD-015, TD-016, TD-020 Runtime2D fixes.")
    parser.add_argument(
        "--out",
        type=Path,
        default=Path(tempfile.gettempdir()) / "nova-swarm-td-runtime" / "verify-out",
        help="Out-of-tree output directory for logs and report.json",
    )
    parser.add_argument(
        "--build-dir",
        type=Path,
        default=Path(tempfile.gettempdir()) / "nova-swarm-td-runtime" / "build-wasm",
        help="Existing out-of-tree CMake build directory containing nova_runtime_2d_tests",
    )
    parser.add_argument(
        "--sdk-root",
        type=Path,
        default=Path(r"C:\nv41sdk"),
        help="Emscripten/Node SDK root",
    )
    parser.add_argument("--skip-docs", action="store_true", help="Skip scripts/check_docs.py and script unittests")
    args = parser.parse_args()

    out_dir: Path = args.out.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    tmp_dir = out_dir / "tmp"
    tmp_dir.mkdir(parents=True, exist_ok=True)

    report: dict[str, object] = {
        "suite": "td_runtime_chain",
        "items": ["TD-014", "TD-015", "TD-016", "TD-020"],
        "repo_root": str(REPO_ROOT),
        "build_dir": str(args.build_dir),
        "checks": {},
        "ok": True,
    }
    checks = report["checks"]
    assert isinstance(checks, dict)

    # 1. ADR-0012 Zero-STL static audit on owned C++ files.
    stl_violations = audit_zero_stl()
    checks["adr0012_zero_stl"] = {"ok": len(stl_violations) == 0, "violations": stl_violations}
    if stl_violations:
        report["ok"] = False
        print(f"FAIL [adr0012_zero_stl]: {stl_violations}")
    else:
        print(f"PASS [adr0012_zero_stl]: {len(OWNED_CPP_FILES)} files clean")

    # 2. Repo docs & script unittests.
    if not args.skip_docs:
        rc_docs, out_docs, err_docs = run_cmd([sys.executable, "-B", "scripts/check_docs.py"], REPO_ROOT)
        checks["check_docs"] = {"ok": rc_docs == 0, "rc": rc_docs, "stdout": out_docs.strip(), "stderr": err_docs.strip()}
        if rc_docs != 0:
            report["ok"] = False
            print(f"FAIL [check_docs] rc={rc_docs}\n{out_docs}\n{err_docs}")
        else:
            print(f"PASS [check_docs]: {out_docs.strip().splitlines()[-1] if out_docs.strip() else 'ok'}")

        rc_ut, out_ut, err_ut = run_cmd(
            [sys.executable, "-B", "-m", "unittest", "discover", "-s", "scripts", "-p", "test_*.py"],
            REPO_ROOT,
        )
        checks["scripts_unittest"] = {"ok": rc_ut == 0, "rc": rc_ut, "stderr_tail": err_ut.strip().splitlines()[-3:]}
        if rc_ut != 0:
            report["ok"] = False
            print(f"FAIL [scripts_unittest] rc={rc_ut}\n{out_ut}\n{err_ut}")
        else:
            print(f"PASS [scripts_unittest]: {' | '.join(err_ut.strip().splitlines()[-2:])}")

    # 3. Execute nova_runtime_2d_tests (.js via Node or native binary).
    js_test = args.build_dir / "bin" / "nova_runtime_2d_tests.js"
    if not js_test.is_file():
        js_test = args.build_dir / "engine" / "runtime_2d" / "nova_runtime_2d_tests.js"
    exe_test = args.build_dir / "bin" / "nova_runtime_2d_tests.exe"
    if not exe_test.is_file():
        exe_test = args.build_dir / "bin" / "Release" / "nova_runtime_2d_tests.exe"
    if not exe_test.is_file():
        exe_test = args.build_dir / "engine" / "runtime_2d" / "nova_runtime_2d_tests.exe"

    node = find_node(args.sdk_root)
    if js_test.is_file() and node:
        cmd_r2d = [node, str(js_test)]
    elif exe_test.is_file():
        cmd_r2d = [str(exe_test), str(tmp_dir)]
    else:
        report["ok"] = False
        checks["nova_runtime_2d_tests"] = {"ok": False, "error": f"binary not found under {args.build_dir}"}
        print(f"FAIL [nova_runtime_2d_tests]: binary not found under {args.build_dir}")
        (out_dir / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
        return 1

    rc_r2d, out_r2d, err_r2d = run_cmd(cmd_r2d, REPO_ROOT)
    (out_dir / "nova_runtime_2d_tests.log").write_text(out_r2d + "\n" + err_r2d, encoding="utf-8")
    missing_markers = [m for m in REQUIRED_TEST_MARKERS if m not in out_r2d]
    r2d_ok = rc_r2d == 0 and len(missing_markers) == 0
    checks["nova_runtime_2d_tests"] = {
        "ok": r2d_ok,
        "rc": rc_r2d,
        "cmd": cmd_r2d,
        "missing_markers": missing_markers,
        "summary_line": out_r2d.strip().splitlines()[-1] if out_r2d.strip() else "",
    }
    if not r2d_ok:
        report["ok"] = False
        print(f"FAIL [nova_runtime_2d_tests] rc={rc_r2d} missing={missing_markers}")
    else:
        print(f"PASS [nova_runtime_2d_tests]: {out_r2d.strip().splitlines()[-1]}")

    # 4. Execute nova_runtime_2d_view_lifetime if built (WASM).
    js_ext = args.build_dir / "bin" / "nova_runtime_2d_view_lifetime.js"
    if not js_ext.is_file():
        js_ext = args.build_dir / "engine" / "runtime_2d" / "nova_runtime_2d_view_lifetime.js"
    if js_ext.is_file() and node:
        cmd_ext = [node, str(js_ext)]
        rc_ext, out_ext, err_ext = run_cmd(cmd_ext, REPO_ROOT)
        (out_dir / "external_view_lifetime.log").write_text(out_ext + "\n" + err_ext, encoding="utf-8")
        ext_ok = rc_ext == 0 and "PASS external_view_lifetime" in out_ext
        checks["external_view_lifetime"] = {"ok": ext_ok, "rc": rc_ext, "cmd": cmd_ext}
        if not ext_ok:
            report["ok"] = False
            print(f"FAIL [external_view_lifetime] rc={rc_ext}")
        else:
            print("PASS [external_view_lifetime]")

    report_path = out_dir / "report.json"
    report_path.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(f"Report written: {report_path}")
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
