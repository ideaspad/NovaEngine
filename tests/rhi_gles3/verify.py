#!/usr/bin/env python3
"""Verification for Android Native OpenGL ES 3.0 + EGL RHI Backend (engine/platform/gles3)."""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
GLES3_DIR = ROOT / "engine/platform/gles3"
SCAN_DIRS = (GLES3_DIR, HERE)
DEFAULT_OUT = Path("C:/AA/.temp/NovaEngine/RHI-GLES3/rhi-gles3-20261215")
DEFAULT_NDK = Path("D:/Android/Sdk/ndk/28.2.13676358")
DEFAULT_TC = Path("C:/AA/.temp/NovaEngine/TASK-008-03/toolchain")

BANNED_STL = re.compile(
    r"#\s*include\s*<(?:vector|string|string_view|map|unordered_map|set|unordered_set|"
    r"memory|algorithm|functional|iostream|sstream|fstream|deque|list|queue|stack|optional|variant|any|regex)>",
    re.I,
)
STL_SYMBOL = re.compile(r"std::(?:vector|basic_string|map|unordered_map|function|shared_ptr|unique_ptr)<")
FORBIDDEN_HEADER_LEAK = re.compile(r"[/\\](EGL[/\\]egl\.h|GLES3[/\\]gl3\.h|android[/\\]native_window\.h|windows\.h)", re.I)


def run(cmd: list[str], env: dict[str, str], log: Path, timeout: int = 240) -> tuple[int, str]:
    p = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
    text = p.stdout.decode("utf-8", errors="replace")
    log.write_text(f"$ {' '.join(cmd)}\nexit={p.returncode}\n\n{text}", encoding="utf-8")
    return p.returncode, text


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    args = parser.parse_args()
    out = args.output.resolve()
    if out.is_relative_to(ROOT):
        parser.error("--output must be outside the repository")
    if out.exists():
        shutil.rmtree(out)
    logs = out / "logs"
    logs.mkdir(parents=True, exist_ok=True)

    tc = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT", str(DEFAULT_TC)))
    ndk = Path(os.environ.get("ANDROID_NDK_ROOT", str(DEFAULT_NDK)))
    ndk_bin = ndk / "toolchains/llvm/prebuilt/windows-x86_64/bin"
    env = dict(os.environ, TEMP=str(out), TMP=str(out), TMPDIR=str(out), PYTHONDONTWRITEBYTECODE="1")
    clean_path = [p for p in env.get("PATH", "").split(";") if p and not p.upper().startswith("F:")]
    env["PATH"] = ";".join([str(tc / "w64devkit/bin"), str(tc), str(ndk_bin)] + clean_path)

    checks: list[dict] = []

    def rec(ok: bool, msg: str) -> None:
        checks.append({"ok": bool(ok), "message": msg})
        print(("PASS " if ok else "FAIL ") + msg, flush=True)

    # 1. Zero-STL scan
    cpp_files = sorted(
        p for d in SCAN_DIRS for p in d.rglob("*")
        if p.is_file() and p.suffix.lower() in {".hpp", ".h", ".cpp", ".c"}
    )
    stl_hits = [str(p.relative_to(ROOT)) for p in cpp_files if BANNED_STL.search(p.read_text(encoding="utf-8"))]
    rec(not stl_hits, f"zero-STL scan files={len(cpp_files)} violations={len(stl_hits)}")

    # 2. Standalone header compiles (host g++ & Android NDK clang++ aarch64)
    gpp = str(tc / "w64devkit/bin/g++.exe")
    ndk_clang = str(ndk_bin / "clang++.exe")
    includes = [f"-I{GLES3_DIR}", f"-I{ROOT / 'engine/rendering/rhi'}", f"-I{ROOT / 'engine/foundation'}"]
    probe_dir = out / "probes"
    probe_dir.mkdir(parents=True, exist_ok=True)
    src = probe_dir / "hdr_gles3.cpp"
    src.write_text('#include "gles3_device.hpp"\nint main() { return 0; }\n', encoding="utf-8")
    rc, txt = run([gpp, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions",
                   "-fno-rtti", "-H", "-fsyntax-only", *includes, str(src)], env, logs / "hdr_gpp.log")
    rec(rc == 0 and not FORBIDDEN_HEADER_LEAK.search(txt),
        "standalone header gles3_device.hpp on g++ (zero EGL/GLES3/OS header leak)")
    rc2, txt2 = run([ndk_clang, "--target=aarch64-linux-android29", "-std=c++20", "-O2",
                     "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti", "-H",
                     "-fsyntax-only", *includes, str(src)], env, logs / "hdr_ndk.log")
    rec(rc2 == 0 and not FORBIDDEN_HEADER_LEAK.search(txt2),
        "standalone header gles3_device.hpp on Android NDK clang++ aarch64 (zero EGL/GLES3/OS header leak)")

    # 3. Native Windows build & full contract test execution
    win_build = out / "win64"
    rc, _ = run(["cmake", "-G", "Ninja", "-S", HERE.as_posix(), "-B", win_build.as_posix(),
                 "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_CXX_COMPILER={Path(gpp).as_posix()}"],
                env, logs / "win_cfg.log")
    rec(rc == 0, "Windows native configure exit=0")
    rc, _ = run(["cmake", "--build", win_build.as_posix()], env, logs / "win_build.log")
    rec(rc == 0, "Windows native build exit=0")

    win_exe = win_build / "nova_rhi_gles3_tests.exe"
    if win_exe.is_file():
        rc, run_out = run([str(win_exe)], env, logs / "win_run.log", timeout=60)
        rec(rc == 0 and "failures=0 leaks=0" in run_out, f"Windows GLES3 contract test suite exit={rc}")
        for line in run_out.splitlines():
            if line.startswith("NOVA_RHI_GLES3_TESTS"):
                print("  " + line, flush=True)
        objdump = str(tc / "w64devkit/bin/objdump.exe")
        rc_imp, imp_txt = run([objdump, "-p", str(win_exe)], env, logs / "win_imports.log")
        dlls = sorted({m.group(1).lower() for m in re.finditer(r"DLL Name:\s*(\S+)", imp_txt)})
        rec(rc_imp == 0 and set(dlls) <= {"kernel32.dll", "msvcrt.dll"}, f"Windows PE imports clean: {dlls}")
    else:
        rec(False, "Windows native executable missing")

    # 4. Android NDK 28 Dual-ABI (arm64-v8a + armeabi-v7a) build + real shared .so ELF/NEEDED/symbol audit
    toolchain_cmake = (ndk / "build/cmake/android.toolchain.cmake").as_posix()
    readelf = str(ndk_bin / "llvm-readelf.exe")
    llvm_nm = str(ndk_bin / "llvm-nm.exe")
    req_syms = [
        "eglGetDisplay", "eglInitialize", "eglChooseConfig", "eglCreateWindowSurface",
        "eglCreateContext", "eglMakeCurrent", "eglSwapBuffers",
        "glGenBuffers", "glTexStorage2D", "glGenSamplers", "glBindFramebuffer",
        "glDrawElementsInstanced", "glCopyBufferSubData", "glReadPixels",
    ]
    for abi, expected_machine in [("arm64-v8a", "AArch64"), ("armeabi-v7a", "ARM")]:
        abuild = out / f"android-{abi}"
        rc, _ = run([
            "cmake", "-G", "Ninja", "-S", HERE.as_posix(), "-B", abuild.as_posix(),
            f"-DCMAKE_TOOLCHAIN_FILE={toolchain_cmake}",
            f"-DANDROID_ABI={abi}",
            "-DANDROID_PLATFORM=android-29",
            "-DCMAKE_BUILD_TYPE=Release",
        ], env, logs / f"android_{abi}_cfg.log")
        rec(rc == 0, f"Android {abi} configure exit=0")
        rc, _ = run(["cmake", "--build", abuild.as_posix()], env, logs / f"android_{abi}_build.log")
        rec(rc == 0, f"Android {abi} build libnova_rhi_gles3.a + .so exit=0")

        so_path = abuild / "libnova_rhi_gles3_android_probe.so"
        rec(so_path.is_file(), f"Android {abi} libnova_rhi_gles3_android_probe.so exists ({so_path.stat().st_size if so_path.is_file() else 0} B)")
        rc_elf, elf_txt = run([readelf, "-h", str(so_path)], env, logs / f"android_{abi}_elf.log")
        rec(rc_elf == 0 and expected_machine in elf_txt, f"Android {abi} ELF machine == {expected_machine}")
        rc_dyn, dyn_txt = run([readelf, "-d", str(so_path)], env, logs / f"android_{abi}_dyn.log")
        needed = sorted(re.findall(r"Shared library:\s*\[([^\]]+)\]", dyn_txt))
        has_egl_gles = "libEGL.so" in needed and "libGLESv3.so" in needed
        no_cpp_rt = not any(lib.startswith(("libc++", "libstdc++")) for lib in needed)
        rec(rc_dyn == 0 and has_egl_gles and no_cpp_rt, f"Android {abi} ELF NEEDED clean: {needed}")
        archive = abuild / "gles3/libnova_rhi_gles3.a"
        rc_nm, nm_txt = run([llvm_nm, "-C", str(archive)], env, logs / f"android_{abi}_nm.log")
        missing_syms = [s for s in req_syms if s not in nm_txt]
        has_stl = bool(STL_SYMBOL.search(nm_txt))
        rec(rc_nm == 0 and not missing_syms and not has_stl,
            f"Android {abi} libnova_rhi_gles3.a binds all {len(req_syms)} EGL/GLES3 APIs & zero STL (missing={missing_syms})")

    summary = {"checks": len(checks), "passed": sum(1 for c in checks if c["ok"]),
               "failed": sum(1 for c in checks if not c["ok"]), "details": checks}
    (out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(f"RESULT {'PASS' if summary['failed'] == 0 else 'FAIL'} {summary['passed']}/{summary['checks']}", flush=True)
    return 0 if summary["failed"] == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
