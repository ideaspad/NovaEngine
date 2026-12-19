#!/usr/bin/env python3
"""Live Android physical device runner for Vulkan 1.1 Compute, P19 Compaction, TD-021 Sync & GLES3 probes."""
from __future__ import annotations

import argparse
import hashlib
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
P19_SLANG = ROOT / "engine/vfx/compute/shaders/particle_compute_kernels.slang"
LOCAL_SHADERS = HERE / "shaders"
REMOTE_DIR = "/data/local/tmp/nova_vk_td"


def run(cmd: list[str], env: dict[str, str], log: Path, timeout: int = 240) -> tuple[int, str]:
    p = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
    txt = p.stdout.decode("utf-8", errors="replace")
    log.write_text(f"$ {' '.join(cmd)}\nexit={p.returncode}\n\n{txt}", encoding="utf-8")
    return p.returncode, txt


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", default="4be26c9c", help="ADB device serial")
    parser.add_argument("--output", type=Path, required=True, help="Out-of-tree build & report directory")
    parser.add_argument("--abi", default="arm64-v8a")
    parser.add_argument("--platform", default="android-29")
    args = parser.parse_args()

    out = args.output.resolve()
    if out.is_relative_to(ROOT):
        parser.error("--output must be outside the repository")
    logs = out / "logs"
    spv_dir = out / "spv"
    build_dir = out / f"build-{args.abi}"
    logs.mkdir(parents=True, exist_ok=True)
    spv_dir.mkdir(parents=True, exist_ok=True)

    env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
    ndk = Path(env.get("ANDROID_NDK_ROOT", ""))
    vma = Path(env.get("NOVA_VMA_INCLUDE", ""))
    slangc = shutil.which("slangc", path=env.get("PATH"))
    spirv_val = shutil.which("spirv-val", path=env.get("PATH"))
    adb = shutil.which("adb", path=env.get("PATH"))
    if not ndk.is_dir() or not (ndk / "build/cmake/android.toolchain.cmake").is_file():
        parser.error("ANDROID_NDK_ROOT must point to a valid Android NDK")
    if not vma.is_dir() or not (vma / "vk_mem_alloc.h").is_file():
        parser.error("NOVA_VMA_INCLUDE must contain vk_mem_alloc.h")
    if not slangc or not spirv_val:
        parser.error("slangc and spirv-val must be on PATH (dot-source C:\\nv41slang\\env.ps1)")
    if not adb:
        parser.error("adb must be on PATH")

    ndk_bin = ndk / "toolchains/llvm/prebuilt/windows-x86_64/bin"
    readelf = str(ndk_bin / "llvm-readelf.exe")
    llvm_nm = str(ndk_bin / "llvm-nm.exe")

    # 1. Compile and validate all SPIR-V 1.1 shaders.
    shader_jobs = [
        ("p18_sentinel65.spv", LOCAL_SHADERS / "p18_sentinel65.slang", "cs_sentinel65"),
        ("td021_heavy_alu.spv", LOCAL_SHADERS / "td021_heavy_alu.slang", "cs_td021_bench"),
        ("p19_cs_prefix_scan_local.spv", P19_SLANG, "cs_prefix_scan_local"),
        ("p19_cs_stable_compact.spv", P19_SLANG, "cs_stable_compact"),
        ("p19_cs_normal_emit.spv", P19_SLANG, "cs_normal_emit"),
        ("p19_cs_write_indirect_args.spv", P19_SLANG, "cs_write_indirect_args"),
    ]
    shader_report: list[dict] = []
    for out_name, src_path, entry in shader_jobs:
        spv_path = spv_dir / out_name
        rc, txt = run(
            [slangc, str(src_path), "-target", "spirv", "-profile", "sm_6_0", "-stage", "compute",
             "-entry", entry, "-o", str(spv_path)],
            env, logs / f"slang_{out_name}.log",
        )
        if rc != 0 or not spv_path.is_file():
            print(f"FAIL slangc {out_name}: exit={rc}\n{txt}", flush=True)
            return 1
        rc_v, txt_v = run(
            [spirv_val, "--target-env", "vulkan1.1", str(spv_path)],
            env, logs / f"spirv_val_{out_name}.log",
        )
        if rc_v != 0:
            print(f"FAIL spirv-val {out_name}: exit={rc_v}\n{txt_v}", flush=True)
            return 1
        shader_report.append({
            "file": out_name,
            "source": src_path.relative_to(ROOT).as_posix(),
            "entry": entry,
            "bytes": spv_path.stat().st_size,
            "sha256": sha256_file(spv_path),
            "spirv_val_vulkan1_1": "PASS",
        })
        print(f"PASS shader {out_name} ({spv_path.stat().st_size} B) spirv-val=vulkan1.1", flush=True)

    # 2. Configure & build Android arm64-v8a device probes.
    toolchain_cmake = (ndk / "build/cmake/android.toolchain.cmake").as_posix()
    rc, txt = run([
        "cmake", "-G", "Ninja", "-S", HERE.as_posix(), "-B", build_dir.as_posix(),
        f"-DCMAKE_TOOLCHAIN_FILE={toolchain_cmake}",
        f"-DANDROID_ABI={args.abi}",
        f"-DANDROID_PLATFORM={args.platform}",
        f"-DNOVA_VMA_INCLUDE={vma.as_posix()}",
        "-DNOVA_BUILD_ANDROID_DEVICE_PROBES=ON",
        "-DCMAKE_BUILD_TYPE=Release",
    ], env, logs / "cmake_cfg.log")
    if rc != 0:
        print(f"FAIL cmake configure exit={rc}\n{txt}", flush=True)
        return 1

    rc, txt = run([
        "cmake", "--build", build_dir.as_posix(),
        "--target", "nova_vk_compute_device_probe", "nova_gles3_device_probe",
    ], env, logs / "cmake_build.log")
    if rc != 0:
        print(f"FAIL cmake build exit={rc}\n{txt}", flush=True)
        return 1

    vk_bin = build_dir / "nova_vk_compute_device_probe"
    gl_bin = build_dir / "nova_gles3_device_probe"

    # Audit ELF NEEDED & post-minSdk direct symbols.
    elf_audit: dict[str, dict] = {}
    for label, bin_path in [("vk_compute_probe", vk_bin), ("gles3_probe", gl_bin)]:
        rc_d, dyn_txt = run([readelf, "-d", str(bin_path)], env, logs / f"readelf_{label}.log")
        needed = sorted(re.findall(r"Shared library:\s*\[([^\]]+)\]", dyn_txt))
        no_cpp = not any(lib.startswith(("libc++", "libstdc++")) for lib in needed)
        rc_n, syms = run([llvm_nm, "-D", "-C", str(bin_path)], env, logs / f"nm_{label}.log")
        direct_12 = [s for s in ("vkGetSemaphoreCounterValue", "vkWaitSemaphores", "vkCmdBeginRendering",
                                 "vkCmdEndRendering", "vkCmdPipelineBarrier2", "vkQueueSubmit2") if s in syms]
        elf_audit[label] = {
            "bytes": bin_path.stat().st_size,
            "needed": needed,
            "no_cpp_rt": no_cpp,
            "post_minsdk_direct": direct_12,
        }
        if rc_d != 0 or rc_n != 0 or not no_cpp or direct_12:
            print(f"FAIL ELF audit {label}: needed={needed} direct_12={direct_12}", flush=True)
            return 1
        print(f"PASS ELF {label} ({bin_path.stat().st_size} B) NEEDED={needed} post_minsdk_direct=[]", flush=True)

    # 3. Query device properties & run live on physical hardware via ADB.
    adb_dev = [adb, "-s", args.serial]
    def getprop(prop: str) -> str:
        _, out_s = run([*adb_dev, "shell", "getprop", prop], env, logs / f"prop_{prop}.log", timeout=20)
        return out_s.strip()

    device_props = {
        "serial": args.serial,
        "model": getprop("ro.product.model"),
        "device": getprop("ro.product.device"),
        "manufacturer": getprop("ro.product.manufacturer"),
        "android_release": getprop("ro.build.version.release"),
        "sdk_int": getprop("ro.build.version.sdk"),
        "abi": getprop("ro.product.cpu.abi"),
        "vulkan_hw": getprop("ro.hardware.vulkan"),
        "egl_hw": getprop("ro.hardware.egl"),
        "fingerprint": getprop("ro.build.fingerprint"),
    }
    print(f"DEVICE serial={args.serial} model={device_props['model']} android={device_props['android_release']} "
          f"sdk={device_props['sdk_int']} vk={device_props['vulkan_hw']}", flush=True)

    vk_rc = -1
    vk_out = ""
    gl_rc = -1
    gl_out = ""
    try:
        run([*adb_dev, "shell", "rm", "-rf", REMOTE_DIR], env, logs / "adb_rm_pre.log", timeout=30)
        rc, txt = run([*adb_dev, "shell", "mkdir", "-p", REMOTE_DIR], env, logs / "adb_mkdir.log", timeout=30)
        if rc != 0:
            print(f"FAIL adb mkdir: {txt}", flush=True)
            return 1

        push_files = [vk_bin, gl_bin, *(spv_dir / job[0] for job in shader_jobs)]
        for fpath in push_files:
            rc, txt = run([*adb_dev, "push", str(fpath), f"{REMOTE_DIR}/{fpath.name}"],
                          env, logs / f"adb_push_{fpath.name}.log", timeout=60)
            if rc != 0:
                print(f"FAIL adb push {fpath.name}: {txt}", flush=True)
                return 1

        rc, txt = run([*adb_dev, "shell", "chmod", "755",
                       f"{REMOTE_DIR}/nova_vk_compute_device_probe",
                       f"{REMOTE_DIR}/nova_gles3_device_probe"], env, logs / "adb_chmod.log", timeout=30)
        if rc != 0:
            print(f"FAIL adb chmod: {txt}", flush=True)
            return 1

        print("--- LIVE VULKAN 1.1 COMPUTE + P19 + TD-021 ON DEVICE ---", flush=True)
        vk_rc, vk_out = run(
            [*adb_dev, "shell", f"{REMOTE_DIR}/nova_vk_compute_device_probe {REMOTE_DIR}"],
            env, logs / "live_vk_compute.log", timeout=120,
        )
        print(vk_out.rstrip(), flush=True)
        print(f"LIVE_VK_EXIT={vk_rc}", flush=True)

        print("--- LIVE GLES3 ON DEVICE ---", flush=True)
        gl_rc, gl_out = run(
            [*adb_dev, "shell", f"{REMOTE_DIR}/nova_gles3_device_probe"],
            env, logs / "live_gles3.log", timeout=60,
        )
        print(gl_out.rstrip(), flush=True)
        print(f"LIVE_GLES3_EXIT={gl_rc}", flush=True)
    finally:
        run([*adb_dev, "shell", "rm", "-rf", REMOTE_DIR], env, logs / "adb_rm_post.log", timeout=30)

    report = {
        "device": device_props,
        "shaders": shader_report,
        "elf_audit": elf_audit,
        "vk_compute_probe": {"exit_code": vk_rc, "output_lines": vk_out.splitlines()},
        "gles3_probe": {"exit_code": gl_rc, "output_lines": gl_out.splitlines()},
        "passed": (vk_rc == 0 and gl_rc == 0
                   and "VK_COMPUTE_DEVICE_PROBE result=PASS" in vk_out
                   and "GLES3_DEVICE_PROBE result=PASS" in gl_out),
    }
    report_path = out / "device_report.json"
    report_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"REPORT={report_path}", flush=True)
    print(f"OVERALL={'PASS' if report['passed'] else 'FAIL'}", flush=True)
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
