"""Exercise Nova's actual Vulkan swapchain/readback code on a host CPU.

Requires a C++20 compiler, the same Vulkan 1.3 headers as the Android build
and its Vulkan Memory Allocator headers. No Android device or GPU is used.
"""
from __future__ import annotations

import argparse
from collections.abc import Iterator
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

if __package__:
    from .run_host_contracts import _compile, _discover_compiler
else:
    from run_host_contracts import _compile, _discover_compiler


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
FOUNDATION = ROOT / "engine/foundation"
RHI = ROOT / "engine/rendering/rhi"
BACKEND = RHI / "backends/vulkan"
TEST = HERE / "test_vulkan_readback.cpp"
# Same core units used by nova_rhi. The harness includes vulkan_device.cpp
# in its own translation unit, with an entirely CPU-backed API dispatch.
SOURCES = [
    TEST, FOUNDATION / "nova_foundation.cpp",
    *(RHI / name for name in (
        "device/device_base.cpp", "device/rhi_types.cpp", "device/release_owner.cpp",
        "resources/format.cpp", "resources/descriptors.cpp", "resources/upload_ring.cpp",
        "resources/deferred_deletion.cpp", "binding/binding.cpp", "binding/pipeline.cpp",
        "binding/pipeline_cache.cpp", "commands/command_stream.cpp", "commands/command_encoder.cpp",
        "sync/barrier_compiler.cpp", "sync/tracker.cpp",
    )),
]


def _ndk_headers(ndk: Path) -> Path:
    matches = sorted((ndk / "toolchains/llvm/prebuilt").glob("*/sysroot/usr/include/vulkan/vulkan.h"))
    if len(matches) != 1:
        raise ValueError("Expected one Vulkan include directory in the specified NDK")
    return matches[0].parents[1]


def _stl_audit() -> None:
    cmd = [
        sys.executable, "-B", str(ROOT / "scripts/library/check_lib_stl.py"),
        "--json", "--root", str(ROOT), "--target", TEST.relative_to(ROOT).as_posix(),
    ]
    audit = json.loads(subprocess.check_output(cmd, cwd=ROOT, text=True))
    if not audit.get("ok") or audit.get("files_scanned") != 1 or audit.get("violation_count") != 0:
        raise RuntimeError(f"Incomplete C++ STL audit {audit}")


def _pins(headers: Path, vma: Path) -> dict[str, str]:
    files = {p.relative_to(ROOT).as_posix(): p for p in SOURCES}
    for part in ("*.hpp", "*.inc", "vulkan_device.cpp"):
        for path in BACKEND.glob(part):
            files[path.relative_to(ROOT).as_posix()] = path
    files.update({"vk_mem_alloc.h": vma / "vk_mem_alloc.h", "vulkan_core.h": headers / "vulkan/vulkan_core.h"})
    return {name: hashlib.sha256(p.read_bytes()).hexdigest() for name, p in sorted(files.items())}


@contextmanager
def _workspace() -> Iterator[Path]:
    parent = Path(tempfile.gettempdir()).resolve()
    if parent.is_relative_to(ROOT):
        raise ValueError("Choose a temporary directory outside the repository")
    temp = tempfile.TemporaryDirectory(prefix="nova_vulkan_readback_", dir=parent)
    work = Path(temp.name)
    identity = work.stat()
    try:
        yield work
    finally:
        try:
            temp.cleanup()
        except PermissionError as error:
            # On Windows an open directory handle can outlive the child process.
            # Retry only the final, non-recursive removal of our own empty root.
            if getattr(error, "winerror", None) != 32 or not error.filename or Path(error.filename) != work:
                raise
            for delay in (0.05, 0.15, 0.4, 0.8, 1.6):
                time.sleep(delay)
                if not os.path.samestat(identity, work.stat(follow_symlinks=False)):
                    raise
                try:
                    work.rmdir()
                    break
                except PermissionError as retry:
                    if getattr(retry, "winerror", None) != 32:
                        raise
            else:
                raise


def run(headers: Path, vma: Path, shipping: bool) -> dict:
    _stl_audit()
    pins = _pins(headers, vma)
    with _workspace() as work:
        # Do not put NDK's libc headers ahead of the host system headers.
        for subdir in ("vulkan", "vk_video"):
            shutil.copytree(headers / subdir, work / subdir)
        kind, compiler, env = _discover_compiler(work)
        binary = work / ("vulkan_readback.exe" if os.name == "nt" else "vulkan_readback")
        _compile(
            kind, compiler, env, sources=SOURCES, includes=[FOUNDATION, RHI, BACKEND, work, vma],
            defines=["VMA_STATIC_VULKAN_FUNCTIONS=0", "VMA_DYNAMIC_VULKAN_FUNCTIONS=1",
                     *(["NOVA_SHIPPING=1"] if shipping else [])],
            out_exe=binary, obj_dir=work / "obj",
        )
        result = subprocess.run([str(binary)], cwd=work, env=env, capture_output=True, text=True, timeout=45)
        if result.returncode:
            raise RuntimeError(f"CPU readback failed ({result.returncode})\n{result.stdout}\n{result.stderr}")
        rows = re.findall(r"^vulkan_readback mode=(\w+) checks=([1-9]\d*) failures=0$", result.stdout, re.M)
        if [name for name, _ in rows] != ["classic", "modern", "enhanced"]:
            raise RuntimeError(f"Incomplete Vulkan dispatch results\n{result.stdout}\n{result.stderr}")
        if pins != _pins(headers, vma):
            raise RuntimeError("Inputs changed while the readback contracts ran")
    return {
        "status": "PASSED", "scope": "CPU driver fixture with the Vulkan backend and RHI core",
        "shipping": shipping, "compiler": compiler, "stlViolations": 0, "pins": pins,
        "checks": {name: int(count) for name, count in rows},
        "totalAssertions": sum(int(count) for _, count in rows),
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    sdk = parser.add_mutually_exclusive_group()
    sdk.add_argument("--ndk", type=Path, help="Android NDK root, defaults to ANDROID_NDK_HOME")
    sdk.add_argument("--vulkan-include", type=Path, help="Alternative path containing vulkan/ and vk_video/")
    parser.add_argument("--vma", type=Path, default=os.environ.get("NOVA_VMA_INCLUDE"))
    parser.add_argument("--shipping", action="store_true")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    if not args.vma or not (args.vma / "vk_mem_alloc.h").is_file():
        parser.error("--vma or NOVA_VMA_INCLUDE must contain vk_mem_alloc.h")
    headers = args.vulkan_include
    if not headers:
        ndk = args.ndk or os.environ.get("ANDROID_NDK_HOME")
        if not ndk:
            parser.error("Set --ndk, ANDROID_NDK_HOME, or --vulkan-include")
        headers = _ndk_headers(Path(ndk))
    report = run(headers.resolve(), args.vma.resolve(), args.shipping)
    if args.json:
        print(json.dumps(report, sort_keys=True, indent=2))
    else:
        print(f"Vulkan readback CPU checks passed ({report['totalAssertions']} assertions)")
        for mode, count in report["checks"].items():
            print(f"  {mode} {count}")


if __name__ == "__main__":
    main()
