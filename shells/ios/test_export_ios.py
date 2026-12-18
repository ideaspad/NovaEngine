"""Host-only N03 contract tests. They do not emulate Apple compilation or signing."""
import datetime as dt
import hashlib
import json
from pathlib import Path
import plistlib
import sys
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest.mock import patch
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import export_ios as ios
from nova_builder.templates_engine import render_template_dir


class ArchiveContract(unittest.TestCase):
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

    def test_version_lock(self):
        self.assertEqual(ios.version("15.0"), 0x000f0000)
        self.assertEqual(ios.version("2.4.1"), 0x00020401)
        for value in ("dev", "0.1", "65536.1", "14.256", "14.1.256", "13.0.1.1", "13.00"):
            with self.subTest(value=value), self.assertRaises(ValueError):
                ios.version(value)

    def test_project_args(self):
        cfg = SimpleNamespace(package=self.package, native=self.native, dascript=self.root, rmlui=self.root)
        inventory = dict(minimumOS="15.0", platform=dict(msl="2.4"), tools={"cmake": {"path": "/bin/cmake"}})
        cmd = ios.project_args(cfg, self.cfg, inventory, self.root / "build")
        for option in ("CMAKE_OSX_ARCHITECTURES=arm64", "CMAKE_OSX_SYSROOT=iphoneos", "NOVA_BACKEND=Metal",
                       "NOVA_IOS_MIN_VERSION=0x000f0000", "NOVA_MSL_VERSION=0x00020400", "NOVA_SHIPPING=ON"):
            self.assertIn("-D" + option, cmd)
        self.assertEqual(ios.export_options(self.cfg)["destination"], "export")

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
        for entry in ("Payload/Other.app/Info.plist", "Payload/NovaGame.app/../Info.plist", "/Payload/invalid"):
            with zipfile.ZipFile(ipa, "w") as z:
                z.writestr(entry, b"x")
            with self.subTest(entry=entry), self.assertRaises(ValueError):
                ios.extract_app(ipa, self.root / "check")
        with zipfile.ZipFile(ipa, "w") as z:
            z.writestr("Payload/NovaGame.app/Info.plist", b"test")
        self.assertEqual((ios.extract_app(ipa, self.root / "check") / "Info.plist").read_bytes(), b"test")


if __name__ == "__main__":
    unittest.main()
