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
        batch = subprocess.run([cmake, "-P", str(harness)], capture_output=True, text=True, check=False)
        self.assertEqual(batch.returncode, 0, batch.stderr + batch.stdout)

        # Also verify nova_validate_ios_baseline() exits non-zero with FATAL_ERROR on iOS 14.0.
        fatal = subprocess.run(
            [cmake, "-DNOVA_RUN_IOS_BASELINE_CHECK=ON",
             *(f"-D{k}={v}" for k, v in (valid | {"CMAKE_OSX_DEPLOYMENT_TARGET": "14.0", "NOVA_IOS_MIN_VERSION": "0x000e0000"}).items()),
             "-P", script],
            capture_output=True, text=True, check=False,
        )
        self.assertNotEqual(fatal.returncode, 0)
        self.assertIn("below 15.0", fatal.stderr)


if __name__ == "__main__":
    unittest.main()
