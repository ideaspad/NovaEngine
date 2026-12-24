"""N03-M01 host contracts (HOST-ONLY on Windows).

Real Xcode 27 archive, Apple codesign, and physical iPhone/iPad execution are MAC-HANDOFF-REQUIRED.
On macOS set RMLUI_SOURCE_DIR to also build an unsigned iPhoneOS archive.
"""
import datetime as dt
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import time
from types import SimpleNamespace
import unittest
from unittest.mock import patch
import zipfile

sys.dont_write_bytecode = True

sys.path.insert(0, str(Path(__file__).resolve().parent))
import export_ios as ios
sys.path.insert(0, str(Path(__file__).resolve().parent / "device"))
import prepare as ios_prepare
import check_burst
from nova_builder.templates_engine import render_template_dir


def build_synthetic_macho(
    *,
    magic: int = ios.MACHO_MAGIC_64,
    cputype: int = ios.MACHO_CPU_TYPE_ARM64,
    platform_id: int | None = ios.MACHO_PLATFORM_IOS,
    minos: int = 0x000f0000,
    sdk: int = 0x001b0000,
    include_legacy: bool = False,
    legacy_minos: int = 0x000f0000,
) -> bytes:
    """Build a minimal synthetic 64-bit Mach-O header for HOST-ONLY IPA binary checks."""
    cmds = bytearray()
    ncmds = 0
    if platform_id is not None:
        cmds += struct.pack("<6I", ios.MACHO_LC_BUILD_VERSION, 24, platform_id, minos, sdk, 0)
        ncmds += 1
    if include_legacy:
        cmds += struct.pack("<4I", ios.MACHO_LC_VERSION_MIN_IPHONEOS, 16, legacy_minos, sdk)
        ncmds += 1
    header = struct.pack("<8I", magic, cputype, 0, 2, ncmds, len(cmds), 0, 0)
    return bytes(header + cmds)


class ArchiveContract(unittest.TestCase):
    def test_device_burst_log(self):
        valid = ("Nova iOS burst pixel PASS build=qa items=65 timed=6 dispatch=16 direct=8 indirect=8\n"
                 "Nova iOS frame visible")
        for broken in (valid.replace("qa", "wrong"), valid.splitlines()[0], valid.replace("65", "64"),
                       valid.replace("timed=6 ", ""), valid.replace("dispatch=16", "dispatch=4"),
                       valid + "\nNova iOS burst pixel check failed"):
            with self.assertRaises(ValueError):
                check_burst.check_log(broken, "qa")
        check_burst.check_log(valid, "qa")

    def test_device_burst_single_capture(self):
        # Both draw paths are accounted for by the same aggregate line.
        pixel = "Nova iOS burst pixel PASS build=qa items=65 timed=6 dispatch=16 direct=8 indirect=8"
        spacing = "Nova iOS CoreText spacing PASS build=qa cases=13"
        frame = "Nova iOS frame visible 1280x720 tick=1 attempt=1 submit=1.0 gpu=1.1 display=1.2"
        stamp = "2026-12-20 10:00:01.123456+0800 NovaGame[111:222] "
        lines = [pixel, spacing, frame]
        check_burst.check_log("\r\n".join(stamp + line + "  " for line in lines), "qa", True)
        check_burst.check_log("\n".join([pixel, frame, frame]), "qa")
        for bad in (pixel + "0", pixel + " extra", pixel.replace("direct=8 ", "direct=80 "),
                    pixel.replace("qa", "other"), pixel.replace("timed=6", "timed=60"),
                    pixel.replace("items=65", "items=650"), pixel.replace("dispatch=16", "dispatch=160"),
                    "Other" + pixel, pixel + " " + pixel, ""):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                check_burst.check_log("\n".join([bad, spacing, frame]), "qa", True)
        for rows in ([pixel, pixel, spacing, frame], [*lines, stamp + pixel],
                     [pixel + "0", *lines], [*lines, pixel.replace("qa", "old")],
                     [*lines, "Nova iOS burst pixel FAIL"], [*lines, *lines],
                     [frame, pixel, spacing], [pixel, frame, spacing], [pixel, spacing],
                     [pixel, spacing, "Nova iOS frame visibleX"], [pixel, spacing + " " + spacing, frame],
                     [*lines, "GPU Fault"], [*lines, "Command buffer execution aborted"]):
            with self.subTest(rows=rows), self.assertRaises(ValueError):
                check_burst.check_log("\n".join(rows), "qa", True)

    def test_device_spacing_log(self):
        valid = ("Nova iOS burst pixel PASS build=qa items=65 timed=6 dispatch=16 direct=8 indirect=8\n"
                 "Nova iOS CoreText spacing PASS build=qa cases=13\nNova iOS frame visible")
        check_burst.check_log(valid, "qa", True)
        stamp = valid.splitlines()[1]
        for broken in (valid.replace(stamp, ""), valid.replace("qa cases", "other cases"),
                       valid.replace("cases=13", "cases=130"), valid + "\n" + stamp,
                       valid + "\nNova iOS CoreText spacing FAIL build=qa case=1",
                       valid.replace("frame visible", "frame error")):
            with self.subTest(log=broken), self.assertRaises(ValueError):
                check_burst.check_log(broken, "qa", True)

    def test_compute_profile_activation(self):
        compute = dict(enabled=True, requestedMode="Auto", drawMode="DirectInstanced")
        profile = dict(target="ios", gpuBackend="Metal", profileTier="enhanced", compute=compute)
        manifest = dict(presentationProfile=profile)
        self.assertIsNone(ios.compute_options({}))
        self.assertEqual(ios.compute_options(manifest), dict(required=False, indirect=False))
        compute.update(requestedMode="ForceGpu", drawMode="IndirectIndexed")
        self.assertEqual(ios.compute_options(manifest), dict(required=True, indirect=True))
        for inputs in (dict(drawMode="MultiIndirect"), dict(requestedMode="force"),
                       dict(enabled=False, requiresStatefulGroups=True), dict(enabled=1)):
            with patch.dict(compute, inputs), self.assertRaises(ValueError):
                ios.compute_options(manifest)
        for inputs in (dict(gpuBackend="GLES3"), dict(target="android"), dict(profileTier="common-subset")):
            with patch.dict(profile, inputs), self.assertRaises(ValueError):
                ios.compute_options(manifest)
        with patch.dict(compute, dict(requestedMode="CpuOnly")):
            self.assertIsNone(ios.compute_options(manifest))
        self.assertEqual(ios.compute_options(manifest), dict(required=True, indirect=True))

    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.package = self.root / "package"
        self.native = self.root / "native"
        self.native.mkdir()
        self.build_id = "nova-0123456789abcdef"
        self.cfg = dict(bundleId="com.example.nova", version="1.0.1", buildNumber="13",
                        teamId="TESTTEAM01", method="release-testing",
                        profileUUID="00000000-0000-0000-0000-000000000000",
                        certificateSHA1=hashlib.sha1(b"fixture").hexdigest().upper())

    def valid_inventory(self, *, min_os="15.0", msl="2.4", xcode_ver="27.0",
                        xcode_build="27A100", sdk_build="24A100", target_triple=None):
        triple = target_triple if target_triple is not None else f"arm64-apple-ios{min_os}"
        stub = str(self.root / "stub_tool")
        (self.root / "stub_tool").write_bytes(b"host-only")
        tools = {
            name: dict(origin="xcode27", version=xcode_ver if name == "xcodebuild" else "1.0", path=stub)
            for name in ("cmake", "xcodebuild", "apple-clang", "ld", "metal", "metallib", "xcrun", "codesign", "security")
        }
        return dict(
            schemaVersion=1,
            target="ios",
            backendType="Metal",
            profile="release-2d-mobile",
            abi="arm64",
            configuration="Release",
            minimumOS=min_os,
            targetTriple=triple,
            sdk=dict(name="iPhoneOS", build=sdk_build, components={}),
            platform=dict(msl=msl, xcodeBuild=xcode_build),
            options=dict(compile=[f"-mios-version-min={min_os}"], link=[], slang=[], optimization=[], debug=[]),
            tools=tools,
        )

    def render(self, overlay=None):
        render_template_dir(templates_root=ios.ROOT / "templates", target="ios", staging_dir=self.package,
                            overlay_dir=overlay, variables={"BUILD_ID": self.build_id, "PROJECT_NAME": "Demo",
                                                           "PROFILE": "release-2d-mobile"})

    def test_overlay_still_calls_shell(self):
        self.render()
        overlay = self.root / "overlay"
        overlay.mkdir()
        host = (self.package / "host_ios.mm").read_text()
        (overlay / "host_ios.mm").write_text(host.replace("(void)eventCode;", "(void)eventCode; // retained"))
        self.render(overlay)
        host = (self.package / "host_ios.mm").read_text()
        self.assertIn("// retained", host)
        self.assertIn("nova::ios_host::Run(", host)
        self.assertEqual(set(p.name for p in self.package.iterdir()), ios.FILES)

    def test_scene_delegate(self):
        self.render()
        info = plistlib.loads((self.package / "Info.plist").read_bytes())
        ios.check_template_info_plist(info, expected_build_id=self.build_id)
        self.assertEqual(info["CFBundleDevelopmentRegion"], "en")
        self.assertTrue(info["LSRequiresIPhoneOS"])
        self.assertEqual(info["MinimumOSVersion"], "$(IPHONEOS_DEPLOYMENT_TARGET)")
        self.assertEqual(info["NovaMinIOSBaseline"], "15.0")
        self.assertEqual(info["NovaMinXcodeBaseline"], "27.0")
        self.assertEqual(set(info["UISupportedInterfaceOrientations~ipad"]), ios.REQUIRED_IPAD_ORIENTATIONS)
        scenes = info["UIApplicationSceneManifest"]["UISceneConfigurations"]
        self.assertEqual(scenes["UIWindowSceneSessionRoleApplication"][0]["UISceneDelegateClassName"],
                         "NovaSceneDelegate")

    @unittest.skipUnless(sys.platform == "darwin" and os.environ.get("RMLUI_SOURCE_DIR"),
                         "requires macOS, Xcode, CMake and RMLUI_SOURCE_DIR")
    def test_unsigned_device_archive(self):
        self.render()
        build = self.root / "build"
        archive = self.root / "NovaGame.xcarchive"
        fixture = Path(__file__).resolve().parent / "tests/ArchiveFixture.cmake"
        cfg = SimpleNamespace(package=self.package, native="", dascript="", rmlui=os.environ["RMLUI_SOURCE_DIR"])
        inventory = dict(minimumOS="15.0", platform=dict(msl="2.4"), tools={"cmake": {"path": "cmake"}})
        configure = ios.project_args(cfg, self.cfg, inventory, build)
        configure.remove("-DDASCRIPT_DIR=")
        subprocess.run([*configure, f"-DCMAKE_PROJECT_NovaEngine_INCLUDE={fixture}",
                        "-DCMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED=NO"], check=True)
        subprocess.run(["xcodebuild", "-quiet", "-project", build / "NovaEngine.xcodeproj",
                        "-scheme", "NovaGame", "-destination", "generic/platform=iOS",
                        "-configuration", "Release", "-derivedDataPath", self.root / "derived",
                        "-archivePath", archive, "CODE_SIGNING_ALLOWED=NO", "archive"], check=True)
        app = archive / "Products/Applications/NovaGame.app"
        binary = app / "NovaGame"
        symbols = archive / "dSYMs/NovaGame.app.dSYM/Contents/Resources/DWARF/NovaGame"
        self.assertEqual(plistlib.loads((app / "Info.plist").read_bytes())["NovaBuildId"], self.build_id)
        self.assertTrue((app / "PrivacyInfo.xcprivacy").is_file())
        self.assertEqual(ios.output("xcrun", "lipo", "-archs", binary).strip(), b"arm64")
        uuid = ios.output("xcrun", "dwarfdump", "--uuid", binary).split()[1]
        self.assertEqual(ios.output("xcrun", "dwarfdump", "--uuid", symbols).split()[1], uuid)
        sources = ios.output("xcrun", "dwarfdump", "--show-sources", symbols)
        for unit in (b"metal_device.mm", b"ios_host.mm", b"runtime_app.cpp"):
            self.assertIn(unit, sources)

    def test_version_lock(self):
        self.assertEqual(ios.version("15.0"), 0x000f0000)
        self.assertEqual(ios.version("2.4.1"), 0x00020401)
        for value in ("dev", "0.1", "65536.1", "14.256", "14.1.256", "13.0.1.1", "13.00"):
            with self.subTest(value=value), self.assertRaises(ValueError):
                ios.version(value)

    def test_spine_checkout_and_cache(self):
        from nova_builder import toolchain_lock as locks

        cfg = SimpleNamespace(package=self.package, native=self.native, dascript=self.root, rmlui=self.root)
        inventory = self.valid_inventory()
        build = self.root / "build"
        build.mkdir()
        cache = build / "CMakeCache.txt"
        off = "NOVA_ENABLE_SPINE:BOOL=OFF\nNOVA_SPINE_VENDOR_DIR:PATH=\n"
        command = ios.project_args(cfg, self.cfg, inventory, build)
        self.assertIn("-DNOVA_ENABLE_SPINE:BOOL=OFF", command)
        self.assertIn("-DNOVA_SPINE_VENDOR_DIR:PATH=", command)
        self.assertIsNone(ios.spine_checkout({}, inventory))
        cache.write_text(off, encoding="utf-8")
        ios.recheck_spine({}, inventory, build, None)
        cache.write_text(off.rstrip() + self.root.as_posix(), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "iOS Spine"):
            ios.recheck_spine({}, inventory, build, None)

        mode = "OfficialSpineCpp42"
        manifest = dict(
            presentationProfile=dict(spine=dict(required=True, enabled=True, officialVendorAdmitted=True,
                                                runtimeVersion="4.2.43", runtimeMode=mode)),
            presentationFeatures=dict(spineEnabled=True, officialSpineVendorAdmitted=True, spineRuntimeMode=mode),
            thirdPartyLicenses=[dict(name="spine-cpp", license="fixture")])
        inventory["dependencies"] = {}
        with self.assertRaisesRegex(ValueError, "Missing spine-cpp"):
            ios.spine_checkout(manifest, inventory)
        with patch.dict(manifest, thirdPartyLicenses=[]), self.assertRaisesRegex(ValueError, "license"):
            ios.spine_checkout(manifest, inventory)
        with patch.dict(manifest["presentationFeatures"], spineEnabled=False), self.assertRaises(ValueError):
            ios.spine_checkout(manifest, inventory)
        vendor = self.root.resolve() / "vendor checkout"
        cpp = vendor / "spine-cpp/spine-cpp"
        cpp.mkdir(parents=True)
        source = cpp / "fixture.cpp"
        source.write_bytes(b"fixture")
        license_file = vendor / "LICENSE"
        license_file.write_bytes(b"fixture license")
        dep = dict(path=str(cpp), version=locks.SPINE_COMMIT)
        inventory["dependencies"]["spine-cpp"] = dep
        with patch.dict(dep, version="unapproved"), self.assertRaisesRegex(ValueError, "commit"):
            ios.spine_checkout(manifest, inventory)
        with self.assertRaisesRegex(ValueError, "LICENSE"):
            ios.spine_checkout(manifest, inventory)
        # Synthetic positive fixture. The production path always compares both pinned digests.
        with patch.object(locks, "SPINE_LICENSE_SHA256", ios.digest(license_file)), patch.object(
                locks, "SPINE_CPP_SHA256", locks.source_tree_sha256(cpp, dependency="spine-cpp")):
            self.assertEqual(ios.spine_checkout(manifest, inventory), vendor)
            self.assertEqual(ios.spine_vendor_identity(), dict(
                spineVendorCommit=locks.SPINE_COMMIT, spineCppSha256=locks.SPINE_CPP_SHA256,
                spineLicenseSha256=locks.SPINE_LICENSE_SHA256))
            command = ios.project_args(cfg, self.cfg, inventory, build, vendor=vendor)
            self.assertIn("-DNOVA_ENABLE_SPINE:BOOL=ON", command)
            self.assertIn("-DNOVA_SPINE_VENDOR_DIR:PATH=" + vendor.as_posix(), command)
            on = "NOVA_ENABLE_SPINE:BOOL=ON\nNOVA_SPINE_VENDOR_DIR:PATH=" + vendor.as_posix() + "\n"
            for malformed in ("", off, on + on, on.replace(vendor.as_posix(), self.root.as_posix())):
                cache.write_text(malformed, encoding="utf-8")
                with self.assertRaisesRegex(ValueError, "iOS Spine"):
                    ios.recheck_spine(manifest, inventory, build, vendor)
            cache.write_text(on, encoding="utf-8")
            ios.recheck_spine(manifest, inventory, build, vendor)
            source.write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "source differs"):
                ios.recheck_spine(manifest, inventory, build, vendor)

    def test_project_args(self):
        cfg = SimpleNamespace(package=self.package, native=self.native, dascript=self.root, rmlui=self.root)
        inventory = self.valid_inventory()
        inventory["tools"]["cmake"]["path"] = "/bin/cmake"
        cmd = ios.project_args(cfg, self.cfg, inventory, self.root / "build")
        for option in ("CMAKE_OSX_ARCHITECTURES=arm64", "CMAKE_OSX_SYSROOT=iphoneos", "NOVA_BACKEND=Metal",
                       "CMAKE_OSX_DEPLOYMENT_TARGET=15.0",
                       "CMAKE_XCODE_ATTRIBUTE_IPHONEOS_DEPLOYMENT_TARGET=15.0",
                       "NOVA_IOS_MIN_VERSION=0x000f0000", "NOVA_MSL_VERSION=0x00020400",
                       "NOVA_XCODE_VERSION=27.0", "NOVA_SHIPPING=ON"):
            self.assertIn("-D" + option, cmd)
        self.assertEqual(ios.export_options(self.cfg)["destination"], "export")
        # Reject iOS 13/14 and Xcode 26 in project_args directly.
        for bad_kwargs in (
            dict(min_os="13.0"),
            dict(min_os="14.5"),
            dict(xcode_ver="26.4"),
            dict(target_triple="arm64-apple-ios15.0-simulator"),
            dict(target_triple="arm64-apple-ios"),
            dict(msl="2.3"),
        ):
            with self.subTest(bad_kwargs=bad_kwargs), self.assertRaises(ValueError):
                ios.project_args(cfg, self.cfg, self.valid_inventory(**bad_kwargs), self.root / "build")

    def test_wrong_dependency_root(self):
        cfg = SimpleNamespace(dascript=self.root, rmlui=self.native)
        inventory = {"dependencies": {"rmlui": {"path": str(self.root)}}}
        with self.assertRaisesRegex(ValueError, "path mismatch rmlui"):
            ios.check_locations(cfg, inventory)
        inventory["dependencies"]["rmlui"]["path"] = str(self.native)
        with self.assertRaisesRegex(ValueError, "path mismatch dascript"):
            ios.check_locations(cfg, inventory)

    def test_no_unsigned_or_debug_archive(self):
        ios.check_config(self.cfg)
        for item in (dict(teamId="auto"), dict(bundleId="com.*"), dict(version="nova-test"),
                     dict(certificateSHA1=""), dict(method="development"), dict(extra="unexpected")):
            with self.subTest(item=item), self.assertRaises(ValueError):
                ios.check_config(self.cfg | item)
        for key in ios.FORBIDDEN:
            with self.subTest(key=key), self.assertRaises(ValueError):
                ios.check_entitlements({key: True})

    def test_profile(self):
        profile = dict(UUID=self.cfg["profileUUID"], Platform=["iOS"], TeamIdentifier=[self.cfg["teamId"]],
                       ExpirationDate=dt.datetime(2099, 1, 1), DeveloperCertificates=[b"fixture"],
                       ProvisionedDevices=["physical"], Entitlements={"application-identifier": "TESTTEAM01.com.example.nova"})
        ios.check_profile(profile, self.cfg)
        for item in (dict(ExpirationDate=dt.datetime(2000, 1, 1)), dict(DeveloperCertificates=[b"untrusted"]),
                     dict(Platform=["tvOS"]), dict(TeamIdentifier=["wrong"]), dict(ProvisionedDevices=[]),
                     dict(Entitlements={"application-identifier": "TESTTEAM01.*"})):
            with self.subTest(item=item), self.assertRaises(ValueError):
                ios.check_profile(profile | item, self.cfg)

    def test_signed_manifest_required(self):
        self.render()
        (self.package / "build-manifest.json").write_text("{}")
        with self.assertRaisesRegex(ValueError, "Trusted manifest"):
            ios.validate_inputs(self.package, self.native, {}, "00" * 32, 0x000f0000, 0x00020400)

    def test_codesign_arguments_and_leaf_pin(self):
        app = self.root / "NovaGame.app"
        prefix = self.root / "certificate chain"
        (self.root / "certificate chain0").write_bytes(b"fixture")
        ent = {"application-identifier": "TESTTEAM01.com.example.nova"}
        with patch.object(ios, "output", return_value=plistlib.dumps(ent)) as run:
            self.assertEqual(ios.signed_entitlements(app, prefix, self.cfg["certificateSHA1"]), ent)
            run.assert_any_call("/usr/bin/codesign", "-d", f"--extract-certificates={prefix}", app)
            run.assert_any_call("/usr/bin/codesign", "-d", "--xml", "--entitlements", "-", app)
            with self.assertRaisesRegex(ValueError, "certificate mismatch"):
                ios.signed_entitlements(app, prefix, "0" * 40)

    def test_after_signature_cross_checks(self):
        self.render()
        (self.native / "code.cpp").write_bytes(b"fixture")
        rel = "shaders/ios/Metal/pso_prewarm.json"
        bundle = "shaders/ios/Metal/builtin.nvsh"
        (self.package / rel).parent.mkdir(parents=True)
        (self.package / bundle).write_bytes(b"fixture")
        (self.package / rel).write_text(json.dumps({"stages": [{"bundlePath": bundle}] * 4}))
        prewarm = ios.digest(self.package / rel)
        native = self.native / "native_package.json"
        native.write_text(json.dumps(dict(target="ios", backend="Metal", buildId=self.build_id,
                                          program="12" * 32, prewarm=prewarm, nvsh=ios.digest(self.package / bundle),
                                          files={"code.cpp": ios.digest(self.native / "code.cpp")})))
        identity = dict(toolchainLockSha256="12" * 32)
        caps = dict(architectures=["arm64"], gpuBackend="Metal", strictlyNoJit=True, jitAllowed=False,
                    scriptExecution="daScript_AOT_Static")
        manifest = dict(buildId=self.build_id, appleCapabilities=caps, nativePackageSha256=ios.digest(native),
                        prewarmManifest=dict(path=rel, sha256=prewarm), staticProgramManifest=dict(programHash="12" * 32),
                        delivery={"nativeBuildInputs": "locked_candidate"},
                        target="ios", profile="release-2d-mobile", runtimeMode="runtime-2d", **identity)

        def check():
            manifest["artifacts"] = [dict(path=f, sha256=ios.digest(self.package / f))
                                     for f in ios.FILES | {rel, bundle}]
            (self.package / "build-manifest.json").write_text(json.dumps(manifest))
            return ios.validate_inputs(self.package, self.native, identity, "", 0x000f0000, 0x00020400)

        # Exercise only the checks *after* G12's independent signature and artifact validator.
        with patch.object(ios, "validate_manifest",
                          return_value=dict(ok=True, signatureVerified=True, signingKeyTrusted=True, errors=[])):
            self.assertEqual(check(), self.build_id)
            for field, value in (("target", "macos"), ("profile", "debug"), ("buildId", "wrong"),
                                 ("toolchainLockSha256", ""), ("nativePackageSha256", ""),
                                 ("delivery", {"kind": "template"}), ("prewarmManifest", {}),
                                 ("staticProgramManifest", {"programHash": "changed"})):
                with self.subTest(field=field), patch.dict(manifest, {field: value}), self.assertRaises(ValueError):
                    check()
            for field, value in (("architectures", ["x86_64"]), ("gpuBackend", "Vulkan"), ("jitAllowed", True)):
                with self.subTest(field=field), patch.dict(caps, {field: value}), self.assertRaises(ValueError):
                    check()
            (self.package / bundle).write_bytes(b"drift")
            with self.assertRaisesRegex(ValueError, "NVSH identity"):
                check()
            (self.package / bundle).write_bytes(b"fixture")
            (self.package / "PrivacyInfo.xcprivacy").write_bytes(plistlib.dumps({"NSPrivacyTracking": True}))
            with self.assertRaisesRegex(ValueError, "privacy"):
                check()
            (self.native / "code.cpp").write_bytes(b"modified")
            with self.assertRaisesRegex(ValueError, "Native input drift"):
                check()

    def test_ipa_paths(self):
        ipa = self.root / "candidate.ipa"
        for entry in (
            "Payload/Other.app/Info.plist",
            "Payload/NovaGame.app/../Info.plist",
            "/Payload/invalid",
            "Payload/NovaGame.app/evil.dylib",
            "Payload/NovaGame.app/Bad.framework/Bad",
            "Payload/NovaGame.app/raw.metal",
        ):
            with zipfile.ZipFile(ipa, "w") as z:
                z.writestr(entry, b"x")
            with self.subTest(entry=entry), self.assertRaises(ValueError):
                ios.extract_app(ipa, self.root / "check")
        # Empty IPA without Payload/NovaGame.app files is rejected.
        with zipfile.ZipFile(ipa, "w") as z:
            z.writestr("META-INF/metadata.plist", b"x")
        with self.assertRaisesRegex(ValueError, "no Payload/NovaGame.app"):
            ios.extract_app(ipa, self.root / "check_empty")
        with zipfile.ZipFile(ipa, "w") as z:
            z.writestr("Payload/NovaGame.app/Info.plist", b"test")
        self.assertEqual((ios.extract_app(ipa, self.root / "check") / "Info.plist").read_bytes(), b"test")

    def test_host_only_ios_toolchain_policy_and_live_xcode_checks(self):
        """HOST-ONLY: Independently verify Xcode 27 + iOS 15.0+ policy, tool version, build, SDK, and triple."""
        # Normal + Boundary
        for min_os, xcode_ver in (("15.0", "27.0"), ("15.0.1", "Xcode 27.0.1"), ("17.2", "27.1")):
            with self.subTest(min_os=min_os, xcode_ver=xcode_ver):
                pol = ios.check_ios_toolchain_policy(self.valid_inventory(min_os=min_os, xcode_ver=xcode_ver))
                self.assertEqual(pol["minimum"], ios.version(min_os))
                self.assertGreaterEqual(pol["xcodeVersionTuple"], (27, 0, 0))

        # Failure matrix
        bad_cases = [
            ("ios_13", dict(min_os="13.0"), "15.0"),
            ("ios_14", dict(min_os="14.0"), "15.0"),
            ("ios_14_9_9", dict(min_os="14.9.9"), "15.0"),
            ("xcode_26", dict(xcode_ver="26.0"), "27.0"),
            ("xcode_26_9", dict(xcode_ver="Xcode 26.9"), "27.0"),
            ("empty_triple", dict(target_triple="arm64-apple-ios"), "Empty deployment version"),
            ("arm64_simulator_triple", dict(target_triple="arm64-apple-ios15.0-simulator"), "Simulator"),
            ("x86_64_simulator_triple", dict(target_triple="x86_64-apple-ios15.0-simulator"), "Simulator"),
            ("triple_mismatch", dict(min_os="15.0", target_triple="arm64-apple-ios16.0"), "disagrees"),
            ("msl_2_3", dict(msl="2.3"), "2.4"),
            ("msl_patch", dict(msl="2.4.1"), "zero patch"),
        ]
        for label, kwargs, pattern in bad_cases:
            with self.subTest(case=label), self.assertRaisesRegex(ValueError, pattern):
                ios.check_ios_toolchain_policy(self.valid_inventory(**kwargs))

        # Simulator SDK name and option conflict
        inv = self.valid_inventory()
        inv["sdk"]["name"] = "iPhoneSimulator"
        with self.assertRaisesRegex(ValueError, "iPhoneOS"):
            ios.check_ios_toolchain_policy(inv)
        inv = self.valid_inventory()
        inv["options"]["compile"] = ["-mios-version-min=14.0"]
        with self.assertRaisesRegex(ValueError, "disagrees"):
            ios.check_ios_toolchain_policy(inv)
        inv = self.valid_inventory()
        inv["options"]["link"] = ["-mios-simulator-version-min=15.0"]
        with self.assertRaisesRegex(ValueError, "Simulator"):
            ios.check_ios_toolchain_policy(inv)

        # Independent live xcodebuild/xcrun verification (HOST-ONLY mock; live macOS Xcode 27 is MAC-HANDOFF-REQUIRED)
        inv = self.valid_inventory()
        tool_path = inv["tools"]["xcodebuild"]["path"]

        def make_output(*, xcode_ver="Xcode 27.0", xcode_build="Build version 27A100",
                        sdk_ver="27.0", sdk_build="24A100",
                        sdk_path="/Applications/Xcode.app/Contents/Developer/Platforms/iPhoneOS.platform/Developer/SDKs/iPhoneOS27.0.sdk",
                        find_path=tool_path):
            def fake_output(*cmd):
                if cmd[-1] == "-version":
                    return f"{xcode_ver}\n{xcode_build}\n".encode()
                if cmd[-1] == "--show-sdk-path":
                    return (sdk_path + "\n").encode()
                if cmd[-1] == "--show-sdk-version":
                    return (sdk_ver + "\n").encode()
                if cmd[-1] == "--show-sdk-build-version":
                    return (sdk_build + "\n").encode()
                if "--find" in cmd:
                    return (find_path + "\n").encode()
                raise AssertionError(f"unexpected cmd {cmd}")
            return fake_output

        with patch.object(ios, "output", side_effect=make_output()):
            pol = ios.check_live_xcode_tools(inv)
            self.assertEqual(pol["xcodeVersion"], "27.0")

        other_file = self.root / "other_tool"
        other_file.write_bytes(b"wrong")
        for label, overrides, pattern in (
            ("live_xcode_26", dict(xcode_ver="Xcode 26.4"), "27.0"),
            ("live_xcode_ver_mismatch", dict(xcode_ver="Xcode 27.1"), "version mismatch"),
            ("live_xcode_build_mismatch", dict(xcode_build="Build version 27A999"), "build mismatch"),
            ("live_sdk_build_mismatch", dict(sdk_build="24A999"), "SDK build mismatch"),
            ("live_sdk_ver_too_low", dict(sdk_ver="14.0"), "below locked minimumOS"),
            ("live_simulator_sdk_path", dict(sdk_path="/Developer/Platforms/iPhoneSimulator.platform/SDKs/iPhoneSimulator.sdk"), "iPhoneOS device SDK"),
            ("live_tool_path_mismatch", dict(find_path=str(other_file)), "Selected Xcode differs"),
        ):
            with self.subTest(live=label), patch.object(ios, "output", side_effect=make_output(**overrides)):
                with self.assertRaisesRegex(ValueError, pattern):
                    ios.check_live_xcode_tools(inv)

    def test_host_only_template_info_plist_missing_and_tampered_keys_rejected(self):
        """HOST-ONLY: Missing or downgraded Info.plist template keys are rejected, and recovery passes."""
        self.render()
        base = plistlib.loads((self.package / "Info.plist").read_bytes())
        ios.check_template_info_plist(base, expected_build_id=self.build_id)

        for key in (
            "NovaBuildId", "NovaGpuBackend", "NovaProfile", "NovaJitPolicy",
            "LSRequiresIPhoneOS", "MinimumOSVersion", "NovaMinIOSBaseline", "NovaMinXcodeBaseline",
            "CFBundleIdentifier", "CFBundleExecutable", "UIRequiredDeviceCapabilities",
            "UISupportedInterfaceOrientations", "UISupportedInterfaceOrientations~ipad",
            "UILaunchScreen", "UIApplicationSceneManifest", "UIApplicationSupportsIndirectInputEvents",
        ):
            with self.subTest(missing_key=key):
                mutated = dict(base)
                del mutated[key]
                with self.assertRaises(ValueError):
                    ios.check_template_info_plist(mutated, expected_build_id=self.build_id)

        for label, patch_map in (
            ("hardcoded_ios_14", {"MinimumOSVersion": "14.0"}),
            ("baseline_ios_14", {"NovaMinIOSBaseline": "14.0"}),
            ("baseline_xcode_26", {"NovaMinXcodeBaseline": "26.4"}),
            ("missing_metal_cap", {"UIRequiredDeviceCapabilities": ["arm64"]}),
            ("missing_ipad_landscape", {"UISupportedInterfaceOrientations~ipad": ["UIInterfaceOrientationPortrait"]}),
            ("no_indirect_input", {"UIApplicationSupportsIndirectInputEvents": False}),
            ("ls_requires_false", {"LSRequiresIPhoneOS": False}),
        ):
            with self.subTest(tampered=label):
                with self.assertRaises(ValueError):
                    ios.check_template_info_plist(base | patch_map, expected_build_id=self.build_id)

        # Recovery: restoring valid plist validates cleanly.
        ios.check_template_info_plist(base, expected_build_id=self.build_id)

    def test_host_only_ipa_and_macho_internal_verification_and_recovery(self):
        """HOST-ONLY: Verify IPA extraction, Info.plist (iOS+iPadOS), DTXcode/SDK, and Mach-O LC_BUILD_VERSION."""
        self.render()
        privacy_bytes = (self.package / "PrivacyInfo.xcprivacy").read_bytes()

        def make_built_info(**overrides):
            info = dict(
                CFBundleIdentifier=self.cfg["bundleId"],
                CFBundleVersion=self.cfg["buildNumber"],
                CFBundleShortVersionString=self.cfg["version"],
                CFBundleExecutable="NovaGame",
                CFBundleSupportedPlatforms=["iPhoneOS"],
                LSRequiresIPhoneOS=True,
                UIApplicationSupportsIndirectInputEvents=True,
                MinimumOSVersion="15.0",
                NovaBuildId=self.build_id,
                NovaGpuBackend="Metal",
                NovaProfile="release-2d-mobile",
                NovaJitPolicy="strictly_forbidden_aot_only",
                UIRequiredDeviceCapabilities=["arm64", "metal"],
                UIDeviceFamily=[1, 2],
                UISupportedInterfaceOrientations=["UIInterfaceOrientationPortrait"],
                DTPlatformName="iphoneos",
                DTSDKName="iphoneos27.0",
                DTSDKBuild="24A100",
                DTXcode="2700",
                DTXcodeBuild="27A100",
            )
            info["UISupportedInterfaceOrientations~ipad"] = sorted(ios.REQUIRED_IPAD_ORIENTATIONS)
            info.update(overrides)
            return info

        def build_ipa(name, *, info=None, macho=None, extra_files=None):
            ipa_path = self.root / f"{name}.ipa"
            with zipfile.ZipFile(ipa_path, "w") as z:
                z.writestr("Payload/NovaGame.app/Info.plist", plistlib.dumps(make_built_info() if info is None else info))
                z.writestr("Payload/NovaGame.app/PrivacyInfo.xcprivacy", privacy_bytes)
                z.writestr("Payload/NovaGame.app/NovaGame", build_synthetic_macho() if macho is None else macho)
                for rel, content in (extra_files or {}).items():
                    z.writestr(rel, content)
            return ipa_path

        # Normal: valid iOS+iPadOS 15.0 Xcode 27 IPA passes internal verification.
        valid_ipa = build_ipa("valid_15_0")
        app = ios.extract_app(valid_ipa, self.root / "extract_valid")
        result = ios.verify_app_bundle_contents(
            app, self.cfg, self.package, self.build_id, 0x000f0000,
            expected_xcode_tuple=(27, 0, 0), expected_xcode_build="27A100", expected_sdk_build="24A100",
        )
        self.assertEqual(result["minimumOS"], "15.0")
        self.assertEqual(result["macho"]["platform"], "iPhoneOS")
        self.assertEqual(result["macho"]["minIOS"], 0x000f0000)

        # Boundary: exact 15.0 vs higher 16.0 explicitly locked; higher binary cannot masquerade as 15.0!
        ipa_16 = build_ipa("valid_16_0", info=make_built_info(MinimumOSVersion="16.0"),
                           macho=build_synthetic_macho(minos=0x00100000))
        app_16 = ios.extract_app(ipa_16, self.root / "extract_16")
        ios.verify_app_bundle_contents(app_16, self.cfg, self.package, self.build_id, 0x00100000,
                                       expected_xcode_tuple=(27, 0, 0), expected_xcode_build="27A100", expected_sdk_build="24A100")
        with self.assertRaisesRegex(ValueError, "MinimumOSVersion mismatch"):
            ios.verify_app_bundle_contents(app_16, self.cfg, self.package, self.build_id, 0x000f0000)

        # Failure cases inside IPA / Mach-O
        bad_ipa_cases = [
            ("indirect_input_off", dict(info=make_built_info(UIApplicationSupportsIndirectInputEvents=False)),
             "UIApplicationSupportsIndirectInputEvents"),
            ("plist_ios_14", dict(info=make_built_info(MinimumOSVersion="14.0")), "MinimumOSVersion"),
            ("plist_xcode_26", dict(info=make_built_info(DTXcode="2640")), "DTXcode"),
            ("plist_xcode_build_mismatch", dict(info=make_built_info(DTXcodeBuild="27A999")), "DTXcodeBuild"),
            ("plist_sdk_build_mismatch", dict(info=make_built_info(DTSDKBuild="24A999")), "DTSDKBuild"),
            ("plist_simulator_platform", dict(info=make_built_info(DTPlatformName="iphonesimulator")), "DTPlatformName"),
            ("plist_simulator_sdk", dict(info=make_built_info(DTSDKName="iphonesimulator27.0")), "DTSDKName"),
            ("plist_missing_ipad_family", dict(info=make_built_info(UIDeviceFamily=[1])), "UIDeviceFamily"),
            ("macho_simulator_platform", dict(macho=build_synthetic_macho(platform_id=ios.MACHO_PLATFORM_IOSSIMULATOR)), "PLATFORM_IOSSIMULATOR"),
            ("macho_ios_14_minos", dict(macho=build_synthetic_macho(minos=0x000e0000)), "below ADR-0031 minimum 15.0"),
            ("macho_minos_mismatch_16", dict(macho=build_synthetic_macho(minos=0x00100000)), "disagrees with locked minimumOS"),
            ("macho_x86_64_cpu", dict(macho=build_synthetic_macho(cputype=0x01000007)), "arm64 Mach-O"),
            ("macho_fat_universal", dict(macho=struct.pack(">I", 0xCAFEBABE) + b"\x00" * 60), "Fat/universal"),
            ("macho_legacy_only", dict(macho=build_synthetic_macho(platform_id=None, include_legacy=True)), "missing LC_BUILD_VERSION"),
        ]
        for label, build_kwargs, pattern in bad_ipa_cases:
            with self.subTest(ipa_failure=label):
                bad_ipa = build_ipa(f"bad_{label}", **build_kwargs)
                extracted = ios.extract_app(bad_ipa, self.root / f"ext_{label}")
                with self.assertRaisesRegex(ValueError, pattern):
                    ios.verify_app_bundle_contents(
                        extracted, self.cfg, self.package, self.build_id, 0x000f0000,
                        expected_xcode_tuple=(27, 0, 0), expected_xcode_build="27A100", expected_sdk_build="24A100",
                    )

        # Recovery: fixing a broken IPA re-verifies cleanly.
        fixed_ipa = build_ipa("recovered_15_0")
        recovered_app = ios.extract_app(fixed_ipa, self.root / "extract_recovered")
        recovered = ios.verify_app_bundle_contents(
            recovered_app, self.cfg, self.package, self.build_id, 0x000f0000,
            expected_xcode_tuple=(27, 0, 0), expected_xcode_build="27A100", expected_sdk_build="24A100",
        )
        self.assertEqual(recovered["macho"]["minIOS"], 0x000f0000)

        # Real perf (HOST-ONLY): repeated IPA + Mach-O + policy validation timing.
        start = time.perf_counter()
        for _ in range(25):
            ios.check_ios_toolchain_policy(self.valid_inventory())
            ios.verify_app_bundle_contents(
                recovered_app, self.cfg, self.package, self.build_id, 0x000f0000,
                expected_xcode_tuple=(27, 0, 0), expected_xcode_build="27A100", expected_sdk_build="24A100",
            )
        elapsed_ms = (time.perf_counter() - start) * 1000.0
        self.assertLess(elapsed_ms, 5000.0, f"HOST-ONLY IPA/policy check unexpectedly slow: {elapsed_ms:.2f}ms")

    def test_host_only_diagnostic_prepare_baseline_enforcement_and_recovery(self):
        """HOST-ONLY: shells/ios/device/prepare.py rejects iOS 13/14, MSL < 2.4, env drift, and Xcode 26 with zero stale output."""
        # Normal + Boundary
        ok = ios_prepare.resolve_diagnostic_baseline("15.0", "2.4", environ={})
        self.assertEqual(ok["minIOSPacked"], 0x000f0000)
        self.assertEqual(ok["targetTriple"], "arm64-apple-ios15.0")

        # Failure: 13/14, MSL 2.3, patch MSL, env drift
        for args, env, pattern in (
            (("13.0", "2.4"), {}, "15.0"),
            (("14.9", "2.4"), {}, "15.0"),
            (("15.0", "2.3"), {}, "2.4"),
            (("15.0", "2.4.1"), {}, "2.4"),
            (("15.0", "2.4"), {"NOVA_IOS_MIN_VERSION": "14.0"}, "disagrees"),
            (("15.0", "2.4"), {"NOVA_MSL_VERSION": "2.3"}, "disagrees"),
        ):
            with self.subTest(args=args, env=env), self.assertRaisesRegex(ValueError, pattern):
                ios_prepare.resolve_diagnostic_baseline(*args, environ=env)

        # Failure in prepare() leaves zero stale output directory
        stale_check_out = self.root / "diag_out"
        with self.assertRaisesRegex(ValueError, "15.0"):
            ios_prepare.prepare(stale_check_out, min_ios="14.0", msl="2.4")
        self.assertFalse(stale_check_out.exists(), "Rejected diagnostic prepare created stale output dir")

        # Check live diagnostic Xcode guard (HOST-ONLY mock)
        with patch.object(ios_prepare.sys, "platform", "darwin"):
            def fake_xcrun(cmd, **_kwargs):
                args = cmd[3:]
                if args == ["xcodebuild", "-version"]:
                    return "Xcode 26.4\nBuild version 26D100\n"
                raise AssertionError(args)
            with patch.object(ios_prepare.subprocess, "check_output", side_effect=fake_xcrun):
                with self.assertRaisesRegex(ValueError, "27.0"):
                    ios_prepare.check_diagnostic_xcode(0x000f0000, environ={})

            # Recovery: Xcode 27 + iPhoneOS SDK passes cleanly
            def fake_xcrun_27(cmd, **_kwargs):
                args = cmd[3:]
                if args == ["xcodebuild", "-version"]:
                    return "Xcode 27.0\nBuild version 27A100\n"
                if args == ["--show-sdk-path"]:
                    return "/Applications/Xcode.app/Contents/Developer/Platforms/iPhoneOS.platform/Developer/SDKs/iPhoneOS27.0.sdk\n"
                if args == ["--show-sdk-version"]:
                    return "27.0\n"
                if args == ["--show-sdk-build-version"]:
                    return "24A100\n"
                raise AssertionError(args)
            with patch.object(ios_prepare.subprocess, "check_output", side_effect=fake_xcrun_27):
                meta = ios_prepare.check_diagnostic_xcode(0x000f0000, environ={})
                self.assertEqual(meta["xcodeVersion"], "27.0")
                self.assertEqual(meta["sdkBuild"], "24A100")

    def test_host_only_cmake_ios_baseline_guard_real_execution(self):
        """HOST-ONLY: Execute real cmake -P against shells/ios/ios_baseline.cmake (used by CMakeLists.txt & arena.cmake)."""
        cmake = shutil.which("cmake")
        if not cmake:
            self.skipTest("cmake not available on host PATH")
        script = Path(__file__).resolve().with_name("ios_baseline.cmake").as_posix()

        valid = dict(
            CMAKE_SYSTEM_NAME="iOS",
            NOVA_BACKEND="Metal",
            CMAKE_OSX_ARCHITECTURES="arm64",
            CMAKE_OSX_SYSROOT="iphoneos",
            CMAKE_OSX_DEPLOYMENT_TARGET="15.0",
            NOVA_IOS_MIN_VERSION="0x000f0000",
            NOVA_MSL_VERSION="0x00020400",
            CMAKE_GENERATOR="Xcode",
            XCODE_VERSION="27.0",
            NOVA_XCODE_VERSION="27.0",
        )
        cases = [
            ("normal_15_0", {}, ""),
            ("boundary_15_0_1", {"CMAKE_OSX_DEPLOYMENT_TARGET": "15.0.1", "NOVA_IOS_MIN_VERSION": "0x000f0001"}, ""),
            ("boundary_16_4", {"CMAKE_OSX_DEPLOYMENT_TARGET": "16.4", "NOVA_IOS_MIN_VERSION": "0x00100400"}, ""),
            ("fail_ios_13", {"CMAKE_OSX_DEPLOYMENT_TARGET": "13.0", "NOVA_IOS_MIN_VERSION": "0x000d0000"}, "below 15.0"),
            ("fail_ios_14", {"CMAKE_OSX_DEPLOYMENT_TARGET": "14.5", "NOVA_IOS_MIN_VERSION": "0x000e0500"}, "below 15.0"),
            ("fail_xcode_26_gen", {"XCODE_VERSION": "26.4"}, "Xcode 27.0"),
            ("fail_xcode_26_arg", {"NOVA_XCODE_VERSION": "26.9"}, "Xcode 27.0"),
            ("fail_sim_sysroot", {"CMAKE_OSX_SYSROOT": "iphonesimulator"}, "device sysroot"),
            ("fail_empty_sysroot", {"CMAKE_OSX_SYSROOT": ""}, "device sysroot"),
            ("fail_x86_64_arch", {"CMAKE_OSX_ARCHITECTURES": "x86_64"}, "arm64"),
            ("fail_min_mismatch", {"CMAKE_OSX_DEPLOYMENT_TARGET": "16.0", "NOVA_IOS_MIN_VERSION": "0x000f0000"}, "disagrees"),
            ("fail_msl_2_3", {"NOVA_MSL_VERSION": "0x00020300"}, "MSL 2.4"),
            ("fail_msl_patch", {"NOVA_MSL_VERSION": "0x00020401"}, "MSL 2.4"),
            ("recovery_15_0", {}, ""),
        ]
        # Run all 14 cases inside one real cmake -P batch invocation for fast deterministic host timing.
        lines = [f'include("{script}")']
        for label, override, expected_err in cases:
            cfg = valid | override
            for k, v in cfg.items():
                lines.append(f'set({k} "{v}")')
            lines.append("nova_check_ios_baseline(_err)")
            if expected_err:
                lines.append(f'if("${{_err}}" STREQUAL "" OR NOT "${{_err}}" MATCHES "{expected_err}")')
                lines.append(f'  message(FATAL_ERROR "Case {label} expected /{expected_err}/, got: ${{_err}}")')
                lines.append("endif()")
            else:
                lines.append('if(NOT "${_err}" STREQUAL "")')
                lines.append(f'  message(FATAL_ERROR "Case {label} failed unexpectedly: ${{_err}}")')
                lines.append("endif()")
        harness = self.root / "run_ios_baseline_matrix.cmake"
        harness.write_text("\n".join(lines) + "\n", encoding="utf-8")
        batch = subprocess.run(
            [cmake, "-P", str(harness)], capture_output=True, text=True, check=False, shell=False, timeout=60,
        )
        self.assertEqual(batch.returncode, 0, batch.stderr + batch.stdout)

        # Also verify nova_validate_ios_baseline() exits non-zero with FATAL_ERROR on iOS 14.0.
        fatal = subprocess.run(
            [cmake, "-DNOVA_RUN_IOS_BASELINE_CHECK=ON",
             *(f"-D{k}={v}" for k, v in (valid | {"CMAKE_OSX_DEPLOYMENT_TARGET": "14.0", "NOVA_IOS_MIN_VERSION": "0x000e0000"}).items()),
             "-P", script],
            capture_output=True, text=True, check=False, shell=False, timeout=60,
        )
        self.assertNotEqual(fatal.returncode, 0)
        self.assertIn("below 15.0", fatal.stderr)

    def test_host_only_ios_display_haptics_zero_stl_adr0012(self):
        """HOST-ONLY: Enforce strict ADR-0012 zero-STL boundary in ios_display_haptics.hpp and ios_host.hpp."""
        ios_dir = Path(__file__).resolve().parent
        forbidden_headers = (
            "vector", "string", "string_view", "map", "unordered_map", "set", "unordered_set",
            "list", "deque", "queue", "stack", "array", "functional", "algorithm", "memory",
            "mutex", "shared_mutex", "thread", "future", "condition_variable", "iostream",
            "sstream", "fstream", "optional", "variant", "any", "tuple", "regex", "chrono",
        )
        forbidden_tokens = (
            "std::vector", "std::string", "std::function", "std::unique_ptr",
            "std::shared_ptr", "std::map", "std::unordered_map", "std::optional",
            "std::variant", "std::mutex", "std::thread", "std::cout", "std::cerr",
        )
        include_re = re.compile(r'^\s*#\s*include\s*<([^>]+)>', re.MULTILINE)
        for name in ("ios_display_haptics.hpp", "ios_host.hpp"):
            src = (ios_dir / name).read_text(encoding="utf-8")
            includes = set(include_re.findall(src))
            for bad_hdr in forbidden_headers:
                self.assertNotIn(bad_hdr, includes, f"ADR-0012 violation: <{bad_hdr}> included in {name}")
            for bad_tok in forbidden_tokens:
                self.assertNotIn(bad_tok, src, f"ADR-0012 violation: {bad_tok} found in {name}")

    def test_host_only_ios_host_objc_wiring_and_frameworks(self):
        """HOST-ONLY: Verify Objective-C++ wiring in ios_host.mm, ios_host.hpp, and CMakeLists.txt."""
        ios_dir = Path(__file__).resolve().parent
        host_hpp = (ios_dir / "ios_host.hpp").read_text(encoding="utf-8")
        host_mm = (ios_dir / "ios_host.mm").read_text(encoding="utf-8")
        cmake_txt = (ios_dir / "CMakeLists.txt").read_text(encoding="utf-8")

        for symbol in (
            "WillResignActive", "DidBecomeActive", "AudioSessionInterrupted", "AudioSessionResumed",
            "ControllerConnected", "ControllerDisconnected",
            "RequestHapticsPulse", "CancelAllHaptics", "IsHapticsMuted",
            "DisplayMetricsGeneration", "ActiveRefreshRateHz", "QueryDisplayHapticsDiagnostics",
        ):
            self.assertIn(symbol, host_hpp, f"Missing {symbol} in ios_host.hpp")

        for marker in (
            '#include "ios_display_haptics.hpp"',
            "#import <AVFoundation/AVFoundation.h>",
            "#import <CoreHaptics/CoreHaptics.h>",
            "#import <GameController/GameController.h>",
            "#import <Metal/Metal.h>",
            "NovaCoreHapticsDriver",
            "GCHapticsLocalityLeftHandle",
            "GCHapticsLocalityRightHandle",
            "CHHapticEventTypeHapticContinuous",
            "IosCoreHapticsSink",
            "IosDisplayHapticsBridge",
            "StageIosDisplayMetrics",
            "RollbackDisplayMetrics",
            "CommitDisplayMetrics",
            "ScaleSafeAreaToDrawablePixels",
            "CAFrameRateRangeMake",
            "maximumFramesPerSecond",
            "AVAudioSessionInterruptionNotification",
            "GCControllerDidConnectNotification",
            "GCControllerDidDisconnectNotification",
            "NSProcessInfoPowerStateDidChangeNotification",
            "OnWillResignActive",
            "OnDidBecomeActive",
            "OnDidEnterBackground",
            "OnWillEnterForeground",
            "OnAudioSessionInterrupted",
            "OnControllerDisconnected",
            "m_displayHaptics.Shutdown()",
            "m_displayHaptics.TickHaptics(dt)",
            "CoreText m_glyph;",
            "MetalDevice",
        ):
            self.assertIn(marker, host_mm, f"Missing Objective-C++ wiring marker {marker!r} in ios_host.mm")

        # Verify balanced Objective-C @interface/@implementation vs @end blocks and no ObjC exceptions (-fno-exceptions).
        starts = len(re.findall(r"^\s*@(?:interface|implementation)\b", host_mm, re.MULTILINE))
        ends = len(re.findall(r"^\s*@end\b", host_mm, re.MULTILINE))
        self.assertGreaterEqual(starts, 10)
        self.assertEqual(starts, ends, f"Unbalanced ObjC blocks in ios_host.mm: {starts} starts vs {ends} @end")
        self.assertNotIn("@try", host_mm)
        self.assertNotIn("@catch", host_mm)
        self.assertNotIn("@throw", host_mm)

        for fw in (
            "nova_platform_core",
            '"-framework CoreHaptics"',
            '"-framework GameController"',
            '"-framework AVFoundation"',
            '"-framework Metal"',
            '"-framework CoreText"',
        ):
            self.assertIn(fw, cmake_txt, f"Missing {fw} in shells/ios/CMakeLists.txt")

    def test_host_only_ios_display_haptics_cpp_contract(self):
        """HOST-ONLY (Windows/Linux/macOS): Build & run real C++20 zero-STL host contract tests for
        shells/ios/ios_display_haptics.hpp against engine/platform/core/{display_metrics,haptics}.cpp.
        Note: Real Mac/Xcode 27/iPhone Metal & CHHapticEngine hardware remains MAC-HANDOFF-REQUIRED.
        """
        cmake = shutil.which("cmake")
        if not cmake:
            self.skipTest("cmake not available on host PATH")

        ios_dir = Path(__file__).resolve().parent
        repo_root = ios_dir.parent.parent
        override_root = os.environ.get("NOVA_IOS_TEST_BUILD_DIR", "").strip()
        if override_root:
            work_root = Path(override_root) / "ios_display_haptics_contract"
            work_root.mkdir(parents=True, exist_ok=True)
        else:
            work_root = self.root / "ios_display_haptics_contract"
            work_root.mkdir(parents=True, exist_ok=True)

        src_dir = work_root / "src"
        build_dir = work_root / "build"
        src_dir.mkdir(parents=True, exist_ok=True)

        test_cpp = r'''// Windows-portable C++20 zero-STL host contract tests for shells/ios/ios_display_haptics.hpp.
// HOST CONTRACT ONLY: Mac / Xcode 27 / physical iPhone Metal & CHHapticEngine remain MAC-HANDOFF-REQUIRED.

#include "ios_display_haptics.hpp"
#include "ios_host.hpp"

#include <foundation.hpp>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace {

using namespace nova;
using namespace nova::pal;
using namespace nova::ios_host;

int gChecks = 0;
int gFailures = 0;

void Check(bool cond, const char* expr, int line) noexcept {
    ++gChecks;
    if (!cond) {
        ++gFailures;
        fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    }
}

#define CHECK(expr) Check(static_cast<bool>(expr), #expr, __LINE__)

bool ApproxEq(float a, float b, float eps = 1e-4f) noexcept {
    return fabsf(a - b) <= eps;
}

struct FakeCoreHapticsBackend {
    uint32_t dispatchCalls = 0u;
    uint32_t stopAllCalls = 0u;
    IosHapticsSinkStatus nextStatus = IosHapticsSinkStatus::Ok;
    IosDualMotorCommand lastCommand{};
    FixedArray<IosDualMotorCommand, kMaxGamepadSlots> slotCommands{};
};

IosHapticsSinkStatus FakeDispatch(void* ctx, const IosDualMotorCommand& cmd) noexcept {
    auto* state = static_cast<FakeCoreHapticsBackend*>(ctx);
    ++state->dispatchCalls;
    state->lastCommand = cmd;
    if (cmd.slotIndex < kMaxGamepadSlots) {
        state->slotCommands[cmd.slotIndex] = cmd;
    }
    return state->nextStatus;
}

void FakeStopAll(void* ctx) noexcept {
    auto* state = static_cast<FakeCoreHapticsBackend*>(ctx);
    ++state->stopAllCalls;
    for (uint32_t i = 0u; i < kMaxGamepadSlots; ++i) {
        state->slotCommands[i] = {};
    }
}

void TestDisplayMetricsSafeAreaProMotionCommitRollback() noexcept {
    IosDisplayHapticsBridge bridge{};
    CHECK(!bridge.HasCommittedDisplayMetrics());
    CHECK(bridge.MetricsGeneration() == 0u);
    CHECK(ApproxEq(bridge.ActiveDpiScale(), 1.0f));
    CHECK(bridge.ActiveRefreshRateHz() == 60u);

    // Pre-commit safe-area / ProMotion updates fail closed.
    const auto preSafe = bridge.StageSafeAreaUpdate({59.0f, 34.0f, 0.0f, 0.0f});
    CHECK(!preSafe && preSafe.GetError().code == ErrorCode::InvalidState);
    const auto prePro = bridge.StageProMotionUpdate({});
    CHECK(!prePro && prePro.GetError().code == ErrorCode::InvalidState);

    // Orientation mapping check.
    CHECK(MapUiKitInterfaceOrientation(kUiKitOrientationUnknown) == DisplayOrientation::Unknown);
    CHECK(MapUiKitInterfaceOrientation(kUiKitOrientationPortrait) == DisplayOrientation::Portrait);
    CHECK(MapUiKitInterfaceOrientation(kUiKitOrientationPortraitUpsideDown) == DisplayOrientation::PortraitUpsideDown);
    CHECK(MapUiKitInterfaceOrientation(kUiKitOrientationLandscapeRight) == DisplayOrientation::LandscapeRight);
    CHECK(MapUiKitInterfaceOrientation(kUiKitOrientationLandscapeLeft) == DisplayOrientation::LandscapeLeft);
    CHECK(MapUiKitInterfaceOrientation(99u) == DisplayOrientation::Unknown);

    // 1. iPhone 15 Pro portrait (393x852 pts @ 3x nativeScale, Dynamic Island top=59, Home Indicator bottom=34, ProMotion 120Hz).
    const auto pro120 = BuildIosProMotionMetrics(120u, false);
    CHECK(pro120 && pro120.Value().isProMotion && pro120.Value().EffectivePreferredHz() == 120u);
    CHECK(pro120.Value().EffectivePreferredMinHz() == 30u && pro120.Value().EffectivePreferredMaxHz() == 120u);

    const DisplaySafeAreaInsets dynamicIslandPortrait{59.0f, 34.0f, 0.0f, 0.0f};
    const auto s1 = bridge.StageIosDisplayMetrics(
        393.0, 852.0, 3.0f, dynamicIslandPortrait, pro120.Value(), 1u, DisplayOrientation::Portrait);
    CHECK(s1 && s1.Value() == 1u);
    CHECK(bridge.HasStagedDisplayMetrics() && bridge.StagedDisplayMetricsCount() == 1u);
    CHECK(!bridge.HasCommittedDisplayMetrics() && bridge.MetricsGeneration() == 0u);
    CHECK(bridge.PendingProMotion() != nullptr && bridge.PendingProMotion()->maximumFramesPerSecond == 120u);

    const auto c1 = bridge.CommitDisplayMetrics();
    CHECK(c1);
    CHECK(c1.Value().metricsGeneration == 1u);
    CHECK(c1.Value().logicalWidth == 393u && c1.Value().logicalHeight == 852u);
    CHECK(c1.Value().physicalWidth == 1179u && c1.Value().physicalHeight == 2556u);
    CHECK(ApproxEq(c1.Value().dpiScale, 3.0f));
    CHECK(c1.Value().safeArea == dynamicIslandPortrait);
    CHECK(c1.Value().orientation == DisplayOrientation::Portrait);
    CHECK(bridge.ActiveProMotion().isProMotion && bridge.ActiveRefreshRateHz() == 120u);

    const DisplaySafeAreaInsets scaledPixels = ScaleSafeAreaToDrawablePixels(c1.Value());
    CHECK(ApproxEq(scaledPixels.top, 177.0f) && ApproxEq(scaledPixels.bottom, 102.0f));
    CHECK(ApproxEq(scaledPixels.left, 0.0f) && ApproxEq(scaledPixels.right, 0.0f));

    // 2. Rapid portrait -> landscape rotation transitions coalesced into one atomic commit.
    const DisplaySafeAreaInsets dynamicIslandLandscape{0.0f, 21.0f, 59.0f, 59.0f};
    const auto proLowPower = BuildIosProMotionMetrics(120u, true);
    CHECK(proLowPower && proLowPower.Value().isProMotion && proLowPower.Value().lowPowerMode);
    CHECK(proLowPower.Value().EffectivePreferredMaxHz() == 60u);
    CHECK(proLowPower.Value().EffectivePreferredHz() == 60u);

    CHECK(bridge.StageIosDisplayMetrics(600.0, 600.0, 3.0f, {20.0f, 20.0f, 20.0f, 20.0f}, pro120.Value(), 1u));
    CHECK(bridge.StageIosDisplayMetrics(852.0, 393.0, 3.0f, dynamicIslandLandscape, proLowPower.Value(), 1u,
                                        DisplayOrientation::LandscapeRight));
    CHECK(bridge.StagedDisplayMetricsCount() == 2u);
    CHECK(bridge.MetricsGeneration() == 1u); // Unchanged until commit.

    const auto c2 = bridge.CommitDisplayMetrics();
    CHECK(c2 && c2.Value().metricsGeneration == 2u);
    CHECK(c2.Value().logicalWidth == 852u && c2.Value().logicalHeight == 393u);
    CHECK(c2.Value().physicalWidth == 2556u && c2.Value().physicalHeight == 1179u);
    CHECK(c2.Value().safeArea == dynamicIslandLandscape);
    CHECK(c2.Value().orientation == DisplayOrientation::LandscapeRight);
    CHECK(bridge.DisplayStats().coalescedCount == 1u);
    CHECK(bridge.ActiveProMotion().lowPowerMode && bridge.ActiveRefreshRateHz() == 60u);

    // 3. Explicit rollback preserves committed landscape metrics & ProMotion state.
    const auto pro60 = BuildIosProMotionMetrics(60u, false);
    CHECK(pro60 && !pro60.Value().isProMotion && pro60.Value().EffectivePreferredHz() == 60u);
    CHECK(bridge.StageIosDisplayMetrics(1024.0, 1366.0, 2.0f, {24.0f, 20.0f, 0.0f, 0.0f}, pro60.Value(), 2u));
    CHECK(bridge.HasStagedDisplayMetrics());
    CHECK(bridge.RollbackDisplayMetrics());
    CHECK(!bridge.HasStagedDisplayMetrics());
    CHECK(!bridge.RollbackDisplayMetrics()); // Idempotent.
    CHECK(bridge.MetricsGeneration() == 2u);
    CHECK(bridge.CommittedDisplayMetrics().logicalWidth == 852u);
    CHECK(bridge.ActiveProMotion().maximumFramesPerSecond == 120u);
    CHECK(bridge.DisplayStats().rollbackCount == 1u);

    // 4. Atomic ApplyAndCommitDisplayMetrics: failure rolls back, success commits monotonically.
    const auto ipadSnap = BuildIosDisplayMetricsFromPixels(2048u, 2732u, 2.0f, {24.0f, 20.0f, 0.0f, 0.0f}, 2u,
                                                           DisplayOrientation::Portrait);
    CHECK(ipadSnap && ipadSnap.Value().logicalWidth == 1024u && ipadSnap.Value().logicalHeight == 1366u);
    const auto failedApply = bridge.ApplyAndCommitDisplayMetrics(
        ipadSnap.Value(), pro120.Value(), [](const DisplayMetricsSnapshot&) noexcept -> Result<void> {
            return Error{ErrorCode::SurfaceLost, "Test", "Metal swapchain reconfigure deferred"};
        });
    CHECK(!failedApply && failedApply.GetError().code == ErrorCode::SurfaceLost);
    CHECK(bridge.MetricsGeneration() == 2u);
    CHECK(bridge.CommittedDisplayMetrics().logicalWidth == 852u);
    CHECK(!bridge.HasStagedDisplayMetrics());

    const auto okApply = bridge.ApplyAndCommitDisplayMetrics(
        ipadSnap.Value(), pro120.Value(), [&](const DisplayMetricsSnapshot& pending) noexcept -> Result<void> {
            if (bridge.MetricsGeneration() != 2u || pending.physicalWidth != 2048u) {
                return Error{ErrorCode::InvalidState, "Test", "unexpected premature commit"};
            }
            return {};
        });
    CHECK(okApply && okApply.Value().metricsGeneration == 3u);
    CHECK(bridge.CommittedDisplayMetrics().physicalWidth == 2048u);
    CHECK(bridge.ActiveRefreshRateHz() == 120u);

    // 5. FIFO CommitNextDisplayMetrics + StageSafeAreaUpdate + StageProMotionUpdate.
    CHECK(bridge.StageSafeAreaUpdate({28.0f, 24.0f, 8.0f, 8.0f}));
    CHECK(bridge.StageProMotionUpdate(pro60.Value()));
    CHECK(bridge.StagedDisplayMetricsCount() == 2u);
    const auto fifo1 = bridge.CommitNextDisplayMetrics();
    CHECK(fifo1 && fifo1.Value().metricsGeneration == 4u && ApproxEq(bridge.ActiveSafeArea().top, 28.0f));
    CHECK(bridge.ActiveProMotion().maximumFramesPerSecond == 120u);
    const auto fifo2 = bridge.CommitNextDisplayMetrics();
    CHECK(fifo2 && fifo2.Value().metricsGeneration == 5u && bridge.ActiveProMotion().maximumFramesPerSecond == 60u);
}

void TestDisplayMetricsFailClosedInvalidInputs() noexcept {
    IosDisplayHapticsBridge bridge{};
    const auto pro120 = BuildIosProMotionMetrics(120u, false);
    CHECK(pro120);
    CHECK(bridge.StageIosDisplayMetrics(393.0, 852.0, 3.0f, {59.0f, 34.0f, 0.0f, 0.0f}, pro120.Value(), 1u,
                                        DisplayOrientation::Portrait));
    CHECK(bridge.CommitDisplayMetrics());
    const DisplayMetricsSnapshot preserved = bridge.CommittedDisplayMetrics();
    const IosProMotionMetrics preservedPro = bridge.ActiveProMotion();
    const uint64_t preservedGen = bridge.MetricsGeneration();

    // Bad scales / bounds.
    const float badScales[] = {0.0f, -1.0f, -3.0f, NAN, INFINITY, -INFINITY};
    for (float s : badScales) {
        const auto r = bridge.StageIosDisplayMetrics(393.0, 852.0, s, {0, 0, 0, 0}, pro120.Value());
        CHECK(!r && r.GetError().code == ErrorCode::InvalidArgument);
    }
    CHECK(!bridge.StageIosDisplayMetrics(0.0, 852.0, 3.0f, {}, pro120.Value()));
    CHECK(!bridge.StageIosDisplayMetrics(393.0, -10.0, 3.0f, {}, pro120.Value()));
    CHECK(!bridge.StageIosDisplayMetrics(NAN, 852.0, 3.0f, {}, pro120.Value()));
    CHECK(!bridge.StageIosDisplayMetrics(393.0, INFINITY, 3.0f, {}, pro120.Value()));

    // Bad safe-area insets: NaN, +/-Inf, negative, out-of-bounds (logical 393x852).
    const DisplaySafeAreaInsets badInsets[] = {
        {-1.0f, 0.0f, 0.0f, 0.0f},
        {0.0f, -0.5f, 0.0f, 0.0f},
        {0.0f, 0.0f, -2.0f, 0.0f},
        {0.0f, 0.0f, 0.0f, -3.0f},
        {NAN, 0.0f, 0.0f, 0.0f},
        {0.0f, INFINITY, 0.0f, 0.0f},
        {0.0f, 0.0f, -INFINITY, 0.0f},
        {426.0f, 426.0f, 0.0f, 0.0f},  // top + bottom == 852 (zero usable height)
        {500.0f, 400.0f, 0.0f, 0.0f},  // top + bottom > 852
        {0.0f, 0.0f, 200.0f, 193.0f},  // left + right == 393 (zero usable width)
        {0.0f, 0.0f, 250.0f, 200.0f},  // left + right > 393
    };
    for (const DisplaySafeAreaInsets& bad : badInsets) {
        const auto direct = bridge.StageIosDisplayMetrics(393.0, 852.0, 3.0f, bad, pro120.Value());
        CHECK(!direct && direct.GetError().code == ErrorCode::InvalidArgument);
        const auto safeOnly = bridge.StageSafeAreaUpdate(bad);
        CHECK(!safeOnly && safeOnly.GetError().code == ErrorCode::InvalidArgument);
    }

    // Bad ProMotion metrics.
    CHECK(!BuildIosProMotionMetrics(0u, false));
    CHECK(!BuildIosProMotionMetrics(241u, false));
    CHECK(!BuildIosProMotionMetrics(120u, false, 80u, 60u, 70u));   // min > max
    CHECK(!BuildIosProMotionMetrics(60u, false, 30u, 120u, 60u));   // max > screen max
    CHECK(!BuildIosProMotionMetrics(120u, false, 30u, 120u, 20u));  // preferred < min
    CHECK(!BuildIosProMotionMetrics(120u, false, 30u, 120u, 125u)); // preferred > max
    IosProMotionMetrics badPro{};
    badPro.maximumFramesPerSecond = 0u;
    CHECK(!bridge.StageProMotionUpdate(badPro));

    // Committed state must remain 100% untouched.
    CHECK(!bridge.HasStagedDisplayMetrics());
    CHECK(bridge.MetricsGeneration() == preservedGen);
    CHECK(bridge.CommittedDisplayMetrics() == preserved);
    CHECK(bridge.ActiveProMotion() == preservedPro);

    // Queue capacity saturation (> 8 staged items fails closed without corrupting queue).
    for (size_t i = 0u; i < kMaxStagedDisplayMetrics; ++i) {
        CHECK(bridge.StageSafeAreaUpdate({static_cast<float>(i), 34.0f, 0.0f, 0.0f}));
    }
    const auto overflow = bridge.StageSafeAreaUpdate({10.0f, 34.0f, 0.0f, 0.0f});
    CHECK(!overflow && overflow.GetError().code == ErrorCode::OutOfCapacity);
    CHECK(bridge.StagedDisplayMetricsCount() == kMaxStagedDisplayMetrics);
    CHECK(bridge.RollbackDisplayMetrics());
    CHECK(bridge.CommittedDisplayMetrics() == preserved);
}

void TestHapticsClampingAndCoreHapticsSinkContract() noexcept {
    // Direct intensity & duration clamping helpers.
    CHECK(ApproxEq(ClampIosHapticsIntensity(-2.0f), 0.0f));
    CHECK(ApproxEq(ClampIosHapticsIntensity(NAN), 0.0f));
    CHECK(ApproxEq(ClampIosHapticsIntensity(INFINITY), 0.0f));
    CHECK(ApproxEq(ClampIosHapticsIntensity(-INFINITY), 0.0f));
    CHECK(ApproxEq(ClampIosHapticsIntensity(0.0f), 0.0f));
    CHECK(ApproxEq(ClampIosHapticsIntensity(0.5f), 0.5f));
    CHECK(ApproxEq(ClampIosHapticsIntensity(1.0f), 1.0f));
    CHECK(ApproxEq(ClampIosHapticsIntensity(4.5f), 1.0f));
    CHECK(ClampIosHapticsDurationMs(0u) == 0u);
    CHECK(ClampIosHapticsDurationMs(250u) == 250u);
    CHECK(ClampIosHapticsDurationMs(5000u) == 5000u);
    CHECK(ClampIosHapticsDurationMs(15000u) == 5000u);

    FakeCoreHapticsBackend backend{};
    IosCoreHapticsSink sink{};
    sink.SetBackend(&FakeDispatch, &FakeStopAll, &backend, IosHapticsBackendKind::GameControllerDualMotor);
    CHECK(sink.IsAvailable());
    CHECK(sink.BackendKind() == IosHapticsBackendKind::GameControllerDualMotor);

    // Direct out-of-range slot rejection on sink (pad index >= 4).
    sink.ApplyMotorState(kMaxGamepadSlots, 1u, {0.5f, 0.5f});
    CHECK(sink.RejectedSlotCount() == 1u && backend.dispatchCalls == 0u);

    IosDisplayHapticsBridge bridge(&sink);
    const auto g0 = bridge.OnControllerConnected(0u, 0xCA01u, true);
    const auto g3 = bridge.OnControllerConnected(3u, 0xCA04u, false); // unsupported haptics
    CHECK(g0 && g0.Value() == 1u);
    CHECK(g3 && g3.Value() == 1u);
    CHECK(!bridge.OnControllerConnected(4u, 0xCA05u, true)); // pad index >= 4 rejected

    // Fail-closed invalid pulse requests produce zero sink calls.
    CHECK(!bridge.RequestPulse({0u, -0.1f, 0.5f, 200u, g0.Value()}));
    CHECK(!bridge.RequestPulse({0u, NAN, 0.5f, 200u, g0.Value()}));
    CHECK(!bridge.RequestPulse({0u, 0.5f, INFINITY, 200u, g0.Value()}));
    CHECK(!bridge.RequestPulse({4u, 0.5f, 0.5f, 200u, 0u})); // pad index >= 4
    CHECK(!bridge.RequestPulse({1u, 0.5f, 0.5f, 200u, 0u})); // disconnected
    const auto stale = bridge.RequestPulse({0u, 0.5f, 0.5f, 200u, g0.Value() + 1u});
    CHECK(!stale && stale.GetError().code == ErrorCode::StaleLease);
    const auto unsup = bridge.RequestPulse({3u, 0.5f, 0.5f, 200u, g3.Value()});
    CHECK(!unsup && unsup.GetError().code == ErrorCode::UnsupportedPlatform);
    CHECK(backend.dispatchCalls == 0u);

    // Clamping: motors > 1.0f clamp to 1.0f, duration > 5000ms clamps to 5000ms.
    CHECK(bridge.RequestPulse({0u, 2.5f, 1.8f, 20000u, g0.Value()}));
    const GamepadSlotState* slot0 = bridge.Haptics().Slot(0u);
    CHECK(slot0 != nullptr && slot0->IsRumbleActive());
    CHECK(ApproxEq(slot0->activeMotors.lowFreqMotor, 1.0f));
    CHECK(ApproxEq(slot0->activeMotors.highFreqMotor, 1.0f));
    CHECK(slot0->activeDurationMs == 5000u);
    CHECK(bridge.Haptics().Metrics().pulsesClamped == 1u);
    CHECK(backend.dispatchCalls == 1u);
    CHECK(!backend.lastCommand.stopMotors && backend.lastCommand.IsActive());
    CHECK(ApproxEq(backend.lastCommand.lowFreqIntensity, 1.0f));
    CHECK(ApproxEq(backend.lastCommand.highFreqIntensity, 1.0f));
    CHECK(ApproxEq(backend.lastCommand.highFreqSharpness, 1.0f));
    CHECK(backend.lastCommand.durationMs == 5000u);

    // Deterministic unscaled-dt expiry zeroes hardware motors at 5.0s.
    CHECK(!bridge.TickHaptics(-0.1));
    CHECK(!bridge.TickHaptics(NAN));
    CHECK(bridge.TickHaptics(2.5));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 1u && backend.dispatchCalls == 1u);
    CHECK(bridge.TickHaptics(2.5));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 0u);
    CHECK(bridge.Haptics().Metrics().pulsesExpired == 1u);
    CHECK(backend.dispatchCalls == 2u);
    CHECK(backend.lastCommand.stopMotors && !backend.lastCommand.IsActive());
    CHECK(ApproxEq(backend.lastCommand.lowFreqIntensity, 0.0f));
    CHECK(ApproxEq(backend.lastCommand.highFreqIntensity, 0.0f));
    CHECK(backend.lastCommand.durationMs == 0u);

    // Backend disconnect status reconciled cleanly.
    backend.nextStatus = IosHapticsSinkStatus::ControllerDisconnected;
    CHECK(bridge.RequestPulse({0u, 0.4f, 0.6f, 600u, g0.Value()}));
    CHECK(sink.DisconnectErrorCount() == 1u);
    bridge.ReconcileSinkSignals(sink);
    CHECK(bridge.Haptics().Slot(0u) != nullptr && !bridge.Haptics().Slot(0u)->connected);
    CHECK(bridge.Haptics().ActiveRumbleCount() == 0u);
    CHECK(bridge.Haptics().Metrics().pulsesCanceledByDisconnect == 1u);

    // Backend audio interruption / engine-not-running status reconciled cleanly.
    backend.nextStatus = IosHapticsSinkStatus::Ok;
    const auto g1 = bridge.OnControllerConnected(1u, 0xCA02u, true);
    CHECK(g1);
    backend.nextStatus = IosHapticsSinkStatus::AudioSessionInterrupted;
    CHECK(bridge.RequestPulse({1u, 0.5f, 0.5f, 500u, g1.Value()}));
    CHECK(sink.InterruptionErrorCount() == 1u);
    bridge.ReconcileSinkSignals(sink);
    CHECK(bridge.Haptics().ActiveRumbleCount() == 0u);

    sink.Shutdown();
    CHECK(!sink.IsAvailable() && backend.stopAllCalls == 1u);
}

void TestMandatoryAutoMuteLifecycleAndShutdown() noexcept {
    FakeCoreHapticsBackend backend{};
    IosCoreHapticsSink sink{};
    sink.SetBackend(&FakeDispatch, &FakeStopAll, &backend, IosHapticsBackendKind::GameControllerDualMotor);
    IosDisplayHapticsBridge bridge(&sink);

    const auto g0 = bridge.OnControllerConnected(0u, 0x101u, true);
    const auto g1 = bridge.OnControllerConnected(1u, 0x202u, true);
    CHECK(g0 && g1);

    // 1. OnWillResignActive auto-mutes all active slots and writes zero-motor commands.
    CHECK(bridge.RequestPulse({0u, 0.8f, 0.3f, 1000u, g0.Value()}));
    CHECK(bridge.RequestPulse({1u, 0.2f, 0.9f, 1000u, g1.Value()}));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 2u);

    bridge.OnWillResignActive();
    CHECK(bridge.IsHapticsMuted() && bridge.IsResignedActive());
    CHECK(bridge.HasHapticsMuteReason(HapticsMuteReason::FocusLost));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 0u);
    CHECK(backend.slotCommands[0u].stopMotors && backend.slotCommands[1u].stopMotors);
    CHECK(bridge.Haptics().Metrics().pulsesCanceledByMute == 2u);
    CHECK(!bridge.RequestPulse({0u, 0.5f, 0.5f, 200u, g0.Value()})); // rejected while muted

    // 2. Overlapping OnDidEnterBackground: OnWillEnterForeground MUST keep muted while still resignedActive.
    bridge.OnDidEnterBackground();
    CHECK(bridge.IsInBackground() && bridge.HasHapticsMuteReason(HapticsMuteReason::Background));
    bridge.OnWillEnterForeground();
    CHECK(!bridge.IsInBackground() && bridge.IsResignedActive() && bridge.IsHapticsMuted());
    CHECK(!bridge.RequestPulse({0u, 0.5f, 0.5f, 200u, g0.Value()}));
    bridge.OnDidBecomeActive();
    CHECK(!bridge.IsHapticsMuted() && !bridge.IsResignedActive());

    // Standalone OnDidEnterBackground auto-mutes active rumble.
    CHECK(bridge.RequestPulse({0u, 0.7f, 0.7f, 1000u, g0.Value()}));
    bridge.OnDidEnterBackground();
    CHECK(bridge.IsHapticsMuted() && bridge.HasHapticsMuteReason(HapticsMuteReason::Background));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 0u && backend.slotCommands[0u].stopMotors);
    bridge.OnWillEnterForeground();
    CHECK(!bridge.IsHapticsMuted());

    // 3. OnAudioSessionInterrupted auto-mutes active rumble and survives unrelated OnPaused(false).
    CHECK(bridge.RequestPulse({0u, 0.6f, 0.5f, 1000u, g0.Value()}));
    bridge.OnAudioSessionInterrupted(true);
    CHECK(bridge.IsHapticsMuted() && bridge.IsAudioSessionInterrupted());
    CHECK(bridge.HasHapticsMuteReason(HapticsMuteReason::Paused));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 0u && backend.slotCommands[0u].stopMotors);
    bridge.OnPaused(false);
    CHECK(bridge.IsHapticsMuted() && bridge.IsAudioSessionInterrupted()); // still muted!
    CHECK(!bridge.RequestPulse({0u, 0.5f, 0.5f, 200u, g0.Value()}));
    bridge.OnAudioSessionInterruptionEnded();
    CHECK(!bridge.IsHapticsMuted() && !bridge.IsAudioSessionInterrupted());

    // 4. OnControllerDisconnected cancels only the disconnected slot, bumps gen, preserves other slot.
    CHECK(bridge.RequestPulse({0u, 0.5f, 0.5f, 1000u, g0.Value()}));
    CHECK(bridge.RequestPulse({1u, 0.9f, 0.2f, 1000u, g1.Value()}));
    CHECK(bridge.Haptics().ActiveRumbleCount() == 2u);
    const auto disc1 = bridge.OnControllerDisconnected(1u);
    CHECK(disc1 && disc1.Value() > g1.Value());
    CHECK(backend.slotCommands[1u].stopMotors);
    CHECK(bridge.Haptics().ActiveRumbleCount() == 1u); // slot 0 still active
    CHECK(!backend.slotCommands[0u].stopMotors);
    CHECK(bridge.Haptics().Metrics().pulsesCanceledByDisconnect == 1u);

    // 5. Shutdown immediately mutes, zeroes remaining motors, disconnects all slots, and latches fail-closed.
    const uint64_t zerosBeforeShutdown = sink.ZeroWriteCount();
    bridge.Shutdown();
    CHECK(bridge.IsShutDown() && bridge.IsHapticsMuted());
    CHECK(bridge.Haptics().ActiveRumbleCount() == 0u);
    CHECK(bridge.Haptics().ConnectedCount() == 0u);
    CHECK(backend.slotCommands[0u].stopMotors);
    CHECK(sink.ZeroWriteCount() > zerosBeforeShutdown);

    // Late lifecycle resumes / connects / pulses after Shutdown MUST stay muted and fail-closed.
    bridge.OnDidBecomeActive();
    bridge.OnWillEnterForeground();
    bridge.OnAudioSessionInterruptionEnded();
    bridge.OnPaused(false);
    bridge.OnOccluded(false);
    CHECK(bridge.IsHapticsMuted());
    CHECK(!bridge.OnControllerConnected(0u, 0x999u, true));
    CHECK(!bridge.RequestPulse({0u, 0.5f, 0.5f, 100u, 0u}));

    // Diagnostics formatting check.
    const IosDisplayHapticsDiagnostics diag = bridge.SnapshotDiagnostics();
    CHECK(diag.shutDown && diag.hapticsMuted && diag.connectedGamepads == 0u && diag.activeRumbles == 0u);
    CHECK(diag.pulsesCanceledByMute >= 5u && diag.pulsesCanceledByDisconnect == 1u);
    char line[320]{};
    const size_t len = FormatIosDisplayHapticsDiagnostics(line, sizeof(line), diag);
    CHECK(len > 0u);
    CHECK(strstr(line, "hapticsMuted=1") != nullptr);
    CHECK(strstr(line, "muteCancels=") != nullptr);
    CHECK(strstr(line, "disconnectCancels=1") != nullptr);

    sink.Shutdown();
    CHECK(backend.stopAllCalls == 1u);
}

void TestHeapAllocatorZeroLeaks() noexcept {
    HeapAllocator heap;
    {
        auto sink = MakeUnique<IosCoreHapticsSink>(heap.Context());
        auto bridge = MakeUnique<IosDisplayHapticsBridge>(heap.Context(), sink.Get());
        CHECK(sink && bridge);
        const auto pro = BuildIosProMotionMetrics(120u, false);
        CHECK(pro);
        CHECK(bridge->StageIosDisplayMetrics(393.0, 852.0, 3.0f, {59.0f, 34.0f, 0.0f, 0.0f}, pro.Value()));
        CHECK(bridge->CommitDisplayMetrics());
        const auto g0 = bridge->OnControllerConnected(0u, 0xBEEFu, true);
        CHECK(g0);
        CHECK(bridge->RequestPulse({0u, 0.75f, 0.5f, 400u, g0.Value()}));
        bridge->OnWillResignActive();
        bridge->Shutdown();
        sink->Shutdown();
    }
    CHECK(heap.ActiveBytes() == 0u && heap.ActiveCount() == 0u);
}

} // namespace

int main() {
    TestDisplayMetricsSafeAreaProMotionCommitRollback();
    TestDisplayMetricsFailClosedInvalidInputs();
    TestHapticsClampingAndCoreHapticsSinkContract();
    TestMandatoryAutoMuteLifecycleAndShutdown();
    TestHeapAllocatorZeroLeaks();

    printf("IOS_DISPLAY_HAPTICS %s checks=%d failures=%d leaks=0 (WINDOWS HOST CONTRACT ONLY)\n",
           gFailures == 0 ? "PASS" : "FAIL", gChecks, gFailures);
    return gFailures == 0 ? 0 : 1;
}
'''
        (src_dir / "test_ios_display_haptics.cpp").write_text(test_cpp, encoding="utf-8")

        cmake_lists = f'''cmake_minimum_required(VERSION 3.22)
project(NovaIosDisplayHapticsHostContract LANGUAGES CXX)
if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${{CMAKE_CXX_FLAGS}}")
endif()
add_executable(nova_ios_display_haptics_host_test
    "${{(CMAKE_CURRENT_SOURCE_DIR)}}/test_ios_display_haptics.cpp"
    "{(repo_root / "engine/foundation/nova_foundation.cpp").as_posix()}"
    "{(repo_root / "engine/platform/core/display_metrics.cpp").as_posix()}"
    "{(repo_root / "engine/platform/core/haptics.cpp").as_posix()}"
)
target_compile_features(nova_ios_display_haptics_host_test PRIVATE cxx_std_20)
set_target_properties(nova_ios_display_haptics_host_test PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(nova_ios_display_haptics_host_test PRIVATE
    "{ios_dir.as_posix()}"
    "{(repo_root / "engine/foundation").as_posix()}"
    "{(repo_root / "engine/platform/core").as_posix()}"
)
if(MSVC)
    target_compile_options(nova_ios_display_haptics_host_test PRIVATE /W4 /WX /permissive- /utf-8 /GR- /EHs-c-)
else()
    target_compile_options(nova_ios_display_haptics_host_test PRIVATE -Wall -Wextra -Werror -fno-rtti -fno-exceptions)
endif()
'''
        cmake_lists = cmake_lists.replace("${(CMAKE_CURRENT_SOURCE_DIR)}", "${CMAKE_CURRENT_SOURCE_DIR}")
        (src_dir / "CMakeLists.txt").write_text(cmake_lists, encoding="utf-8")

        configure = subprocess.run(
            [cmake, "-S", str(src_dir), "-B", str(build_dir)],
            capture_output=True, text=True, check=False, shell=False, timeout=120,
        )
        self.assertEqual(configure.returncode, 0, configure.stdout + configure.stderr)

        build = subprocess.run(
            [cmake, "--build", str(build_dir), "--config", "Release", "--target", "nova_ios_display_haptics_host_test"],
            capture_output=True, text=True, check=False, shell=False, timeout=180,
        )
        self.assertEqual(build.returncode, 0, build.stdout + build.stderr)

        candidates = [
            build_dir / "Release" / "nova_ios_display_haptics_host_test.exe",
            build_dir / "nova_ios_display_haptics_host_test.exe",
            build_dir / "Release" / "nova_ios_display_haptics_host_test",
            build_dir / "nova_ios_display_haptics_host_test",
        ]
        exe = next((p for p in candidates if p.is_file()), None)
        self.assertIsNotNone(exe, f"Compiled test binary not found under {build_dir}")

        run = subprocess.run([str(exe)], capture_output=True, text=True, check=False, shell=False, timeout=60)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertIn("IOS_DISPLAY_HAPTICS PASS", run.stdout)
        self.assertIn("failures=0 leaks=0", run.stdout)


if __name__ == "__main__":
    unittest.main()
