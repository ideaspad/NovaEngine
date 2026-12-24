#!/usr/bin/env python3
"""Live Android physical device runner for Vulkan 1.1 Compute, P19 Compaction, TD-021 Sync & GLES3 probes."""
from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
import hashlib
import json
import math
import os
import re
import shutil
import stat
import subprocess
from collections.abc import Mapping, Sequence
from pathlib import Path

os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
P19_SLANG = ROOT / "engine/vfx/compute/shaders/particle_compute_kernels.slang"
LOCAL_SHADERS = HERE / "shaders"
REMOTE_DIR = "/data/local/tmp/nova_vk_td"
DEFAULT_STEP_TIMEOUT_S = 240.0
ADB_QUERY_TIMEOUT_S = 20.0
ADB_FS_TIMEOUT_S = 30.0
ADB_PUSH_TIMEOUT_S = 60.0
LIVE_VK_TIMEOUT_S = 120.0
LIVE_GLES3_TIMEOUT_S = 60.0

_SAFE_SERIAL_RE = re.compile(r"^[A-Za-z0-9._:-]+$")
_SAFE_IDENT_RE = re.compile(r"^[A-Za-z0-9._-]+$")
_EMULATOR_HARDWARE = frozenset(("ranchu", "goldfish", "qemu"))
_REPARSE_LINK_TAGS = frozenset((
    getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
    getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
))
_FILE_ATTRIBUTE_REPARSE_POINT = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)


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
    os_isjunction = getattr(os.path, "isjunction", None)
    if callable(os_isjunction):
        try:
            if os_isjunction(path):
                return True
        except OSError:
            return True
    try:
        st = os.lstat(path)
    except (FileNotFoundError, NotADirectoryError):
        return False
    except OSError:
        return True
    if stat.S_ISLNK(st.st_mode):
        return True
    if getattr(st, "st_reparse_tag", 0) in _REPARSE_LINK_TAGS:
        return True
    return bool(getattr(st, "st_file_attributes", 0) & _FILE_ATTRIBUTE_REPARSE_POINT)


def _is_root_path(path: Path) -> bool:
    return (
        path == path.parent
        or not path.name
        or (bool(path.anchor) and path == Path(path.anchor))
        or len(path.parts) <= 1
    )


def _reject_reparse_ancestors(path: Path, label: str = "--output") -> None:
    anchor = Path(path.anchor) if path.anchor else None
    for ancestor in (path, *path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if _is_root_path(ancestor):
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"{label} must not be or traverse a symlink or NTFS junction: {ancestor}")


def _validate_path_text(raw_value: str | Path, label: str) -> str:
    if not isinstance(raw_value, (str, Path)):
        raise ValueError(f"{label} must be a path string or Path")
    text = os.fspath(raw_value)
    if not isinstance(text, str) or not text or not text.strip():
        raise ValueError(f"{label} must be a non-empty path")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise ValueError(f"{label} contains NUL, control, or surrogate characters")
    slash_norm = text.replace("/", "\\")
    if slash_norm.startswith(("\\\\?\\", "\\\\.\\")):
        raise ValueError(f"{label} must not use a device namespace prefix: {raw_value}")
    if os.name == "nt" and slash_norm.startswith("\\\\"):
        raise ValueError(f"{label} must not use a UNC network path: {raw_value}")
    raw_path = Path(text)
    if os.name == "nt" and raw_path.drive.replace("/", "\\").startswith("\\\\"):
        raise ValueError(f"{label} must not use a UNC or device drive: {raw_value}")
    if raw_path.drive and not raw_path.root:
        raise ValueError(f"{label} must not be a drive-relative path: {raw_value}")
    non_drive = raw_path.parts[1:] if raw_path.drive else raw_path.parts
    if any(":" in part for part in non_drive):
        raise ValueError(f"{label} contains invalid colon or alternate data stream: {raw_value}")
    return text


def validate_output_dir(raw_output: str | Path, repo_root: Path = ROOT) -> Path:
    text = _validate_path_text(raw_output, "--output")
    raw_path = Path(text)

    if raw_path.is_absolute():
        cur = Path(raw_path.anchor)
        walk_parts = raw_path.parts[1:] if raw_path.anchor else raw_path.parts
    elif os.name == "nt" and not raw_path.drive and raw_path.root:
        cur = Path(Path.cwd().anchor)
        walk_parts = raw_path.parts[1:]
    else:
        cwd = Path.cwd()
        _reject_reparse_ancestors(cwd, "--output")
        cur = cwd
        walk_parts = raw_path.parts

    for part in walk_parts:
        if part in ("", "."):
            continue
        if part == "..":
            cur = cur.parent
            if not _is_root_path(cur) and _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {cur}")
            continue
        cur = cur / part
        if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(cur):
            raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {cur}")
        try:
            st_cur = os.lstat(cur)
        except (FileNotFoundError, NotADirectoryError):
            st_cur = None
        if st_cur is not None and not stat.S_ISDIR(st_cur.st_mode):
            raise ValueError(f"--output or ancestor exists and is not a directory: {cur}")

    normalized = Path(os.path.abspath(text))
    if os.name == "nt" and str(normalized).replace("/", "\\").startswith("\\\\"):
        raise ValueError(f"--output must not normalize to a UNC or device path: {normalized}")
    if _is_root_path(normalized):
        raise ValueError(f"--output must not be a drive or filesystem root: {normalized}")
    _reject_reparse_ancestors(normalized, "--output")
    try:
        st = os.lstat(normalized)
    except (FileNotFoundError, NotADirectoryError):
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {normalized}")

    resolved = normalized.resolve(strict=False)
    if os.name == "nt" and str(resolved).replace("/", "\\").startswith("\\\\"):
        raise ValueError(f"--output must not resolve to a UNC or device path: {resolved}")
    if _is_root_path(resolved):
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")
    _reject_reparse_ancestors(resolved, "--output")

    roots: list[Path] = []
    for base in (Path(os.path.abspath(str(repo_root))), repo_root.resolve(strict=False)):
        roots.append(base)
        if base.parent != base and (base.parent / ".git").exists():
            roots.append(base.parent)
            roots.append(base.parent.resolve(strict=False))

    for forbidden in roots:
        for candidate in (normalized, resolved):
            if candidate.is_relative_to(forbidden):
                raise ValueError(f"--output must be strictly outside repository ({forbidden}): {candidate}")
            if forbidden.is_relative_to(candidate):
                raise ValueError(f"--output must not be an ancestor of repository ({forbidden}): {candidate}")
    return resolved


def _validate_existing_dir(raw_dir: str | Path, label: str) -> Path:
    text = _validate_path_text(raw_dir, label)
    normalized = Path(os.path.abspath(text))
    if os.name == "nt" and str(normalized).replace("/", "\\").startswith("\\\\"):
        raise ValueError(f"{label} must not normalize to a UNC or device path: {normalized}")
    _reject_reparse_ancestors(normalized, label)
    if not normalized.is_dir():
        raise ValueError(f"{label} must point to an existing directory: {normalized}")
    resolved = normalized.resolve(strict=True)
    if os.name == "nt" and str(resolved).replace("/", "\\").startswith("\\\\"):
        raise ValueError(f"{label} must not resolve to a UNC or device path: {resolved}")
    _reject_reparse_ancestors(resolved, label)
    return resolved


def _reject_duplicate_json_keys(pairs: list[tuple[str, object]]) -> dict[str, object]:
    result: dict[str, object] = {}
    for key, value in pairs:
        if "\x00" in key:
            raise ValueError("NUL byte not allowed in JSON key")
        if key in result:
            raise ValueError(f"Duplicate JSON key not allowed: {key!r}")
        result[key] = value
    return result


def _reject_json_constant(token: str) -> None:
    raise ValueError(f"Non-standard JSON constant not allowed: {token!r}")


def _strict_json_float(token: str) -> float:
    value = float(token)
    if not math.isfinite(value):
        raise ValueError(f"Non-finite JSON float not allowed: {token!r}")
    return value


def strict_json_loads(raw: str | bytes | bytearray) -> object:
    if isinstance(raw, (bytes, bytearray)):
        data = bytes(raw)
        if data.startswith(b"\xef\xbb\xbf"):
            raise ValueError("UTF-8 BOM is not allowed in JSON")
        if b"\x00" in data:
            raise ValueError("NUL byte is not allowed in JSON")
        text = data.decode("utf-8", errors="strict")
    elif isinstance(raw, str):
        if raw.startswith("\ufeff"):
            raise ValueError("UTF-8 BOM is not allowed in JSON")
        if "\x00" in raw:
            raise ValueError("NUL byte is not allowed in JSON")
        text = raw
    else:
        raise TypeError("JSON input must be str or bytes")
    return json.loads(
        text,
        object_pairs_hook=_reject_duplicate_json_keys,
        parse_constant=_reject_json_constant,
        parse_float=_strict_json_float,
    )


def strict_json_dumps(obj: object, *, indent: int = 2, ensure_ascii: bool = True) -> str:
    return json.dumps(obj, indent=indent, ensure_ascii=ensure_ascii, allow_nan=False)


def _validate_timeout(timeout: int | float) -> float:
    if (
        isinstance(timeout, bool)
        or not isinstance(timeout, (int, float))
        or not math.isfinite(timeout)
        or timeout <= 0
    ):
        raise ValueError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return float(timeout)


def _validate_cmd(cmd: Sequence[str | os.PathLike[str]]) -> list[str]:
    if isinstance(cmd, (str, bytes)) or not isinstance(cmd, Sequence) or len(cmd) == 0:
        raise ValueError("subprocess command must be a non-empty sequence of strings")
    argv: list[str] = []
    for idx, item in enumerate(cmd):
        if not isinstance(item, (str, os.PathLike)):
            raise ValueError(f"subprocess argv[{idx}] must be str or PathLike")
        token = os.fspath(item)
        if not isinstance(token, str) or "\x00" in token:
            raise ValueError(f"subprocess argv[{idx}] contains invalid or NUL characters")
        if idx == 0 and (not token or not token.strip()):
            raise ValueError("subprocess executable must be non-empty")
        argv.append(token)
    return argv


def _child_env(base_env: Mapping[str, str] | None = None) -> dict[str, str]:
    merged = dict(os.environ if base_env is None else base_env)
    merged["PYTHONDONTWRITEBYTECODE"] = "1"
    return merged


def validate_serial(serial: str) -> str:
    if not isinstance(serial, str) or not serial or serial.startswith("-"):
        raise ValueError(f"--serial must be a valid physical ADB serial, got {serial!r}")
    if not _SAFE_SERIAL_RE.fullmatch(serial):
        raise ValueError(f"--serial contains disallowed characters: {serial!r}")
    if serial.lower().startswith("emulator-"):
        raise ValueError(f"--serial must target a physical Android device, not an emulator: {serial!r}")
    return serial


def validate_ident(value: str, label: str) -> str:
    if (
        not isinstance(value, str)
        or not value
        or value in (".", "..")
        or not _SAFE_IDENT_RE.fullmatch(value)
    ):
        raise ValueError(f"{label} contains disallowed characters: {value!r}")
    return value


def parse_adb_devices(output: str) -> dict[str, str]:
    devices: dict[str, str] = {}
    for raw_line in output.splitlines():
        line = raw_line.strip()
        if not line or line.startswith("*") or line.lower().startswith("list of devices"):
            continue
        parts = line.split()
        if len(parts) >= 2:
            devices[parts[0]] = parts[1]
    return devices


def run(
    cmd: Sequence[str | os.PathLike[str]],
    env: Mapping[str, str] | None,
    log: Path,
    timeout: int | float = DEFAULT_STEP_TIMEOUT_S,
) -> tuple[int, str]:
    argv = _validate_cmd(cmd)
    validated_timeout = _validate_timeout(timeout)
    child_env = _child_env(env)
    try:
        proc = subprocess.run(
            argv,
            env=child_env,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=validated_timeout,
            shell=False,
        )
        txt = proc.stdout.decode("utf-8", errors="replace")
        log.write_text(f"$ {' '.join(argv)}\nexit={proc.returncode}\n\n{txt}", encoding="utf-8")
        return proc.returncode, txt
    except subprocess.TimeoutExpired as exc:
        partial = exc.stdout.decode("utf-8", errors="replace") if isinstance(exc.stdout, bytes) else (exc.stdout or "")
        msg = f"TIMEOUT after {validated_timeout}s\n{partial}"
        log.write_text(f"$ {' '.join(argv)}\nexit=124\n\n{msg}", encoding="utf-8")
        return 124, msg


def verify_physical_device(
    adb: str,
    serial: str,
    env: Mapping[str, str],
    logs: Path,
) -> dict[str, str]:
    rc_dev, dev_txt = run([adb, "devices"], env, logs / "adb_devices.log", timeout=ADB_QUERY_TIMEOUT_S)
    if rc_dev != 0:
        raise RuntimeError(f"FAIL adb devices (exit={rc_dev}): {dev_txt.strip()}")
    devices = parse_adb_devices(dev_txt)
    state = devices.get(serial)
    if state != "device":
        raise RuntimeError(
            f"FAIL physical Android device {serial!r} is not connected in 'device' state "
            f"(observed={state!r}, attached={devices})"
        )

    adb_dev = [adb, "-s", serial]
    rc_st, st_txt = run([*adb_dev, "get-state"], env, logs / "adb_get_state.log", timeout=ADB_QUERY_TIMEOUT_S)
    if rc_st != 0 or st_txt.strip() != "device":
        raise RuntimeError(f"FAIL adb get-state for {serial!r}: exit={rc_st} output={st_txt.strip()!r}")

    def getprop(prop: str) -> str:
        rc_p, out_s = run([*adb_dev, "shell", "getprop", prop], env, logs / f"prop_{prop}.log", timeout=ADB_QUERY_TIMEOUT_S)
        if rc_p != 0:
            raise RuntimeError(f"FAIL adb getprop {prop} on {serial!r}: exit={rc_p} output={out_s.strip()!r}")
        return out_s.strip()

    qemu_kernel = getprop("ro.kernel.qemu")
    qemu_boot = getprop("ro.boot.qemu")
    hardware = getprop("ro.hardware")
    if qemu_kernel == "1" or qemu_boot == "1" or hardware.lower() in _EMULATOR_HARDWARE:
        raise RuntimeError(
            f"FAIL refusing emulator/virtual target {serial!r} "
            f"(ro.kernel.qemu={qemu_kernel!r}, ro.boot.qemu={qemu_boot!r}, ro.hardware={hardware!r})"
        )

    device_props = {
        "serial": serial,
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
    for req_key in ("model", "android_release", "sdk_int", "abi", "fingerprint"):
        if not device_props[req_key]:
            raise RuntimeError(f"FAIL incomplete physical device identity for {serial!r}: missing {req_key}")
    if not device_props["sdk_int"].isdigit():
        raise RuntimeError(f"FAIL invalid Android sdk_int for {serial!r}: {device_props['sdk_int']!r}")
    return device_props


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", default="4be26c9c", help="ADB physical device serial")
    parser.add_argument("--output", type=Path, required=True, help="Out-of-tree build & report directory")
    parser.add_argument("--abi", default="arm64-v8a")
    parser.add_argument("--platform", default="android-29")
    parser.add_argument("--timeout", type=float, default=DEFAULT_STEP_TIMEOUT_S, help="Positive finite step timeout in seconds")
    args = parser.parse_args(argv)

    try:
        out = validate_output_dir(args.output, ROOT)
        serial = validate_serial(args.serial)
        abi = validate_ident(args.abi, "--abi")
        platform = validate_ident(args.platform, "--platform")
        step_timeout = _validate_timeout(args.timeout)
    except ValueError as exc:
        parser.error(str(exc))

    env = _child_env()
    try:
        ndk = _validate_existing_dir(env.get("ANDROID_NDK_ROOT", ""), "ANDROID_NDK_ROOT")
    except ValueError as exc:
        parser.error(f"ANDROID_NDK_ROOT must point to a valid Android NDK ({exc})")
    if not (ndk / "build/cmake/android.toolchain.cmake").is_file():
        parser.error("ANDROID_NDK_ROOT must contain build/cmake/android.toolchain.cmake")

    try:
        vma = _validate_existing_dir(env.get("NOVA_VMA_INCLUDE", ""), "NOVA_VMA_INCLUDE")
    except ValueError as exc:
        parser.error(f"NOVA_VMA_INCLUDE must contain vk_mem_alloc.h ({exc})")
    if not (vma / "vk_mem_alloc.h").is_file():
        parser.error("NOVA_VMA_INCLUDE must contain vk_mem_alloc.h")

    cmake = shutil.which("cmake", path=env.get("PATH"))
    slangc = shutil.which("slangc", path=env.get("PATH"))
    spirv_val = shutil.which("spirv-val", path=env.get("PATH"))
    adb = shutil.which("adb", path=env.get("PATH"))
    if not cmake:
        parser.error("cmake must be on PATH")
    if not slangc or not spirv_val:
        parser.error("slangc and spirv-val must be on PATH (dot-source C:\\nv41slang\\env.ps1)")
    if not adb:
        parser.error("adb must be on PATH")

    host_tag = "windows-x86_64" if os.name == "nt" else "linux-x86_64"
    exe_suffix = ".exe" if os.name == "nt" else ""
    ndk_bin = ndk / "toolchains/llvm/prebuilt" / host_tag / "bin"
    readelf_path = ndk_bin / f"llvm-readelf{exe_suffix}"
    llvm_nm_path = ndk_bin / f"llvm-nm{exe_suffix}"
    if not readelf_path.is_file() or not llvm_nm_path.is_file():
        parser.error(f"NDK LLVM tools missing under {ndk_bin}")
    readelf = str(readelf_path)
    llvm_nm = str(llvm_nm_path)

    logs = out / "logs"
    spv_dir = out / "spv"
    build_dir = out / f"build-{abi}"
    logs.mkdir(parents=True, exist_ok=True)
    spv_dir.mkdir(parents=True, exist_ok=True)

    # 0. Fail closed immediately unless the real physical Android device is attached & ready.
    try:
        device_props = verify_physical_device(adb, serial, env, logs)
    except RuntimeError as exc:
        print(str(exc), flush=True)
        return 1
    print(
        f"DEVICE serial={serial} model={device_props['model']} android={device_props['android_release']} "
        f"sdk={device_props['sdk_int']} vk={device_props['vulkan_hw']}",
        flush=True,
    )

    # 1. Compile and validate all SPIR-V 1.1 shaders.
    shader_jobs = [
        ("p18_sentinel65.spv", LOCAL_SHADERS / "p18_sentinel65.slang", "cs_sentinel65"),
        ("td021_heavy_alu.spv", LOCAL_SHADERS / "td021_heavy_alu.slang", "cs_td021_bench"),
        ("p19_cs_prefix_scan_local.spv", P19_SLANG, "cs_prefix_scan_local"),
        ("p19_cs_stable_compact.spv", P19_SLANG, "cs_stable_compact"),
        ("p19_cs_normal_emit.spv", P19_SLANG, "cs_normal_emit"),
        ("p19_cs_write_indirect_args.spv", P19_SLANG, "cs_write_indirect_args"),
    ]
    shader_report: list[dict[str, object]] = []
    for out_name, src_path, entry in shader_jobs:
        spv_path = spv_dir / out_name
        rc, txt = run(
            [
                slangc,
                str(src_path),
                "-target",
                "spirv",
                "-profile",
                "sm_6_0",
                "-stage",
                "compute",
                "-entry",
                entry,
                "-o",
                str(spv_path),
            ],
            env,
            logs / f"slang_{out_name}.log",
            timeout=step_timeout,
        )
        if rc != 0 or not spv_path.is_file():
            print(f"FAIL slangc {out_name}: exit={rc}\n{txt}", flush=True)
            return 1
        rc_v, txt_v = run(
            [spirv_val, "--target-env", "vulkan1.1", str(spv_path)],
            env,
            logs / f"spirv_val_{out_name}.log",
            timeout=step_timeout,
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
    rc, txt = run(
        [
            cmake,
            "-G",
            "Ninja",
            "-S",
            HERE.as_posix(),
            "-B",
            build_dir.as_posix(),
            f"-DCMAKE_TOOLCHAIN_FILE={toolchain_cmake}",
            f"-DANDROID_ABI={abi}",
            f"-DANDROID_PLATFORM={platform}",
            f"-DNOVA_VMA_INCLUDE={vma.as_posix()}",
            "-DNOVA_BUILD_ANDROID_DEVICE_PROBES=ON",
            "-DCMAKE_BUILD_TYPE=Release",
        ],
        env,
        logs / "cmake_cfg.log",
        timeout=step_timeout,
    )
    if rc != 0:
        print(f"FAIL cmake configure exit={rc}\n{txt}", flush=True)
        return 1

    rc, txt = run(
        [
            cmake,
            "--build",
            build_dir.as_posix(),
            "--target",
            "nova_vk_compute_device_probe",
            "nova_gles3_device_probe",
        ],
        env,
        logs / "cmake_build.log",
        timeout=step_timeout,
    )
    if rc != 0:
        print(f"FAIL cmake build exit={rc}\n{txt}", flush=True)
        return 1

    vk_bin = build_dir / "nova_vk_compute_device_probe"
    gl_bin = build_dir / "nova_gles3_device_probe"

    # Audit ELF NEEDED & post-minSdk direct symbols.
    elf_audit: dict[str, dict[str, object]] = {}
    for label, bin_path in [("vk_compute_probe", vk_bin), ("gles3_probe", gl_bin)]:
        rc_d, dyn_txt = run([readelf, "-d", str(bin_path)], env, logs / f"readelf_{label}.log", timeout=step_timeout)
        needed = sorted(re.findall(r"Shared library:\s*\[([^\]]+)\]", dyn_txt))
        no_cpp = not any(lib.startswith(("libc++", "libstdc++")) for lib in needed)
        rc_n, syms = run([llvm_nm, "-D", "-C", str(bin_path)], env, logs / f"nm_{label}.log", timeout=step_timeout)
        direct_12 = [
            s
            for s in (
                "vkGetSemaphoreCounterValue",
                "vkWaitSemaphores",
                "vkCmdBeginRendering",
                "vkCmdEndRendering",
                "vkCmdPipelineBarrier2",
                "vkQueueSubmit2",
            )
            if s in syms
        ]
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

    # 3. Push & execute live on physical hardware via ADB.
    adb_dev = [adb, "-s", serial]
    vk_rc = -1
    vk_out = ""
    gl_rc = -1
    gl_out = ""
    try:
        run([*adb_dev, "shell", "rm", "-rf", REMOTE_DIR], env, logs / "adb_rm_pre.log", timeout=ADB_FS_TIMEOUT_S)
        rc, txt = run([*adb_dev, "shell", "mkdir", "-p", REMOTE_DIR], env, logs / "adb_mkdir.log", timeout=ADB_FS_TIMEOUT_S)
        if rc != 0:
            print(f"FAIL adb mkdir: {txt}", flush=True)
            return 1

        push_files = [vk_bin, gl_bin, *(spv_dir / job[0] for job in shader_jobs)]
        for fpath in push_files:
            rc, txt = run(
                [*adb_dev, "push", str(fpath), f"{REMOTE_DIR}/{fpath.name}"],
                env,
                logs / f"adb_push_{fpath.name}.log",
                timeout=ADB_PUSH_TIMEOUT_S,
            )
            if rc != 0:
                print(f"FAIL adb push {fpath.name}: {txt}", flush=True)
                return 1

        rc, txt = run(
            [
                *adb_dev,
                "shell",
                "chmod",
                "755",
                f"{REMOTE_DIR}/nova_vk_compute_device_probe",
                f"{REMOTE_DIR}/nova_gles3_device_probe",
            ],
            env,
            logs / "adb_chmod.log",
            timeout=ADB_FS_TIMEOUT_S,
        )
        if rc != 0:
            print(f"FAIL adb chmod: {txt}", flush=True)
            return 1

        print("--- LIVE VULKAN 1.1 COMPUTE + P19 + TD-021 ON DEVICE ---", flush=True)
        vk_rc, vk_out = run(
            [*adb_dev, "shell", f"{REMOTE_DIR}/nova_vk_compute_device_probe {REMOTE_DIR}"],
            env,
            logs / "live_vk_compute.log",
            timeout=LIVE_VK_TIMEOUT_S,
        )
        print(vk_out.rstrip(), flush=True)
        print(f"LIVE_VK_EXIT={vk_rc}", flush=True)

        print("--- LIVE GLES3 ON DEVICE ---", flush=True)
        gl_rc, gl_out = run(
            [*adb_dev, "shell", f"{REMOTE_DIR}/nova_gles3_device_probe"],
            env,
            logs / "live_gles3.log",
            timeout=LIVE_GLES3_TIMEOUT_S,
        )
        print(gl_out.rstrip(), flush=True)
        print(f"LIVE_GLES3_EXIT={gl_rc}", flush=True)
    finally:
        run([*adb_dev, "shell", "rm", "-rf", REMOTE_DIR], env, logs / "adb_rm_post.log", timeout=ADB_FS_TIMEOUT_S)

    report = {
        "device": device_props,
        "shaders": shader_report,
        "elf_audit": elf_audit,
        "vk_compute_probe": {"exit_code": vk_rc, "output_lines": vk_out.splitlines()},
        "gles3_probe": {"exit_code": gl_rc, "output_lines": gl_out.splitlines()},
        "passed": (
            vk_rc == 0
            and gl_rc == 0
            and "VK_COMPUTE_DEVICE_PROBE result=PASS" in vk_out
            and "GLES3_DEVICE_PROBE result=PASS" in gl_out
        ),
    }
    report_path = out / "device_report.json"
    serialized = strict_json_dumps(report, indent=2) + "\n"
    strict_json_loads(serialized)
    report_path.write_text(serialized, encoding="utf-8")
    print(f"REPORT={report_path}", flush=True)
    print(f"OVERALL={'PASS' if report['passed'] else 'FAIL'}", flush=True)
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
