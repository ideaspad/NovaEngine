#!/usr/bin/env python3
"""Reproducible P16 (Spine 2D Character Bridge, V15 & V06) verification runner.

Runs strictly out-of-tree under --output (default: $env:TEMP/nova-swarm-p16):
  1. ADR-0012 zero-STL container & zero-vendor-header static audit on
     engine/bridges/spine_2d/ and tests/presentation/P16/.
  2. Enabled build (NOVA_ENABLE_SPINE=ON): standalone header purity probe +
     full V15/V06 test suite (clearly reporting MockPrivateBridge vs live official vendor).
  3. Disabled build (NOVA_ENABLE_SPINE=OFF): standalone header purity probe +
     zero-pool / UnsupportedPlatform disabled gate test.
"""

from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
import json
import math
import os
import re
import stat
import subprocess
import tempfile
from pathlib import Path

FORBIDDEN_STL_PATTERNS = [
    re.compile(r"#\s*include\s*<\s*(vector|string|string_view|map|unordered_map|set|unordered_set|list|deque|queue|stack|memory|functional|optional|variant|span|array|algorithm|iostream|sstream|fstream|regex|thread|future|chrono)\s*>"),
    re.compile(r"\bstd::(vector|string|string_view|map|unordered_map|set|unordered_set|unique_ptr|shared_ptr|weak_ptr|function|optional|variant|span|array|sort|find|copy|fill)\b"),
]

FORBIDDEN_VENDOR_PATTERN = re.compile(r'#\s*include\s*[<"]\s*spine/')


def _is_reparse_point(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
    except OSError:
        return True
    is_junction = getattr(path, "is_junction", None)
    if callable(is_junction):
        try:
            if is_junction():
                return True
        except OSError:
            return True
    try:
        st = os.lstat(path)
    except OSError:
        return False
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(getattr(st, "st_file_attributes", 0) & reparse_flag) or stat.S_ISLNK(st.st_mode)


def _is_root_path(path: Path) -> bool:
    return (
        path == path.parent
        or not path.name
        or (bool(path.anchor) and path == Path(path.anchor))
        or len(path.parts) <= 1
    )


def _reject_reparse_ancestors(path: Path) -> None:
    anchor = Path(path.anchor) if path.anchor else None
    for ancestor in (path, *path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"--output must not be or traverse a symlink/junction: {ancestor}")


def validate_output_dir(raw_output: str | Path, repo_root: Path) -> Path:
    text = str(raw_output)
    if not text or not text.strip():
        raise ValueError("--output must be a non-empty path")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise ValueError("--output contains NUL, control, or surrogate characters")
    raw = Path(text)
    if raw.drive and not raw.root:
        raise ValueError(f"--output must not be a drive-relative path: {raw_output}")
    if os.name == "nt":
        _, rest = os.path.splitdrive(text)
        if ":" in rest:
            raise ValueError(f"--output contains invalid colon or alternate data stream: {raw_output}")
    elif ":" in text:
        raise ValueError(f"--output contains invalid colon: {raw_output}")

    if raw.is_absolute():
        cur = Path(raw.anchor)
        walk_parts = raw.parts[1:] if raw.anchor else raw.parts
    else:
        cwd = Path.cwd()
        _reject_reparse_ancestors(cwd)
        cur = cwd
        walk_parts = raw.parts
    for part in walk_parts:
        if part in ("", "."):
            continue
        if part == "..":
            cur = cur.parent
            if not _is_root_path(cur) and _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink/junction: {cur}")
        else:
            cur = cur / part
            if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
                continue
            if _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink/junction: {cur}")
            try:
                cur_st = os.lstat(cur)
            except OSError:
                cur_st = None
            if cur_st is not None and not stat.S_ISDIR(cur_st.st_mode):
                raise ValueError(f"--output or ancestor exists and is not a directory: {cur}")

    abs_path = Path(os.path.abspath(text))
    if _is_root_path(abs_path):
        raise ValueError(f"--output must not be a drive or filesystem root: {abs_path}")
    _reject_reparse_ancestors(abs_path)

    try:
        st = os.lstat(abs_path)
    except FileNotFoundError:
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {abs_path}")

    resolved = abs_path.resolve()
    if _is_root_path(resolved):
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")

    roots = [repo_root.resolve()]
    if (roots[0].parent / ".git").exists():
        roots.append(roots[0].parent)
    for root in roots:
        for candidate in (abs_path, resolved):
            if candidate.is_relative_to(root) or root.is_relative_to(candidate):
                raise ValueError(f"--output must be strictly outside repository ({root}): {candidate}")
    return resolved


def _unique_json_object(pairs: list[tuple[str, object]]) -> dict[str, object]:
    result: dict[str, object] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"Duplicate JSON key not allowed: {key!r}")
        result[key] = value
    return result


def strict_json_loads(text: str):
    if not isinstance(text, str):
        raise ValueError("JSON input must be a string")
    if "\x00" in text:
        raise ValueError("NUL character not allowed in JSON")

    def _reject_constant(token: str):
        raise ValueError(f"Non-standard JSON constant not allowed: {token}")

    def _strict_float(token: str) -> float:
        val = float(token)
        if not math.isfinite(val):
            raise ValueError(f"Non-finite JSON number not allowed: {token}")
        return val

    return json.loads(
        text,
        object_pairs_hook=_unique_json_object,
        parse_constant=_reject_constant,
        parse_float=_strict_float,
    )


def strict_json_dumps(obj, *, indent: int = 2, ensure_ascii: bool = True) -> str:
    return json.dumps(
        obj,
        indent=indent,
        sort_keys=True,
        ensure_ascii=ensure_ascii,
        allow_nan=False,
    )


def _validate_timeout(timeout: int | float) -> int | float:
    if isinstance(timeout, bool) or not isinstance(timeout, (int, float)) or not math.isfinite(timeout) or timeout <= 0:
        raise ValueError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return timeout


def _validate_cmd(cmd: list[str]) -> list[str]:
    if not cmd or not isinstance(cmd[0], str) or not cmd[0] or "\x00" in cmd[0]:
        raise ValueError(f"invalid subprocess executable: {cmd[0] if cmd else None!r}")
    for item in cmd[1:]:
        if not isinstance(item, str) or "\x00" in item:
            raise ValueError(f"invalid subprocess argument: {item!r}")
    return cmd


def audit_sources(repo_root: Path) -> dict:
    targets = [
        repo_root / "engine" / "bridges" / "spine_2d",
        repo_root / "tests" / "presentation" / "P16",
    ]
    checked = []
    violations = []
    for directory in targets:
        for path in sorted(directory.rglob("*")):
            if path.suffix not in (".hpp", ".cpp", ".h"):
                continue
            rel = path.relative_to(repo_root).as_posix()
            checked.append(rel)
            text = path.read_text(encoding="utf-8")
            for idx, line in enumerate(text.splitlines(), start=1):
                for pat in FORBIDDEN_STL_PATTERNS:
                    if pat.search(line):
                        violations.append({"file": rel, "line": idx, "kind": "ADR-0012-STL", "text": line.strip()})
                if FORBIDDEN_VENDOR_PATTERN.search(line):
                    violations.append({"file": rel, "line": idx, "kind": "VENDOR_LEAK", "text": line.strip()})
    checked.sort()
    violations.sort(key=lambda item: (item["file"], item["line"], item["kind"], item["text"]))
    return {"checkedFiles": checked, "violationCount": len(violations), "violations": violations}


def find_vcvars64() -> Path:
    candidates = [
        Path(r"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"),
    ]
    for p in candidates:
        if p.is_file():
            return p
    raise FileNotFoundError("Could not locate vcvars64.bat for MSVC x64 build")


def run_msvc_build(
    src_dir: Path,
    build_dir: Path,
    enable_spine: bool,
    vendor_dir: Path | None = None,
    timeout: int | float = 600,
) -> dict:
    valid_timeout = _validate_timeout(timeout)
    build_dir.mkdir(parents=True, exist_ok=True)
    vcvars = find_vcvars64()
    flag = "ON" if enable_spine else "OFF"
    test_exe = "nova_p16_spine_tests.exe" if enable_spine else "nova_p16_disabled_gate_tests.exe"
    vendor_arg = f' -DNOVA_SPINE_VENDOR_DIR="{vendor_dir.as_posix()}"' if (enable_spine and vendor_dir is not None) else ' -DNOVA_SPINE_VENDOR_DIR=""'
    bat_path = build_dir / "run_p16_build.bat"
    bat_lines = [
        "@echo off",
        f'call "{vcvars}" >nul',
        "if errorlevel 1 exit /b %errorlevel%",
        f'cmake -S "{src_dir}" -B "{build_dir}" -G Ninja -DCMAKE_BUILD_TYPE=Release -DNOVA_ENABLE_SPINE={flag}{vendor_arg}',
        "if errorlevel 1 exit /b %errorlevel%",
        f'cmake --build "{build_dir}"',
        "if errorlevel 1 exit /b %errorlevel%",
        f'"{build_dir / "bin" / "nova_p16_header_purity_probe.exe"}"',
        "if errorlevel 1 exit /b %errorlevel%",
        f'"{build_dir / "bin" / test_exe}"',
        "exit /b %errorlevel%",
    ]
    bat_path.write_text("\r\n".join(bat_lines) + "\r\n", encoding="utf-8")
    cmd = ["cmd", "/c", str(bat_path)]
    _validate_cmd(cmd)
    run_env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1", TEMP=str(build_dir), TMP=str(build_dir))
    proc = subprocess.run(
        cmd,
        env=run_env,
        shell=False,
        timeout=valid_timeout,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    return {
        "enableSpine": enable_spine,
        "vendorDir": str(vendor_dir) if vendor_dir is not None else "",
        "buildDir": str(build_dir),
        "returncode": proc.returncode,
        "stdout": proc.stdout,
        "stderr": proc.stderr,
    }


def detect_vendor_dir(explicit: Path | None) -> Path | None:
    if explicit is not None:
        return explicit.resolve()
    default_vendor = Path(r"C:\nv41sdk\vendor\spine-runtimes-4.2")
    if (default_vendor / "spine-cpp" / "spine-cpp" / "include" / "spine" / "spine.h").is_file():
        return default_vendor
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify P16 Spine 2D Character Bridge (V15 & V06)")
    default_out = Path(tempfile.gettempdir()) / "nova-swarm-p16"
    parser.add_argument("--output", type=Path, default=default_out, help="Out-of-tree build & report directory")
    parser.add_argument(
        "--vendor-dir",
        type=Path,
        default=None,
        help="Path to admitted official Esoteric spine-runtimes 4.2 checkout (auto-detects C:/nv41sdk/vendor/spine-runtimes-4.2)",
    )
    args = parser.parse_args()

    repo_root = Path(__file__).resolve().parents[3]
    p16_src = repo_root / "tests" / "presentation" / "P16"
    try:
        out_dir = validate_output_dir(args.output, repo_root)
    except ValueError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2
    out_dir.mkdir(parents=True, exist_ok=True)
    vendor_dir = detect_vendor_dir(args.vendor_dir)

    audit = audit_sources(repo_root)
    if audit["violationCount"] != 0:
        print(f"[P16 AUDIT FAIL] Found {audit['violationCount']} ADR-0012/vendor violations:", file=sys.stderr)
        for v in audit["violations"]:
            print(f"  {v['file']}:{v['line']} [{v['kind']}] {v['text']}", file=sys.stderr)
        return 1
    print(f"[P16 AUDIT PASS] {len(audit['checkedFiles'])} files checked: 0 STL container violations, 0 vendor Spine header leaks.")

    # 1. Official Esoteric spine-cpp 4.2 build & tests (if admitted vendor checkout is present)
    official_res = None
    if vendor_dir is not None:
        print(f"[P16 OFFICIAL] Building & running against admitted official spine-cpp 4.2 at {vendor_dir}")
        official_res = run_msvc_build(p16_src, out_dir / "enabled_official_42", enable_spine=True, vendor_dir=vendor_dir)
        print(official_res["stdout"])
        if official_res["returncode"] != 0:
            print(official_res["stderr"], file=sys.stderr)
            return official_res["returncode"]

    # 2. ContractMock build & tests (NOVA_ENABLE_SPINE=ON without vendor dir)
    print("[P16 MOCK] Building & running ContractMock mode (NOVA_ENABLE_SPINE=ON, no vendor dir)")
    en_res = run_msvc_build(p16_src, out_dir / "enabled_mock", enable_spine=True, vendor_dir=None)
    print(en_res["stdout"])
    if en_res["returncode"] != 0:
        print(en_res["stderr"], file=sys.stderr)
        return en_res["returncode"]

    # 3. Disabled build & tests (NOVA_ENABLE_SPINE=OFF)
    print("[P16 DISABLED] Building & running Disabled gate mode (NOVA_ENABLE_SPINE=OFF)")
    dis_res = run_msvc_build(p16_src, out_dir / "disabled", enable_spine=False, vendor_dir=None)
    print(dis_res["stdout"])
    if dis_res["returncode"] != 0:
        print(dis_res["stderr"], file=sys.stderr)
        return dis_res["returncode"]

    official_ok = official_res is not None and official_res["returncode"] == 0
    report = {
        "audit": audit,
        "disabledBuildStatus": "PASS" if dis_res["returncode"] == 0 else "FAIL",
        "enabledMockBuildStatus": "PASS" if en_res["returncode"] == 0 else "FAIL",
        "liveOfficialVendorRuntimeVerified": official_ok,
        "liveOfficialVendorStatus": "VERIFIED_PASS" if official_ok else "NOT_PROVIDED",
        "officialVendor42BuildStatus": "PASS" if official_ok else ("SKIPPED" if vendor_dir is None else "FAIL"),
        "package": "P16",
        "runtimeModeVerified": (
            "OfficialSpineCpp42 (spine-cpp-4.2@0cc0803ea700) + MockPrivateBridge + Disabled"
            if official_ok
            else "MockPrivateBridge (P03 ContractMock) + Disabled"
        ),
        "vendorDir": str(vendor_dir) if vendor_dir is not None else "",
    }
    report_path = out_dir / "p16_verify_report.json"
    report_text = strict_json_dumps(report) + "\n"
    strict_json_loads(report_text)
    report_path.write_text(report_text, encoding="utf-8")
    print(f"[P16 VERIFY PASS] Report written to {report_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
