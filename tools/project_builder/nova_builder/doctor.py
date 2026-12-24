"""C25 Developer Experience: Read-only environment inspector (`nova_build.py doctor [--json]`).

Inspects local host toolchains without mutating the filesystem and reports
per-target readiness across Web, Windows, Android, iOS, and Headless targets.
"""
from __future__ import annotations

import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
from typing import Any, Callable


ProbeFn = Callable[[list[str]], tuple[int, str]]
WhichFn = Callable[[str, str | None], str | None]


def _safe_is_file(path: Path) -> bool:
    try:
        return path.is_file()
    except (OSError, ValueError):
        return False


def _safe_is_dir(path: Path) -> bool:
    try:
        return path.is_dir()
    except (OSError, ValueError):
        return False


def _safe_iterdir(path: Path) -> list[Path]:
    try:
        return list(path.iterdir())
    except (OSError, ValueError):
        return []


def _default_which(name: str, path_env: str | None) -> str | None:
    try:
        return shutil.which(name, path=path_env)
    except (OSError, ValueError):
        return None


def _default_probe(argv: list[str]) -> tuple[int, str]:
    """Run a strictly read-only version probe with shell=False and a short timeout."""
    cmd = list(argv)
    if os.name == "nt" and cmd and cmd[0].lower().endswith((".bat", ".cmd")):
        cmd = ["cmd", "/c", *cmd]
    try:
        completed = subprocess.run(
            cmd,
            shell=False,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=5,
            check=False,
        )
    except (OSError, ValueError, subprocess.TimeoutExpired) as exc:
        return 1, str(exc)
    out = completed.stdout.decode("utf-8", errors="replace").strip()
    first_line = out.splitlines()[0].strip() if out else ""
    return completed.returncode, first_line


def _safe_which(which_fn: WhichFn, name: str, path_env: str | None) -> str | None:
    try:
        resolved = which_fn(name, path_env)
    except (OSError, ValueError, TypeError):
        return None
    if not isinstance(resolved, str) or not resolved.strip() or "\x00" in resolved:
        return None
    return resolved


def _safe_probe(probe_fn: ProbeFn, argv: list[str]) -> tuple[int, str]:
    try:
        rc, out = probe_fn(argv)
    except (OSError, ValueError, TypeError, subprocess.SubprocessError) as exc:
        return 1, str(exc)
    return int(rc), str(out or "").strip()


def _check_entry(
    tool_id: str,
    name: str,
    *,
    status: str,
    found: bool,
    version: str | None = None,
    path: str | None = None,
    hint: str | None = None,
) -> dict[str, Any]:
    return {
        "id": tool_id,
        "name": name,
        "status": status,
        "found": found,
        "version": version,
        "path": path,
        "hint": hint,
    }


def _find_tool(
    candidates: tuple[str, ...],
    path_env: str | None,
    which_fn: WhichFn,
    extra_files: tuple[Path, ...] = (),
) -> str | None:
    for name in candidates:
        resolved = _safe_which(which_fn, name, path_env)
        if resolved:
            return resolved
    for candidate in extra_files:
        if _safe_is_file(candidate):
            return str(candidate)
    return None


def _probe_version_checked(
    exe: str,
    flag: str,
    probe_fn: ProbeFn,
) -> tuple[bool, str | None, str | None]:
    """Run version probe and distinguish healthy invocation (rc==0) from broken shims/errors."""
    rc, line = _safe_probe(probe_fn, [exe, flag])
    if rc == 0:
        return True, (line if line else None), None
    err_detail = line or f"exit code {rc}"
    return False, None, f"Probe '{Path(exe).name} {flag}' failed ({err_detail})"


def _probe_version(
    exe: str,
    flag: str,
    probe_fn: ProbeFn,
) -> str | None:
    ok, ver, _ = _probe_version_checked(exe, flag, probe_fn)
    return ver if ok else None


def _check_cli_tool(
    tool_id: str,
    name: str,
    exe: str,
    flag: str,
    probe_fn: ProbeFn,
    *,
    fallback_hint: str,
) -> dict[str, Any]:
    ok, ver, err = _probe_version_checked(exe, flag, probe_fn)
    if not ok:
        return _check_entry(
            tool_id,
            name,
            status="warn",
            found=False,
            version=None,
            path=exe,
            hint=f"{err}. {fallback_hint}",
        )
    return _check_entry(
        tool_id,
        name,
        status="ok",
        found=True,
        version=ver,
        path=exe,
    )


def _check_python(version_info: tuple[int, int, int] | None = None) -> dict[str, Any]:
    ver = version_info or (sys.version_info.major, sys.version_info.minor, sys.version_info.micro)
    ver_str = f"{ver[0]}.{ver[1]}.{ver[2]}"
    ok = (ver[0], ver[1]) >= (3, 11)
    return _check_entry(
        "python",
        "Python 3.11+",
        status="ok" if ok else "missing",
        found=ok,
        version=ver_str,
        path=sys.executable,
        hint=None if ok else "Install Python 3.11 or newer and ensure 'python' resolves to it.",
    )


def _check_cmake(path_env: str | None, which_fn: WhichFn, probe_fn: ProbeFn) -> dict[str, Any]:
    hint = "Install CMake 3.24+ (https://cmake.org/download/) and add it to PATH."
    exe = _find_tool(("cmake",), path_env, which_fn)
    if not exe:
        return _check_entry("cmake", "CMake", status="missing", found=False, hint=hint)
    return _check_cli_tool("cmake", "CMake", exe, "--version", probe_fn, fallback_hint=hint)


def _check_ninja(path_env: str | None, which_fn: WhichFn, probe_fn: ProbeFn) -> dict[str, Any]:
    hint = "Install Ninja (optional but recommended for fast CMake builds) and add it to PATH."
    exe = _find_tool(("ninja",), path_env, which_fn)
    if not exe:
        return _check_entry("ninja", "Ninja", status="warn", found=False, hint=hint)
    return _check_cli_tool("ninja", "Ninja", exe, "--version", probe_fn, fallback_hint=hint)


def _check_node(path_env: str | None, which_fn: WhichFn, probe_fn: ProbeFn) -> dict[str, Any]:
    hint = "Install Node.js 18+ (required for Web WASM smoke tests and JS script-check runners)."
    exe = _find_tool(("node",), path_env, which_fn)
    if not exe:
        return _check_entry("node", "Node.js", status="missing", found=False, hint=hint)
    return _check_cli_tool("node", "Node.js", exe, "--version", probe_fn, fallback_hint=hint)


def _check_msvc(
    plat: str,
    path_env: str | None,
    env: dict[str, str],
    which_fn: WhichFn,
    probe_fn: ProbeFn,
) -> dict[str, Any]:
    if plat != "win32":
        return _check_entry(
            "msvc",
            "MSVC (cl.exe)",
            status="not_applicable",
            found=False,
            hint="MSVC x64 builds require a Windows host.",
        )
    install_hint = "Install Visual Studio 2022 Build Tools with 'Desktop development with C++' (x64) and activate vcvars64.bat."
    cl_exe = _find_tool(("cl",), path_env, which_fn)
    if cl_exe:
        rc, banner = _safe_probe(probe_fn, [cl_exe])
        if rc != 0:
            return _check_entry(
                "msvc",
                "MSVC (cl.exe)",
                status="warn",
                found=False,
                version=None,
                path=cl_exe,
                hint=f"Probe 'cl.exe' failed ({banner or f'exit code {rc}'}). {install_hint}",
            )
        return _check_entry(
            "msvc",
            "MSVC (cl.exe)",
            status="ok",
            found=True,
            version=banner or "cl.exe available",
            path=cl_exe,
        )
    # Check if Visual Studio is installed via vswhere without mutating anything.
    prog_x86 = (env.get("ProgramFiles(x86)") or "").strip() or r"C:\Program Files (x86)"
    if "\x00" not in prog_x86:
        vswhere = Path(prog_x86) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
        if _safe_is_file(vswhere):
            rc, vs_path = _safe_probe(probe_fn, [
                str(vswhere),
                "-latest",
                "-requires",
                "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                "-property",
                "installationPath",
            ])
            if rc == 0 and vs_path:
                return _check_entry(
                    "msvc",
                    "MSVC (cl.exe)",
                    status="warn",
                    found=False,
                    version=f"VS installed at {vs_path}",
                    path=vs_path,
                    hint="Open 'x64 Native Tools Command Prompt for VS' or run vcvars64.bat before compiling Windows targets.",
                )
    return _check_entry(
        "msvc",
        "MSVC (cl.exe)",
        status="missing",
        found=False,
        hint=install_hint,
    )


def _check_clang(path_env: str | None, which_fn: WhichFn, probe_fn: ProbeFn) -> dict[str, Any]:
    hint = "Install LLVM/Clang and add clang++ to PATH (optional on Windows when MSVC is installed)."
    exe = _find_tool(("clang++", "clang"), path_env, which_fn)
    if not exe:
        return _check_entry("clang", "Clang / LLVM", status="missing", found=False, hint=hint)
    return _check_cli_tool("clang", "Clang / LLVM", exe, "--version", probe_fn, fallback_hint=hint)


def _check_emscripten(
    path_env: str | None,
    env: dict[str, str],
    which_fn: WhichFn,
    probe_fn: ProbeFn,
) -> dict[str, Any]:
    hint = "Install emsdk (https://emscripten.org/) and activate emsdk_env (or set EMSDK / PATH) for Web --compile-native."
    extra: list[Path] = []
    emsdk = env.get("EMSDK", "").strip()
    if emsdk and "\x00" not in emsdk:
        for rel in ("upstream/emscripten/em++.bat", "upstream/emscripten/em++", "upstream/emscripten/emcc.bat", "upstream/emscripten/emcc"):
            extra.append(Path(emsdk) / rel)
    exe = _find_tool(("em++", "emcc"), path_env, which_fn, tuple(extra))
    if not exe:
        return _check_entry("emscripten", "Emscripten (em++/emcc)", status="missing", found=False, hint=hint)
    return _check_cli_tool("emscripten", "Emscripten (em++/emcc)", exe, "--version", probe_fn, fallback_hint=hint)


def _check_slang(
    path_env: str | None,
    env: dict[str, str],
    which_fn: WhichFn,
    probe_fn: ProbeFn,
) -> dict[str, Any]:
    hint = "Install Slang (slangc) and add it to PATH or set SLANG_DIR/VULKAN_SDK for custom shader compilation."
    extra: list[Path] = []
    for var in ("SLANG_DIR", "VULKAN_SDK", "NOVA_VULKAN_SDK"):
        val = env.get(var, "").strip()
        if val and "\x00" not in val:
            base = Path(val)
            extra.extend((base / "bin" / "slangc.exe", base / "Bin" / "slangc.exe", base / "bin" / "slangc"))
    exe = _find_tool(("slangc",), path_env, which_fn, tuple(extra))
    if not exe:
        return _check_entry("slang", "Slang (slangc)", status="missing", found=False, hint=hint)
    return _check_cli_tool("slang", "Slang (slangc)", exe, "-v", probe_fn, fallback_hint=hint)


def _check_dxc(
    path_env: str | None,
    env: dict[str, str],
    which_fn: WhichFn,
    probe_fn: ProbeFn,
) -> dict[str, Any]:
    hint = "Install Windows 10/11 SDK or DirectX Shader Compiler (dxc) and add it to PATH for Windows D3D12 DXIL."
    extra: list[Path] = []
    for var in ("VULKAN_SDK", "NOVA_VULKAN_SDK", "DXC_DIR"):
        val = env.get(var, "").strip()
        if val and "\x00" not in val:
            base = Path(val)
            extra.extend((base / "Bin" / "dxc.exe", base / "bin" / "dxc.exe", base / "bin" / "dxc"))
    exe = _find_tool(("dxc",), path_env, which_fn, tuple(extra))
    if not exe:
        return _check_entry("dxc", "DirectX Shader Compiler (dxc)", status="missing", found=False, hint=hint)
    return _check_cli_tool("dxc", "DirectX Shader Compiler (dxc)", exe, "--version", probe_fn, fallback_hint=hint)


def _check_android_sdk(env: dict[str, str]) -> dict[str, Any]:
    sdk_raw = env.get("ANDROID_SDK_ROOT") or env.get("ANDROID_HOME") or ""
    sdk_raw = sdk_raw.strip()
    if not sdk_raw or "\x00" in sdk_raw:
        return _check_entry(
            "android_sdk",
            "Android SDK",
            status="missing",
            found=False,
            hint="Install Android SDK Command-line Tools (API 29-34) and set ANDROID_SDK_ROOT (or ANDROID_HOME).",
        )
    sdk_path = Path(sdk_raw)
    if not _safe_is_dir(sdk_path):
        return _check_entry(
            "android_sdk",
            "Android SDK",
            status="missing",
            found=False,
            path=sdk_raw,
            hint=f"ANDROID_SDK_ROOT/ANDROID_HOME points to missing directory '{sdk_raw}'. Update env var to a valid Android SDK.",
        )
    has_platforms = _safe_is_dir(sdk_path / "platforms") or _safe_is_dir(sdk_path / "platform-tools")
    return _check_entry(
        "android_sdk",
        "Android SDK",
        status="ok" if has_platforms else "warn",
        found=has_platforms,
        version="detected" if has_platforms else "directory present (platforms/platform-tools not found)",
        path=str(sdk_path),
        hint=None if has_platforms else "Install Android SDK platform-tools and API 34 platform via sdkmanager.",
    )


def _check_android_ndk(env: dict[str, str]) -> dict[str, Any]:
    ndk_path: Path | None = None
    for var in ("ANDROID_NDK_HOME", "ANDROID_NDK_ROOT", "NDK_ROOT"):
        raw = env.get(var, "").strip()
        if raw and "\x00" not in raw:
            cand = Path(raw)
            if _safe_is_dir(cand):
                ndk_path = cand
                break
    if ndk_path is None:
        sdk_raw = (env.get("ANDROID_SDK_ROOT") or env.get("ANDROID_HOME") or "").strip()
        if sdk_raw and "\x00" not in sdk_raw:
            ndk_parent = Path(sdk_raw) / "ndk"
            if _safe_is_dir(ndk_parent):
                versions = sorted((p for p in _safe_iterdir(ndk_parent) if _safe_is_dir(p)), reverse=True)
                if versions:
                    ndk_path = versions[0]
    if ndk_path is None:
        return _check_entry(
            "android_ndk",
            "Android NDK",
            status="missing",
            found=False,
            hint="Install Android NDK r26+ (arm64-v8a) and set ANDROID_NDK_HOME.",
        )
    toolchain_cmake = ndk_path / "build" / "cmake" / "android.toolchain.cmake"
    if not _safe_is_file(toolchain_cmake):
        return _check_entry(
            "android_ndk",
            "Android NDK",
            status="warn",
            found=False,
            path=str(ndk_path),
            hint=f"Android NDK directory '{ndk_path}' is missing build/cmake/android.toolchain.cmake.",
        )
    return _check_entry(
        "android_ndk",
        "Android NDK",
        status="ok",
        found=True,
        version=ndk_path.name,
        path=str(ndk_path),
    )


def _check_xcode(plat: str, path_env: str | None, which_fn: WhichFn, probe_fn: ProbeFn) -> dict[str, Any]:
    if plat != "darwin":
        return _check_entry(
            "xcode",
            "Xcode & iPhoneOS SDK",
            status="not_applicable",
            found=False,
            hint="iOS/Metal archives require a macOS host with Xcode and iPhoneOS SDK (ADR-0031).",
        )
    xcodebuild = _find_tool(("xcodebuild",), path_env, which_fn)
    if not xcodebuild:
        return _check_entry(
            "xcode",
            "Xcode & iPhoneOS SDK",
            status="missing",
            found=False,
            hint="Install Xcode from the Mac App Store and run 'xcode-select --switch /Applications/Xcode.app'.",
        )
    rc, ver_line = _safe_probe(probe_fn, [xcodebuild, "-version"])
    if rc != 0:
        return _check_entry(
            "xcode",
            "Xcode & iPhoneOS SDK",
            status="warn",
            found=False,
            path=xcodebuild,
            hint="Xcode CLI tools detected, but full Xcode.app is not active. Run 'sudo xcode-select -s /Applications/Xcode.app'.",
        )
    xcrun = _find_tool(("xcrun",), path_env, which_fn)
    sdk_suffix = ""
    if xcrun:
        sdk_rc, sdk_ver = _safe_probe(probe_fn, [xcrun, "--sdk", "iphoneos", "--show-sdk-version"])
        if sdk_rc != 0:
            return _check_entry(
                "xcode",
                "Xcode & iPhoneOS SDK",
                status="warn",
                found=False,
                version=ver_line or "Xcode",
                path=xcodebuild,
                hint="Xcode detected, but iPhoneOS SDK is missing. Install the iOS platform SDK in Xcode Settings > Platforms.",
            )
        if sdk_ver:
            sdk_suffix = f" (iPhoneOS SDK {sdk_ver})"
    return _check_entry(
        "xcode",
        "Xcode & iPhoneOS SDK",
        status="ok",
        found=True,
        version=(ver_line or "Xcode") + sdk_suffix,
        path=xcodebuild,
    )


def _target_readiness(
    *,
    name: str,
    checks_by_id: dict[str, dict[str, Any]],
    required_compile: tuple[str, ...],
    recommended: tuple[str, ...] = (),
    host_supported: bool = True,
    unsupported_reason: str | None = None,
) -> dict[str, Any]:
    py_ok = checks_by_id["python"]["status"] == "ok"
    if not host_supported:
        return {
            "target": name,
            "status": "unsupported_host" if not py_ok else "template_only",
            "hostCompileSupported": False,
            "templateReady": py_ok,
            "compileReady": False,
            "missing": [],
            "recommendedMissing": [],
            "hints": [unsupported_reason] if unsupported_reason else [],
        }
    missing = [cid for cid in required_compile if checks_by_id[cid]["status"] != "ok"]
    rec_missing = [cid for cid in recommended if checks_by_id[cid]["status"] != "ok"]
    compile_ready = py_ok and not missing
    if compile_ready:
        status = "ready"
    elif py_ok:
        status = "template_only"
    else:
        status = "missing_prereqs"
    hints: list[str] = []
    for cid in missing + rec_missing:
        hint = checks_by_id[cid].get("hint")
        if hint and hint not in hints:
            hints.append(hint)
    return {
        "target": name,
        "status": status,
        "hostCompileSupported": True,
        "templateReady": py_ok,
        "compileReady": compile_ready,
        "missing": missing,
        "recommendedMissing": rec_missing,
        "hints": hints,
    }


def run_doctor(
    *,
    env: dict[str, str] | None = None,
    platform_name: str | None = None,
    python_version: tuple[int, int, int] | None = None,
    which_fn: WhichFn | None = None,
    probe_fn: ProbeFn | None = None,
) -> dict[str, Any]:
    """Inspect local development environment without mutating disk state."""
    active_env = dict(os.environ if env is None else env)
    plat = platform_name or sys.platform
    path_env = active_env.get("PATH")
    which = which_fn or _default_which
    probe = probe_fn or _default_probe

    checks = [
        _check_python(python_version),
        _check_cmake(path_env, which, probe),
        _check_ninja(path_env, which, probe),
        _check_node(path_env, which, probe),
        _check_msvc(plat, path_env, active_env, which, probe),
        _check_clang(path_env, which, probe),
        _check_emscripten(path_env, active_env, which, probe),
        _check_slang(path_env, active_env, which, probe),
        _check_dxc(path_env, active_env, which, probe),
        _check_android_sdk(active_env),
        _check_android_ndk(active_env),
        _check_xcode(plat, path_env, which, probe),
    ]
    by_id = {c["id"]: c for c in checks}

    # Headless native compiler check: MSVC on Windows or Clang on any OS.
    has_cpp_compiler = by_id["msvc"]["status"] == "ok" or by_id["clang"]["status"] == "ok"
    headless_req = ("python", "cmake", "msvc") if (plat == "win32" and not by_id["clang"]["found"]) else ("python", "cmake", "clang")
    if has_cpp_compiler:
        headless_req = ("python", "cmake")

    targets = {
        "web": _target_readiness(
            name="web",
            checks_by_id=by_id,
            required_compile=("python", "cmake", "emscripten", "node"),
            recommended=("ninja", "slang"),
        ),
        "windows": _target_readiness(
            name="windows",
            checks_by_id=by_id,
            required_compile=("python", "cmake", "msvc", "dxc"),
            recommended=("ninja", "slang"),
            host_supported=(plat == "win32"),
            unsupported_reason="Windows D3D12 native compilation requires a Windows x64 host with MSVC + Windows SDK/DXC (template export still works).",
        ),
        "android": _target_readiness(
            name="android",
            checks_by_id=by_id,
            required_compile=("python", "cmake", "android_sdk", "android_ndk"),
            recommended=("ninja", "slang"),
        ),
        "ios": _target_readiness(
            name="ios",
            checks_by_id=by_id,
            required_compile=("python", "cmake", "xcode"),
            recommended=("slang",),
            host_supported=(plat == "darwin"),
            unsupported_reason="iOS Metal archives require a macOS host with Xcode and iPhoneOS SDK (template export still works).",
        ),
        "headless": _target_readiness(
            name="headless",
            checks_by_id=by_id,
            required_compile=headless_req,
            recommended=("ninja",),
        ),
    }

    py_ver = python_version or (sys.version_info.major, sys.version_info.minor, sys.version_info.micro)
    ready_targets = sorted(t for t, info in targets.items() if info["compileReady"])
    template_only_targets = sorted(
        t for t, info in targets.items() if info["templateReady"] and not info["compileReady"]
    )
    return {
        "schemaVersion": 1,
        "ok": by_id["python"]["status"] == "ok",
        "host": {
            "platform": plat,
            "os": platform.system(),
            "machine": platform.machine(),
            "pythonVersion": f"{py_ver[0]}.{py_ver[1]}.{py_ver[2]}",
        },
        "checks": checks,
        "targets": targets,
        "summary": {
            "readyTargets": ready_targets,
            "templateOnlyTargets": template_only_targets,
        },
    }


def format_doctor_report(report: dict[str, Any]) -> str:
    """Format a readable terminal summary of toolchain checks and per-target readiness."""
    host = report["host"]
    lines = [
        f"NovaEngine Doctor ({host['platform']} / {host['machine']}, Python {host['pythonVersion']})",
        "",
        "Toolchain Checks:",
    ]
    badge_map = {"ok": "OK", "warn": "WARN", "missing": "MISSING", "not_applicable": "N/A"}
    for chk in report["checks"]:
        badge = badge_map.get(chk["status"], chk["status"].upper())
        detail = chk["version"] or chk["path"] or ""
        suffix = f" - {detail}" if detail else ""
        lines.append(f"  [{badge:<7}] {chk['name']}{suffix}")
        if chk["status"] in ("missing", "warn") and chk.get("hint"):
            lines.append(f"            hint: {chk['hint']}")

    lines.append("")
    lines.append("Target Readiness:")
    for tname in ("web", "windows", "android", "ios", "headless"):
        info = report["targets"][tname]
        badge = info["status"].upper()
        missing = f" (missing: {', '.join(info['missing'])})" if info["missing"] else ""
        lines.append(f"  {tname:<10} [{badge}]{missing}")
        if not info["compileReady"] and info["hints"]:
            lines.append(f"             -> {info['hints'][0]}")
    return "\n".join(lines)
