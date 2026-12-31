"""Independent offline IPA / .app / Mach-O / Info.plist / shipping isolation verifier for LBSHIP-02.

Verifies an iOS arm64 + Metal package produced for SPEC-010 (LIB) against its
pinned receipt.json without requiring macOS, Xcode, or physical iOS hardware:

- Receipt SHA-256 pin, strict duplicate-key & non-finite JSON rejection
- Single-slice 64-bit little-endian arm64 Mach-O header (0xfeedfacf +
  CPU_TYPE_ARM64), MH_EXECUTE, LC_BUILD_VERSION (PLATFORM_IOS=2, minos=15.0;
  rejects simulator & fat binaries), and system-only dylib load commands
- Info.plist validation (MinimumOSVersion=15.0, CFBundleExecutable,
  CFBundlePackageType=APPL, LSRequiresIPhoneOS=true,
  UIRequiredDeviceCapabilities arm64+metal, no simulator platform markers)
- Embedded p/ and optional q/ content digests (delivery.json, catalog.json,
  startup.pack and any declared onDemand.pack) plus buildId & delivery digests in Mach-O
- App Store static-only compliance (rejects .dylib, embedded .framework,
  non-system LC_LOAD_DYLIB, JIT/unsigned-memory entitlements)
- Native no-VM isolation vs managed static-linked .NET iOS runtime checks
- Shipping isolation (rejects sources.json, debug artifacts, local workspace
  paths, and development observation hooks)

Offline verification only produces PASSED_OFFLINE_ONLY / deviceExecution=not_run
and never substitutes for macOS/Xcode 27+ compilation or physical iOS testing.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath
import plistlib
import re
import stat
import struct
import sys
import zipfile

_HEX64 = re.compile(r"^[0-9a-f]{64}$")
_VERSION_RE = re.compile(r"^[1-9]\d{0,4}(?:\.(?:0|[1-9]\d{0,2})){1,2}$", re.ASCII)
_BUNDLE_ID_RE = re.compile(r"^[A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)+$", re.ASCII)

# Mach-O constants (little-endian 64-bit arm64 iPhoneOS)
MACHO_MAGIC_64 = 0xFEEDFACF
MACHO_FAT_MAGICS = frozenset({0xCAFEBABE, 0xBEBAFECA, 0xCAFEBABF, 0xBFBAFECA})
CPU_TYPE_ARM64 = 0x0100000C
MH_EXECUTE = 0x00000002

LC_LOAD_DYLIB = 0x0000000C
LC_LOAD_WEAK_DYLIB = 0x80000018
LC_REEXPORT_DYLIB = 0x8000001F
LC_LAZY_LOAD_DYLIB = 0x00000020
LC_LOAD_UPWARD_DYLIB = 0x80000023
LC_DYLIB_COMMANDS = frozenset({
    LC_LOAD_DYLIB,
    LC_LOAD_WEAK_DYLIB,
    LC_REEXPORT_DYLIB,
    LC_LAZY_LOAD_DYLIB,
    LC_LOAD_UPWARD_DYLIB,
})
LC_VERSION_MIN_IPHONEOS = 0x00000025
LC_BUILD_VERSION = 0x00000032
LC_RPATH = 0x8000001C

PLATFORM_IOS = 2
PLATFORM_IOSSIMULATOR = 7
IOS_MIN_VERSION_STR = "15.0"
IOS_MIN_VERSION_TUPLE = (15, 0, 0)
IOS_MIN_VERSION_PACKED = 0x000F0000

_STARTUP_FILES = ("delivery.json", "catalog.json", "startup.pack")

_FORBIDDEN_STATIC_SUFFIXES = (".dylib", ".so", ".a")
_FORBIDDEN_SOURCE_SUFFIXES = (".metal", ".air", ".das", ".cpp", ".mm", ".hpp", ".h")
_FORBIDDEN_NATIVE_VM_SUFFIXES = (".dll", ".exe", ".pdb", ".aotdata", ".runtimeconfig.json", ".deps.json")
_FORBIDDEN_NATIVE_VM_PATH_TOKENS = (
    "coreclr",
    "monosgen",
    "libmono",
    "dotnet",
    "microsoft.ios",
    "novaios",
)
_MANAGED_EVIDENCE_BINARY_MARKERS = (
    b"Desktop.Game.Enter",
    b"Nova.IosHost",
    # Registered by AppDelegate.cs only. The common NovaIos* exports and
    # native_main.mm audio diagnostics are present in no-VM builds too.
    b"NovaMetalView",
    b"System.Private.CoreLib",
    b"Microsoft.iOS",
    b"Nova.Language",
)
_FORBIDDEN_NATIVE_VM_BINARY_MARKERS = (
    b"libcoreclr",
    b"libmonosgen",
    b"NovaIos.dll",
    *_MANAGED_EVIDENCE_BINARY_MARKERS,
)
_REQUIRED_SYSTEM_FRAMEWORKS = ("Metal", "UIKit", "Foundation", "QuartzCore")
_FORBIDDEN_DYLIB_TOKENS = (
    "opengles",
    "glkit",
    "moltenvk",
    "vulkan",
    "gles",
    "coreclr",
    "monosgen",
    "libmono",
)
_FORBIDDEN_ENTITLEMENTS = (
    "com.apple.security.cs.allow-jit",
    "com.apple.security.cs.allow-unsigned-executable-memory",
    "com.apple.security.cs.disable-library-validation",
    "dynamic-codesigning",
)
_SHIPPING_FORBIDDEN_PATH_PATTERNS = (
    b"F:/NovaEngine",
    b"F:\\NovaEngine",
    b"C:/Users/",
    b"C:\\Users\\",
    b"/Users/",
    b"/Volumes/",
    b"NovaEngine/engine/",
    b"NovaEngine\\engine\\",
)
_SHIPPING_FORBIDDEN_DEV_MARKERS = (
    b"novaInspect",
    b"NovaTrace",
    b"Nova::Trace",
    b"NOVA_GRAPHICS_TRACE",
    b"NovaIosQueryObservation",
    b"nova_dev_session",
    b"NOVA_LIBRARY_DEVELOPMENT=1",
)
_SHIPPING_FORBIDDEN_DEBUG_SUFFIXES = (".pdb", ".map", ".dwarf")


class IosVerifyError(ValueError):
    """Raised when an iOS .ipa, .app bundle, or receipt fails offline verification."""


def _require(ok: bool, message: str) -> None:
    if not ok:
        raise IosVerifyError(message)


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _parse_version_tuple(value: str) -> tuple[int, int, int]:
    _require(isinstance(value, str) and _VERSION_RE.fullmatch(value) is not None,
             f"invalid version string {value!r}; expected major.minor[.patch]")
    parts = [int(p) for p in value.split(".")]
    if len(parts) == 2:
        parts.append(0)
    major, minor, patch = parts
    _require(major <= 65535 and minor <= 255 and patch <= 255, f"version component overflow: {value!r}")
    return major, minor, patch


def _pack_version(ver: tuple[int, int, int]) -> int:
    return (ver[0] << 16) | (ver[1] << 8) | ver[2]


def _unpack_version(packed: int) -> str:
    major = (packed >> 16) & 0xFFFF
    minor = (packed >> 8) & 0xFF
    patch = packed & 0xFF
    return f"{major}.{minor}" if patch == 0 else f"{major}.{minor}.{patch}"


def _check_plain_path(path: Path) -> None:
    attrs = path.lstat()
    _require(
        not stat.S_ISLNK(attrs.st_mode)
        and not (getattr(attrs, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)),
        f"symlink or reparse point forbidden at {path}",
    )


def _validate_archive_entry_name(name: str) -> str:
    _require(
        bool(name) and "\\" not in name and ":" not in name and "\x00" not in name and not name.startswith("/"),
        f"unsafe archive entry path: {name!r}",
    )
    # Inspect the original segments before PurePosixPath can collapse '.' or '//'.
    parts = name.removesuffix("/").split("/")
    _require(not any(part in ("", ".", "..") for part in parts), f"path traversal entry forbidden: {name!r}")
    return name


def _load_receipt(package_dir: Path, pin: str) -> dict:
    _require(isinstance(pin, str) and _HEX64.fullmatch(pin) is not None, f"invalid receipt pin: {pin!r}")
    rpath = package_dir / "receipt.json"
    _require(rpath.is_file(), f"missing receipt.json in {package_dir}")
    _check_plain_path(rpath)
    raw = rpath.read_bytes()
    actual = _sha(raw)
    _require(actual == pin, f"receipt.json digest mismatch: expected {pin}, got {actual}")

    def unique_pairs(pairs: list[tuple[str, object]]) -> dict:
        obj: dict = {}
        for k, v in pairs:
            if k in obj:
                raise IosVerifyError(f"duplicate JSON key {k!r} in receipt.json")
            obj[k] = v
        return obj

    def reject_constant(token: str) -> None:
        raise IosVerifyError(f"non-finite JSON constant {token!r} in receipt.json")

    try:
        receipt = json.loads(raw.decode("utf-8"), object_pairs_hook=unique_pairs, parse_constant=reject_constant)
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise IosVerifyError(f"invalid receipt.json: {exc}") from exc

    _require(isinstance(receipt, dict), "receipt.json must be a JSON object")
    _require(receipt.get("schema") == "nova.platform.app.v1", f"unexpected receipt schema {receipt.get('schema')!r}")
    _require(receipt.get("target") == "ios", f"expected target='ios', got {receipt.get('target')!r}")
    _require(type(receipt.get("linked")) is bool and receipt["linked"] is True, "expected linked=true")
    _require(receipt.get("backend") == "metal",
             f"ADR-0031 requires backend='metal' only on iOS, got {receipt.get('backend')!r}")
    _require(receipt.get("profile") in ("development", "shipping"),
             f"invalid profile {receipt.get('profile')!r}")
    _require(receipt.get("language") in ("native", "managed"),
             f"invalid language {receipt.get('language')!r}")

    entry = receipt.get("entry")
    _require(isinstance(entry, str) and entry in ("NovaGame.ipa", "NovaGame.app"),
             f"unexpected iOS entry {entry!r}; expected 'NovaGame.ipa' or 'NovaGame.app'")

    build_id = receipt.get("buildId")
    _require(isinstance(build_id, str) and _HEX64.fullmatch(build_id) is not None,
             f"invalid buildId in receipt.json: {build_id!r}")

    content = receipt.get("content")
    _require(isinstance(content, dict) and set(content) in ({"p"}, {"p", "q"}),
             "receipt.json expected p and optional q content")
    if "inputs" in receipt:
        _require(isinstance(receipt["inputs"], dict) and receipt["inputs"].get("content") == content,
                 "receipt.json content does not match build inputs")
    deliveries: dict[str, str] = {}
    for slot in content:
        slot_obj = content.get(slot)
        _require(isinstance(slot_obj, dict), f"receipt.json content.{slot} must be an object")
        d = slot_obj.get("delivery")
        _require(isinstance(d, str) and _HEX64.fullmatch(d) is not None,
                 f"invalid content.{slot}.delivery digest: {d!r}")
        deliveries[slot] = d
    _require(deliveries["p"] != deliveries.get("q"), "p and q delivery digests must be distinct revisions")

    files = receipt.get("files")
    _require(isinstance(files, dict) and bool(files), "receipt.json missing files map")
    for k, v in files.items():
        _require(isinstance(k, str) and isinstance(v, str) and _HEX64.fullmatch(v) is not None,
                 f"invalid receipt.json files entry: {k!r}")
        if k.casefold().startswith(("p/", "q/")):
            _require(k[0] in content, f"undeclared slot in receipt.json files: {k}")
    return receipt


def inspect_macho_arm64(raw: bytes, *, expected_min_os: str = IOS_MIN_VERSION_STR) -> dict:
    """Validate single-slice 64-bit little-endian arm64 Mach-O executable and load commands."""
    _require(isinstance(raw, (bytes, bytearray)) and len(raw) >= 32, "Mach-O executable is missing or truncated")
    magic_be = struct.unpack_from(">I", raw, 0)[0]
    _require(magic_be not in MACHO_FAT_MAGICS,
             "fat/universal Mach-O binary is forbidden; ADR-0031 requires single-slice arm64")

    magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, _reserved = struct.unpack_from("<8I", raw, 0)
    _require(magic == MACHO_MAGIC_64,
             f"expected 64-bit little-endian Mach-O magic 0x{MACHO_MAGIC_64:08x}, got 0x{magic:08x}")
    _require(cputype == CPU_TYPE_ARM64,
             f"expected CPU_TYPE_ARM64 (0x{CPU_TYPE_ARM64:08x}), got 0x{cputype:08x}")
    _require(filetype == MH_EXECUTE,
             f"expected MH_EXECUTE (0x{MH_EXECUTE:08x}) main binary, got 0x{filetype:08x}")
    _require(32 + sizeofcmds <= len(raw),
             f"Mach-O load commands ({sizeofcmds} bytes) exceed executable size ({len(raw)} bytes)")

    expected_packed = _pack_version(_parse_version_tuple(expected_min_os))
    offset = 32
    end = 32 + sizeofcmds
    build_cmd: tuple[int, int, int] | None = None
    legacy_min_ios: tuple[int, int] | None = None
    linked_dylibs: list[str] = []

    for idx in range(ncmds):
        _require(offset + 8 <= end, f"truncated Mach-O load command #{idx}")
        cmd, cmdsize = struct.unpack_from("<2I", raw, offset)
        _require(cmdsize >= 8 and cmdsize % 4 == 0 and offset + cmdsize <= end,
                 f"invalid Mach-O load command #{idx} bounds (cmd=0x{cmd:x}, size={cmdsize})")

        if cmd == LC_BUILD_VERSION:
            _require(cmdsize >= 24, "truncated LC_BUILD_VERSION load command")
            _require(build_cmd is None, "duplicate LC_BUILD_VERSION load command")
            platform_id, minos, sdk_ver, ntools = struct.unpack_from("<4I", raw, offset + 8)
            _require(cmdsize == 24 + 8 * ntools, "LC_BUILD_VERSION tool list size mismatch")
            build_cmd = (platform_id, minos, sdk_ver)
        elif cmd == LC_VERSION_MIN_IPHONEOS:
            _require(cmdsize == 16, "invalid LC_VERSION_MIN_IPHONEOS load command size")
            _require(legacy_min_ios is None, "duplicate LC_VERSION_MIN_IPHONEOS load command")
            legacy_min_ios = struct.unpack_from("<2I", raw, offset + 8)
        elif cmd == LC_RPATH:
            raise IosVerifyError("App Store static-only violation: LC_RPATH load command is forbidden")
        elif cmd in LC_DYLIB_COMMANDS:
            _require(cmdsize >= 24, f"truncated dylib load command 0x{cmd:x}")
            name_offset = struct.unpack_from("<I", raw, offset + 8)[0]
            _require(24 <= name_offset < cmdsize, f"invalid dylib name offset {name_offset} in cmd 0x{cmd:x}")
            name_slice = raw[offset + name_offset : offset + cmdsize]
            nul = name_slice.find(b"\x00")
            _require(nul >= 0, "unterminated dylib path in Mach-O load command")
            name_bytes = name_slice[:nul]
            try:
                dylib_path = name_bytes.decode("utf-8")
            except UnicodeDecodeError as exc:
                raise IosVerifyError(f"non-UTF-8 dylib path in Mach-O load command: {exc}") from exc
            _require(bool(dylib_path), "empty dylib path in Mach-O load command")
            _require(
                dylib_path.startswith(("/System/Library/Frameworks/", "/usr/lib/"))
                and not any(part in ("", ".", "..") for part in dylib_path[1:].split("/")),
                f"App Store static-only violation: non-system dynamic library linked: {dylib_path!r}",
            )
            low = dylib_path.lower()
            for token in _FORBIDDEN_DYLIB_TOKENS:
                _require(token not in low, f"forbidden dynamic library in Mach-O load command: {dylib_path!r}")
            linked_dylibs.append(dylib_path)

        offset += cmdsize

    _require(offset == end, "Mach-O ncmds and sizeofcmds disagree")
    _require(build_cmd is not None,
             "Mach-O missing LC_BUILD_VERSION (legacy LC_VERSION_MIN_IPHONEOS-only binary rejected)")
    platform_id, minos, sdk_ver = build_cmd
    _require(platform_id != PLATFORM_IOSSIMULATOR,
             "Mach-O targets iPhoneSimulator (PLATFORM_IOSSIMULATOR=7); expected iPhoneOS device (PLATFORM_IOS=2)")
    _require(platform_id == PLATFORM_IOS,
             f"Mach-O platform mismatch: expected PLATFORM_IOS ({PLATFORM_IOS}), got {platform_id}")
    _require(minos >= IOS_MIN_VERSION_PACKED,
             f"Mach-O LC_BUILD_VERSION minos {_unpack_version(minos)} is below ADR-0031 minimum 15.0")
    _require(minos == expected_packed,
             f"Mach-O LC_BUILD_VERSION minos {_unpack_version(minos)} does not match required {expected_min_os}")
    _require(sdk_ver >= minos,
             f"Mach-O SDK version {_unpack_version(sdk_ver)} is below minos {_unpack_version(minos)}")
    if legacy_min_ios is not None:
        _require(legacy_min_ios[0] == minos and legacy_min_ios[0] >= IOS_MIN_VERSION_PACKED,
                 "legacy LC_VERSION_MIN_IPHONEOS disagrees with LC_BUILD_VERSION")
    for framework in _REQUIRED_SYSTEM_FRAMEWORKS:
        expected = f"/System/Library/Frameworks/{framework}.framework/{framework}"
        _require(expected in linked_dylibs, f"missing required system framework {framework}")

    return {
        "magic": f"0x{magic:08x}",
        "cpuType": "arm64",
        "cpuSubtype": cpusubtype,
        "fileType": "MH_EXECUTE",
        "platform": "iPhoneOS",
        "minOS": _unpack_version(minos),
        "sdkVersion": _unpack_version(sdk_ver),
        "loadCommandCount": ncmds,
        "linkedDylibs": sorted(set(linked_dylibs)),
    }


def inspect_info_plist(raw: bytes, *, expected_min_os: str = IOS_MIN_VERSION_STR,
                       expected_language: str | None = None, expected_profile: str | None = None) -> dict:
    """Validate Info.plist (XML or binary plist) against ADR-0031 iOS 15.0 + Metal rules."""
    _require(isinstance(raw, (bytes, bytearray)) and len(raw) > 0, "Info.plist is empty")
    try:
        info = plistlib.loads(raw)
    except Exception as exc:
        raise IosVerifyError(f"failed to parse Info.plist: {exc}") from exc

    _require(isinstance(info, dict), "Info.plist root must be a dictionary")
    for field, expected in (("NovaLanguage", expected_language), ("NovaProfile", expected_profile)):
        if expected is not None and field in info:
            _require(info[field] == expected, f"Info.plist {field} does not match receipt {expected!r}")

    exe = info.get("CFBundleExecutable")
    _require(
        isinstance(exe, str) and bool(exe) and "/" not in exe and "\\" not in exe
        and ".." not in exe and "$(" not in exe and "@" not in exe,
        f"invalid Info.plist CFBundleExecutable: {exe!r}",
    )

    _require(info.get("CFBundlePackageType") == "APPL",
             f"Info.plist CFBundlePackageType must be 'APPL', got {info.get('CFBundlePackageType')!r}")

    bundle_id = info.get("CFBundleIdentifier")
    _require(isinstance(bundle_id, str) and _BUNDLE_ID_RE.fullmatch(bundle_id) is not None,
             f"invalid Info.plist CFBundleIdentifier: {bundle_id!r}")

    min_os = info.get("MinimumOSVersion")
    _require(isinstance(min_os, str) and "$(" not in min_os and "@" not in min_os,
             f"Info.plist MinimumOSVersion missing or unexpanded: {min_os!r}")
    parsed_min = _parse_version_tuple(min_os)
    expected_tuple = _parse_version_tuple(expected_min_os)
    _require(parsed_min >= IOS_MIN_VERSION_TUPLE,
             f"Info.plist MinimumOSVersion {min_os!r} is below ADR-0031 minimum 15.0")
    _require(parsed_min == expected_tuple,
             f"Info.plist MinimumOSVersion must be {expected_min_os!r}, got {min_os!r}")

    _require(info.get("LSRequiresIPhoneOS") is True,
             "Info.plist must set LSRequiresIPhoneOS=true")

    caps = info.get("UIRequiredDeviceCapabilities")
    if isinstance(caps, list):
        cap_set = {c for c in caps if isinstance(c, str)}
        has_arm64 = "arm64" in cap_set
        has_metal = "metal" in cap_set
    elif isinstance(caps, dict):
        has_arm64 = caps.get("arm64") is True
        has_metal = caps.get("metal") is True
    else:
        has_arm64 = False
        has_metal = False
    _require(has_arm64 and has_metal,
             f"Info.plist UIRequiredDeviceCapabilities must require 'arm64' and 'metal', got {caps!r}")

    platform_name = info.get("DTPlatformName")
    if platform_name is not None:
        _require(platform_name == "iphoneos",
                 f"Info.plist DTPlatformName must be 'iphoneos' (simulator forbidden), got {platform_name!r}")

    supported_platforms = info.get("CFBundleSupportedPlatforms")
    if supported_platforms is not None:
        _require(supported_platforms == ["iPhoneOS"],
                 f"Info.plist CFBundleSupportedPlatforms must be ['iPhoneOS'], got {supported_platforms!r}")

    gpu_backend = info.get("NovaGpuBackend")
    if gpu_backend is not None:
        _require(isinstance(gpu_backend, str) and gpu_backend.lower() == "metal",
                 f"Info.plist NovaGpuBackend must be Metal, got {gpu_backend!r}")

    plugin_policy = info.get("NovaPluginPolicy")
    if plugin_policy is not None:
        _require(plugin_policy == "static_only_no_dynamic_loading",
                 f"Info.plist NovaPluginPolicy must be 'static_only_no_dynamic_loading', got {plugin_policy!r}")

    jit_policy = info.get("NovaJitPolicy")
    if jit_policy is not None:
        _require(jit_policy == "strictly_forbidden_aot_only",
                 f"Info.plist NovaJitPolicy must be 'strictly_forbidden_aot_only', got {jit_policy!r}")

    min_xcode = info.get("NovaMinXcodeBaseline")
    if min_xcode is not None:
        _require(_parse_version_tuple(min_xcode) >= (27, 0, 0),
                 f"Info.plist NovaMinXcodeBaseline must be >= 27.0, got {min_xcode!r}")

    return {
        "bundleIdentifier": bundle_id,
        "executable": exe,
        "minimumOSVersion": min_os,
        "packageType": "APPL",
        "requiresIPhoneOS": True,
        "novaBuildId": info.get("NovaBuildId"),
    }


def _check_entitlements_bytes(raw: bytes, *, profile: str, entry_name: str) -> None:
    try:
        ent = plistlib.loads(raw)
    except Exception as exc:
        raise IosVerifyError(f"invalid entitlements plist {entry_name}: {exc}") from exc
    _require(isinstance(ent, dict), f"entitlements {entry_name} must be a dictionary")
    for key in _FORBIDDEN_ENTITLEMENTS:
        _require(ent.get(key, False) is False, f"forbidden entitlement {key!r} in {entry_name}")
    if profile == "shipping":
        _require(ent.get("get-task-allow", False) is False,
                 f"shipping bundle must not enable get-task-allow in {entry_name}")


def _check_static_only_entries(all_entries: set[str], *, app_prefix: str) -> None:
    for entry in sorted(all_entries):
        low = entry.lower()
        parts = PurePosixPath(entry).parts
        # Reject .dylib, .so, static .a archives shipped in payload
        for suf in _FORBIDDEN_STATIC_SUFFIXES:
            _require(not low.endswith(suf),
                     f"App Store static-only violation: forbidden binary {entry!r} ({suf})")
        # Reject embedded .framework or .xcframework directories anywhere in package
        for part in parts:
            part_low = part.lower()
            _require(not part_low.endswith(".framework") and not part_low.endswith(".xcframework"),
                     f"App Store static-only violation: embedded framework forbidden at {entry!r}")
        # Reject any file under <App>.app/Frameworks/
        rel = entry[len(app_prefix):] if app_prefix and entry.startswith(app_prefix) else entry
        rel_parts = PurePosixPath(rel).parts
        _require(not (rel_parts and rel_parts[0].lower() == "frameworks"),
                 f"App Store static-only violation: Frameworks/ payload forbidden at {entry!r}")
        # Reject raw shader / C++ source files inside app payload
        for suf in _FORBIDDEN_SOURCE_SUFFIXES:
            _require(not low.endswith(suf),
                     f"forbidden raw source/shader artifact inside iOS bundle: {entry!r}")


def _resolve_content_prefix(bundle_entries: dict[str, bytes]) -> str:
    has_root = "p/delivery.json" in bundle_entries
    has_assets = "assets/p/delivery.json" in bundle_entries
    _require(not (has_root and has_assets),
             "ambiguous embedded content layout: both p/ and assets/p/ present")
    if has_root:
        return ""
    if has_assets:
        return "assets/"
    raise IosVerifyError("iOS bundle missing embedded p/delivery.json (checked p/ and assets/p/)")


def inspect_bundle(bundle_entries: dict[str, bytes], all_entries: set[str], receipt: dict,
                   *, app_prefix: str = "", app_bundle_name: str = "NovaGame.app") -> dict:
    """Core pure-Python audit shared by .ipa archives and unpacked .app bundles."""
    _check_static_only_entries(all_entries, app_prefix=app_prefix)

    _require("Info.plist" in bundle_entries, f"{app_bundle_name} missing Info.plist")
    plist_info = inspect_info_plist(bundle_entries["Info.plist"], expected_language=receipt["language"],
                                    expected_profile=receipt["profile"])
    if plist_info["novaBuildId"] is not None:
        _require(plist_info["novaBuildId"] == receipt["buildId"],
                 f"Info.plist NovaBuildId {plist_info['novaBuildId']!r} != receipt buildId {receipt['buildId']!r}")

    exe_name = plist_info["executable"]
    _require(exe_name in bundle_entries, f"{app_bundle_name} missing main executable {exe_name!r}")
    exe_bytes = bundle_entries[exe_name]
    macho_info = inspect_macho_arm64(exe_bytes, expected_min_os=plist_info["minimumOSVersion"])

    # Verify the build and each selected revision against the linked Mach-O executable.
    _require(receipt["buildId"].encode("ascii") in exe_bytes,
             f"{exe_name} missing embedded application buildId")
    content_prefix = _resolve_content_prefix(bundle_entries)
    slots = sorted(receipt["content"])
    expected = set()
    for slot in slots:
        delivery_sha = receipt["content"][slot]["delivery"]
        _require(delivery_sha.encode("ascii") in exe_bytes,
                 f"{exe_name} missing embedded {slot} delivery digest")
        names = list(_STARTUP_FILES)
        if f"{slot}/onDemand.pack" in receipt["files"]:
            names.append("onDemand.pack")
        for fname in names:
            rel_path = f"{content_prefix}{slot}/{fname}"
            expected.add(rel_path)
            _require(rel_path in bundle_entries, f"{app_bundle_name} missing embedded {rel_path}")
            payload = bundle_entries[rel_path]
            actual_sha = _sha(payload)
            expected_sha = receipt["files"].get(f"{slot}/{fname}")
            _require(expected_sha is not None, f"receipt.json missing files[{slot}/{fname!r}]")
            _require(actual_sha == expected_sha,
                     f"{app_bundle_name}/{rel_path} digest mismatch: expected {expected_sha}, got {actual_sha}")
            if fname == "delivery.json":
                _require(actual_sha == delivery_sha,
                         f"{app_bundle_name}/{rel_path} does not match receipt content.{slot}.delivery")
            if fname.endswith(".pack"):
                _require(len(payload) >= 4 and payload[:4] == b"NPK1",
                         f"{app_bundle_name}/{rel_path} missing NPK1 pack header")

        # Reissuing a receipt without a pack cannot cancel the delivery's declaration.
        try:
            delivery = json.loads(bundle_entries[f"{content_prefix}{slot}/delivery.json"])
            catalog = json.loads(bundle_entries[f"{content_prefix}{slot}/catalog.json"])
        except ValueError as exc:
            raise IosVerifyError(f"invalid embedded {slot} metadata") from exc
        packs = delivery.get("packs") if isinstance(delivery, dict) else None
        groups = {name.removesuffix(".pack") for name in names if name.endswith(".pack")}
        catalog_pin = receipt["files"][f"{slot}/catalog.json"]
        _require(isinstance(delivery, dict) and delivery.get("catalog") ==
                 {"file": "catalog.json", "sha256": catalog_pin},
                 f"embedded {slot} catalog digest mismatch")
        _require(isinstance(packs, dict) and set(packs) == groups and
                 isinstance(catalog, dict) and catalog.get("packs") == packs,
                 f"embedded {slot} pack declarations disagree with receipt")
        for group in groups:
            descriptor = packs[group]
            filename = group + ".pack"
            data = bundle_entries[f"{content_prefix}{slot}/{filename}"]
            _require(isinstance(descriptor, dict) and descriptor.get("file") == filename
                     and descriptor.get("size") == len(data)
                     and descriptor.get("sha256") == receipt["files"][f"{slot}/{filename}"],
                     f"embedded {slot}/{filename} descriptor mismatch")

    for name in bundle_entries:
        if name.casefold().startswith(("p/", "q/", "assets/p/", "assets/q/")):
            _require(name in expected, f"unexpected embedded content {name}")

    # Check any bundled entitlements plist
    profile = receipt["profile"]
    for rel_name, raw in bundle_entries.items():
        low = rel_name.lower()
        if low.endswith(".xcent") or low == "entitlements.plist":
            _check_entitlements_bytes(raw, profile=profile, entry_name=rel_name)

    # Native no-VM vs Managed isolation
    language = receipt["language"]
    if language == "native":
        for entry in sorted(all_entries):
            low = entry.lower()
            for suf in _FORBIDDEN_NATIVE_VM_SUFFIXES:
                _require(not low.endswith(suf),
                         f"native no-VM iOS package must not contain managed artifact {entry!r}")
            for tok in _FORBIDDEN_NATIVE_VM_PATH_TOKENS:
                _require(tok not in low,
                         f"native no-VM iOS package must not contain VM/managed entry {entry!r}")
        for marker in _FORBIDDEN_NATIVE_VM_BINARY_MARKERS:
            _require(marker not in exe_bytes,
                     f"native no-VM Mach-O executable must not contain VM marker {marker.decode('ascii')!r}")
    else:
        # Managed iOS must remain strictly static-linked (already enforced above) AND carry managed runtime/entry proof
        has_managed_binary_marker = any(m in exe_bytes for m in _MANAGED_EVIDENCE_BINARY_MARKERS)
        has_managed_bundle_artifact = any(
            rel.lower().endswith((".dll", ".aotdata")) for rel in bundle_entries
        )
        _require(
            has_managed_binary_marker or has_managed_bundle_artifact,
            "managed iOS package missing managed runtime/entry evidence (static managed symbol or AOT metadata)",
        )

    # Shipping isolation
    if profile == "shipping":
        sources_in_pkg = [e for e in sorted(all_entries) if PurePosixPath(e).name.lower() == "sources.json"]
        _require(not sources_in_pkg, f"shipping iOS package must not contain sources.json: {sources_in_pkg}")
        sources_in_receipt = [k for k in sorted(receipt["files"]) if PurePosixPath(k).name.lower() == "sources.json"]
        _require(not sources_in_receipt, f"shipping receipt.json must not list sources.json: {sources_in_receipt}")

        for entry in sorted(all_entries):
            low = entry.lower()
            parts = PurePosixPath(entry).parts
            _require(not any(p.lower().endswith(".dsym") for p in parts),
                     f"shipping iOS package must not embed dSYM debug bundle: {entry!r}")
            for suf in _SHIPPING_FORBIDDEN_DEBUG_SUFFIXES:
                _require(not low.endswith(suf),
                         f"shipping iOS package must not contain debug artifact: {entry!r}")

        for pattern in _SHIPPING_FORBIDDEN_PATH_PATTERNS:
            _require(pattern not in exe_bytes,
                     f"shipping Mach-O executable leaked local workspace path {pattern.decode('ascii', 'replace')!r}")
            _require(pattern not in bundle_entries["Info.plist"],
                     f"shipping Info.plist leaked local workspace path {pattern.decode('ascii', 'replace')!r}")

        for marker in _SHIPPING_FORBIDDEN_DEV_MARKERS:
            _require(marker not in exe_bytes,
                     f"shipping Mach-O executable leaked development hook/symbol {marker.decode('ascii')!r}")

    return {
        "appBundle": app_bundle_name,
        "executable": exe_name,
        "executableSha256": _sha(exe_bytes),
        "entryCount": len(all_entries),
        "contentLayout": ",".join(content_prefix + slot for slot in slots),
        "macho": macho_info,
        "infoPlist": plist_info,
    }


def inspect_ipa_contents(ipa_path: Path, receipt: dict) -> dict:
    """Pure-Python ZIP & Mach-O audit for a packaged NovaGame.ipa."""
    _require(ipa_path.is_file(), f"missing IPA at {ipa_path}")
    _check_plain_path(ipa_path)
    ipa_bytes = ipa_path.read_bytes()
    ipa_sha = _sha(ipa_bytes)
    entry_key = receipt["entry"]
    expected_ipa_sha = receipt["files"].get(entry_key)
    _require(ipa_sha == expected_ipa_sha,
             f"{entry_key} digest mismatch: expected {expected_ipa_sha}, got {ipa_sha}")

    try:
        zf_ctx = zipfile.ZipFile(ipa_path, "r")
    except zipfile.BadZipFile as exc:
        raise IosVerifyError(f"corrupt IPA archive {ipa_path}: {exc}") from exc

    all_entries: set[str] = set()
    seen_casefold: set[str] = set()
    app_bundles: set[str] = set()
    raw_by_name: dict[str, bytes] = {}

    with zf_ctx as zf:
        for info in zf.infolist():
            name = _validate_archive_entry_name(info.filename)
            _require(info.orig_filename == name, f"invalid IPA member name: {info.orig_filename!r}")
            # Reject symlinks stored inside ZIP archives
            unix_mode = (info.external_attr >> 16) & 0o170000
            _require(unix_mode != stat.S_IFLNK, f"symlink entry forbidden inside IPA: {name!r}")
            folded = name.removesuffix("/").casefold()
            _require(folded not in seen_casefold, f"duplicate or case-colliding IPA entry: {name!r}")
            seen_casefold.add(folded)
            if info.is_dir():
                parts = PurePosixPath(name).parts
                if len(parts) >= 2 and parts[0] == "Payload" and parts[1].endswith(".app"):
                    app_bundles.add(parts[1])
                continue
            all_entries.add(name)
            parts = PurePosixPath(name).parts
            if len(parts) >= 2 and parts[0] == "Payload" and parts[1].endswith(".app"):
                app_bundles.add(parts[1])
            raw_by_name[name] = zf.read(info)

    _require(len(app_bundles) == 1,
             f"IPA must contain exactly one Payload/<App>.app bundle, found {sorted(app_bundles)}")
    app_name = next(iter(app_bundles))
    app_prefix = f"Payload/{app_name}/"

    # Reject stray files outside Payload/<App>.app/ (except standard Apple top-level metadata if needed; strict for LIB)
    stray = [e for e in sorted(all_entries) if not e.startswith(app_prefix)]
    _require(not stray, f"unexpected entries outside {app_prefix}: {stray[:4]}")

    bundle_entries = {name[len(app_prefix):]: data for name, data in raw_by_name.items()}
    audit = inspect_bundle(bundle_entries, all_entries, receipt, app_prefix=app_prefix, app_bundle_name=app_name)
    return {
        "format": "ipa",
        "entry": entry_key,
        "sha256": ipa_sha,
        "bytes": len(ipa_bytes),
        **audit,
    }


def inspect_app_contents(app_dir: Path, receipt: dict) -> dict:
    """Pure-Python directory & Mach-O audit for an unpacked NovaGame.app bundle."""
    _require(app_dir.is_dir(), f"missing .app bundle directory at {app_dir}")
    _check_plain_path(app_dir)
    entry_key = receipt["entry"]

    all_entries: set[str] = set()
    seen_casefold: set[str] = set()
    bundle_entries: dict[str, bytes] = {}
    total_bytes = 0

    def walk(base: Path) -> None:
        nonlocal total_bytes
        for child in sorted(base.iterdir()):
            _check_plain_path(child)
            if child.is_dir():
                walk(child)
            elif child.is_file():
                rel = child.relative_to(app_dir).as_posix()
                _validate_archive_entry_name(rel)
                folded = rel.casefold()
                _require(folded not in seen_casefold, f"case-colliding file in {app_dir.name}: {rel!r}")
                seen_casefold.add(folded)
                data = child.read_bytes()
                total_bytes += len(data)
                bundle_entries[rel] = data
                all_entries.add(f"{app_dir.name}/{rel}")
            else:
                raise IosVerifyError(f"unsupported non-regular filesystem entry at {child}")

    walk(app_dir)
    _require(bool(bundle_entries), f"empty .app bundle directory at {app_dir}")

    # Verify per-file digests against receipt["files"] for all <entry_key>/* entries
    receipt_app_prefix = f"{entry_key}/"
    receipt_app_files = {
        k[len(receipt_app_prefix):]: v
        for k, v in receipt["files"].items()
        if k.startswith(receipt_app_prefix)
    }
    _require(bool(receipt_app_files),
             f"receipt.json missing {receipt_app_prefix}* file entries for .app bundle")
    actual_app_files = {rel: _sha(data) for rel, data in bundle_entries.items()}
    if actual_app_files != receipt_app_files:
        bad = sorted(k for k in actual_app_files.keys() | receipt_app_files.keys()
                     if actual_app_files.get(k) != receipt_app_files.get(k))
        raise IosVerifyError(f".app bundle files differ from receipt.json: {bad[:4]}")

    audit = inspect_bundle(
        bundle_entries,
        all_entries,
        receipt,
        app_prefix=f"{app_dir.name}/",
        app_bundle_name=app_dir.name,
    )
    bundle_manifest_sha = _sha(
        json.dumps(actual_app_files, sort_keys=True, separators=(",", ":")).encode("utf-8")
    )
    return {
        "format": "app",
        "entry": entry_key,
        "sha256": bundle_manifest_sha,
        "bytes": total_bytes,
        **audit,
    }


def verify_package(package_dir: Path, pin: str) -> dict:
    """Verify an iOS LIB package directory against its pinned receipt.json."""
    _require(package_dir.exists(), f"missing package directory: {package_dir}")
    _check_plain_path(package_dir)
    package_dir = package_dir.resolve()
    receipt = _load_receipt(package_dir, pin)
    app_dir = package_dir / "app"
    _require(app_dir.is_dir(), f"missing app directory in {package_dir}")
    _check_plain_path(app_dir)
    entry_path = app_dir / receipt["entry"]

    if receipt["entry"].endswith(".ipa"):
        pkg_audit = inspect_ipa_contents(entry_path, receipt)
    else:
        pkg_audit = inspect_app_contents(entry_path, receipt)

    macho_info = pkg_audit.pop("macho")
    plist_info = pkg_audit.pop("infoPlist")
    return {
        "schema": "nova.platform.ios.offline_verify.v1",
        "status": "PASSED_OFFLINE_ONLY",
        "deviceExecution": "not_run",
        "backend": receipt["backend"],
        "profile": receipt["profile"],
        "language": receipt["language"],
        "buildId": receipt["buildId"],
        "receiptPin": pin,
        "package": pkg_audit,
        "macho": macho_info,
        "infoPlist": plist_info,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", type=Path, required=True, help="iOS package directory containing receipt.json and app/")
    parser.add_argument("--pin", required=True, help="Expected 64-hex SHA-256 of receipt.json")
    args = parser.parse_args(argv)
    try:
        result = verify_package(args.package, args.pin)
    except IosVerifyError as exc:
        print(f"iOS offline verification failed: {exc}", file=sys.stderr)
        return 1
    print(json.dumps(result, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
