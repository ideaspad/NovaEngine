"""iOS arm64 / Metal backend for the installed Nova library project builder.

Builds both pure C++/ObjC++ (no-VM UIKit/CAMetalLayer) and C# (.NET 10
net10.0-ios / ios-arm64 static AOT) IPAs for Metal (Apple3, MSL 2.4, iOS 15.0+)
from a relocated iOS SDK per ADR-0031 and SPEC-010 (LBSHIP-02).

Building iOS device binaries requires an Apple Silicon Mac (macOS 26.6+) with
Xcode 27+ and the iPhoneOS SDK. Non-macOS hosts fail closed immediately with a
MAC-HANDOFF-REQUIRED diagnostic; pure-Python Mach-O, Info.plist, static-only,
and shipping-isolation helpers remain runnable offline for host verification.
"""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import platform as py_platform
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile


MAC_HANDOFF_TAG = "MAC-HANDOFF-REQUIRED"
IOS_MIN_VERSION = (15, 0, 0)
IOS_MIN_VERSION_STR = "15.0"
IOS_MIN_VERSION_PACKED = 0x000F0000
XCODE_MIN_VERSION = (27, 0, 0)
MSL_MIN_VERSION = (2, 4, 0)
MSL_MIN_VERSION_STR = "2.4"
TARGET_TRIPLE = "arm64-apple-ios15.0"
DEFAULT_BUNDLE_ID = "org.novaengine.library"
DEFAULT_APP_VERSION = "1.0.0"
DEFAULT_BUILD_NUMBER = "1"
DEFAULT_EXECUTABLE = "NovaGame"

MACHO_MAGIC_64 = 0xFEEDFACF
MACHO_MH_EXECUTE = 2
MACHO_FAT_MAGICS = frozenset({0xCAFEBABE, 0xBEBAFECA, 0xCAFEBABF, 0xBFBAFECA})
MACHO_CPU_TYPE_ARM64 = 0x0100000C
MACHO_LC_LOAD_DYLIB = 0x0C
MACHO_LC_LOAD_WEAK_DYLIB = 0x80000018
MACHO_LC_REEXPORT_DYLIB = 0x8000001F
MACHO_LC_LAZY_LOAD_DYLIB = 0x20
MACHO_DYLIB_LOAD_COMMANDS = frozenset({
    MACHO_LC_LOAD_DYLIB,
    MACHO_LC_LOAD_WEAK_DYLIB,
    MACHO_LC_REEXPORT_DYLIB,
    MACHO_LC_LAZY_LOAD_DYLIB,
})
MACHO_LC_RPATH = 0x8000001C
MACHO_LC_VERSION_MIN_IPHONEOS = 0x25
MACHO_LC_BUILD_VERSION = 0x32
MACHO_PLATFORM_IOS = 2
MACHO_PLATFORM_IOSSIMULATOR = 7

REQUIRED_IOS_SYMBOLS = (
    "NovaIosStart",
    "NovaIosState",
    "NovaIosInput",
    "NovaIosTick",
    "NovaIosStop",
    "NovaIosBackendName",
)
ALLOWED_SYSTEM_DYLIB_PREFIXES = (
    "/System/Library/Frameworks/",
    "/usr/lib/",
)
FORBIDDEN_DYLIB_TOKENS = (
    "@rpath/",
    "@loader_path/",
    "@executable_path/",
    "OpenGLES",
    "GLKit",
    "MoltenVK",
    "libvulkan",
    "libmonosgen",
    "libcoreclr",
)
REQUIRED_SYSTEM_FRAMEWORKS = (
    "Metal",
    "UIKit",
    "Foundation",
    "QuartzCore",
)
FORBIDDEN_BUNDLE_SUFFIXES = (
    ".dylib",
    ".framework",
    ".so",
    ".das",
    ".air",
    ".metal",
    ".cpp",
    ".mm",
)
FORBIDDEN_SHIPPING_SYMBOLS = (
    "novaInspect",
    "NovaTrace",
    "Nova::Trace",
    "NOVA_GRAPHICS_TRACE",
)
_STARTUP_FILES = ("delivery.json", "catalog.json", "startup.pack")
_CONTENT_FILES = (*_STARTUP_FILES, "onDemand.pack")
_HEX64_RE = re.compile(r"^[0-9a-f]{64}$")
_VERSION_RE = re.compile(r"[1-9]\d{0,4}(?:\.(?:0|[1-9]\d{0,2})){1,2}", re.ASCII)
_XCODE_VER_RE = re.compile(
    r"(?:Xcode\s+)?([1-9][0-9]{0,4}\.(?:0|[1-9][0-9]{0,2})(?:\.(?:0|[1-9][0-9]{0,2}))?)",
    re.ASCII,
)
_BUILD_ID_RE = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]*", re.ASCII)
_LOCAL_PATH_RES = (
    re.compile(r"(?<![a-z0-9])[a-z]:/(?!/)", re.IGNORECASE),
    re.compile(r"(?:^|[^a-z0-9_])/(?:users|volumes|home)/[a-z0-9._-]+/", re.IGNORECASE),
)


class IosHostRequirementError(RuntimeError):
    """Raised when the current host or Xcode toolchain cannot perform iOS device builds."""


def _require(ok: bool, message: str) -> None:
    if not ok:
        raise ValueError(message)


def _sha_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _sha_file(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def parse_version_tuple(value: str) -> tuple[int, int, int]:
    """Parse a strict major.minor[.patch] version into an NVSH-compatible 3-tuple."""
    _require(
        isinstance(value, str) and _VERSION_RE.fullmatch(value.strip()) is not None,
        f"version must be major.minor or major.minor.patch, got {value!r}",
    )
    parts = [int(x) for x in (value.strip().split(".") + ["0"])[:3]]
    major, minor, patch = parts
    _require(major <= 65535 and minor <= 255 and patch <= 255, f"version out of range: {value!r}")
    return major, minor, patch


def pack_version(value: str) -> int:
    """Pack major.minor[.patch] into Mach-O/NVSH uint32 (major<<16 | minor<<8 | patch)."""
    major, minor, patch = parse_version_tuple(value)
    return (major << 16) | (minor << 8) | patch


def parse_xcode_version(value: str) -> tuple[str, tuple[int, int, int]]:
    """Enforce ADR-0031 Xcode 27.0+ baseline (explicitly rejects Xcode 26 and earlier)."""
    _require(isinstance(value, str), f"expected Xcode version string >= 27.0, got {value!r}")
    match = _XCODE_VER_RE.fullmatch(value.strip())
    _require(match is not None, f"invalid Xcode version: {value!r}")
    normalized = match.group(1)
    parsed = parse_version_tuple(normalized)
    if parsed < XCODE_MIN_VERSION:
        raise IosHostRequirementError(
            f"{MAC_HANDOFF_TAG}: ADR-0031 requires Xcode 27.0 or later "
            f"(Xcode 26 and earlier rejected), got {value!r}"
        )
    return normalized, parsed


def parse_xcodebuild_version_output(text: str) -> tuple[str, tuple[int, int, int], str]:
    """Parse `xcodebuild -version` output and enforce Xcode 27+."""
    lines = [line.strip() for line in text.splitlines() if line.strip()]
    _require(
        len(lines) >= 2 and lines[0].startswith("Xcode ") and lines[1].startswith("Build version "),
        f"unexpected xcodebuild -version output: {lines!r}",
    )
    ver_str, ver_tuple = parse_xcode_version(lines[0])
    build = lines[1][len("Build version "):].strip()
    _require(_BUILD_ID_RE.fullmatch(build) is not None, f"invalid Xcode build version: {build!r}")
    return ver_str, ver_tuple, build


def require_macos_host(*, host_platform: str | None = None, host_arch: str | None = None) -> dict:
    """Fail closed with MAC-HANDOFF-REQUIRED when not running on an Apple Silicon Mac."""
    plat = sys.platform if host_platform is None else host_platform
    arch = py_platform.machine().lower() if host_arch is None else host_arch.lower()
    if plat != "darwin":
        raise IosHostRequirementError(
            f"{MAC_HANDOFF_TAG}: iOS arm64/Metal builds require Apple Silicon macOS (macOS 26.6+) "
            f"with Xcode 27+ and iPhoneOS SDK (current host: {plat}/{arch}). "
            f"See ci/library/ios/README.md for the Mac handoff runbook."
        )
    if arch not in ("arm64", "aarch64"):
        raise IosHostRequirementError(
            f"{MAC_HANDOFF_TAG}: ADR-0031 requires an Apple Silicon (arm64) Mac host for Xcode 27+ "
            f"(current arch: {arch}). See ci/library/ios/README.md for the Mac handoff runbook."
        )
    return {"platform": plat, "arch": arch}


def _invoke(work: Path, env: dict, label: str, command: list[str], cwd: Path | None = None,
            *, private: bool = False) -> str:
    log = work / f"{label}.log"
    with log.open("xb") as out:
        proc = subprocess.run(command, cwd=cwd or work, env=env, stdout=subprocess.DEVNULL if private else out,
                              stderr=subprocess.STDOUT)
        if private:
            out.write(f"{label} exited {proc.returncode} (private signing details omitted)\n".encode())
    with (work / "commands.jsonl").open("a", encoding="utf-8") as stream:
        stream.write(json.dumps({
            "argv": [command[0], "<private>"] if private else command,
            "cwd": str(cwd or work),
            "log": log.name,
            "returncode": proc.returncode,
        }) + "\n")
    if proc.returncode != 0:
        raise RuntimeError(f"{label} exited {proc.returncode}, see {log}")
    return log.read_text(encoding="utf-8-sig", errors="replace")


def _find_exec(name: str, env: dict) -> Path:
    found = shutil.which(name, path=env.get("PATH"))
    if not found:
        raise IosHostRequirementError(
            f"{MAC_HANDOFF_TAG}: missing required macOS/Xcode build tool {name!r}"
        )
    return Path(found)


def probe_macos_toolchain(
    work: Path,
    env: dict,
    options: dict,
    *,
    host_platform: str | None = None,
    host_arch: str | None = None,
) -> dict:
    """Validate Apple Silicon macOS host, Xcode 27+, iPhoneOS SDK (>=15.0), and Metal tools."""
    host = require_macos_host(host_platform=host_platform, host_arch=host_arch)
    probe_env = dict(env)
    xcode_opt = options.get("xcode")
    if xcode_opt is not None:
        xcode_path = Path(xcode_opt).resolve(strict=True)
        dev_dir = xcode_path / "Contents/Developer" if (xcode_path / "Contents/Developer").is_dir() else xcode_path
        _require(dev_dir.is_dir(), f"invalid Xcode developer directory: {xcode_path}")
        probe_env["DEVELOPER_DIR"] = str(dev_dir)

    xcodebuild = _find_exec("xcodebuild", probe_env)
    xcrun = _find_exec("xcrun", probe_env)
    _find_exec("cmake", probe_env)
    _find_exec("ninja", probe_env)

    xcode_out = _invoke(work, probe_env, "xcode-version", [str(xcodebuild), "-version"])
    xcode_ver, _xcode_tuple, xcode_build = parse_xcodebuild_version_output(xcode_out)

    sdk_path_str = _invoke(
        work, probe_env, "ios-sdk-path", [str(xcrun), "--sdk", "iphoneos", "--show-sdk-path"]
    ).strip()
    _require(bool(sdk_path_str) and "iphonesimulator" not in sdk_path_str.lower(),
             f"ADR-0031 requires iPhoneOS device SDK (simulator rejected), got {sdk_path_str!r}")
    sdk_path = Path(sdk_path_str)
    _require(sdk_path.is_dir(), f"iPhoneOS SDK directory not found: {sdk_path}")

    sdk_ver = _invoke(
        work, probe_env, "ios-sdk-version", [str(xcrun), "--sdk", "iphoneos", "--show-sdk-version"]
    ).strip()
    _require(parse_version_tuple(sdk_ver) >= IOS_MIN_VERSION,
             f"iPhoneOS SDK version {sdk_ver!r} is below ADR-0031 minimum {IOS_MIN_VERSION_STR}")

    sdk_build = _invoke(
        work, probe_env, "ios-sdk-build", [str(xcrun), "--sdk", "iphoneos", "--show-sdk-build-version"]
    ).strip()
    _require(_BUILD_ID_RE.fullmatch(sdk_build) is not None, f"invalid iPhoneOS SDK build: {sdk_build!r}")

    tools: dict[str, Path] = {}
    for tool_name in ("clang++", "libtool", "metal", "metallib", "otool", "nm", "strip", "codesign"):
        resolved = _invoke(
            work, probe_env, f"xcrun-find-{tool_name.replace('+', 'p')}",
            [str(xcrun), "--sdk", "iphoneos", "--find", tool_name],
        ).strip()
        tool_path = Path(resolved)
        _require(tool_path.is_file(), f"missing Xcode iphoneos tool {tool_name}: {resolved!r}")
        tools[tool_name] = tool_path

    return {
        "host": host,
        "xcodeVersion": xcode_ver,
        "xcodeBuild": xcode_build,
        "sdkPath": sdk_path,
        "sdkVersion": sdk_ver,
        "sdkBuild": sdk_build,
        "minimumOS": IOS_MIN_VERSION_STR,
        "msl": MSL_MIN_VERSION_STR,
        "targetTriple": TARGET_TRIPLE,
        "developerDir": probe_env.get("DEVELOPER_DIR"),
        "tools": tools,
    }


def _read_cstr(buf: bytes, start: int, end: int) -> str:
    _require(0 <= start < end <= len(buf), "Mach-O load command string offset out of bounds")
    nul = buf.find(b"\x00", start, end)
    raw = buf[start:end] if nul < 0 else buf[start:nul]
    return raw.decode("utf-8", errors="strict")


def inspect_macho_binary(
    binary_or_bytes: Path | bytes,
    *,
    expected_min_ios: int = IOS_MIN_VERSION_PACKED,
    require_system_frameworks: bool = False,
) -> dict:
    """Inspect a 64-bit arm64 iPhoneOS Mach-O binary in pure Python (host-portable).

    Verifies single-slice arm64 (0xFEEDFACF + CPU_TYPE_ARM64), LC_BUILD_VERSION
    targeting PLATFORM_IOS (rejecting simulator and < 15.0 deployment targets),
    and App Store static-only dynamic library policy (Apple system frameworks
    and /usr/lib only; zero @rpath/third-party .dylib, OpenGLES, or MoltenVK).
    """
    raw = (
        bytes(binary_or_bytes)
        if isinstance(binary_or_bytes, (bytes, bytearray, memoryview))
        else Path(binary_or_bytes).read_bytes()
    )
    _require(len(raw) >= 32, "Mach-O binary is truncated (< 32 bytes)")
    magic_be = struct.unpack_from(">I", raw, 0)[0]
    _require(
        magic_be not in MACHO_FAT_MAGICS,
        "fat/universal Mach-O binary is forbidden; expected single-slice arm64",
    )
    magic, cputype, _cpusubtype, filetype, ncmds, sizeofcmds, _flags, _reserved = struct.unpack_from("<8I", raw, 0)
    _require(
        magic == MACHO_MAGIC_64,
        f"expected 64-bit little-endian Mach-O (0xFEEDFACF), got 0x{magic:08x}",
    )
    _require(
        cputype == MACHO_CPU_TYPE_ARM64,
        f"expected arm64 Mach-O (0x0100000C), got 0x{cputype:08x}",
    )
    _require(filetype == MACHO_MH_EXECUTE, "Mach-O main image must be MH_EXECUTE")
    _require(32 + sizeofcmds <= len(raw), "Mach-O load commands exceed file size")

    offset = 32
    end = 32 + sizeofcmds
    build_cmd: tuple[int, int, int] | None = None
    legacy_min_ios: tuple[int, int] | None = None
    linked_dylibs: list[str] = []
    rpaths: list[str] = []

    for _ in range(ncmds):
        _require(offset + 8 <= end, "truncated Mach-O load command header")
        cmd, cmdsize = struct.unpack_from("<2I", raw, offset)
        _require(cmdsize >= 8 and cmdsize % 4 == 0 and offset + cmdsize <= end, "invalid Mach-O load command bounds")
        cmd_end = offset + cmdsize

        if cmd == MACHO_LC_BUILD_VERSION:
            _require(cmdsize >= 24, "truncated LC_BUILD_VERSION load command")
            _require(build_cmd is None, "duplicate LC_BUILD_VERSION load command")
            platform_id, minos, sdk_ver, ntools = struct.unpack_from("<4I", raw, offset + 8)
            _require(cmdsize == 24 + 8 * ntools, "LC_BUILD_VERSION tool count does not match command size")
            build_cmd = (platform_id, minos, sdk_ver)
        elif cmd == MACHO_LC_VERSION_MIN_IPHONEOS:
            _require(cmdsize == 16, "invalid LC_VERSION_MIN_IPHONEOS load command")
            _require(legacy_min_ios is None, "duplicate LC_VERSION_MIN_IPHONEOS load command")
            legacy_min_ios = struct.unpack_from("<2I", raw, offset + 8)
        elif cmd in MACHO_DYLIB_LOAD_COMMANDS:
            _require(cmdsize >= 24, "truncated LC_*_DYLIB load command")
            name_offset = struct.unpack_from("<I", raw, offset + 8)[0]
            _require(name_offset >= 24 and offset + name_offset < cmd_end, "invalid dylib name offset")
            dylib_path = _read_cstr(raw, offset + name_offset, cmd_end)
            _require(bool(dylib_path), "empty dylib load command path")
            linked_dylibs.append(dylib_path)
        elif cmd == MACHO_LC_RPATH:
            _require(cmdsize >= 12, "truncated LC_RPATH load command")
            path_offset = struct.unpack_from("<I", raw, offset + 8)[0]
            _require(path_offset >= 12 and offset + path_offset < cmd_end, "invalid LC_RPATH string offset")
            rpath = _read_cstr(raw, offset + path_offset, cmd_end)
            rpaths.append(rpath)

        offset = cmd_end

    _require(offset == end, "Mach-O ncmds does not cover sizeofcmds")
    _require(
        build_cmd is not None,
        "Mach-O missing LC_BUILD_VERSION (legacy LC_VERSION_MIN_IPHONEOS-only binary rejected)",
    )
    platform_id, minos, sdk_ver = build_cmd
    _require(
        platform_id != MACHO_PLATFORM_IOSSIMULATOR,
        "Mach-O targets iPhoneSimulator (PLATFORM_IOSSIMULATOR=7); expected iPhoneOS device (PLATFORM_IOS=2)",
    )
    _require(
        platform_id == MACHO_PLATFORM_IOS,
        f"Mach-O platform mismatch: expected PLATFORM_IOS (2), got {platform_id}",
    )
    _require(
        minos >= IOS_MIN_VERSION_PACKED,
        f"Mach-O minos 0x{minos:08x} is below ADR-0031 minimum 15.0 (0x000f0000)",
    )
    if expected_min_ios is not None:
        _require(
            minos >= expected_min_ios,
            f"Mach-O minos 0x{minos:08x} is below expected 0x{expected_min_ios:08x}",
        )
    _require(
        sdk_ver >= minos and sdk_ver >= IOS_MIN_VERSION_PACKED,
        f"Mach-O SDK version 0x{sdk_ver:08x} is below deployment target 0x{minos:08x}",
    )
    if legacy_min_ios is not None:
        _require(
            legacy_min_ios[0] == minos and legacy_min_ios[0] >= IOS_MIN_VERSION_PACKED,
            "legacy LC_VERSION_MIN_IPHONEOS disagrees with LC_BUILD_VERSION",
        )

    # App Store static-only & Metal single-backend verification.
    _require(not rpaths, f"App Store static-only policy forbids LC_RPATH entries: {rpaths}")
    for dylib in linked_dylibs:
        lower = dylib.lower()
        for token in FORBIDDEN_DYLIB_TOKENS:
            _require(
                token.lower() not in lower,
                f"forbidden dynamic library reference {dylib!r} (matched {token!r})",
            )
        _require(
            dylib.startswith(ALLOWED_SYSTEM_DYLIB_PREFIXES),
            f"non-system dynamic library violates App Store static-only policy: {dylib!r}",
        )

    if require_system_frameworks:
        for fw in REQUIRED_SYSTEM_FRAMEWORKS:
            expected_fw = f"/System/Library/Frameworks/{fw}.framework/{fw}"
            _require(
                expected_fw in linked_dylibs,
                f"iOS Metal host binary missing required system framework {expected_fw}",
            )

    return {
        "cpuType": "arm64",
        "platform": "iPhoneOS",
        "minIOS": minos,
        "sdk": sdk_ver,
        "linkedDylibs": sorted(set(linked_dylibs)),
        "staticOnlyVerified": True,
        "binarySha256": _sha_bytes(raw),
    }


def check_info_plist(
    plist_or_bytes: Path | bytes | dict,
    *,
    expected_build_id: str | None = None,
    expected_executable: str = DEFAULT_EXECUTABLE,
    expected_language: str | None = None,
    expected_profile: str | None = None,
) -> dict:
    """Validate Info.plist keys against ADR-0031 (iOS 15.0+, arm64, Metal)."""
    if isinstance(plist_or_bytes, dict):
        info = plist_or_bytes
    elif isinstance(plist_or_bytes, (bytes, bytearray)):
        info = plistlib.loads(bytes(plist_or_bytes))
    else:
        info = plistlib.loads(Path(plist_or_bytes).read_bytes())

    _require(isinstance(info, dict), "Info.plist must decode to a dictionary")
    _require(info.get("CFBundlePackageType") == "APPL", "Info.plist CFBundlePackageType must be APPL")
    _require(
        info.get("CFBundleExecutable") == expected_executable,
        f"Info.plist CFBundleExecutable must be {expected_executable!r}, got {info.get('CFBundleExecutable')!r}",
    )
    _require(info.get("LSRequiresIPhoneOS") is True, "Info.plist must set LSRequiresIPhoneOS=true")
    min_os = info.get("MinimumOSVersion")
    _require(
        isinstance(min_os, str) and parse_version_tuple(min_os) >= IOS_MIN_VERSION,
        f"Info.plist MinimumOSVersion must be >= {IOS_MIN_VERSION_STR}, got {min_os!r}",
    )
    caps = info.get("UIRequiredDeviceCapabilities")
    _require(
        isinstance(caps, list) and {"arm64", "metal"} <= set(caps),
        f"Info.plist UIRequiredDeviceCapabilities must require arm64 and metal, got {caps!r}",
    )
    if expected_build_id is not None and "NovaBuildId" in info:
        _require(info["NovaBuildId"] == expected_build_id, "Info.plist NovaBuildId mismatch")
    for field, expected in (("NovaLanguage", expected_language), ("NovaProfile", expected_profile)):
        if expected is not None and field in info:
            _require(info[field] == expected, f"Info.plist {field} mismatch")
    if "NovaGpuBackend" in info:
        _require(
            str(info["NovaGpuBackend"]).lower() == "metal",
            f"Info.plist NovaGpuBackend must be metal/Metal, got {info['NovaGpuBackend']!r}",
        )
    return {
        "bundleId": info.get("CFBundleIdentifier"),
        "executable": info.get("CFBundleExecutable"),
        "minimumOS": min_os,
        "capabilities": sorted(set(caps)),
    }


def _scan_text_for_local_paths(raw: bytes, label: str, forbidden_roots: list[Path] | None = None) -> None:
    text = raw.decode("utf-8", errors="replace").replace("\\\\", "/").replace("\\/", "/").replace("\\", "/")
    lower = text.casefold()
    for pat in _LOCAL_PATH_RES:
        match = pat.search(lower)
        if match is not None:
            raise ValueError(f"shipping artifact {label} leaked local path ({match.group(0)!r})")
    for root in forbidden_roots or ():
        prefix = root.resolve().as_posix().rstrip("/").casefold() + "/"
        if prefix != "/":
            _require(prefix not in lower, f"shipping artifact {label} leaked build root {prefix!r}")


def check_shipping_isolation(
    app_dir: Path,
    *,
    development: bool,
    managed: bool,
    forbidden_roots: list[Path] | None = None,
    link_map: Path | None = None,
    executable_name: str = DEFAULT_EXECUTABLE,
) -> dict:
    """Enforce static-only bundle layout, native no-VM separation, and shipping isolation."""
    app_dir = Path(app_dir)
    _require(app_dir.is_dir(), f"missing iOS .app bundle directory: {app_dir}")
    checked_files = 0
    for path in sorted(app_dir.rglob("*")):
        _require(not path.is_symlink(), f"symlink forbidden inside iOS app bundle: {path}")
        rel = path.relative_to(app_dir).as_posix()
        rel_lower = rel.lower()

        if path.is_dir():
            _require(
                not rel_lower.endswith(".framework") and not rel_lower.startswith("frameworks/"),
                f"embedded framework violates App Store static-only policy: {rel}",
            )
            continue

        checked_files += 1
        _require(
            not any(rel_lower.endswith(sfx) for sfx in FORBIDDEN_BUNDLE_SUFFIXES),
            f"forbidden dynamic/source artifact in iOS bundle: {rel}",
        )
        _require(
            not rel_lower.startswith("frameworks/"),
            f"embedded Frameworks/ artifact violates App Store static-only policy: {rel}",
        )

        if not managed:
            _require(
                not rel_lower.endswith(".dll")
                and "coreclr" not in rel_lower
                and "monosgen" not in rel_lower
                and "system.private.corelib" not in rel_lower,
                f"native no-VM iOS bundle must not contain CLR/Mono artifact: {rel}",
            )

        if not development:
            _require(
                path.name.lower() != "sources.json",
                f"shipping iOS bundle must not contain sources.json: {rel}",
            )
            if path.suffix.lower() in (".plist", ".json") or path.name == executable_name:
                raw = path.read_bytes()
                _scan_text_for_local_paths(raw, rel, forbidden_roots)
                if path.name == executable_name:
                    for sym in FORBIDDEN_SHIPPING_SYMBOLS:
                        _require(
                            sym.encode("ascii") not in raw,
                            f"shipping binary {rel} contains forbidden development symbol {sym!r}",
                        )

    if not development and link_map is not None and link_map.is_file():
        map_text = link_map.read_text(encoding="utf-8", errors="replace")
        for sym in FORBIDDEN_SHIPPING_SYMBOLS:
            _require(
                sym not in map_text,
                f"shipping link map {link_map.name} contains forbidden development symbol {sym!r}",
            )

    return {
        "checkedFiles": checked_files,
        "shippingIsolated": not development,
        "nativeNoVm": not managed,
        "staticOnly": True,
    }


def check_language_evidence(payload: bytes, names: set[str], *, managed: bool) -> None:
    # Native and managed hosts both export NovaIosStart and use the NovaIos
    # diagnostic prefix. Only AppDelegate.cs registers NovaMetalView.
    markers = (b"Desktop.Game.Enter", b"Nova.IosHost", b"NovaMetalView",
               b"System.Private.CoreLib", b"Microsoft.iOS", b"Nova.Language")
    linked = any(marker in payload for marker in markers)
    metadata = any(name.lower().endswith((".dll", ".aotdata")) for name in names)
    if managed:
        _require(linked or metadata, "managed iOS IPA missing managed runtime or entry evidence")
    else:
        runtime = any(token in payload for token in (b"libcoreclr", b"libmonosgen", b"NovaIos.dll"))
        _require(not (linked or metadata or runtime)
                 and not any("coreclr" in name.lower() or "monosgen" in name.lower() for name in names),
                 "native iOS IPA must not embed managed assemblies or VM runtimes")


def check_ipa_archive(
    ipa_path: Path,
    *,
    build_id: str,
    content_dir: Path,
    development: bool,
    managed: bool,
    forbidden_roots: list[Path] | None = None,
    executable_name: str = DEFAULT_EXECUTABLE,
) -> dict:
    """Verify a packaged NovaGame.ipa archive in pure Python."""
    from .platform import _archive_names

    ipa_path = Path(ipa_path)
    _require(ipa_path.is_file(), f"missing IPA archive at {ipa_path}")
    prefix = "Payload/NovaGame.app/"
    with zipfile.ZipFile(ipa_path, "r") as zf:
        names = _archive_names(zf)
        plist_entry = f"{prefix}Info.plist"
        exe_entry = f"{prefix}{executable_name}"
        _require(plist_entry in names, f"IPA missing {plist_entry}")
        _require(exe_entry in names, f"IPA missing {exe_entry}")

        plist_info = check_info_plist(
            zf.read(plist_entry),
            expected_build_id=build_id,
            expected_executable=executable_name,
            expected_language="managed" if managed else "native",
            expected_profile="development" if development else "shipping",
        )
        exe_bytes = zf.read(exe_entry)
        check_language_evidence(exe_bytes, names, managed=managed)
        macho_info = inspect_macho_binary(
            exe_bytes,
            expected_min_ios=IOS_MIN_VERSION_PACKED,
            require_system_frameworks=True,
        )
        _require(
            build_id.encode("ascii") in exe_bytes,
            f"IPA executable {exe_entry} missing application buildId",
        )

        layout = _content_layout(content_dir)
        for slot, files in layout.items():
            delivery_sha = _sha_file(content_dir / slot / "delivery.json")
            _require(
                delivery_sha.encode("ascii") in exe_bytes,
                f"IPA executable {exe_entry} missing {slot} delivery digest",
            )
            for fname in files:
                asset_entry = f"{prefix}{slot}/{fname}"
                _require(asset_entry in names, f"IPA missing bundled content {asset_entry}")
                actual_sha = _sha_bytes(zf.read(asset_entry))
                expected_sha = _sha_file(content_dir / slot / fname)
                _require(
                    actual_sha == expected_sha,
                    f"IPA content digest mismatch for {asset_entry}",
                )
        expected = {f"{prefix}{slot}/{name}" for slot, files in layout.items() for name in files}
        roots = tuple(f"{prefix}{slot}/".casefold() for slot in ("p", "q"))
        for entry in sorted(names):
            if entry.endswith("/"):
                continue
            if entry.casefold().startswith(roots):
                _require(entry in expected, f"unexpected IPA content {entry}")
            rel = entry[len(prefix):] if entry.startswith(prefix) else entry
            rel_lower = rel.lower()
            _require(
                not rel_lower.startswith("frameworks/")
                and ".framework/" not in rel_lower
                and not any(rel_lower.endswith(sfx) for sfx in FORBIDDEN_BUNDLE_SUFFIXES),
                f"IPA violates App Store static-only policy with {entry!r}",
            )
            if not development:
                _require(
                    not rel_lower.endswith("/sources.json") and rel_lower != "sources.json",
                    f"shipping IPA must not contain sources.json: {entry!r}",
                )

        if not development:
            _scan_text_for_local_paths(exe_bytes, exe_entry, forbidden_roots)
            _scan_text_for_local_paths(zf.read(plist_entry), plist_entry, forbidden_roots)
            for sym in FORBIDDEN_SHIPPING_SYMBOLS:
                _require(
                    sym.encode("ascii") not in exe_bytes,
                    f"shipping IPA binary contains forbidden development symbol {sym!r}",
                )

    return {
        "ipaSha256": _sha_file(ipa_path),
        "ipaBytes": ipa_path.stat().st_size,
        "entryCount": len(names),
        "plist": plist_info,
        "macho": macho_info,
    }


def resolve_resources_root(sdk: Path, *, development: bool) -> Path:
    """Prefer shipping-stripped sdk/resources/ship for Shipping builds when present.

    Falls back to sdk/resources when resources/ship is absent (backward compatibility
    with pre-split SDKs), while failing closed if resources/ship exists but is
    incomplete or symlinked. Development builds always use sdk/resources.
    """
    if development:
        return sdk / "resources"
    ship_root = sdk / "resources/ship"
    if not os.path.lexists(ship_root):
        return sdk / "resources"
    _require(not ship_root.is_symlink() and ship_root.is_dir(), f"invalid resources/ship entry in iOS SDK: {ship_root}")
    res_archive = ship_root / "lib/libnova_resources.a"
    world_res_archive = ship_root / "lib/libnova_world_resources.a"
    _require(
        res_archive.is_file() and world_res_archive.is_file(),
        f"incomplete shipping resources SDK under {ship_root} "
        "(expected both libnova_resources.a and libnova_world_resources.a)",
    )
    return ship_root


def _packages(sdk: Path, build_dir: Path, manifest: dict, development: bool) -> dict[str, str]:
    from .platform import _has_halo
    paths = (build_dir / "packages.txt").read_text(encoding="utf-8").splitlines()
    selected = [Path(name).resolve(strict=True) for name in paths[1:]]
    profile = "dev" if development else "ship"
    metal_gfx = sdk / f"graphics/metal/{profile}/lib/libnova_graphics.a"
    flat_gfx = sdk / f"graphics/{profile}/lib/libnova_graphics.a"
    gfx_archive = metal_gfx if metal_gfx.is_file() else flat_gfx
    res_root = resolve_resources_root(sdk, development=development)
    expected = [
        gfx_archive,
        sdk / "language/lib/libnova_language.a",
        *([sdk / "ship/lib/libnova_halo.a"] if _has_halo(manifest) else []),
        res_root / "lib/libnova_world_resources.a",
        sdk / "world/lib/libnova_world.a",
        res_root / "lib/libnova_resources.a",
        sdk / "runtime/lib/libnova_runtime.a",
    ]
    _require(
        bool(paths) and paths[0] == manifest["buildId"] and selected == expected,
        "link inputs outside the selected iOS SDK",
    )
    return {p.relative_to(sdk).as_posix(): _sha_file(p) for p in selected}


def _check_host_symbols(
    nm: Path,
    otool: Path,
    target_path: Path,
    *,
    is_executable: bool,
    managed: bool,
    development: bool,
    work: Path,
    env: dict,
) -> dict:
    syms = _invoke(work, env, f"macho-nm-{target_path.stem}", [str(nm), "-g", "--defined-only", str(target_path)])
    # NativeAOT supplies its own entry point. The native archive must supply exactly one.
    mains = re.findall(r"^\s*(?:[0-9A-Fa-f]+\s+)?T\s+_main\s*$", syms, re.MULTILINE)
    _require(len(mains) == (0 if managed else 1), f"unexpected iOS main count in {target_path.name}")
    for sym in REQUIRED_IOS_SYMBOLS:
        _require(
            re.search(rf"(?:^|[\s_]){sym}\b", syms, re.MULTILINE) is not None,
            f"missing required iOS host symbol {sym} in {target_path.name}",
        )
    if not development:
        for forbidden in FORBIDDEN_SHIPPING_SYMBOLS:
            _require(
                forbidden not in syms,
                f"shipping binary {target_path.name} exports forbidden dev symbol {forbidden}",
            )
    otool_dylibs: list[str] = []
    if is_executable:
        out = _invoke(work, env, f"macho-otool-{target_path.stem}", [str(otool), "-L", str(target_path)])
        for line in out.splitlines()[1:]:
            stripped = line.strip()
            if not stripped:
                continue
            dylib = stripped.split(" (", 1)[0].strip()
            otool_dylibs.append(dylib)
            for token in FORBIDDEN_DYLIB_TOKENS:
                _require(token.lower() not in dylib.lower(), f"otool -L rejected forbidden dylib {dylib!r}")
            _require(
                dylib.startswith(ALLOWED_SYSTEM_DYLIB_PREFIXES),
                f"otool -L rejected non-system dylib {dylib!r}",
            )
    return {"definedSymbolsChecked": list(REQUIRED_IOS_SYMBOLS), "otoolDylibs": sorted(set(otool_dylibs))}


def _scene_manifest() -> dict:
    # Both native and NativeAOT register this name, in mutually exclusive executables.
    return {
        "UIApplicationSupportsMultipleScenes": False,
        "UISceneConfigurations": {
            "UIWindowSceneSessionRoleApplication": [{
                "UISceneConfigurationName": "Nova",
                "UISceneDelegateClassName": "NovaSceneDelegate",
            }],
        },
    }


def _check_scene_manifest(info: dict) -> None:
    scene = info.get("UIApplicationSceneManifest")
    _require(isinstance(scene, dict) and scene.get("UIApplicationSupportsMultipleScenes") is False,
             "expected a single iOS scene")
    roles = scene.get("UISceneConfigurations")
    configs = roles.get("UIWindowSceneSessionRoleApplication") if isinstance(roles, dict) else None
    _require(isinstance(configs, list) and len(configs) == 1 and isinstance(configs[0], dict)
             and configs[0].get("UISceneDelegateClassName") == "NovaSceneDelegate",
             "expected NovaSceneDelegate for the iOS application scene")


def _render_info_plist(
    source: Path,
    build_dir: Path,
    *,
    build_id: str,
    bundle_id: str,
    app_version: str,
    build_number: str,
    development: bool,
    managed: bool,
) -> bytes:
    def application_plist(info: dict) -> bytes:
        info["UIApplicationSceneManifest"] = _scene_manifest()
        raw = plistlib.dumps(info, fmt=plistlib.FMT_XML, sort_keys=True)
        check_info_plist(raw, expected_build_id=build_id, expected_executable=DEFAULT_EXECUTABLE)
        return raw

    configured = build_dir / "Info.plist"
    if configured.is_file():
        return application_plist(plistlib.loads(configured.read_bytes()))

    template = source / "ios/Info.plist.in"
    if template.is_file():
        text = template.read_text(encoding="utf-8")
        replacements = {
            "@NOVA_IOS_BUNDLE_ID@": bundle_id,
            "@NOVA_BUNDLE_ID@": bundle_id,
            "@NOVA_IOS_APP_VERSION@": app_version,
            "@NOVA_APP_VERSION@": app_version,
            "@NOVA_IOS_BUILD_NUMBER@": build_number,
            "@NOVA_BUILD_NUMBER@": build_number,
            "@NOVA_IOS_MIN_OS_VERSION@": IOS_MIN_VERSION_STR,
            "@NOVA_LIBRARY_BUILD_ID@": build_id,
            "@NOVA_IOS_BACKEND@": "metal",
            "$(PRODUCT_BUNDLE_IDENTIFIER)": bundle_id,
            "$(EXECUTABLE_NAME)": DEFAULT_EXECUTABLE,
            "$(IPHONEOS_DEPLOYMENT_TARGET)": IOS_MIN_VERSION_STR,
            "$(MARKETING_VERSION)": app_version,
            "$(CURRENT_PROJECT_VERSION)": build_number,
        }
        for key, value in replacements.items():
            text = text.replace(key, value)
        return application_plist(plistlib.loads(text.encode("utf-8")))

    plist_obj = {
        "CFBundleDevelopmentRegion": "en",
        "CFBundleExecutable": DEFAULT_EXECUTABLE,
        "CFBundleIdentifier": bundle_id,
        "CFBundleInfoDictionaryVersion": "6.0",
        "CFBundleName": DEFAULT_EXECUTABLE,
        "CFBundlePackageType": "APPL",
        "CFBundleShortVersionString": app_version,
        "CFBundleVersion": build_number,
        "LSRequiresIPhoneOS": True,
        "MinimumOSVersion": IOS_MIN_VERSION_STR,
        "UIApplicationSupportsIndirectInputEvents": True,
        "UIRequiredDeviceCapabilities": ["arm64", "metal"],
        "NovaBuildId": build_id,
        "NovaGpuBackend": "metal",
        "NovaProfile": "development" if development else "shipping",
        "NovaLanguage": "managed" if managed else "native",
        "NovaMinIOSBaseline": IOS_MIN_VERSION_STR,
        "NovaMinXcodeBaseline": "27.0",
    }
    return application_plist(plist_obj)


def _content_layout(output: Path) -> dict[str, tuple[str, ...]]:
    """The driver has validated the delivery and catalog. Omit development source maps."""
    layout = {}
    for slot in ("p", "q"):
        directory = output / slot
        if slot == "q" and not directory.exists():
            continue
        names = _CONTENT_FILES if (directory / "onDemand.pack").exists() else _STARTUP_FILES
        for name in names:
            _require((directory / name).is_file(), f"missing iOS content {slot}/{name}")
        layout[slot] = names
    return layout


def _stage_content(output: Path, dst_root: Path) -> None:
    for slot, files in _content_layout(output).items():
        dst = dst_root / slot
        dst.mkdir(parents=True, exist_ok=True)
        for name in files:
            shutil.copyfile(output / slot / name, dst / name)


def _zip_ipa(app_dir: Path, ipa_path: Path) -> None:
    with zipfile.ZipFile(ipa_path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for path in sorted(app_dir.rglob("*")):
            if path.is_dir():
                continue
            arcname = f"Payload/{app_dir.name}/{path.relative_to(app_dir).as_posix()}"
            info = zipfile.ZipInfo(arcname, date_time=(2026, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            mode = 0o755 if path.name == DEFAULT_EXECUTABLE else 0o644
            info.external_attr = (mode & 0xFFFF) << 16
            zf.writestr(info, path.read_bytes())


def _read_entitlements(path: Path, *, development: bool) -> bytes:
    # The external file need not be present in the IPA. Enforce the same
    # restrictions as the independent verifier before invoking codesign.
    raw = path.read_bytes()
    try:
        entitlements = plistlib.loads(raw)
    except Exception:
        raise ValueError("invalid signing entitlements plist") from None
    _require(isinstance(entitlements, dict), "signing entitlements must be a dictionary")
    for key in ("com.apple.security.cs.allow-jit", "com.apple.security.cs.allow-unsigned-executable-memory",
                "com.apple.security.cs.disable-library-validation", "dynamic-codesigning"):
        _require(entitlements.get(key, False) is False, f"forbidden iOS entitlement {key}")
    debug = entitlements.get("get-task-allow", False)
    _require(type(debug) is bool and (development or not debug), "invalid get-task-allow for iOS profile")
    return raw


def _maybe_codesign(app_dir: Path, toolchain: dict, options: dict, work: Path, env: dict, *, development: bool) -> bool:
    identity = options.get("signing_identity")
    entitlements = options.get("entitlements")
    if entitlements is not None:
        _require(bool(identity), "iOS entitlements require a signing identity")
        raw = _read_entitlements(Path(entitlements), development=development)
    profile = options.get("provisioning_profile")
    if profile is not None:
        prof_path = Path(profile).resolve(strict=True)
        shutil.copyfile(prof_path, app_dir / "embedded.mobileprovision")
    if not identity:
        return False
    codesign = toolchain["tools"]["codesign"]
    cmd = [str(codesign), "--force", "--sign", str(identity), "--timestamp=none"]
    if entitlements is None:
        _invoke(work, env, "codesign-app", [*cmd, str(app_dir)], private=True)
    else:
        # Pass exactly the validated bytes, outside the app, and retain no
        # private signing inputs in the build logs or output tree.
        with tempfile.TemporaryDirectory(prefix="nova-sign-", dir=work) as temp:
            checked = Path(temp) / "entitlements.plist"
            checked.write_bytes(raw)
            _invoke(work, env, "codesign-app", [*cmd, "--entitlements", str(checked), str(app_dir)], private=True)
    _invoke(work, env, "codesign-verify", [str(codesign), "--verify", "--deep", "--strict", str(app_dir)],
            private=True)
    return True


def _link_native_executable(
    build_dir: Path,
    host_archive: Path,
    sdk_archives: list[Path],
    toolchain: dict,
    development: bool,
    work: Path,
    env: dict,
) -> tuple[Path, Path]:
    existing_exe = build_dir / DEFAULT_EXECUTABLE
    existing_map = build_dir / "nova_ios_host.map"
    if existing_exe.is_file() and existing_map.is_file() and existing_map.stat().st_size > 0:
        return existing_exe, existing_map

    clangxx = toolchain["tools"]["clang++"]
    out_exe = build_dir / DEFAULT_EXECUTABLE
    out_map = build_dir / "nova_ios_host.map"
    cmd = [
        str(clangxx),
        "-arch", "arm64",
        "-isysroot", str(toolchain["sdkPath"]),
        f"-miphoneos-version-min={IOS_MIN_VERSION_STR}",
        f"-target", TARGET_TRIPLE,
        "-fobjc-arc",
        "-Wl,-dead_strip",
        "-Xlinker", "-map", "-Xlinker", str(out_map),
        "-Wl,-force_load", str(host_archive),
        *[str(a) for a in sdk_archives],
        "-framework", "Metal",
        "-framework", "UIKit",
        "-framework", "Foundation",
        "-framework", "QuartzCore",
        "-framework", "CoreGraphics",
        "-framework", "AVFAudio",
        "-o", str(out_exe),
    ]
    _invoke(work, env, "link-native-ios", cmd, cwd=build_dir)
    if not development:
        strip_tool = toolchain["tools"]["strip"]
        _invoke(work, env, "strip-native-ios", [str(strip_tool), "-x", str(out_exe)], cwd=build_dir)
    _require(out_exe.is_file() and out_map.is_file() and out_map.stat().st_size > 0,
             "failed to link native iOS arm64 Mach-O executable and map")
    return out_exe, out_map


def _package_native_ipa(
    *,
    source: Path,
    build_dir: Path,
    work: Path,
    output: Path,
    exe_path: Path,
    build_id: str,
    development: bool,
    toolchain: dict,
    options: dict,
    env: dict,
    forbidden_roots: list[Path],
    link_map: Path,
) -> tuple[Path, dict]:
    pkg_dir = work / "native-ipa"
    app_dir = pkg_dir / "Payload" / f"{DEFAULT_EXECUTABLE}.app"
    app_dir.mkdir(parents=True)

    dst_exe = app_dir / DEFAULT_EXECUTABLE
    shutil.copyfile(exe_path, dst_exe)
    os.chmod(dst_exe, 0o755)

    bundle_id = str(options.get("bundle_id") or DEFAULT_BUNDLE_ID)
    app_version = str(options.get("app_version") or DEFAULT_APP_VERSION)
    build_number = str(options.get("build_number") or DEFAULT_BUILD_NUMBER)
    plist_bytes = _render_info_plist(
        source, build_dir,
        build_id=build_id, bundle_id=bundle_id, app_version=app_version, build_number=build_number,
        development=development, managed=False,
    )
    (app_dir / "Info.plist").write_bytes(plist_bytes)
    (app_dir / "PkgInfo").write_bytes(b"APPL????")
    _stage_content(output, app_dir)

    isolation = check_shipping_isolation(
        app_dir,
        development=development,
        managed=False,
        forbidden_roots=forbidden_roots,
        link_map=link_map,
    )
    signed = _maybe_codesign(app_dir, toolchain, options, work, env, development=development)
    final_ipa = output / f"{DEFAULT_EXECUTABLE}.ipa"
    _zip_ipa(app_dir, final_ipa)
    isolation["codesigned"] = signed
    return final_ipa, isolation


def _managed_publish_command(dotnet: Path, project: Path, merged: Path, content: Path, link_map: Path,
                             bundle_id: str, build_id: str, development: bool) -> list[str]:
    # Keep the outer work path out of MSBuild's comma/semicolon-delimited -p: values.
    # All inputs except the tool and project are siblings in this private build tree.
    def relative(path: Path) -> str:
        return Path(os.path.relpath(path, project.parent)).as_posix()

    _require(re.fullmatch(r"[A-Za-z0-9.-]+", bundle_id), "invalid iOS bundle identifier")
    return [
        str(dotnet), "publish", str(project), "-c", "Release", "-r", "ios-arm64", "--disable-build-servers",
        f"-p:ApplicationId={bundle_id}",
        f"-p:NovaHostLibrary={relative(merged)}",
        f"-p:NovaContentDir={relative(content)}",
        f"-p:NovaBuildId={build_id}",
        f"-p:NovaDevelopment={'true' if development else 'false'}",
        f"-p:OutputPath={relative(link_map.parent)}/",
        f"-p:NovaLinkMap={relative(link_map)}",
        # Sign the final staged .app exactly once using the caller's explicit options.
        "-p:EnableCodeSigning=false", "-p:BuildIpa=false", "-p:RestoreIgnoreFailedSources=true",
    ]


def _check_managed_link_map(path: Path) -> None:
    _require(path.is_file() and not path.is_symlink(), "missing NativeAOT link map")
    text = path.read_text(encoding="utf-8", errors="replace")
    # Dead-stripped symbols in an Apple map are not evidence of static P/Invoke linkage.
    live = text.partition("# Dead Stripped Symbols:")[0]
    _require("# Symbols:" in live, "invalid NativeAOT link map")
    definitions = set(re.findall(r"^0x[0-9a-fA-F]+\s+0x[0-9a-fA-F]+\s+\[\s*\d+\]\s+_(\w+)\s*$",
                                 live.split("# Symbols:", 1)[1], re.MULTILINE))
    for name in ("main", *REQUIRED_IOS_SYMBOLS, "NovaGameInput", "NovaGameDraw"):
        _require(name in definitions, f"missing live NativeAOT symbol {name}")


def _package_managed_ipa(
    *,
    source: Path,
    sdk: Path,
    build_dir: Path,
    work: Path,
    output: Path,
    host_archive: Path,
    sdk_archives: list[Path],
    build_id: str,
    development: bool,
    toolchain: dict,
    options: dict,
    env: dict,
    forbidden_roots: list[Path],
) -> tuple[Path, Path, dict]:
    dotnet = Path(options["dotnet"]).resolve(strict=True)
    _require(dotnet.is_file(), f"missing dotnet executable: {dotnet}")

    libtool = toolchain["tools"]["libtool"]
    merged_archive = build_dir / "libnova_ios_host_merged.a"
    _invoke(
        work, env, "libtool-merge-ios",
        [str(libtool), "-static", "-o", str(merged_archive), str(host_archive), *[str(a) for a in sdk_archives]],
        cwd=build_dir,
    )

    proj_dir = work / "managed-app"
    (proj_dir / "sdk").mkdir(parents=True)
    shutil.copyfile(source / "managed/NovaIos.csproj", proj_dir / "NovaIos.csproj")
    shutil.copyfile(source / "managed/AppDelegate.cs", proj_dir / "AppDelegate.cs")
    from .platform import _stage_managed_project, _stage_managed_sdk
    _stage_managed_project(source / "project", proj_dir)
    _stage_managed_sdk(sdk, proj_dir / "sdk")

    bundle_id = str(options.get("bundle_id") or DEFAULT_BUNDLE_ID)
    app_version = str(options.get("app_version") or DEFAULT_APP_VERSION)
    build_number = str(options.get("build_number") or DEFAULT_BUILD_NUMBER)
    plist_bytes = _render_info_plist(
        source, build_dir,
        build_id=build_id, bundle_id=bundle_id, app_version=app_version, build_number=build_number,
        development=development, managed=True,
    )
    info_plist_path = proj_dir / "Info.plist"
    info_plist_path.write_bytes(plist_bytes)

    content_stage = work / "managed-assets"
    _stage_content(output, content_stage)

    publish_dir = work / "managed-publish"
    publish_dir.mkdir()
    link_map = publish_dir / "nova_ios_host.map"
    managed_env = dict(
        env,
        DOTNET_ROOT=str(dotnet.parent),
        PATH=os.pathsep.join([str(dotnet.parent), env.get("PATH", "")]),
    )
    if options.get("nuget_cache"):
        managed_env["NUGET_PACKAGES"] = str(Path(options["nuget_cache"]).resolve(strict=True))

    cmd = _managed_publish_command(dotnet, proj_dir / "NovaIos.csproj", merged_archive, content_stage,
                                   link_map, bundle_id, build_id, development)
    _invoke(work, managed_env, "dotnet-publish-ios", cmd, cwd=proj_dir)

    _check_managed_link_map(link_map)
    built_app = publish_dir / f"{DEFAULT_EXECUTABLE}.app"
    _require(built_app.is_dir() and not built_app.is_symlink()
             and (built_app / DEFAULT_EXECUTABLE).is_file(), f"missing NativeAOT app or executable in {built_app}")
    _require(not (built_app / "_CodeSignature").exists() and not (built_app / "embedded.mobileprovision").exists(),
             "unexpected signing artifacts before final iOS staging")
    info = plistlib.loads((built_app / "Info.plist").read_bytes())
    validated = check_info_plist(info, expected_build_id=build_id)
    _require(validated["bundleId"] == bundle_id and info.get("NovaBuildId") == build_id,
             "NativeAOT app does not match the selected bundle and build")
    _check_scene_manifest(info)
    pkg_dir = work / "managed-ipa"
    staged_app = pkg_dir / "Payload" / f"{DEFAULT_EXECUTABLE}.app"
    shutil.copytree(built_app, staged_app, symlinks=True)
    layout = _content_layout(output)
    for slot in ("p", "q"):
        files = layout.get(slot, ())
        folder = staged_app / slot
        if not files:
            _require(not folder.exists(), f"unexpected NativeAOT bundle resources in {slot}")
            continue
        _require(folder.is_dir() and {p.name for p in folder.iterdir()} == set(files),
                 f"unexpected NativeAOT bundle resources in {slot}")
        for name in files:
            asset = staged_app / slot / name
            _require(asset.is_file() and _sha_file(asset) == _sha_file(output / slot / name),
                     f"missing or changed NativeAOT bundle resource {slot}/{name}")

    isolation = check_shipping_isolation(
        staged_app,
        development=development,
        managed=True,
        forbidden_roots=forbidden_roots,
        link_map=link_map,
    )
    signed = _maybe_codesign(staged_app, toolchain, options, work, env, development=development)
    final_ipa = output / f"{DEFAULT_EXECUTABLE}.ipa"
    _zip_ipa(staged_app, final_ipa)
    isolation["codesigned"] = signed
    return final_ipa, link_map, isolation


def build(
    *,
    source: Path,
    sdk: Path,
    work: Path,
    output: Path,
    managed: bool,
    development: bool,
    build_id: str,
    options: dict,
) -> dict:
    """Compile and package one iOS arm64 Metal IPA. Fails closed on non-macOS hosts."""
    _require(type(managed) is bool and type(development) is bool, "invalid iOS build flags")
    _require(
        isinstance(build_id, str) and _HEX64_RE.fullmatch(build_id) is not None,
        "invalid buildId",
    )
    backend = options.get("backend", "metal")
    _require(
        backend == "metal",
        f"unsupported iOS backend {backend!r} (ADR-0031 permits Metal single-backend only)",
    )
    jobs = options.get("jobs", 2)
    _require(type(jobs) is int and jobs > 0, "invalid build parallelism")

    # Fail closed immediately on Windows/Linux or non-Apple-Silicon hosts.
    require_macos_host()

    source, sdk, work, output = (Path(p).resolve(strict=True) for p in (source, sdk, work, output))
    _require(
        not any(work.iterdir()) and not ({p.name for p in output.iterdir()} - {"p", "q"}),
        "use a fresh work and deployment directory",
    )

    manifest = json.loads((sdk / "language/share/NovaLanguage/manifest.json").read_text(encoding="utf-8"))
    _require(
        isinstance(manifest, dict)
        and manifest.get("platform") == "ios"
        and manifest.get("abiVersion") == 1
        and manifest.get("callConvention") == "cdecl"
        and isinstance(manifest.get("buildId"), str)
        and _HEX64_RE.fullmatch(manifest["buildId"]) is not None,
        "incompatible iOS language SDK",
    )

    temp = work / "temp"
    home = work / "home"
    temp.mkdir()
    home.mkdir()
    env = os.environ.copy()
    for name in ("CMAKE_PREFIX_PATH", "CMAKE_TOOLCHAIN_FILE", "CXXFLAGS", "LDFLAGS", "IPHONEOS_DEPLOYMENT_TARGET"):
        env.pop(name, None)
    env.update(
        HOME=str(home),
        TMP=str(temp),
        TEMP=str(temp),
        TMPDIR=str(temp),
        DOTNET_CLI_HOME=str(home),
        DOTNET_NOLOGO="1",
        DOTNET_CLI_TELEMETRY_OPTOUT="1",
        DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="1",
        MSBUILDDISABLENODEREUSE="1",
    )

    toolchain = probe_macos_toolchain(work, env, options)
    if toolchain["developerDir"]:
        env["DEVELOPER_DIR"] = toolchain["developerDir"]

    bundle_id = str(options.get("bundle_id") or DEFAULT_BUNDLE_ID)
    app_version = str(options.get("app_version") or DEFAULT_APP_VERSION)
    build_number = str(options.get("build_number") or DEFAULT_BUILD_NUMBER)
    res_root = resolve_resources_root(sdk, development=development)
    resources_shipping_stripped = (not development) and (res_root == sdk / "resources/ship")

    build_dir = work / "native"
    build_dir.mkdir()
    _invoke(work, env, "cmake-configure", [
        "cmake", "-G", "Ninja",
        "-S", str(source / "ios"),
        "-B", str(build_dir),
        "-DCMAKE_SYSTEM_NAME=iOS",
        "-DCMAKE_OSX_ARCHITECTURES=arm64",
        f"-DCMAKE_OSX_SYSROOT={toolchain['sdkPath']}",
        f"-DCMAKE_OSX_DEPLOYMENT_TARGET={IOS_MIN_VERSION_STR}",
        "-DCMAKE_BUILD_TYPE=Release",
        f"-DNOVA_LIBRARY_SDK={sdk}",
        f"-DNovaResources_DIR={res_root / 'lib/cmake/NovaResources'}",
        f"-DNOVA_RESOURCES_SHIPPING_STRIP={'ON' if resources_shipping_stripped else 'OFF'}",
        f"-DNOVA_LIBRARY_BUILD_ID={build_id}",
        f"-DNOVA_LIBRARY_MANAGED={'ON' if managed else 'OFF'}",
        f"-DNOVA_LIBRARY_DEVELOPMENT={'ON' if development else 'OFF'}",
        "-DNOVA_IOS_BACKEND=metal",
        f"-DNOVA_IOS_BUNDLE_ID={bundle_id}",
        f"-DNOVA_IOS_APP_VERSION={app_version}",
        f"-DNOVA_IOS_BUILD_NUMBER={build_number}",
        f"-DNOVA_IOS_MIN_OS_VERSION={IOS_MIN_VERSION_STR}",
    ])
    _invoke(work, env, "cmake-build", [
        "cmake", "--build", str(build_dir), "--parallel", str(jobs),
    ])

    host_archive = build_dir / "libnova_ios_host.a"
    _require(host_archive.is_file(), f"missing compiled static host library {host_archive}")
    archives = _packages(sdk, build_dir, manifest, development)
    sdk_archives = [sdk / rel for rel in archives]

    nm = toolchain["tools"]["nm"]
    otool = toolchain["tools"]["otool"]
    symbol_info = _check_host_symbols(
        nm, otool, host_archive,
        is_executable=False, managed=managed, development=development, work=work, env=env,
    )

    forbidden_roots = [source, sdk, work, output]
    if managed:
        final_ipa, link_map, isolation_info = _package_managed_ipa(
            source=source, sdk=sdk, build_dir=build_dir, work=work, output=output,
            host_archive=host_archive, sdk_archives=sdk_archives,
            build_id=build_id, development=development,
            toolchain=toolchain, options=options, env=env, forbidden_roots=forbidden_roots,
        )
    else:
        exe_path, link_map = _link_native_executable(
            build_dir, host_archive, sdk_archives, toolchain, development, work, env,
        )
        symbol_info = _check_host_symbols(
            nm, otool, exe_path,
            is_executable=True, managed=False, development=development, work=work, env=env,
        )
        final_ipa, isolation_info = _package_native_ipa(
            source=source, build_dir=build_dir, work=work, output=output,
            exe_path=exe_path, build_id=build_id, development=development,
            toolchain=toolchain, options=options, env=env,
            forbidden_roots=forbidden_roots, link_map=link_map,
        )

    ipa_info = check_ipa_archive(
        final_ipa,
        build_id=build_id,
        content_dir=output,
        development=development,
        managed=managed,
        forbidden_roots=forbidden_roots,
    )

    isolation_info["resourcesShippingStripped"] = resources_shipping_stripped
    return {
        "entry": f"{DEFAULT_EXECUTABLE}.ipa",
        "backend": "metal",
        "languageBuildId": manifest["buildId"],
        "archives": archives,
        "map": link_map.relative_to(work).as_posix(),
        "macho": {
            **ipa_info["macho"],
            "symbols": symbol_info,
        },
        "isolation": isolation_info,
        "toolchain": {
            "xcodeVersion": toolchain["xcodeVersion"],
            "xcodeBuild": toolchain["xcodeBuild"],
            "sdkVersion": toolchain["sdkVersion"],
            "sdkBuild": toolchain["sdkBuild"],
            "minimumOS": IOS_MIN_VERSION_STR,
            "msl": MSL_MIN_VERSION_STR,
            "targetTriple": TARGET_TRIPLE,
        },
    }
