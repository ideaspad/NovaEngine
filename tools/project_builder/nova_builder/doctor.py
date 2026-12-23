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


def _default_which(name: str, path_env: str | None) -> str | None:
    return shutil.which(name, path=path_env)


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
    except (OSError, subprocess.TimeoutExpired) as exc:
        return 1, str(exc)
    out = completed.stdout.decode("utf-8", errors="replace").strip()
    first_line = out.splitlines()[0].strip() if out else ""
    return completed.returncode, first_line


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
        resolved = which_fn(name, path_env)
        if resolved:
            return resolved
    for candidate in extra_files:
        if candidate.is_file():
            return str(candidate)
    return None


def _probe_version(
    exe: str,
    flag: str,
    probe_fn: ProbeFn,
) -> str | None:
    rc, line = probe_fn([exe, flag])
    if rc == 0 and line:
        return line
    return line if line else None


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
    exe = _find_tool(("cmake",), path_env, which_fn)
    if not exe:
        return _check_entry(
            "cmake",
            "CMake",
            status="missing",
            found=False,
            hint="Install CMake 3.24+ (https://cmake.org/download/) and add it to PATH.",
        )
    return _check_entry(
        "cmake",
        "CMake",
        status="ok",
        found=True,
        version=_probe_version(exe, "--version", probe_fn),
        path=exe,
    )


def _check_ninja(path_env: str | None, which_fn: WhichFn, probe_fn: ProbeFn) -> dict[str, Any]:
    exe = _find_tool(("ninja",), path_env, which_fn)
    if not exe:
        return _check_entry(
            "ninja",
            "Ninja",
            status="warn",
            found=False,
            hint="Install Ninja (optional but recommended for fast CMake builds) and add it to PATH.",
        )
    return _check_entry(
        "ninja",
        "Ninja",
        status="ok",
        found=True,
        version=_probe_version(exe, "--version", probe_fn),
        path=exe,
    )


def _check_node(path_env: str | None, which_fn: WhichFn, probe_fn: ProbeFn) -> dict[str, Any]:
    exe = _find_tool(("node",), path_env, which_fn)
    if not exe:
        return _check_entry(
            "node",
            "Node.js",
            status="missing",
            found=False,
            hint="Install Node.js 18+ (required for Web WASM smoke tests and JS script-check runners).",
        )
    return _check_entry(
        "node",
        "Node.js",
        status="ok",
        found=True,
        version=_probe_version(exe, "--version", probe_fn),
        path=exe,
    )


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
    cl_exe = _find_tool(("cl",), path_env, which_fn)
    if cl_exe:
        _, banner = probe_fn([cl_exe])
        return _check_entry(
            "msvc",
            "MSVC (cl.exe)",
            status="ok",
            found=True,
            version=banner or "cl.exe available",
            path=cl_exe,
        )
    # Check if Visual Studio is installed via vswhere without mutating anything.
    prog_x86 = env.get("ProgramFiles(x86)", r"C:\Program Files (x86)")
    vswhere = Path(prog_x86) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    if vswhere.is_file():
        rc, vs_path = probe_fn([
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
        hint="Install Visual Studio 2022 Build Tools with 'Desktop development with C++' (x64) and activate vcvars64.bat.",
    )


def _check_clang(path_env: str | None, which_fn: WhichFn, probe_fn: ProbeFn) -> dict[str, Any]:
    exe = _find_tool(("clang++", "clang"), path_env, which_fn)
    if not exe:
        return _check_entry(
            "clang",
            "Clang / LLVM",
            status="missing",
            found=False,
            hint="Install LLVM/Clang and add clang++ to PATH (optional on Windows when MSVC is installed).",
        )
    return _check_entry(
        "clang",
        "Clang / LLVM",
        status="ok",
        found=True,
        version=_probe_version(exe, "--version", probe_fn),
        path=exe,
    )


def _check_emscripten(
    path_env: str | None,
    env: dict[str, str],
    which_fn: WhichFn,
    probe_fn: ProbeFn,
) -> dict[str, Any]:
    extra: list[Path] = []
    emsdk = env.get("EMSDK", "").strip()
    if emsdk:
        for rel in ("upstream/emscripten/em++.bat", "upstream/emscripten/em++", "upstream/emscripten/emcc.bat", "upstream/emscripten/emcc"):
            extra.append(Path(emsdk) / rel)
    exe = _find_tool(("em++", "emcc"), path_env, which_fn, tuple(extra))
    if not exe:
        return _check_entry(
            "emscripten",
            "Emscripten (em++/emcc)",
            status="missing",
            found=False,
            hint="Install emsdk (https://emscripten.org/) and activate emsdk_env (or set EMSDK / PATH) for Web --compile-native.",
        )
    return _check_entry(
        "emscripten",
        "Emscripten (em++/emcc)",
        status="ok",
        found=True,
        version=_probe_version(exe, "--version", probe_fn),
        path=exe,
    )


def _check_slang(
    path_env: str | None,
    env: dict[str, str],
    which_fn: WhichFn,
    probe_fn: ProbeFn,
) -> dict[str, Any]:
    extra: list[Path] = []
    for var in ("SLANG_DIR", "VULKAN_SDK", "NOVA_VULKAN_SDK"):
        val = env.get(var, "").strip()
        if val:
            base = Path(val)
            extra.extend((base / "bin" / "slangc.exe", base / "Bin" / "slangc.exe", base / "bin" / "slangc"))
    exe = _find_tool(("slangc",), path_env, which_fn, tuple(extra))
    if not exe:
        return _check_entry(
            "slang",
            "Slang (slangc)",
            status="missing",
            found=False,
            hint="Install Slang (slangc) and add it to PATH or set SLANG_DIR/VULKAN_SDK for custom shader compilation.",
        )
    return _check_entry(
        "slang",
        "Slang (slangc)",
        status="ok",
        found=True,
        version=_probe_version(exe, "-v", probe_fn),
        path=exe,
    )


def _check_dxc(
    path_env: str | None,
    env: dict[str, str],
    which_fn: WhichFn,
    probe_fn: ProbeFn,
) -> dict[str, Any]:
    extra: list[Path] = []
    for var in ("VULKAN_SDK", "NOVA_VULKAN_SDK", "DXC_DIR"):
        val = env.get(var, "").strip()
        if val:
            base = Path(val)
            extra.extend((base / "Bin" / "dxc.exe", base / "bin" / "dxc.exe", base / "bin" / "dxc"))
    exe = _find_tool(("dxc",), path_env, which_fn, tuple(extra))
    if not exe:
        return _check_entry(
            "dxc",
            "DirectX Shader Compiler (dxc)",
            status="missing",
            found=False,
            hint="Install Windows 10/11 SDK or DirectX Shader Compiler (dxc) and add it to PATH for Windows D3D12 DXIL.",
        )
    return _check_entry(
        "dxc",
        "DirectX Shader Compiler (dxc)",
        status="ok",
        found=True,
        version=_probe_version(exe, "--version", probe_fn),
        path=exe,
    )


def _check_android_sdk(env: dict[str, str]) -> dict[str, Any]:
    sdk_raw = env.get("ANDROID_SDK_ROOT") or env.get("ANDROID_HOME") or ""
    sdk_raw = sdk_raw.strip()
    if not sdk_raw:
        return _check_entry(
            "android_sdk",
            "Android SDK",
            status="missing",
            found=False,
            hint="Install Android SDK Command-line Tools (API 29-34) and set ANDROID_SDK_ROOT (or ANDROID_HOME).",
        )
    sdk_path = Path(sdk_raw)
    if not sdk_path.is_dir():
        return _check_entry(
            "android_sdk",
            "Android SDK",
            status="missing",
            found=False,
            path=sdk_raw,
            hint=f"ANDROID_SDK_ROOT/ANDROID_HOME points to missing directory '{sdk_raw}'. Update env var to a valid Android SDK.",
        )
    has_platforms = (sdk_path / "platforms").is_dir() or (sdk_path / "platform-tools").is_dir()
    return _check_entry(
        "android_sdk",
        "Android SDK",
        status="ok" if has_platforms else "warn",
        found=True,
        version="detected" if has_platforms else "directory present (platforms/platform-tools not found)",
        path=str(sdk_path),
        hint=None if has_platforms else "Install Android SDK platform-tools and API 34 platform via sdkmanager.",
    )


def _check_android_ndk(env: dict[str, str]) -> dict[str, Any]:
    ndk_path: Path | None = None
    for var in ("ANDROID_NDK_HOME", "ANDROID_NDK_ROOT", "NDK_ROOT"):
        raw = env.get(var, "").strip()
        if raw:
            cand = Path(raw)
            if cand.is_dir():
                ndk_path = cand
                break
    if ndk_path is None:
        sdk_raw = (env.get("ANDROID_SDK_ROOT") or env.get("ANDROID_HOME") or "").strip()
        if sdk_raw:
            ndk_parent = Path(sdk_raw) / "ndk"
            if ndk_parent.is_dir():
                versions = sorted((p for p in ndk_parent.iterdir() if p.is_dir()), reverse=True)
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
    if not toolchain_cmake.is_file():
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
    rc, ver_line = probe_fn([xcodebuild, "-version"])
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
        sdk_rc, sdk_ver = probe_fn([xcrun, "--sdk", "iphoneos", "--show-sdk-version"])
        if sdk_rc == 0 and sdk_ver:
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
