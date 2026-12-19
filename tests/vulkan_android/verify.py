#!/usr/bin/env python3
"""Verification for Android Native Vulkan Surface & Swapchain Host (engine/platform/vulkan_android)."""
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
VK_DIR = ROOT / "engine/platform/vulkan_android"
SCAN_DIRS = (VK_DIR, HERE)
DEFAULT_OUT = Path("C:/AA/.temp/NovaEngine/VULKAN-ANDROID/vulkan-android-20261215")
DEFAULT_NDK = Path("D:/Android/Sdk/ndk/28.2.13676358")
DEFAULT_TC = Path("C:/AA/.temp/NovaEngine/TASK-008-03/toolchain")

BANNED_STL = re.compile(
    r"#\s*include\s*<(?:vector|string|string_view|map|unordered_map|set|unordered_set|"
    r"memory|algorithm|functional|iostream|sstream|fstream|deque|list|queue|stack|optional|variant|any|regex)>",
    re.I,
)
STL_SYMBOL = re.compile(r"std::(?:__\w+::)?(?:vector|basic_string|map|unordered_map|function|shared_ptr|unique_ptr)<")
FORBIDDEN_LEAK = re.compile(r"[/\\](vulkan[/\\]vulkan.*\.h|android[/\\]native_window\.h|windows\.h)", re.I)


def run(cmd: list[str], env: dict[str, str], log: Path, timeout: int = 240) -> tuple[int, str]:
    p = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
    txt = p.stdout.decode("utf-8", errors="replace")
    log.write_text(f"$ {' '.join(cmd)}\nexit={p.returncode}\n\n{txt}", encoding="utf-8")
    return p.returncode, txt


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    args = parser.parse_args()
    out = args.output.resolve()
    if out.is_relative_to(ROOT):
        parser.error("--output must be outside the repository")
    if out.exists() and any(out.iterdir()):
        parser.error("--output must be a new or empty directory")
    logs = out / "logs"
    logs.mkdir(parents=True, exist_ok=True)

    tc = Path(os.environ.get("NOVA_TOOLCHAIN_ROOT", str(DEFAULT_TC)))
    ndk = Path(os.environ.get("ANDROID_NDK_ROOT", str(DEFAULT_NDK)))
    ndk_bin = ndk / "toolchains/llvm/prebuilt/windows-x86_64/bin"
    env = dict(os.environ, TEMP=str(out), TMP=str(out), TMPDIR=str(out), PYTHONDONTWRITEBYTECODE="1")
    env["PATH"] = os.pathsep.join([str(tc / "w64devkit/bin"), str(tc), str(ndk_bin), env["PATH"]])
    vma = env.get("NOVA_VMA_INCLUDE", "")
    if not vma or not (Path(vma) / "vk_mem_alloc.h").is_file():
        parser.error("NOVA_VMA_INCLUDE must contain vk_mem_alloc.h")

    checks: list[dict] = []

    def rec(ok: bool, msg: str) -> None:
        checks.append({"ok": bool(ok), "message": msg})
        print(("PASS " if ok else "FAIL ") + msg, flush=True)

    cpp_files = sorted(
        p for d in SCAN_DIRS for p in d.rglob("*")
        if p.is_file() and p.suffix.lower() in {".hpp", ".h", ".cpp", ".c"}
    )
    stl_hits = [str(p.relative_to(ROOT)) for p in cpp_files if BANNED_STL.search(p.read_text(encoding="utf-8"))]
    rec(not stl_hits, f"zero-STL scan files={len(cpp_files)} violations={len(stl_hits)}")

    gpp = str(tc / "w64devkit/bin/g++.exe")
    ndk_clang = str(ndk_bin / "clang++.exe")
    includes = [f"-I{VK_DIR}", f"-I{ROOT / 'engine/rendering/rhi'}", f"-I{ROOT / 'engine/foundation'}"]
    probe_dir = out / "probes"
    probe_dir.mkdir(parents=True, exist_ok=True)
    src = probe_dir / "hdr_vk_android.cpp"
    src.write_text('#include "android_vulkan_surface.hpp"\nint main() { return 0; }\n', encoding="utf-8")
    msvc = not Path(gpp).is_file()
    if msvc:
        if not shutil.which("cl"):
            parser.error("run in an x64 Native Tools command prompt or set NOVA_TOOLCHAIN_ROOT to w64devkit parent")
        hdr = ["cl", "/nologo", "/std:c++20", "/W4", "/WX", "/utf-8", "/GR-", "/EHs-c-",
               "/showIncludes", "/Zs"]
    else:
        hdr = [gpp, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions",
               "-fno-rtti", "-H", "-fsyntax-only"]
    rc, txt = run([*hdr, *includes, str(src)], env, logs / "hdr_win.log")
    rec(rc == 0 and not FORBIDDEN_LEAK.search(txt), "standalone Windows header (zero Vulkan/OS leak)")
    rc2, txt2 = run([ndk_clang, "--target=aarch64-linux-android29", "-std=c++20", "-O2",
                     "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti", "-H",
                     "-DNOVA_ANDROID_VULKAN_DRIVER=1", "-fsyntax-only", *includes, str(src)], env, logs / "hdr_ndk.log")
    rec(rc2 == 0 and not FORBIDDEN_LEAK.search(txt2), "standalone header android_vulkan_surface.hpp on NDK clang++ aarch64 (zero Vulkan/OS leak)")

    win_build = out / "win64"
    compiler = (["-DCMAKE_C_COMPILER=cl", "-DCMAKE_CXX_COMPILER=cl", "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded"]
                if msvc else [f"-DCMAKE_CXX_COMPILER={Path(gpp).as_posix()}"])
    rc, _ = run(["cmake", "-G", "Ninja", "-S", HERE.as_posix(), "-B", win_build.as_posix(),
                 "-DCMAKE_BUILD_TYPE=Release", *compiler],
                env, logs / "win_cfg.log")
    rec(rc == 0, "Windows native configure exit=0")
    rc, _ = run(["cmake", "--build", win_build.as_posix()], env, logs / "win_build.log")
    rec(rc == 0, "Windows native build exit=0")

    win_exe = win_build / "nova_vulkan_android_tests.exe"
    if win_exe.is_file():
        rc, run_out = run([str(win_exe)], env, logs / "win_run.log", timeout=60)
        rec(rc == 0 and "failures=0 leaks=0" in run_out and "TD021_BUFFER_SYNC " in run_out,
            f"Windows contract test suite exit={rc}")
        for line in run_out.splitlines():
            if line.startswith(("NOVA_VULKAN_ANDROID_TESTS", "TD021_BUFFER_SYNC")):
                print("  " + line, flush=True)
        objdump = str(ndk_bin / "llvm-objdump.exe" if msvc else tc / "w64devkit/bin/objdump.exe")
        rc_imp, imp_txt = run([objdump, "-p", str(win_exe)], env, logs / "win_imports.log")
        dlls = sorted({m.group(1).lower() for m in re.finditer(r"DLL Name:\s*(\S+)", imp_txt)})
        rec(rc_imp == 0 and bool(dlls) and set(dlls) <= {"kernel32.dll", "msvcrt.dll"}, f"Windows PE imports clean: {dlls}")
    else:
        rec(False, "Windows native executable missing")

    toolchain_cmake = (ndk / "build/cmake/android.toolchain.cmake").as_posix()
    readelf = str(ndk_bin / "llvm-readelf.exe")
    llvm_nm = str(ndk_bin / "llvm-nm.exe")
    req_syms = [
        "vkCreateInstance", "vkCreateAndroidSurfaceKHR", "vkEnumeratePhysicalDevices",
        "vkGetPhysicalDeviceSurfaceSupportKHR", "vkCreateDevice", "vkCreateSwapchainKHR",
        "vkAcquireNextImageKHR", "vkQueuePresentKHR", "vkDestroySwapchainKHR", "vkDestroySurfaceKHR",
    ]
    for abi, machine in [("arm64-v8a", "AArch64"), ("armeabi-v7a", "ARM")]:
        abuild = out / f"android-{abi}"
        rc, _ = run([
            "cmake", "-G", "Ninja", "-S", HERE.as_posix(), "-B", abuild.as_posix(),
            f"-DCMAKE_TOOLCHAIN_FILE={toolchain_cmake}",
            f"-DANDROID_ABI={abi}",
            "-DANDROID_PLATFORM=android-29",
            f"-DNOVA_VMA_INCLUDE={Path(vma).as_posix()}",
            "-DCMAKE_BUILD_TYPE=Release",
        ], env, logs / f"android_{abi}_cfg.log")
        rec(rc == 0, f"Android {abi} configure exit=0")
        rc, _ = run(["cmake", "--build", abuild.as_posix()], env, logs / f"android_{abi}_build.log")
        rec(rc == 0, f"Android {abi} build libnova_vulkan_android.a + .so exit=0")
        so_path = abuild / "libnova_vulkan_android_probe.so"
        rec(so_path.is_file(), f"Android {abi} libnova_vulkan_android_probe.so exists ({so_path.stat().st_size if so_path.is_file() else 0} B)")
        rc_elf, elf_txt = run([readelf, "-h", str(so_path)], env, logs / f"android_{abi}_elf.log")
        rec(rc_elf == 0 and machine in elf_txt, f"Android {abi} ELF machine == {machine}")
        rc_dyn, dyn_txt = run([readelf, "-d", str(so_path)], env, logs / f"android_{abi}_dyn.log")
        needed = sorted(re.findall(r"Shared library:\s*\[([^\]]+)\]", dyn_txt))
        has_vk = "libvulkan.so" in needed
        no_cpp_rt = not any(lib.startswith(("libc++", "libstdc++")) for lib in needed)
        rec(rc_dyn == 0 and has_vk and no_cpp_rt, f"Android {abi} ELF NEEDED clean: {needed}")
        archive = abuild / "vulkan_android/libnova_vulkan_android.a"
        rc_nm, nm_txt = run([llvm_nm, "-C", str(archive)], env, logs / f"android_{abi}_nm.log")
        rec(rc_nm == 0 and "VulkanDevice::Open(" in nm_txt and "vkCreateInstance" not in nm_txt
            and not STL_SYMBOL.search(nm_txt), f"Android {abi} PAL delegates to VulkanDevice and has zero STL")
        rc_nm, symbols = run([llvm_nm, "-D", "-C", str(so_path)], env, logs / f"android_{abi}_linked.log")
        missing = [s for s in req_syms if s not in symbols]
        direct = [s for s in ("vkGetSemaphoreCounterValue", "vkWaitSemaphores", "vkCmdBeginRendering",
                              "vkCmdEndRendering", "vkCmdPipelineBarrier2", "vkQueueSubmit2") if s in symbols]
        rec(rc_nm == 0 and not missing and not direct and "vkGetDeviceProcAddr" in symbols,
            f"Android {abi} final Vulkan Android imports missing={missing} post-minSdk direct={direct}")

    summary = {"checks": len(checks), "passed": sum(1 for c in checks if c["ok"]),
               "failed": sum(1 for c in checks if not c["ok"]), "details": checks}
    (out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(f"RESULT {'PASS' if summary['failed'] == 0 else 'FAIL'} {summary['passed']}/{summary['checks']}", flush=True)
    return 0 if summary["failed"] == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
