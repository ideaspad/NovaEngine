"""N03 local iPhoneOS archive/export. Never uploads or provisions a device."""
from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import plistlib
import re
import stat
import struct
import subprocess
import sys
import zipfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/project_builder"))
from nova_builder.manifest import validate_manifest
from nova_builder.path_safety import safe_join
from nova_builder.spine_admission import check_spine_cache, official_spine_required, spine_vendor_identity
from nova_builder.toolchain_lock import (load_inventory, locked_spine_checkout, verified_build_environment,
                                         verify_toolchain_lock)


TARGET = dict(target="ios", backend_type="Metal", profile="release-2d-mobile", abi="arm64", configuration="Release")
FILES = {"host_ios.mm", "Info.plist", "PrivacyInfo.xcprivacy", "entitlements.plist"}
FORBIDDEN = {"com.apple.security.cs.allow-jit", "com.apple.security.cs.allow-unsigned-executable-memory",
             "com.apple.security.cs.disable-library-validation", "get-task-allow"}
FORBIDDEN_APP_SUFFIXES = {".framework", ".dylib", ".das", ".air", ".metal", ".cpp", ".mm"}
IOS_MIN_VERSION = (15, 0, 0)
IOS_MIN_VERSION_PACKED = 0x000f0000
XCODE_MIN_VERSION = (27, 0, 0)
MSL_MIN_VERSION_PACKED = 0x00020400
_BUILD_ID_RE = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]*", re.ASCII)
_XCODE_VER_RE = re.compile(
    r"(?:Xcode\s+)?([1-9][0-9]{0,4}\.(?:0|[1-9][0-9]{0,2})(?:\.(?:0|[1-9][0-9]{0,2}))?)", re.ASCII
)
_IOS_DEVICE_TRIPLE_RE = re.compile(
    r"arm64-apple-ios([1-9][0-9]{0,4}\.(?:0|[1-9][0-9]{0,2})(?:\.(?:0|[1-9][0-9]{0,2}))?)", re.ASCII
)
REQUIRED_IPAD_ORIENTATIONS = {
    "UIInterfaceOrientationPortrait",
    "UIInterfaceOrientationPortraitUpsideDown",
    "UIInterfaceOrientationLandscapeLeft",
    "UIInterfaceOrientationLandscapeRight",
}
MACHO_MAGIC_64 = 0xFEEDFACF
MACHO_FAT_MAGICS = {0xCAFEBABE, 0xBEBAFECA, 0xCAFEBABF, 0xBFBAFECA}
MACHO_CPU_TYPE_ARM64 = 0x0100000C
MACHO_LC_VERSION_MIN_IPHONEOS = 0x25
MACHO_LC_BUILD_VERSION = 0x32
MACHO_PLATFORM_IOS = 2
MACHO_PLATFORM_IOSSIMULATOR = 7


def require(ok, detail):
    if not ok:
        raise ValueError(detail)


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def parse_version_tuple(value):
    require(isinstance(value, str) and re.fullmatch(r"[1-9]\d{0,4}(?:\.(?:0|[1-9]\d{0,2})){1,2}", value, re.ASCII),
            "version must be major.minor or major.minor.patch")
    major, minor, patch = [int(x) for x in value.split(".") + ["0"]][:3]
    require(major <= 65535 and minor <= 255 and patch <= 255, "NVSH version overflow")
    return major, minor, patch


def version(value):
    major, minor, patch = parse_version_tuple(value)
    return major << 16 | minor << 8 | patch


def parse_xcode_version(value):
    require(isinstance(value, str), f"Expected Xcode version string >= 27.0, got {value!r}")
    match = _XCODE_VER_RE.fullmatch(value.strip())
    require(match is not None, f"Invalid Xcode version {value!r}")
    normalized = match.group(1)
    parsed = parse_version_tuple(normalized)
    require(parsed >= XCODE_MIN_VERSION,
            f"ADR-0031 requires Xcode 27.0 or later (Xcode 26 and earlier rejected), got {value!r}")
    return normalized, parsed


def parse_xcodebuild_version_output(text):
    lines = [line.strip() for line in text.splitlines() if line.strip()]
    require(len(lines) == 2 and lines[0].startswith("Xcode ") and lines[1].startswith("Build version "),
            f"Unexpected xcodebuild -version output: {lines!r}")
    ver_str, ver_tuple = parse_xcode_version(lines[0])
    build = lines[1][len("Build version "):].strip()
    require(bool(_BUILD_ID_RE.fullmatch(build)), f"Invalid Xcode build version: {build!r}")
    return ver_str, ver_tuple, build


def check_ios_toolchain_policy(inventory):
    """Independently enforce ADR-0031 iOS/iPadOS 15.0 + Xcode 27 + arm64 iPhoneOS policy."""
    require(isinstance(inventory, dict), "Expected inventory object")
    require(inventory.get("target") == TARGET["target"] and inventory.get("backendType") == TARGET["backend_type"]
            and inventory.get("profile") == TARGET["profile"] and inventory.get("abi") == TARGET["abi"]
            and inventory.get("configuration") == TARGET["configuration"],
            "Inventory target identity mismatch for ios/Metal/arm64/Release")
    sdk = inventory.get("sdk")
    require(isinstance(sdk, dict) and sdk.get("name") == "iPhoneOS",
            f"ADR-0031 requires iPhoneOS device SDK (got {sdk.get('name') if isinstance(sdk, dict) else sdk!r})")
    sdk_build = sdk.get("build", "")
    require(isinstance(sdk_build, str) and bool(_BUILD_ID_RE.fullmatch(sdk_build)),
            f"Invalid iPhoneOS sdk.build: {sdk_build!r}")
    min_os = inventory.get("minimumOS")
    minimum = version(min_os)
    require(minimum >= IOS_MIN_VERSION_PACKED,
            f"ADR-0031 requires iOS/iPadOS 15.0 or later (13/14 rejected), got {min_os!r}")
    triple = inventory.get("targetTriple", "")
    require(isinstance(triple, str) and "simulator" not in triple.lower(),
            f"Simulator targetTriple {triple!r} is forbidden for arm64 iPhoneOS device export")
    require(triple != "arm64-apple-ios",
            "Empty deployment version in targetTriple 'arm64-apple-ios' is rejected")
    triple_match = _IOS_DEVICE_TRIPLE_RE.fullmatch(triple)
    require(triple_match is not None, f"Invalid arm64 iPhoneOS targetTriple: {triple!r}")
    require(triple_match.group(1) == min_os,
            f"targetTriple deployment target ({triple_match.group(1)!r}) disagrees with minimumOS ({min_os!r})")
    platform_cfg = inventory.get("platform")
    require(isinstance(platform_cfg, dict), "Missing inventory platform settings")
    msl_str = platform_cfg.get("msl")
    msl = version(msl_str)
    require((msl & 255) == 0 and (msl >> 8 & 255) <= 99, "MSL requires major.minor with zero patch")
    require(msl >= MSL_MIN_VERSION_PACKED, f"ADR-0031 requires MSL 2.4 or later, got {msl_str!r}")
    xcode_build = platform_cfg.get("xcodeBuild", "")
    require(isinstance(xcode_build, str) and bool(_BUILD_ID_RE.fullmatch(xcode_build)),
            f"Invalid platform.xcodeBuild: {xcode_build!r}")
    tools = inventory.get("tools")
    require(isinstance(tools, dict) and isinstance(tools.get("xcodebuild"), dict),
            "Missing xcodebuild entry in inventory tools")
    xcode_ver_str, xcode_ver_tuple = parse_xcode_version(tools["xcodebuild"].get("version"))
    options = inventory.get("options", {})
    if isinstance(options, dict):
        for group in ("compile", "link"):
            args = options.get(group, [])
            require(isinstance(args, list), f"Invalid options.{group}")
            for idx, arg in enumerate(args):
                require(isinstance(arg, str) and "simulator" not in arg.lower(),
                        f"Simulator flag/triple {arg!r} forbidden in options.{group}")
                dep_match = re.fullmatch(r"-m(?:ios|iphoneos)-version-min=(.+)", arg)
                if dep_match:
                    require(dep_match.group(1) == min_os,
                            f"options.{group} deployment target {dep_match.group(1)!r} disagrees with minimumOS {min_os!r}")
                target_eq = re.fullmatch(r"--?target=(.+)", arg)
                if target_eq:
                    require(target_eq.group(1) == triple,
                            f"options.{group} target triple {target_eq.group(1)!r} disagrees with {triple!r}")
                if arg in ("-target", "--target") and idx + 1 < len(args):
                    require(args[idx + 1] == triple,
                            f"options.{group} target triple {args[idx + 1]!r} disagrees with {triple!r}")
    return dict(
        minimum=minimum,
        minimumOS=min_os,
        msl=msl,
        xcodeVersion=xcode_ver_str,
        xcodeVersionTuple=xcode_ver_tuple,
        xcodeBuild=xcode_build,
        sdkBuild=sdk_build,
        targetTriple=triple,
    )


def check_template_info_plist(info, *, expected_build_id, expected_profile=TARGET["profile"]):
    """Validate rendered Info.plist template keys before archive/signing."""
    require(isinstance(info, dict), "Invalid Info.plist dictionary")
    require(info.get("NovaBuildId") == expected_build_id, "Info.plist NovaBuildId mismatch")
    require(info.get("NovaGpuBackend") == "Metal", "Info.plist NovaGpuBackend must be Metal")
    require(info.get("NovaProfile") == expected_profile, "Info.plist NovaProfile mismatch")
    require(info.get("NovaJitPolicy") == "strictly_forbidden_aot_only", "Info.plist NovaJitPolicy mismatch")
    require(info.get("UIApplicationSupportsIndirectInputEvents") is True,
            "Missing UIApplicationSupportsIndirectInputEvents=true")
    require(info.get("LSRequiresIPhoneOS") is True, "Info.plist missing LSRequiresIPhoneOS=true")
    require(info.get("MinimumOSVersion") == "$(IPHONEOS_DEPLOYMENT_TARGET)",
            "Info.plist MinimumOSVersion must expand $(IPHONEOS_DEPLOYMENT_TARGET)")
    require(version(info.get("NovaMinIOSBaseline", "")) >= IOS_MIN_VERSION_PACKED,
            "Info.plist NovaMinIOSBaseline must be >= 15.0")
    parse_xcode_version(info.get("NovaMinXcodeBaseline"))
    require(info.get("CFBundlePackageType") == "APPL", "Info.plist CFBundlePackageType must be APPL")
    require(info.get("CFBundleIdentifier") == "$(PRODUCT_BUNDLE_IDENTIFIER)",
            "Info.plist CFBundleIdentifier placeholder missing")
    require(info.get("CFBundleExecutable") == "$(EXECUTABLE_NAME)",
            "Info.plist CFBundleExecutable placeholder missing")
    require(info.get("CFBundleVersion") == "$(CURRENT_PROJECT_VERSION)",
            "Info.plist CFBundleVersion placeholder missing")
    require(info.get("CFBundleShortVersionString") == "$(MARKETING_VERSION)",
            "Info.plist CFBundleShortVersionString placeholder missing")
    caps = info.get("UIRequiredDeviceCapabilities")
    require(isinstance(caps, list) and {"arm64", "metal"} <= set(caps),
            "Info.plist UIRequiredDeviceCapabilities must require arm64 and metal")
    orientations = info.get("UISupportedInterfaceOrientations")
    require(isinstance(orientations, list) and len(orientations) >= 1,
            "Info.plist missing UISupportedInterfaceOrientations")
    ipad_orientations = info.get("UISupportedInterfaceOrientations~ipad")
    require(isinstance(ipad_orientations, list) and REQUIRED_IPAD_ORIENTATIONS <= set(ipad_orientations),
            "Info.plist missing full iPadOS UISupportedInterfaceOrientations~ipad")
    require(isinstance(info.get("UILaunchScreen"), dict), "Info.plist missing UILaunchScreen")
    scenes = info.get("UIApplicationSceneManifest", {}).get("UISceneConfigurations", {})
    app_scenes = scenes.get("UIWindowSceneSessionRoleApplication")
    require(isinstance(app_scenes, list) and app_scenes
            and app_scenes[0].get("UISceneDelegateClassName") == "NovaSceneDelegate",
            "Info.plist missing NovaSceneDelegate scene configuration")


def inspect_macho_build_version(binary_or_bytes, *, expected_min_ios=None):
    """Independently inspect Mach-O 64-bit arm64 header and LC_BUILD_VERSION (host-portable)."""
    raw = binary_or_bytes if isinstance(binary_or_bytes, (bytes, bytearray)) else Path(binary_or_bytes).read_bytes()
    require(len(raw) >= 32, "Mach-O binary is truncated")
    magic_be = struct.unpack_from(">I", raw, 0)[0]
    require(magic_be not in MACHO_FAT_MAGICS, "Fat/universal Mach-O binary is forbidden; expected single-slice arm64")
    magic, cputype, _cpusubtype, _filetype, ncmds, sizeofcmds, _flags, _reserved = struct.unpack_from("<8I", raw, 0)
    require(magic == MACHO_MAGIC_64, f"Expected 64-bit little-endian Mach-O (0xFEEDFACF), got 0x{magic:08x}")
    require(cputype == MACHO_CPU_TYPE_ARM64, f"Expected arm64 Mach-O (0x0100000C), got 0x{cputype:08x}")
    require(32 + sizeofcmds <= len(raw), "Mach-O load commands exceed file size")
    offset = 32
    end = 32 + sizeofcmds
    build_cmd = None
    legacy_min_ios = None
    for _ in range(ncmds):
        require(offset + 8 <= end, "Truncated Mach-O load command")
        cmd, cmdsize = struct.unpack_from("<2I", raw, offset)
        require(cmdsize >= 8 and cmdsize % 4 == 0 and offset + cmdsize <= end, "Invalid Mach-O load command bounds")
        if cmd == MACHO_LC_BUILD_VERSION:
            require(cmdsize >= 24, "Truncated LC_BUILD_VERSION load command")
            require(build_cmd is None, "Duplicate LC_BUILD_VERSION load command")
            platform_id, minos, sdk_ver, _ntools = struct.unpack_from("<4I", raw, offset + 8)
            build_cmd = (platform_id, minos, sdk_ver)
        elif cmd == MACHO_LC_VERSION_MIN_IPHONEOS:
            require(cmdsize >= 16, "Truncated LC_VERSION_MIN_IPHONEOS load command")
            legacy_min_ios = struct.unpack_from("<2I", raw, offset + 8)
        offset += cmdsize
    require(build_cmd is not None,
            "Mach-O missing LC_BUILD_VERSION (legacy LC_VERSION_MIN_IPHONEOS-only binary rejected)")
    platform_id, minos, sdk_ver = build_cmd
    require(platform_id != MACHO_PLATFORM_IOSSIMULATOR,
            "Mach-O targets iPhoneSimulator (PLATFORM_IOSSIMULATOR=7); expected iPhoneOS device (PLATFORM_IOS=2)")
    require(platform_id == MACHO_PLATFORM_IOS,
            f"Mach-O platform mismatch: expected PLATFORM_IOS (2), got {platform_id}")
    require(minos >= IOS_MIN_VERSION_PACKED,
            f"Mach-O LC_BUILD_VERSION minos 0x{minos:08x} is below ADR-0031 minimum 15.0 (0x000f0000)")
    if expected_min_ios is not None:
        require(minos == expected_min_ios,
                f"Mach-O minos 0x{minos:08x} disagrees with locked minimumOS 0x{expected_min_ios:08x}")
    require(sdk_ver >= minos and sdk_ver >= IOS_MIN_VERSION_PACKED,
            f"Mach-O SDK version 0x{sdk_ver:08x} is below deployment target 0x{minos:08x}")
    if legacy_min_ios is not None:
        require(legacy_min_ios[0] == minos and legacy_min_ios[0] >= IOS_MIN_VERSION_PACKED,
                "Legacy LC_VERSION_MIN_IPHONEOS disagrees with LC_BUILD_VERSION")
    return dict(cpuType="arm64", platform="iPhoneOS", minIOS=minos, sdk=sdk_ver)


def check_config(cfg):
    patterns = {
        "bundleId": r"[a-zA-Z0-9-]+(?:\.[a-zA-Z0-9-]+)+",
        "teamId": r"[A-Z0-9]{10}",
        "profileUUID": r"[A-Fa-f0-9]{8}(?:-[A-Fa-f0-9]{4}){3}-[A-Fa-f0-9]{12}",
        "certificateSHA1": r"[A-F0-9]{40}",
        "method": r"release-testing|app-store-connect|enterprise",
        "version": r"\d+\.\d+\.\d+",
        "buildNumber": r"[1-9]\d{0,3}(?:\.\d{1,2}){0,2}",
    }
    require(cfg.keys() == patterns.keys(), f"Expected signing fields {sorted(patterns)}")
    for key, pattern in patterns.items():
        require(isinstance(cfg[key], str) and re.fullmatch(pattern, cfg[key], re.ASCII), f"Invalid {key}")


def check_entitlements(values):
    require(isinstance(values, dict), "Missing entitlements")
    for key in FORBIDDEN:
        require(values.get(key, False) is False, f"Forbidden entitlement {key}")


def check_profile(profile, cfg):
    require(profile["UUID"] == cfg["profileUUID"] and "iOS" in profile["Platform"], "Wrong provisioning profile")
    require(profile["ExpirationDate"] > dt.datetime.now(dt.timezone.utc).replace(tzinfo=None), "Expired profile")
    require(profile["TeamIdentifier"] == [cfg["teamId"]], "Wrong development team")
    require(any(hashlib.sha1(cert).hexdigest().upper() == cfg["certificateSHA1"]
                for cert in profile["DeveloperCertificates"]), "Profile does not include signing identity")
    require(bool(profile.get("ProvisionedDevices")) == (cfg["method"] == "release-testing"), "Device list mismatch")
    require(bool(profile.get("ProvisionsAllDevices")) == (cfg["method"] == "enterprise"), "Enterprise mismatch")
    ent = profile["Entitlements"]
    check_entitlements(ent)
    require(ent["application-identifier"] == cfg["teamId"] + "." + cfg["bundleId"], "Wrong App ID")


def validate_inputs(package, native, identity, public_key, os_version, msl):
    path = package / "build-manifest.json"
    pin = digest(path)
    report = validate_manifest(path, trusted_public_keys_hex={public_key}, strict_licenses=True,
                               expected_min_ios=os_version, expected_msl=msl)
    require(report["ok"] and report["signatureVerified"] and report["signingKeyTrusted"],
            f"Trusted manifest required. {report['errors']}")
    manifest = load_inventory(path)
    require(digest(path) == pin, "Signed input manifest changed during validation")
    require(all(manifest.get(k) == v for k, v in identity.items()), "Toolchain identity mismatch")
    require(manifest["target"] == "ios" and manifest["profile"] == TARGET["profile"] and
            manifest["runtimeMode"] == "runtime-2d", "Not an iOS Runtime2D package")
    caps = manifest["appleCapabilities"]
    require(caps["architectures"] == ["arm64"] and caps["gpuBackend"] == "Metal" and
            caps["strictlyNoJit"] is True and caps["jitAllowed"] is False and
            caps["scriptExecution"] == "daScript_AOT_Static", "Apple capabilities mismatch")
    record = native / "native_package.json"
    require(record.is_file() and not record.is_symlink() and digest(record) == manifest["nativePackageSha256"],
            "Untrusted generated native package")
    data = load_inventory(record)
    require(data["buildId"] == manifest["buildId"] and data["target"] == "ios" and data["backend"] == "Metal",
            "Native package identity mismatch")
    require(set(data["files"]) == {p.name for p in native.iterdir() if p != record}, "Unexpected native files")
    for name, sha in data["files"].items():
        src = native / name
        require(src.is_file() and not src.is_symlink() and digest(src) == sha, f"Native input drift {name}")
    artifacts = {a["path"]: a["sha256"] for a in manifest["artifacts"]}
    check_payload(package, manifest, data, artifacts)
    for name in FILES:
        src = package / name
        require(not src.is_symlink() and artifacts.get(name) == digest(src), f"Template drift {name}")
    info = plistlib.loads((package / "Info.plist").read_bytes())
    check_template_info_plist(info, expected_build_id=manifest["buildId"], expected_profile=TARGET["profile"])
    privacy = plistlib.loads((package / "PrivacyInfo.xcprivacy").read_bytes())
    require(privacy["NSPrivacyTracking"] is False and isinstance(privacy["NSPrivacyCollectedDataTypes"], list)
            and isinstance(privacy["NSPrivacyAccessedAPITypes"], list), "Invalid offline privacy declaration")
    check_entitlements(plistlib.loads((package / "entitlements.plist").read_bytes()))
    return manifest["buildId"]


def check_payload(package, manifest, data, artifacts):
    require(manifest["delivery"].get("nativeBuildInputs") == "locked_candidate", "Missing native build inputs")
    require(manifest["staticProgramManifest"]["programHash"] == data["program"], "AOT program identity mismatch")
    rel = "shaders/ios/Metal/pso_prewarm.json"
    summary = manifest.get("prewarmManifest", {})
    require(summary.get("path") == rel and summary.get("sha256") == data["prewarm"] == artifacts.get(rel)
            and digest(package / rel) == data["prewarm"], "Native prewarm identity mismatch")
    stages = load_inventory(package / rel)["stages"]
    paths = {stage["bundlePath"] for stage in stages}
    require(len(stages) == 4 and len(paths) == 1, "Expected four stages in one builtin Metal package")
    bundle = paths.pop()
    require(bundle.startswith("shaders/ios/Metal/") and bundle.endswith(".nvsh")
            and artifacts.get(bundle) == data["nvsh"] == digest(safe_join(package, bundle)),
            "Native NVSH identity mismatch")


def export_options(cfg):
    return dict(method=cfg["method"], destination="export", signingStyle="manual", teamID=cfg["teamId"],
                signingCertificate=cfg["certificateSHA1"], manageAppVersionAndBuildNumber=False,
                provisioningProfiles={cfg["bundleId"]: cfg["profileUUID"]})


def compute_options(manifest):
    """Compile only an explicit enhanced package. Selection still requires a live GPU at boot."""
    profile = manifest.get("presentationProfile")
    if profile is None:
        return None
    compute = profile["compute"]
    mode = compute["requestedMode"]
    require(mode in ("Auto", "CpuOnly", "ForceGpu") and type(compute["enabled"]) is bool,
            "Invalid iOS compute mode")
    if not compute["enabled"] or mode == "CpuOnly":
        require(mode != "ForceGpu" or not compute.get("requiresStatefulGroups"),
                "ForceGpu requires enabled Metal compute for stateful groups")
        return None
    require(profile["target"] == "ios" and profile["gpuBackend"] == "Metal"
            and profile["profileTier"] == "enhanced"
            and compute["drawMode"] in ("DirectInstanced", "IndirectIndexed"), "Invalid iOS compute profile")
    return {"indirect": compute["drawMode"] == "IndirectIndexed", "required": mode == "ForceGpu"}


def spine_checkout(manifest, inventory):
    return locked_spine_checkout(inventory) if official_spine_required(manifest) else None


def recheck_spine(manifest, inventory, build, vendor):
    require(spine_checkout(manifest, inventory) == vendor, "Spine checkout changed during export")
    # The exact switch and checkout checks also apply to the Xcode CMake cache.
    try:
        check_spine_cache(build, vendor, target="iOS")
    except (ValueError, OSError) as exc:
        raise ValueError("Configured iOS Spine switch or checkout differs from the signed package") from exc


def project_args(args, cfg, inventory, build, *, vendor=None):
    minimum = version(inventory["minimumOS"])
    require(minimum >= IOS_MIN_VERSION_PACKED,
            f"ADR-0031 requires iOS/iPadOS 15.0 or later (13/14 rejected), got {inventory['minimumOS']!r}")
    msl = version(inventory["platform"]["msl"])
    require((msl & 255) == 0 and (msl >> 8 & 255) <= 99 and msl >= MSL_MIN_VERSION_PACKED,
            f"ADR-0031 requires MSL 2.4 or later with zero patch, got {inventory['platform']['msl']!r}")
    if "targetTriple" in inventory:
        triple = inventory["targetTriple"]
        require(isinstance(triple, str) and "simulator" not in triple.lower(),
                f"Simulator targetTriple {triple!r} is forbidden")
        match = _IOS_DEVICE_TRIPLE_RE.fullmatch(triple)
        require(match is not None and match.group(1) == inventory["minimumOS"],
                f"targetTriple {triple!r} disagrees with minimumOS {inventory['minimumOS']!r}")
    xcode_ver = None
    if isinstance(inventory.get("tools"), dict) and isinstance(inventory["tools"].get("xcodebuild"), dict):
        if "version" in inventory["tools"]["xcodebuild"]:
            xcode_ver, _ = parse_xcode_version(inventory["tools"]["xcodebuild"]["version"])
    options = dict(
        CMAKE_SYSTEM_NAME="iOS", CMAKE_OSX_SYSROOT="iphoneos", CMAKE_OSX_ARCHITECTURES="arm64",
        CMAKE_OSX_DEPLOYMENT_TARGET=inventory["minimumOS"],
        CMAKE_XCODE_ATTRIBUTE_IPHONEOS_DEPLOYMENT_TARGET=inventory["minimumOS"],
        CMAKE_CONFIGURATION_TYPES="Release",
        CMAKE_XCODE_ATTRIBUTE_SKIP_INSTALL="YES", NOVA_TARGET="ios", NOVA_BACKEND="Metal",
        NOVA_BUILD_RHI_BACKENDS="ON", NOVA_BUILD_SHELLS="ON", BUILD_TESTING="OFF",
        NOVA_SHIPPING="ON", NOVA_DIAG_PROFILE_MODE="SHIPPING", NOVA_BUILD_FOUNDATION_TESTS="OFF",
        NOVA_IOS_MIN_VERSION=f'0x{minimum:08x}',
        NOVA_MSL_VERSION=f'0x{msl:08x}',
        NOVA_NATIVE_PACKAGE_DIR=args.native, NOVA_IOS_TEMPLATE_DIR=args.package,
        DASCRIPT_DIR=args.dascript, RMLUI_SOURCE_DIR=args.rmlui, NOVA_IOS_BUNDLE_ID=cfg["bundleId"],
        NOVA_IOS_TEAM_ID=cfg["teamId"], NOVA_IOS_PROFILE_UUID=cfg["profileUUID"],
        NOVA_IOS_CERTIFICATE_SHA1=cfg["certificateSHA1"], NOVA_IOS_VERSION=cfg["version"],
        NOVA_IOS_BUILD_NUMBER=cfg["buildNumber"])
    options["NOVA_ENABLE_SPINE:BOOL"] = "ON" if vendor else "OFF"
    options["NOVA_SPINE_VENDOR_DIR:PATH"] = vendor.as_posix() if vendor else ""
    if xcode_ver is not None:
        options["NOVA_XCODE_VERSION"] = xcode_ver
    return [inventory["tools"]["cmake"]["path"], "-S", ROOT, "-B", build, "-G", "Xcode",
            *(f"-D{k}={v}" for k, v in options.items())]


def check_live_xcode_tools(inventory):
    """Independently verify live Xcode product version, build, iPhoneOS SDK, and selected tools."""
    policy = check_ios_toolchain_policy(inventory)
    xcode = inventory["tools"]["xcodebuild"]["path"]
    actual_ver, actual_tuple, actual_build = parse_xcodebuild_version_output(output(xcode, "-version").decode())
    require(actual_tuple >= XCODE_MIN_VERSION,
            f"ADR-0031 requires Xcode 27.0 or later, live xcodebuild reported {actual_ver!r}")
    require(actual_ver == policy["xcodeVersion"],
            f"Xcode version mismatch: expected {policy['xcodeVersion']!r}, got {actual_ver!r}")
    require(actual_build == policy["xcodeBuild"],
            f"Xcode build mismatch: expected {policy['xcodeBuild']!r}, got {actual_build!r}")
    sdk_path = output("/usr/bin/xcrun", "--sdk", "iphoneos", "--show-sdk-path").decode().strip()
    require("simulator" not in sdk_path.lower() and "iphoneos" in sdk_path.lower(),
            f"Expected iPhoneOS device SDK path, got {sdk_path!r}")
    sdk_ver = output("/usr/bin/xcrun", "--sdk", "iphoneos", "--show-sdk-version").decode().strip()
    require(version(sdk_ver) >= policy["minimum"],
            f"iPhoneOS SDK version {sdk_ver!r} is below locked minimumOS {policy['minimumOS']!r}")
    actual_sdk_build = output("/usr/bin/xcrun", "--sdk", "iphoneos", "--show-sdk-build-version").decode().strip()
    require(actual_sdk_build == policy["sdkBuild"],
            f"iPhoneOS SDK build mismatch: expected {policy['sdkBuild']!r}, got {actual_sdk_build!r}")
    for name, tool in (("xcodebuild", "xcodebuild"), ("apple-clang", "clang"), ("ld", "ld"),
                       ("metal", "metal"), ("metallib", "metallib")):
        selected = output("/usr/bin/xcrun", "--sdk", "iphoneos", "--find", tool).decode().strip()
        require(Path(selected).samefile(inventory["tools"][name]["path"]), f"Selected Xcode differs for {tool}")
    return policy


def check_locations(args, inventory):
    for name, path in (("rmlui", args.rmlui), ("dascript", args.dascript)):
        entry = inventory["dependencies"].get(name)
        require(entry and path.is_dir() and path.samefile(entry["path"]), f"Dependency path mismatch {name}")
    for name in ("xcrun", "codesign", "security"):
        entry = inventory["tools"].get(name)
        require(entry and Path("/usr/bin", name).samefile(entry["path"]), f"Missing or different system tool {name}")


def output(*cmd):
    return subprocess.run(cmd, check=True, stdout=subprocess.PIPE).stdout


def signed_entitlements(app, evidence, fingerprint):
    output("/usr/bin/codesign", "--verify", "--deep", "--strict", app)
    output("/usr/bin/codesign", "-d", f"--extract-certificates={evidence}", app)
    require(hashlib.sha1(Path(str(evidence) + "0").read_bytes()).hexdigest().upper() == fingerprint,
            "Signing certificate mismatch")
    return plistlib.loads(output("/usr/bin/codesign", "-d", "--xml", "--entitlements", "-", app))


def _check_dt_xcode(dtxcode, expected_xcode_tuple=None):
    require(isinstance(dtxcode, str) and re.fullmatch(r"\d{4}", dtxcode, re.ASCII),
            f"Invalid DTXcode value in built Info.plist: {dtxcode!r}")
    code = int(dtxcode)
    require(code >= 2700, f"ADR-0031 rejects bundle built with Xcode < 27 (DTXcode={dtxcode!r})")
    if expected_xcode_tuple is not None:
        major, minor, patch = expected_xcode_tuple
        if minor <= 9 and patch <= 9:
            expected_code = f"{major:02d}{minor}{patch}"
            require(dtxcode == expected_code, f"DTXcode mismatch: expected {expected_code!r}, got {dtxcode!r}")
        else:
            require(code // 100 == major, f"DTXcode major mismatch: expected {major}, got {dtxcode!r}")


def verify_app_bundle_contents(
    app, cfg, package, build_id, minimum, *,
    expected_xcode_tuple=None, expected_xcode_build=None, expected_sdk_build=None,
):
    """Host-independent internal verification of NovaGame.app inside xcarchive or extracted IPA."""
    require(minimum >= IOS_MIN_VERSION_PACKED,
            f"ADR-0031 requires iOS/iPadOS 15.0 or later (0x000f0000+), got 0x{minimum:08x}")
    info_path = app / "Info.plist"
    binary = app / "NovaGame"
    privacy_path = app / "PrivacyInfo.xcprivacy"
    for required_file in (info_path, binary, privacy_path):
        require(required_file.is_file() and not required_file.is_symlink(),
                f"Missing required bundle file {required_file.name}")
    info = plistlib.loads(info_path.read_bytes())
    require(info.get("CFBundleIdentifier") == cfg["bundleId"]
            and info.get("CFBundleVersion") == cfg["buildNumber"]
            and info.get("CFBundleShortVersionString") == cfg["version"]
            and info.get("NovaBuildId") == build_id
            and info.get("NovaGpuBackend") == "Metal"
            and info.get("NovaProfile") == TARGET["profile"]
            and info.get("NovaJitPolicy") == "strictly_forbidden_aot_only"
            and info.get("CFBundleExecutable") == "NovaGame"
            and info.get("CFBundleSupportedPlatforms") == ["iPhoneOS"]
            and info.get("LSRequiresIPhoneOS") is True,
            "Signed app identity or platform mismatch")
    require(info.get("UIApplicationSupportsIndirectInputEvents") is True,
            "Missing UIApplicationSupportsIndirectInputEvents=true")
    actual_min = version(info.get("MinimumOSVersion", ""))
    require(actual_min >= IOS_MIN_VERSION_PACKED and actual_min == minimum,
            f"App Info.plist MinimumOSVersion mismatch: expected 0x{minimum:08x}, got {info.get('MinimumOSVersion')!r}")
    caps = info.get("UIRequiredDeviceCapabilities")
    require(isinstance(caps, list) and {"arm64", "metal"} <= set(caps),
            "App Info.plist missing arm64/metal device capabilities")
    families = info.get("UIDeviceFamily")
    require(isinstance(families, list) and {1, 2} <= set(families),
            f"App Info.plist UIDeviceFamily must cover iPhone (1) and iPad (2), got {families!r}")
    orientations = info.get("UISupportedInterfaceOrientations")
    ipad_orientations = info.get("UISupportedInterfaceOrientations~ipad")
    require(isinstance(orientations, list) and len(orientations) >= 1
            and isinstance(ipad_orientations, list) and REQUIRED_IPAD_ORIENTATIONS <= set(ipad_orientations),
            "App Info.plist missing iOS/iPadOS orientation declarations")
    dt_platform = info.get("DTPlatformName")
    if dt_platform is not None:
        require(dt_platform == "iphoneos", f"Unexpected DTPlatformName {dt_platform!r} (simulator forbidden)")
    dt_sdk = info.get("DTSDKName")
    if dt_sdk is not None:
        require(isinstance(dt_sdk, str) and dt_sdk.startswith("iphoneos") and "simulator" not in dt_sdk.lower(),
                f"Unexpected DTSDKName {dt_sdk!r} (simulator forbidden)")
    if expected_xcode_tuple is not None or "DTXcode" in info:
        _check_dt_xcode(info.get("DTXcode"), expected_xcode_tuple)
    if expected_xcode_build is not None:
        require(info.get("DTXcodeBuild") == expected_xcode_build,
                f"DTXcodeBuild mismatch: expected {expected_xcode_build!r}, got {info.get('DTXcodeBuild')!r}")
    if expected_sdk_build is not None:
        require(info.get("DTSDKBuild") == expected_sdk_build,
                f"DTSDKBuild mismatch: expected {expected_sdk_build!r}, got {info.get('DTSDKBuild')!r}")
    require(plistlib.loads(privacy_path.read_bytes()) ==
            plistlib.loads((package / "PrivacyInfo.xcprivacy").read_bytes()), "Privacy declaration changed")
    for path in app.rglob("*"):
        require(not path.is_symlink(), f"Forbidden symlink in app bundle {path.name}")
        require(path.suffix.lower() not in FORBIDDEN_APP_SUFFIXES,
                f"Forbidden app content {path.name}")
    macho = inspect_macho_build_version(binary, expected_min_ios=minimum)
    return dict(minimumOS=info["MinimumOSVersion"], macho=macho, executableSha256=digest(binary))


def check_app(
    app, cfg, package, build_id, minimum, symbols, evidence, *,
    expected_xcode_tuple=None, expected_xcode_build=None, expected_sdk_build=None,
):
    ent = signed_entitlements(app, evidence, cfg["certificateSHA1"])
    check_entitlements(ent)
    internal = verify_app_bundle_contents(
        app, cfg, package, build_id, minimum,
        expected_xcode_tuple=expected_xcode_tuple,
        expected_xcode_build=expected_xcode_build,
        expected_sdk_build=expected_sdk_build,
    )
    require(ent["application-identifier"] == cfg["teamId"] + "." + cfg["bundleId"] and
            ent["com.apple.developer.team-identifier"] == cfg["teamId"], "Signed App ID mismatch")
    for key, value in plistlib.loads((package / "entitlements.plist").read_bytes()).items():
        require(ent.get(key, False) == value, f"Entitlement changed {key}")
    check_profile(plistlib.loads(output("/usr/bin/security", "cms", "-D", "-i", app / "embedded.mobileprovision")), cfg)
    binary = app / "NovaGame"
    require(output("/usr/bin/xcrun", "lipo", "-archs", binary).strip() == b"arm64", "Wrong architecture")
    lines = output("/usr/bin/xcrun", "otool", "-L", binary).decode().splitlines()[1:]
    require(lines and all(line.strip().startswith(("/System/Library/", "/usr/lib/")) for line in lines),
            "Unexpected non-system dynamic library")
    def uuid(path):
        match = re.search(rb"UUID: ([A-Fa-f0-9-]+) \(arm64\)", output("/usr/bin/xcrun", "dwarfdump", "--uuid", path))
        require(match, f"Missing arm64 UUID {path}")
        return match[1].decode()
    app_uuid = uuid(binary)
    require(app_uuid == uuid(symbols), "dSYM UUID mismatch")
    return dict(uuid=app_uuid, executableSha256=internal["executableSha256"],
                minimumOS=internal["minimumOS"], macho=internal["macho"])


def extract_app(ipa, destination):
    with zipfile.ZipFile(ipa) as source:
        names = set()
        app_entries = 0
        for item in source.infolist():
            parts = PurePosixPath(item.filename).parts
            require(parts and ".." not in parts and "\\" not in item.filename and not item.filename.startswith("/")
                    and not stat.S_ISLNK(item.external_attr >> 16), "Invalid IPA path")
            if parts[0] != "Payload" or len(parts) == 1:
                continue
            require(parts[1] == "NovaGame.app" and parts not in names, "Unexpected IPA payload")
            if not item.is_dir():
                for part in parts[2:]:
                    require(PurePosixPath(part).suffix.lower() not in FORBIDDEN_APP_SUFFIXES,
                            f"Forbidden IPA content {item.filename}")
                app_entries += 1
            names.add(parts)
            source.extract(item, destination)
    require(app_entries > 0, "IPA contains no Payload/NovaGame.app files")
    return destination / "Payload" / "NovaGame.app"


def archive(args):
    cfg = load_inventory(args.signing)
    check_config(cfg)
    require(sys.platform == "darwin", "iPhoneOS archive requires macOS, Xcode, a profile and signing identity")
    inventory = load_inventory(args.inventory)
    identity = verify_toolchain_lock(args.lock, args.sha256, inventory, **TARGET)
    policy = check_ios_toolchain_policy(inventory)
    check_locations(args, inventory)
    minimum = policy["minimum"]
    msl = policy["msl"]
    manifest_path = args.package / "build-manifest.json"
    manifest_pin = digest(manifest_path)
    build_id = validate_inputs(args.package, args.native, identity, args.trusted_key, minimum, msl)
    manifest = load_inventory(manifest_path)
    compute = compute_options(manifest)
    vendor = spine_checkout(manifest, inventory)
    require(digest(manifest_path) == manifest_pin, "Presentation inputs changed during validation")
    require("cmake" in inventory["tools"], "Add cmake to the approved inventory")
    check_live_xcode_tools(inventory)
    xcode = inventory["tools"]["xcodebuild"]["path"]
    check_profile(plistlib.loads(output("/usr/bin/security", "cms", "-D", "-i", args.profile)), cfg)
    out = args.out
    for source in (ROOT, args.package, args.native, args.dascript, args.rmlui):
        require(source.is_dir() and not out.is_relative_to(source), f"Invalid input or overlapping output {source}")
    if vendor:
        require(not out.is_relative_to(vendor), "Output overlaps the locked Spine checkout")
    out.mkdir(parents=True, exist_ok=False)
    build = out / "xcode"
    path = out / "NovaGame.xcarchive"
    options = out / "ExportOptions.plist"
    options.write_bytes(plistlib.dumps(export_options(cfg)))

    def run(stage, cmd, *, env=None):
        with (out / f"{stage}.log").open("xb") as log:
            subprocess.run(cmd, check=True, stdout=log, stderr=subprocess.STDOUT, env=env)

    program = out / "metal-compute"
    command = project_args(args, cfg, inventory, build, vendor=vendor)
    if compute:
        env = verified_build_environment(inventory, os.environ.copy(), runtime=True, web_script_profile="nano-aot")
        env.update(NOVA_IOS_MIN_VERSION=inventory["minimumOS"], NOVA_MSL_VERSION=inventory["platform"]["msl"],
                   TMPDIR=str(out))
        run("metal-compute", [sys.executable, "-B", ROOT / "shells/ios/compile_live_vfx.py",
                              "--output", program], env=env)
        header_pin = digest(program / "ios_burst.inc")
        command.extend([f"-DNOVA_IOS_BURST_DIR={program}",
                        f"-DNOVA_IOS_BURST_REQUIRED={int(compute['required'])}",
                        f"-DNOVA_IOS_BURST_INDIRECT={int(compute['indirect'])}"])

    def recheck():
        current = verify_toolchain_lock(args.lock, args.sha256, inventory, **TARGET)
        check_locations(args, inventory)
        recheck_spine(manifest, inventory, build, vendor)
        require(digest(manifest_path) == manifest_pin, "Presentation manifest changed during export")
        if compute:
            require(digest(program / "ios_burst.inc") == header_pin, "Metal compute inputs changed during export")
        require(current == identity and
                validate_inputs(args.package, args.native, current, args.trusted_key, minimum, msl) == build_id,
                "Archive inputs changed during export")

    run("configure", command)
    recheck()
    run("archive", [xcode, "-project", build / "NovaEngine.xcodeproj", "-scheme", "NovaGame",
                    "-destination", "generic/platform=iOS", "-configuration", "Release",
                    "-derivedDataPath", out / "derived", "-archivePath", path, "archive"])
    symbols = path / "dSYMs/NovaGame.app.dSYM/Contents/Resources/DWARF/NovaGame"
    record = dict(
        buildId=build_id, signing=cfg, physicalDeviceExecuted=False,
        minimumOS=policy["minimumOS"], targetTriple=policy["targetTriple"],
        xcodeVersion=policy["xcodeVersion"], xcodeBuild=policy["xcodeBuild"],
        sdkBuild=policy["sdkBuild"], **identity,
    )
    if vendor is not None:
        record["spine"] = spine_vendor_identity()
    if compute:
        record["compute"] = {**compute, "bundleSha256": digest(program / "ios_burst.nvsh"),
                             "headerSha256": header_pin, "receiptSha256": digest(program / "receipt.json")}
    app_check_kwargs = dict(
        expected_xcode_tuple=policy["xcodeVersionTuple"],
        expected_xcode_build=policy["xcodeBuild"],
        expected_sdk_build=policy["sdkBuild"],
    )
    record["archive"] = check_app(path / "Products/Applications/NovaGame.app", cfg, args.package, build_id,
                                  minimum, symbols, out / "archive-cert", **app_check_kwargs)
    recheck()
    run("export", [xcode, "-exportArchive", "-archivePath", path, "-exportOptionsPlist", options,
                   "-exportPath", out / "candidate"])
    candidates = list((out / "candidate").glob("*.ipa"))
    require(len(candidates) == 1, "Expected exactly one IPA")
    app = extract_app(candidates[0], out / "verify")
    record["export"] = check_app(app, cfg, args.package, build_id, minimum, symbols, out / "export-cert",
                                 **app_check_kwargs)
    record.update(ipaSha256=digest(candidates[0]), dsymSha256=digest(symbols))
    recheck()
    (out / "verified.json").write_text(json.dumps(record, indent=2, sort_keys=True), encoding="utf-8")
    print(out / "verified.json")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("package", "native", "signing", "profile", "inventory", "lock", "dascript", "rmlui", "out"):
        parser.add_argument("--" + arg, required=True, type=lambda v: Path(v).resolve())
    parser.add_argument("--trusted-key", required=True, help="Approved manifest Ed25519 public key in hex")
    parser.add_argument("--sha256", required=True, help="Approved toolchain lock digest")
    try:
        archive(parser.parse_args())
    except (ValueError, KeyError, TypeError, OSError, subprocess.CalledProcessError, zipfile.BadZipFile) as exc:
        parser.error(str(exc))
