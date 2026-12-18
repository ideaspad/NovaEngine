"""N03 local iPhoneOS archive/export. Never uploads or provisions a device."""
from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
from pathlib import Path, PurePosixPath
import plistlib
import re
import stat
import subprocess
import sys
import zipfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/project_builder"))
from nova_builder.manifest import validate_manifest
from nova_builder.path_safety import safe_join
from nova_builder.toolchain_lock import load_inventory, verify_toolchain_lock


TARGET = dict(target="ios", backend_type="Metal", profile="release-2d-mobile", abi="arm64", configuration="Release")
FILES = {"host_ios.mm", "Info.plist", "PrivacyInfo.xcprivacy", "entitlements.plist"}
FORBIDDEN = {"com.apple.security.cs.allow-jit", "com.apple.security.cs.allow-unsigned-executable-memory",
             "com.apple.security.cs.disable-library-validation", "get-task-allow"}


def require(ok, detail):
    if not ok:
        raise ValueError(detail)


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def version(value):
    require(isinstance(value, str) and re.fullmatch(r"[1-9]\d{0,4}(?:\.(?:0|[1-9]\d{0,2})){1,2}", value, re.ASCII),
            "version must be major.minor or major.minor.patch")
    major, minor, patch = [int(x) for x in value.split(".") + ["0"]][:3]
    require(major <= 65535 and minor <= 255 and patch <= 255, "NVSH version overflow")
    return major << 16 | minor << 8 | patch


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
    require(info["NovaBuildId"] == manifest["buildId"] and info["NovaGpuBackend"] == "Metal" and
            info["NovaProfile"] == TARGET["profile"] and info["NovaJitPolicy"] == "strictly_forbidden_aot_only" and
            {"arm64", "metal"} <= set(info["UIRequiredDeviceCapabilities"]), "Invalid iOS Info.plist")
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


def project_args(args, cfg, inventory, build):
    options = dict(
        CMAKE_SYSTEM_NAME="iOS", CMAKE_OSX_SYSROOT="iphoneos", CMAKE_OSX_ARCHITECTURES="arm64",
        CMAKE_OSX_DEPLOYMENT_TARGET=inventory["minimumOS"], CMAKE_CONFIGURATION_TYPES="Release",
        CMAKE_XCODE_ATTRIBUTE_SKIP_INSTALL="YES", NOVA_TARGET="ios", NOVA_BACKEND="Metal",
        NOVA_BUILD_RHI_BACKENDS="ON", NOVA_BUILD_SHELLS="ON", BUILD_TESTING="OFF",
        NOVA_SHIPPING="ON", NOVA_DIAG_PROFILE_MODE="SHIPPING", NOVA_BUILD_FOUNDATION_TESTS="OFF",
        NOVA_IOS_MIN_VERSION=f'0x{version(inventory["minimumOS"]):08x}',
        NOVA_MSL_VERSION=f'0x{version(inventory["platform"]["msl"]):08x}',
        NOVA_NATIVE_PACKAGE_DIR=args.native, NOVA_IOS_TEMPLATE_DIR=args.package,
        DASCRIPT_DIR=args.dascript, RMLUI_SOURCE_DIR=args.rmlui, NOVA_IOS_BUNDLE_ID=cfg["bundleId"],
        NOVA_IOS_TEAM_ID=cfg["teamId"], NOVA_IOS_PROFILE_UUID=cfg["profileUUID"],
        NOVA_IOS_CERTIFICATE_SHA1=cfg["certificateSHA1"], NOVA_IOS_VERSION=cfg["version"],
        NOVA_IOS_BUILD_NUMBER=cfg["buildNumber"])
    return [inventory["tools"]["cmake"]["path"], "-S", ROOT, "-B", build, "-G", "Xcode",
            *(f"-D{k}={v}" for k, v in options.items())]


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


def check_app(app, cfg, package, build_id, minimum, symbols, evidence):
    ent = signed_entitlements(app, evidence, cfg["certificateSHA1"])
    check_entitlements(ent)
    info = plistlib.loads((app / "Info.plist").read_bytes())
    require(info["CFBundleIdentifier"] == cfg["bundleId"] and info["CFBundleVersion"] == cfg["buildNumber"]
            and info["CFBundleShortVersionString"] == cfg["version"] and info["NovaBuildId"] == build_id
            and info["CFBundleExecutable"] == "NovaGame" and info["CFBundleSupportedPlatforms"] == ["iPhoneOS"]
            and version(info["MinimumOSVersion"]) == minimum, "Signed app identity or deployment mismatch")
    require(plistlib.loads((app / "PrivacyInfo.xcprivacy").read_bytes()) ==
            plistlib.loads((package / "PrivacyInfo.xcprivacy").read_bytes()), "Privacy declaration changed")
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
    for path in app.rglob("*"):
        require(path.suffix.lower() not in {".framework", ".dylib", ".das", ".air", ".metal", ".cpp", ".mm"},
                f"Forbidden app content {path.name}")
    def uuid(path):
        match = re.search(rb"UUID: ([A-Fa-f0-9-]+) \(arm64\)", output("/usr/bin/xcrun", "dwarfdump", "--uuid", path))
        require(match, f"Missing arm64 UUID {path}")
        return match[1].decode()
    app_uuid = uuid(binary)
    require(app_uuid == uuid(symbols), "dSYM UUID mismatch")
    return dict(uuid=app_uuid, executableSha256=digest(binary))


def extract_app(ipa, destination):
    with zipfile.ZipFile(ipa) as source:
        names = set()
        for item in source.infolist():
            parts = PurePosixPath(item.filename).parts
            require(parts and ".." not in parts and "\\" not in item.filename and not item.filename.startswith("/")
                    and not stat.S_ISLNK(item.external_attr >> 16), "Invalid IPA path")
            if parts[0] != "Payload" or len(parts) == 1:
                continue
            require(parts[1] == "NovaGame.app" and parts not in names, "Unexpected IPA payload")
            names.add(parts)
            source.extract(item, destination)
    return destination / "Payload" / "NovaGame.app"


def archive(args):
    cfg = load_inventory(args.signing)
    check_config(cfg)
    require(sys.platform == "darwin", "iPhoneOS archive requires macOS, Xcode, a profile and signing identity")
    inventory = load_inventory(args.inventory)
    identity = verify_toolchain_lock(args.lock, args.sha256, inventory, **TARGET)
    check_locations(args, inventory)
    minimum = version(inventory["minimumOS"])
    msl = version(inventory["platform"]["msl"])
    require(minimum >= 0x000d0000, "CAMetalLayer shell requires iOS 13 or later")
    require((msl & 255) == 0 and (msl >> 8 & 255) <= 99, "MSL requires major.minor with zero patch")
    build_id = validate_inputs(args.package, args.native, identity, args.trusted_key, minimum, msl)
    require("cmake" in inventory["tools"], "Add cmake to the approved inventory")
    xcode = inventory["tools"]["xcodebuild"]["path"]
    require(output(xcode, "-version").decode().splitlines()[-1] == "Build version " + inventory["platform"]["xcodeBuild"],
            "Xcode build mismatch")
    require(output("/usr/bin/xcrun", "--sdk", "iphoneos", "--show-sdk-build-version").decode().strip()
            == inventory["sdk"]["build"], "iPhoneOS SDK mismatch")
    for name, tool in (("apple-clang", "clang"), ("ld", "ld"), ("metal", "metal"), ("metallib", "metallib")):
        selected = output("/usr/bin/xcrun", "--sdk", "iphoneos", "--find", tool).decode().strip()
        require(Path(selected).samefile(inventory["tools"][name]["path"]), f"Selected Xcode differs for {tool}")
    check_profile(plistlib.loads(output("/usr/bin/security", "cms", "-D", "-i", args.profile)), cfg)
    out = args.out
    for source in (ROOT, args.package, args.native, args.dascript, args.rmlui):
        require(source.is_dir() and not out.is_relative_to(source), f"Invalid input or overlapping output {source}")
    out.mkdir(parents=True, exist_ok=False)
    build = out / "xcode"
    path = out / "NovaGame.xcarchive"
    options = out / "ExportOptions.plist"
    options.write_bytes(plistlib.dumps(export_options(cfg)))

    def run(stage, cmd):
        with (out / f"{stage}.log").open("xb") as log:
            subprocess.run(cmd, check=True, stdout=log, stderr=subprocess.STDOUT)

    def recheck():
        current = verify_toolchain_lock(args.lock, args.sha256, inventory, **TARGET)
        check_locations(args, inventory)
        require(current == identity and
                validate_inputs(args.package, args.native, current, args.trusted_key, minimum, msl) == build_id,
                "Archive inputs changed during export")

    run("configure", project_args(args, cfg, inventory, build))
    recheck()
    run("archive", [xcode, "-project", build / "NovaEngine.xcodeproj", "-scheme", "NovaGame",
                    "-destination", "generic/platform=iOS", "-configuration", "Release",
                    "-derivedDataPath", out / "derived", "-archivePath", path, "archive"])
    symbols = path / "dSYMs/NovaGame.app.dSYM/Contents/Resources/DWARF/NovaGame"
    record = dict(buildId=build_id, signing=cfg, physicalDeviceExecuted=False, **identity)
    record["archive"] = check_app(path / "Products/Applications/NovaGame.app", cfg, args.package, build_id,
                                  minimum, symbols, out / "archive-cert")
    recheck()
    run("export", [xcode, "-exportArchive", "-archivePath", path, "-exportOptionsPlist", options,
                   "-exportPath", out / "candidate"])
    candidates = list((out / "candidate").glob("*.ipa"))
    require(len(candidates) == 1, "Expected exactly one IPA")
    app = extract_app(candidates[0], out / "verify")
    record["export"] = check_app(app, cfg, args.package, build_id, minimum, symbols, out / "export-cert")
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
