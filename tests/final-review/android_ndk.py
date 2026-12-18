"""Run the Android portions of the two mixed-platform RHI probes (ADR-0021)."""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import runpy


ROOT = Path(__file__).resolve().parents[2]
ABIS = {"arm64-v8a": "AArch64", "armeabi-v7a": "ARM"}
SUITES = {
    "rhi_gles3": ("gles3", "gles3_device.hpp", "nova_rhi_gles3", "nova_rhi_gles3_android_probe",
                  {"libEGL.so", "libGLESv3.so"},
                  "eglGetDisplay eglInitialize eglChooseConfig eglCreateWindowSurface eglCreateContext "
                  "eglMakeCurrent eglSwapBuffers glGenBuffers glTexStorage2D glGenSamplers glBindFramebuffer "
                  "glDrawElementsInstanced glCopyBufferSubData glReadPixels"),
    "vulkan_android": ("vulkan_android", "android_vulkan_surface.hpp", "nova_vulkan_android",
                       "nova_vulkan_android_probe", {"libvulkan.so"},
                       "vkCreateInstance vkCreateAndroidSurfaceKHR vkEnumeratePhysicalDevices "
                       "vkGetPhysicalDeviceSurfaceSupportKHR vkCreateDevice vkCreateSwapchainKHR "
                       "vkAcquireNextImageKHR vkQueuePresentKHR vkDestroySwapchainKHR vkDestroySurfaceKHR"),
}
ABI_STEPS = ("configure", "build", "probe", "machine", "needed", "symbols")
EXPECTED = ["source", "header", *(f"{abi}/{step}" for abi in ABIS for step in ABI_STEPS)]


def ndk_metrics(name, run_dir, log, track=Path):
    data = json.loads(track(run_dir / "summary.json").read_text(encoding="utf-8"))
    if (data.get("suite") != name or data.get("target") != "android-29"
            or data.get("checks") != len(EXPECTED) or data.get("passed") != len(EXPECTED)
            or data.get("failed") != 0 or data.get("details") != EXPECTED
            or set(data.get("artifacts", {})) != set(ABIS)
            or f"RESULT PASS {name} {len(EXPECTED)}/{len(EXPECTED)}" not in log.splitlines()):
        raise ValueError(f"{name}: incomplete or unexpected Android checks")
    probe = SUITES[name][3]
    for abi in ABIS:
        path = track(run_dir / f"android-{abi}/lib{probe}.so")
        if (not path.is_file() or not path.stat().st_size
                or data["artifacts"][abi] != sha256(path.read_bytes()).hexdigest()):
            raise ValueError(f"{name}: missing or changed {abi} probe")
    return data


def vulkan_link_ok(pal, linked):
    # The PAL borrows the driver's instance. Newer entry points must be
    # dynamically resolved on API 29, even when compiled with a newer NDK.
    dynamic = ("vkGetSemaphoreCounterValue", "vkWaitSemaphores", "vkCmdBeginRendering",
               "vkCmdEndRendering", "vkCmdPipelineBarrier2", "vkQueueSubmit2")
    return ("VulkanDevice::Open(" in pal and "vkCreateInstance" not in pal
            and "vkGetDeviceProcAddr" in linked and not any(s in linked for s in dynamic)
            and all(s in linked for s in SUITES["vulkan_android"][-1].split()))


def verify(name, out):
    # Reuse only definitions, never invoke the mixed Windows/Android main().
    source = ROOT / "tests" / name
    rules = runpy.run_path(str(source / "verify.py"))
    module, header, library, probe, required, symbols = SUITES[name]
    ndk_override = next((os.environ.get(k, "").strip() for k in ("ANDROID_NDK_HOME", "ANDROID_NDK_ROOT", "ANDROID_NDK")
                         if os.environ.get(k, "").strip()), "")
    ndk = Path(ndk_override) if ndk_override else Path(rules["DEFAULT_NDK"])
    if not ndk.is_dir():
        raise ValueError(f"{name}: Android NDK not found at {ndk} (set ANDROID_NDK_HOME or ANDROID_NDK_ROOT)")
    tools = ndk / "toolchains/llvm/prebuilt/windows-x86_64/bin"
    env = dict(os.environ, TMP=str(out), TEMP=str(out), TMPDIR=str(out))
    options = []
    if name == "vulkan_android":
        vma = Path(env.get("NOVA_VMA_INCLUDE", ""))
        if not vma.is_absolute() or not (vma / "vk_mem_alloc.h").is_file():
            raise ValueError("vulkan_android requires NOVA_VMA_INCLUDE pointing to the locked VMA headers")
        options.append(f"-DNOVA_VMA_INCLUDE={vma.as_posix()}")
    logs = out / "logs"
    logs.mkdir(parents=True)
    details, artifacts = [], {}

    def check(label, ok):
        if not ok:
            raise ValueError(f"{name}: {label} failed, see {logs}")
        details.append(label)
        print("PASS", label, flush=True)

    def run(label, *args):
        rc, text = rules["run"](list(map(str, args)), env, logs / (label.replace("/", "_") + ".log"))
        if rc:
            raise ValueError(f"{name}: {label} exit={rc}, see {logs}")
        return text

    files = [p for d in rules["SCAN_DIRS"] for p in d.rglob("*") if p.suffix.lower() in {".hpp", ".h", ".cpp", ".c"}]
    check("source", files and not any(rules["BANNED_STL"].search(p.read_text(encoding="utf-8")) for p in files))
    src = out / "header.cpp"
    src.write_text(f'#include "{header}"\n', encoding="utf-8")
    includes = [f"-I{ROOT / 'engine' / path}" for path in (f"platform/{module}", "rendering/rhi", "foundation")]
    trace = run("header", tools / "clang++.exe", "--target=aarch64-linux-android29", "-std=c++20", "-O2",
                "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti", "-H", "-fsyntax-only", *includes, src)
    forbidden = rules["FORBIDDEN_HEADER_LEAK" if name == "rhi_gles3" else "FORBIDDEN_LEAK"]
    check("header", header in trace and not forbidden.search(trace))
    for abi, machine in ABIS.items():
        build = out / f"android-{abi}"
        run(f"{abi}/configure", "cmake", "-G", "Ninja", "-S", source, "-B", build,
            f"-DCMAKE_TOOLCHAIN_FILE={ndk.as_posix()}/build/cmake/android.toolchain.cmake",
            f"-DANDROID_ABI={abi}", "-DANDROID_PLATFORM=android-29", "-DCMAKE_BUILD_TYPE=Release", *options)
        check(f"{abi}/configure", (build / "build.ninja").is_file())
        run(f"{abi}/build", "cmake", "--build", build, "--target", probe, "--parallel", "4")
        archive = build / module / f"lib{library}.a"
        check(f"{abi}/build", archive.is_file() and archive.stat().st_size > 0)
        so = build / f"lib{probe}.so"
        check(f"{abi}/probe", so.is_file() and so.stat().st_size > 0)
        elf = run(f"{abi}/machine", tools / "llvm-readelf.exe", "-h", so)
        check(f"{abi}/machine", re.search(rf"Machine:\s+{machine}\b", elf))
        dyn = run(f"{abi}/needed", tools / "llvm-readelf.exe", "-d", so)
        needed = set(re.findall(r"Shared library:\s*\[([^\]]+)\]", dyn))
        check(f"{abi}/needed", required <= needed and not any(s.startswith(("libc++", "libstdc++")) for s in needed))
        nm = run(f"{abi}/symbols", tools / "llvm-nm.exe", "-C", archive)
        if name == "vulkan_android":
            linked = run(f"{abi}/linked", tools / "llvm-nm.exe", "-D", "-C", so)
            valid = vulkan_link_ok(nm, linked)
        else:
            valid = all(s in nm for s in symbols.split())
        check(f"{abi}/symbols", valid and not rules["STL_SYMBOL"].search(nm))
        artifacts[abi] = sha256(so.read_bytes()).hexdigest()
    data = dict(suite=name, target="android-29", passed=len(details), checks=len(details), failed=0,
                details=details, artifacts=artifacts)
    (out / "summary.json").write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
    print(f"RESULT PASS {name} {len(details)}/{len(EXPECTED)}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--suite", choices=SUITES, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    output = args.output.resolve()
    if output.is_relative_to(ROOT) or output.exists():
        parser.error("use a new --output directory outside GameEngine")
    verify(args.suite, output)
