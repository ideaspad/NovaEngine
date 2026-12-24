"""Run the Android portions of the two mixed-platform RHI probes (ADR-0021)."""
import argparse
from hashlib import sha256
import json
import math
import os
from pathlib import Path
import re
import runpy
import subprocess
import sys

sys.dont_write_bytecode = True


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
DEFAULT_TIMEOUT_SEC = 240
MAX_TIMEOUT_SEC = 3600
RETIRED_KEYS = {"native", "windows-x64-mingw", "vulkan", "desktop", "mock"}
DISHONEST_FLAGS = (
    "blocked", "blockers", "skipped", "untested", "failures",
    "mock", "simulated", "extrapolated", "physicalDeviceExecuted",
)
CONTRADICTORY_LOG_PREFIXES = ("RESULT FAIL", "RESULT BLOCKED", "FAIL ")
HEX64_RE = re.compile(r"^[0-9a-f]{64}$")


def _is_reparse(path: Path) -> bool:
    return path.is_symlink() or (hasattr(path, "is_junction") and path.is_junction())


def _reject_constant(token: str):
    raise ValueError(f"non-finite JSON constant: {token}")


def _reject_duplicate_keys(pairs):
    obj = {}
    for key, value in pairs:
        if "\x00" in key:
            raise ValueError("NUL byte in JSON key")
        if key in obj:
            raise ValueError(f"duplicate JSON key: {key!r}")
        obj[key] = value
    return obj


def _strict_loads(text: str) -> dict:
    if not isinstance(text, str) or "\x00" in text:
        raise ValueError("JSON payload must be a NUL-free string")
    data = json.loads(
        text,
        parse_constant=_reject_constant,
        object_pairs_hook=_reject_duplicate_keys,
    )
    if not isinstance(data, dict):
        raise ValueError("JSON root must be an object")
    return data


def _safe_dir(path, label: str = "run_dir") -> Path:
    if not isinstance(path, (Path, str)):
        raise ValueError(f"{label} must be a path")
    raw = str(path)
    if not raw or "\x00" in raw:
        raise ValueError(f"{label} contains invalid characters")
    directory = Path(path)
    if _is_reparse(directory) or not directory.is_dir():
        raise ValueError(f"{label} must be an existing non-symlink directory")
    return directory


def _safe_child_file(base_dir: Path, *parts: str) -> Path:
    base_resolved = base_dir.resolve()
    cur = base_dir
    for part in parts:
        if not isinstance(part, str) or not part or "\x00" in part or part in (".", "..") or "/" in part or "\\" in part:
            raise ValueError(f"invalid path component: {part!r}")
        cur = cur / part
        if _is_reparse(cur):
            raise ValueError(f"symlink or junction not allowed: {cur}")
    if not cur.resolve().is_relative_to(base_resolved):
        raise ValueError(f"path escapes run directory: {cur}")
    if not cur.is_file():
        raise ValueError(f"expected regular file: {cur}")
    return cur


def _check_honest_report(name: str, data: dict, log: str) -> None:
    if any(k in RETIRED_KEYS or k.startswith(("native", "windows-", "vulkan")) for k in data):
        raise ValueError(f"{name}: retired or non-Android platform evidence")
    if "status" in data and data["status"] != "PASS":
        raise ValueError(f"{name}: non-PASS status {data['status']!r}")
    if "result" in data and data["result"] != "PASS":
        raise ValueError(f"{name}: non-PASS result {data['result']!r}")
    for flag in DISHONEST_FLAGS:
        if flag in data and data[flag]:
            raise ValueError(f"{name}: dishonest or blocked field {flag!r} set")
    for line in log.splitlines():
        if line.startswith(CONTRADICTORY_LOG_PREFIXES):
            raise ValueError(f"{name}: contradictory failure or blocked marker in log")


def run_command(cmd, env: dict[str, str], log_path: Path, *, timeout: float = DEFAULT_TIMEOUT_SEC) -> tuple[int, str]:
    if not isinstance(cmd, (list, tuple)) or not cmd:
        raise ValueError("command must be a non-empty sequence of strings")
    argv: list[str] = []
    for arg in cmd:
        if not isinstance(arg, str) or not arg or "\x00" in arg:
            raise ValueError("command arguments must be non-empty NUL-free strings")
        argv.append(arg)
    if type(timeout) not in (int, float) or not math.isfinite(timeout) or timeout <= 0 or timeout > MAX_TIMEOUT_SEC:
        raise ValueError(f"timeout must be finite and in (0, {MAX_TIMEOUT_SEC}]")
    if not isinstance(log_path, (Path, str)) or "\x00" in str(log_path):
        raise ValueError("invalid log path")
    log_file = Path(log_path)
    if _is_reparse(log_file):
        raise ValueError(f"log path must not be a symlink or junction: {log_file}")
    try:
        proc = subprocess.run(
            argv,
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            shell=False,
            timeout=timeout,
        )
    except subprocess.TimeoutExpired as exc:
        partial = exc.stdout.decode("utf-8", errors="replace") if isinstance(exc.stdout, bytes) else (exc.stdout or "")
        log_file.write_text(f"$ {' '.join(argv)}\nexit=TIMEOUT (timeout={timeout}s)\n\n{partial}", encoding="utf-8")
        raise ValueError(f"command timed out after {timeout}s: {argv[0]}") from exc
    except OSError as exc:
        log_file.write_text(f"$ {' '.join(argv)}\nexit=OSERROR ({exc})\n", encoding="utf-8")
        raise ValueError(f"command failed to launch ({argv[0]}): {exc}") from exc
    text = proc.stdout.decode("utf-8", errors="replace")
    log_file.write_text(f"$ {' '.join(argv)}\nexit={proc.returncode}\n\n{text}", encoding="utf-8")
    return proc.returncode, text


def ndk_metrics(name, run_dir, log, track=Path):
    if not isinstance(name, str) or "\x00" in name or name not in SUITES:
        raise ValueError(f"unknown Android NDK suite: {name!r}")
    if not isinstance(log, str) or "\x00" in log:
        raise ValueError(f"{name}: invalid log")
    try:
        base_dir = _safe_dir(run_dir)
        base_resolved = base_dir.resolve()
        summary_path = _safe_child_file(base_dir, "summary.json")
        tracked_summary = track(summary_path)
        if _is_reparse(tracked_summary) or not tracked_summary.is_file() or not tracked_summary.resolve().is_relative_to(base_resolved):
            raise ValueError(f"{name}: redirected or missing summary.json")
        data = _strict_loads(tracked_summary.read_text(encoding="utf-8"))
        _check_honest_report(name, data, log)
        artifacts = data.get("artifacts")
        details = data.get("details")
        if (data.get("suite") != name or data.get("target") != "android-29"
                or type(data.get("checks")) is not int or data["checks"] != len(EXPECTED)
                or type(data.get("passed")) is not int or data["passed"] != len(EXPECTED)
                or type(data.get("failed")) is not int or data["failed"] != 0
                or not isinstance(details, list) or details != EXPECTED
                or not isinstance(artifacts, dict) or set(artifacts) != set(ABIS)
                or not all(type(v) is str and HEX64_RE.fullmatch(v) for v in artifacts.values())
                or f"RESULT PASS {name} {len(EXPECTED)}/{len(EXPECTED)}" not in log.splitlines()):
            raise ValueError(f"{name}: incomplete or unexpected Android checks")
        probe = SUITES[name][3]
        for abi in ABIS:
            probe_path = _safe_child_file(base_dir, f"android-{abi}", f"lib{probe}.so")
            path = track(probe_path)
            if (_is_reparse(path) or not path.is_file() or not path.resolve().is_relative_to(base_resolved)
                    or not path.stat().st_size
                    or artifacts[abi] != sha256(path.read_bytes()).hexdigest()):
                raise ValueError(f"{name}: missing or changed {abi} probe")
        return data
    except ValueError:
        raise
    except (OSError, KeyError, TypeError, AttributeError, UnicodeDecodeError) as exc:
        raise ValueError(f"{name}: invalid Android NDK evidence: {exc}") from exc


def vulkan_link_ok(pal, linked):
    # The PAL borrows the driver's instance. Newer entry points must be
    # dynamically resolved on API 29, even when compiled with a newer NDK.
    if not isinstance(pal, str) or not isinstance(linked, str) or "\x00" in pal or "\x00" in linked:
        return False
    dynamic = ("vkGetSemaphoreCounterValue", "vkWaitSemaphores", "vkCmdBeginRendering",
               "vkCmdEndRendering", "vkCmdPipelineBarrier2", "vkQueueSubmit2")

    def has_symbol(text: str, sym: str) -> bool:
        return bool(re.search(rf"(?<![A-Za-z0-9_]){re.escape(sym)}(?![A-Za-z0-9_])", text))

    return (bool(re.search(r"(?<![A-Za-z0-9_])VulkanDevice::Open\(", pal))
            and not has_symbol(pal, "vkCreateInstance")
            and has_symbol(linked, "vkGetDeviceProcAddr")
            and not any(re.search(rf"(?<![A-Za-z0-9_]){re.escape(s)}", linked) for s in dynamic)
            and all(has_symbol(linked, s) for s in SUITES["vulkan_android"][-1].split()))


def _validate_output_dir(out) -> Path:
    if not isinstance(out, (Path, str)) or not str(out) or "\x00" in str(out):
        raise ValueError("invalid --output path")
    out_path = Path(out)
    if _is_reparse(out_path):
        raise ValueError("--output must not be a symlink or junction")
    resolved = out_path.resolve()
    if resolved.is_relative_to(ROOT.resolve()) or resolved.exists() or out_path.exists():
        raise ValueError("use a new --output directory outside GameEngine")
    return resolved


def verify(name, out, *, timeout: float = DEFAULT_TIMEOUT_SEC):
    # Reuse only definitions, never invoke the mixed Windows/Android main().
    if not isinstance(name, str) or "\x00" in name or name not in SUITES:
        raise ValueError(f"unknown Android NDK suite: {name!r}")
    out = _validate_output_dir(out)
    source = ROOT / "tests" / name
    rules = runpy.run_path(str(source / "verify.py"))
    module, header, library, probe, required, symbols = SUITES[name]
    ndk_override = next((os.environ.get(k, "").strip() for k in ("ANDROID_NDK_HOME", "ANDROID_NDK_ROOT", "ANDROID_NDK")
                         if os.environ.get(k, "").strip()), "")
    if "\x00" in ndk_override:
        raise ValueError(f"BLOCKED {name}: invalid NUL byte in Android NDK environment path")
    ndk = Path(ndk_override) if ndk_override else Path(rules["DEFAULT_NDK"])
    if not ndk.is_dir():
        raise ValueError(f"BLOCKED {name}: Android NDK not found at {ndk} (set ANDROID_NDK_HOME or ANDROID_NDK_ROOT)")
    tools = ndk / "toolchains/llvm/prebuilt/windows-x86_64/bin"
    toolchain_cmake = ndk / "build/cmake/android.toolchain.cmake"
    if not tools.is_dir() or not toolchain_cmake.is_file():
        raise ValueError(f"BLOCKED {name}: incomplete Android NDK toolchain at {ndk}")
    env = dict(os.environ, TMP=str(out), TEMP=str(out), TMPDIR=str(out), PYTHONDONTWRITEBYTECODE="1")
    options = []
    if name == "vulkan_android":
        vma_raw = env.get("NOVA_VMA_INCLUDE", "")
        if "\x00" in vma_raw:
            raise ValueError(f"BLOCKED {name}: invalid NUL byte in NOVA_VMA_INCLUDE")
        vma = Path(vma_raw)
        if not vma.is_absolute() or not (vma / "vk_mem_alloc.h").is_file():
            raise ValueError(f"BLOCKED {name}: vulkan_android requires NOVA_VMA_INCLUDE pointing to locked VMA headers")
        options.append(f"-DNOVA_VMA_INCLUDE={vma.as_posix()}")
    logs = out / "logs"
    logs.mkdir(parents=True)
    details, artifacts = [], {}

    def check(label, ok):
        if not ok:
            raise ValueError(f"FAIL {name}: {label} failed, see {logs}")
        details.append(label)
        print("PASS", label, flush=True)

    def run(label, *args):
        rc, text = run_command(list(map(str, args)), env, logs / (label.replace("/", "_") + ".log"), timeout=timeout)
        if rc:
            raise ValueError(f"FAIL {name}: {label} exit={rc}, see {logs}")
        return text

    files = []
    for scan_dir in rules["SCAN_DIRS"]:
        scan_resolved = Path(scan_dir).resolve()
        for p in Path(scan_dir).rglob("*"):
            if _is_reparse(p) or not p.is_file() or not p.resolve().is_relative_to(scan_resolved):
                continue
            if p.suffix.lower() in {".hpp", ".h", ".cpp", ".c"}:
                files.append(p)
    check("source", bool(files) and not any(rules["BANNED_STL"].search(p.read_text(encoding="utf-8")) for p in files))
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
            f"-DCMAKE_TOOLCHAIN_FILE={toolchain_cmake.as_posix()}",
            f"-DANDROID_ABI={abi}", "-DANDROID_PLATFORM=android-29", "-DCMAKE_BUILD_TYPE=Release", *options)
        check(f"{abi}/configure", (build / "build.ninja").is_file())
        run(f"{abi}/build", "cmake", "--build", build, "--target", probe, "--parallel", "4")
        archive = build / module / f"lib{library}.a"
        check(f"{abi}/build", archive.is_file() and archive.stat().st_size > 0)
        so = build / f"lib{probe}.so"
        check(f"{abi}/probe", so.is_file() and so.stat().st_size > 0)
        elf = run(f"{abi}/machine", tools / "llvm-readelf.exe", "-h", so)
        check(f"{abi}/machine", bool(re.search(rf"Machine:\s+{machine}\b", elf)))
        dyn = run(f"{abi}/needed", tools / "llvm-readelf.exe", "-d", so)
        needed = set(re.findall(r"Shared library:\s*\[([^\]]+)\]", dyn))
        check(f"{abi}/needed", required <= needed and not any(s.startswith(("libc++", "libstdc++")) for s in needed))
        nm = run(f"{abi}/symbols", tools / "llvm-nm.exe", "-C", archive)
        if name == "vulkan_android":
            linked = run(f"{abi}/linked", tools / "llvm-nm.exe", "-D", "-C", so)
            valid = vulkan_link_ok(nm, linked)
        else:
            valid = all(re.search(rf"(?<![A-Za-z0-9_]){re.escape(s)}(?![A-Za-z0-9_])", nm) for s in symbols.split())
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
    try:
        output = _validate_output_dir(args.output)
    except ValueError as exc:
        parser.error(str(exc))
    try:
        verify(args.suite, output)
    except ValueError as exc:
        print(str(exc), file=sys.stderr, flush=True)
        raise SystemExit(1)

