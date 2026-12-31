"""LBSHIP-02 NativeAOT publish and packaging tests, no Apple device or signing required.

Run the optional MSBuild evaluation with a trusted .NET 10 SDK and an unpacked
Microsoft.iOS.Sdk.net10.0_27.0 workload using:
python -B tests/library/platform/ios/test_managed_publish.py --dotnet DOTNET --ios-sdk-props PACK/Sdk/Sdk.props
This checks evaluated project properties/items only. It never restores, publishes or signs.
"""
import argparse
import json
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import xml.etree.ElementTree as ET
import zipfile

ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tools/project_builder"))
from nova_builder import platform_ios as ios

PROJECT = ROOT / "engine/modules/managed/ios/NovaIos.csproj"
BUNDLE = "org.novaengine.test"
BUILD = "c" * 64
FRAMEWORKS = {"UIKit", "CoreGraphics", "Metal", "QuartzCore", "Foundation", "AVFAudio", "AVFoundation"}
SYMBOLS = ("main", *ios.REQUIRED_IOS_SYMBOLS, "NovaGameInput", "NovaGameDraw")


def command(root, development, dotnet=Path("dotnet"), bundle=BUNDLE):
    return ios._managed_publish_command(
        dotnet, root / "managed-app/NovaIos.csproj", root / "native/libnova_ios_host_merged.a",
        root / "managed-assets", root / "managed-publish/nova_ios_host.map", bundle, BUILD, development)


def evaluate(dotnet: Path, props: Path):
    def check(ok, message):
        if not ok:
            raise ValueError(message)

    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp).resolve() / "重定位 SDK"
        project = root / "managed-app/NovaIos.csproj"
        project.parent.mkdir(parents=True)
        shutil.copyfile(PROJECT, project)
        output = {}
        for single, dev in ((True, False), (True, True), (False, False), (False, True)):
            expected = ({f"p/{name}" for name in ios._STARTUP_FILES} if single else
                        {f"{slot}/{name}" for slot in "pq" for name in ios._CONTENT_FILES})
            for name in expected:
                resource = root / "managed-assets" / name
                resource.parent.mkdir(exist_ok=True, parents=True)
                resource.touch()
            publish = command(root, dev, dotnet)
            args = [str(dotnet), "msbuild", str(project), "-nologo", "-p:_IsPublishing=true",
                    "-p:Configuration=Release", "-p:RuntimeIdentifier=ios-arm64",
                    f"-p:CustomBeforeMicrosoftCommonTargets={props}",
                    *(arg for arg in publish if arg.startswith("-p:")),
                    "-getProperty:AssemblyName,TargetName,_NativeExecutableName,_AppBundleName,AppBundleExtension,"
                    "DeviceSpecificOutputPath,TargetPlatformVersion,SupportedOSPlatformVersion,DefineConstants,"
                    "_UseNativeAot,EnableCodeSigning,BuildIpa,AppBundleManifest",
                    "-getItem:NativeReference,LinkerArgument,BundleResource,DirectPInvoke"]
            env = dict(os.environ, MSBuildEnableWorkloadResolver="false", DOTNET_CLI_HOME=tmp,
                       DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_NOLOGO="1", MSBUILDDISABLENODEREUSE="1",
                       DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="1")
            result = subprocess.run(args, cwd=project.parent, env=env, capture_output=True, timeout=60)
            check(result.returncode == 0, (result.stdout + result.stderr).decode("utf-8", "replace"))
            data = json.loads(result.stdout)
            values, items = data["Properties"], data["Items"]
            check(all(values[key] == "NovaGame" for key in
                      ("AssemblyName", "TargetName", "_NativeExecutableName", "_AppBundleName")), "assembly name")
            check(values["AppBundleExtension"] == ".app" and values["AppBundleManifest"] == "Info.plist"
                  and (project.parent / values["DeviceSpecificOutputPath"]).resolve() == root / "managed-publish",
                  "bundle location")
            check(values["_UseNativeAot"] == "true" and values["SupportedOSPlatformVersion"] == "15.0"
                  and values["EnableCodeSigning"] == values["BuildIpa"] == "false", "publish settings")
            check(("NOVA_LIBRARY_DEVELOPMENT" in values["DefineConstants"].split(";")) == dev, "profile")
            archive, = items["NativeReference"]
            check(archive["Kind"] == "Static" and archive["ForceLoad"] == "True"
                  and Path(archive["FullPath"]) == root / "native/libnova_ios_host_merged.a"
                  and FRAMEWORKS <= set(archive["Frameworks"].split()), "merged archive")
            check({item["Identity"] for item in items["DirectPInvoke"]} >= {"__Internal", "nova_web_bridge"},
                  "static P/Invoke")
            check([item["Identity"] for item in items["LinkerArgument"]] ==
                  ["-Xlinker", "-map", "-Xlinker", str(root / "managed-publish/nova_ios_host.map")], "map")
            check({item["LogicalName"] for item in items["BundleResource"]} == expected, "resources")
            key = ("single-" if single else "") + ("development" if dev else "shipping")
            output[key] = values
        return {"evaluation": output, "deviceExecution": "not_run", "macHandoffRequired": True}


def link_map():
    return "# Symbols:\n" + "".join(f"0x100004000 0x00000004 [  1] _{symbol}\n" for symbol in SYMBOLS)


class ManagedPublishTests(unittest.TestCase):
    def test_project_binds_single_archive_and_bridge(self):
        xml = ET.parse(PROJECT)
        name = xml.find("./PropertyGroup/AssemblyName")
        self.assertEqual(name.text, "NovaGame")
        self.assertNotIn("Condition", name.attrib)
        archive, = xml.findall("./ItemGroup/NativeReference")
        self.assertEqual(archive.attrib["Include"], "$(NovaHostLibrary)")
        self.assertEqual(archive.findtext("Kind"), "Static")
        self.assertEqual(archive.findtext("ForceLoad"), "True")
        self.assertTrue(FRAMEWORKS <= set(archive.findtext("Frameworks").split()))
        self.assertEqual({i.attrib["Include"] for i in xml.findall("./ItemGroup/DirectPInvoke")},
                         {"__Internal", "nova_web_bridge"})

    def test_msbuild_single_values(self):
        root = Path("SDK 空格;档,位")
        for dev in (True, False):
            props = [arg for arg in command(root, dev) if arg.startswith("-p:")]
            self.assertFalse(any(";" in p or "," in p or "NovaStaticLibraries" in p for p in props))
            self.assertIn("-p:EnableCodeSigning=false", props)
            self.assertIn("-p:BuildIpa=false", props)
            self.assertIn("-p:NovaDevelopment=" + str(dev).lower(), props)
        with self.assertRaisesRegex(ValueError, "bundle identifier"):
            command(root, False, bundle="org.nova;Bad=1")

    def test_dead_stripped_and_non_map_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "nova_ios_host.map"
            with self.assertRaisesRegex(ValueError, "missing NativeAOT link map"):
                ios._check_managed_link_map(path)
            path.write_text("00000400 T _NovaIosInput\n")
            with self.assertRaisesRegex(ValueError, "invalid NativeAOT link map"):
                ios._check_managed_link_map(path)
            for symbol in SYMBOLS:
                bad = link_map().replace("_" + symbol + "\n", "_removed\n")
                path.write_text(bad + "# Dead Stripped Symbols:\n" + link_map())
                with self.subTest(symbol=symbol), self.assertRaisesRegex(ValueError, symbol):
                    ios._check_managed_link_map(path)

    def package(self, tmp, dev, mutation=None, *, slots="pq", demand="pq"):
        root = Path(tmp)
        source, sdk, work, output = (root / key for key in ("src", "sdk", "work", "output"))
        build = work / "native"
        build.mkdir(parents=True)
        for path in (source / "managed/AppDelegate.cs", source / "project/Game.cs",
                     sdk / "language/share/NovaLanguage/Nova.Language.cs",
                     sdk / "language/share/NovaLanguage/Nova.Language.g.cs"):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.touch()
        shutil.copyfile(PROJECT, source / "managed/NovaIos.csproj")
        expected = set()
        for slot in slots:
            (output / slot).mkdir(parents=True)
            if dev:
                (output / slot / "sources.json").write_bytes(b"source map")
            for name in (ios._CONTENT_FILES if slot in demand else ios._STARTUP_FILES):
                expected.add(f"{slot}/{name}")
                (output / slot / name).write_bytes((slot + name).encode())
        tool = root / "dotnet"
        tool.touch()
        archives = [sdk / f"{n}.a" for n in range(7)]
        calls = []

        def fake_invoke(work, env, label, args, cwd):
            calls.append(label)
            if label == "libtool-merge-ios":
                self.assertEqual(args[4:], [str(build / "host.a"), *map(str, archives)])
                return
            self.assertEqual(args, command(work, dev, tool))
            publish = work / "managed-publish"
            (publish / "nova_ios_host.map").write_text(link_map())
            app = publish / "NovaGame.app"
            shutil.copytree(work / "managed-assets", app)
            shutil.copyfile(cwd / "Info.plist", app / "Info.plist")
            (app / "NovaGame").write_bytes(b"fixture")
            if mutation:
                mutation(app)

        with mock.patch.object(ios, "_invoke", side_effect=fake_invoke):
            ipa, path, info = ios._package_managed_ipa(
                source=source, sdk=sdk, build_dir=build, work=work, output=output, host_archive=build / "host.a",
                sdk_archives=archives, build_id=BUILD, development=dev, toolchain={"tools": {"libtool": "libtool"}},
                options={"dotnet": tool, "bundle_id": BUNDLE}, env={}, forbidden_roots=[work])
        self.assertEqual(calls, ["libtool-merge-ios", "dotnet-publish-ios"])
        self.assertFalse(info["codesigned"])
        self.assertEqual(info["shippingIsolated"], not dev)
        self.assertEqual(path.read_text(), link_map())
        with zipfile.ZipFile(ipa) as archive:
            prefix = "Payload/NovaGame.app/"
            self.assertEqual(archive.getinfo(prefix + "NovaGame").external_attr >> 16, 0o755)
            plist = plistlib.loads(archive.read(prefix + "Info.plist"))
            self.assertEqual(plist["CFBundleIdentifier"], BUNDLE)
            bundled = {p.removeprefix(prefix) for p in archive.namelist()
                       if p.startswith((prefix + "p/", prefix + "q/"))}
            self.assertEqual(bundled, expected)
            for slot in slots:
                self.assertEqual(archive.read(prefix + slot + "/delivery.json"), (slot + "delivery.json").encode())

    def test_both_packages(self):
        for dev in (False, True):
            with self.subTest(dev=dev), tempfile.TemporaryDirectory() as tmp:
                self.package(tmp, dev)

    def test_startup_only_and_independent_on_demand(self):
        for slots, demand in (("p", ""), ("p", "p"), ("pq", ""), ("pq", "p"), ("pq", "q")):
            with self.subTest(slots=slots, demand=demand), tempfile.TemporaryDirectory() as tmp:
                self.package(tmp, True, slots=slots, demand=demand)

    def test_native_staging_validates_all_declared_directories_before_copy(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            primary = root / "p"
            primary.mkdir()
            for name in ios._STARTUP_FILES:
                (primary / name).write_bytes(b"runtime")
            (primary / "sources.json").write_bytes(b"development")
            ios._stage_content(root, root / "first")
            self.assertEqual({p.name for p in (root / "first/p").iterdir()}, set(ios._STARTUP_FILES))
            self.assertFalse((root / "first/q").exists())
            (root / "q").mkdir()
            with self.assertRaisesRegex(ValueError, "missing iOS content q/delivery"):
                ios._stage_content(root, root / "second")
            self.assertFalse((root / "second").exists())

    def test_reject_undeclared_and_missing_resources_before_signing(self):
        for mutation in (lambda app: (app / "q").mkdir(),
                         lambda app: (app / "p/onDemand.pack").write_bytes(b"stale"),
                         lambda app: (app / "p/startup.pack").unlink()):
            with self.subTest(mutation=mutation), tempfile.TemporaryDirectory() as tmp:
                with self.assertRaisesRegex(ValueError, "bundle resources"):
                    self.package(tmp, False, mutation, slots="p", demand="")

    def test_mismatched_app_or_input(self):
        for mutation, reason in (
            (lambda app: app.rename(app.with_name("NovaIos.app")), "app or executable"),
            (lambda app: (app / "NovaGame").rename(app / "NovaIos"), "app or executable"),
            (lambda app: (app / "q/catalog.json").write_bytes(b"wrong"), "bundle resource"),
            (lambda app: (app / "_CodeSignature").mkdir(), "signing artifacts"),
            (lambda app: (app / "Info.plist").write_bytes(
                (app / "Info.plist").read_bytes().replace(BUNDLE.encode(), b"org.other")), "selected bundle"),
        ):
            with self.subTest(reason=reason), tempfile.TemporaryDirectory() as tmp:
                with self.assertRaisesRegex(ValueError, reason):
                    self.package(tmp, False, mutation)

    def test_codesign_uses_only_final_app_and_keeps_private_inputs_out_of_logs(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            app = work / "Payload/NovaGame.app"
            app.mkdir(parents=True)
            profile = work / "fixture-profile"
            profile.write_bytes(b"fixture")
            entitlements = work / "fixture-entitlements"
            entitlements.write_bytes(plistlib.dumps({"get-task-allow": True}))
            options = {"signing_identity": "fixture-identity", "provisioning_profile": profile,
                       "entitlements": entitlements}
            with mock.patch.object(subprocess, "run", return_value=subprocess.CompletedProcess([], 0)) as run:
                self.assertTrue(ios._maybe_codesign(app, {"tools": {"codesign": "codesign"}}, options, work, {},
                                                    development=True))
                self.assertEqual(run.call_count, 2)
                self.assertIn("fixture-identity", run.call_args_list[0].args[0])
                sign = run.call_args_list[0].args[0]
                self.assertFalse(Path(sign[sign.index("--entitlements") + 1]).exists())
                self.assertIn("--verify", run.call_args_list[1].args[0])
                for call in run.call_args_list:
                    self.assertEqual(call.args[0][-1], str(app))
                    self.assertEqual(call.kwargs["stdout"], subprocess.DEVNULL)
            self.assertEqual((app / "embedded.mobileprovision").read_bytes(), b"fixture")
            self.assertNotIn("fixture-", (work / "commands.jsonl").read_text())

    def test_external_entitlements_checked_before_staging_or_signing(self):
        forbidden = ("com.apple.security.cs.allow-jit", "com.apple.security.cs.allow-unsigned-executable-memory",
                     "com.apple.security.cs.disable-library-validation", "dynamic-codesigning")
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(subprocess, "run") as run:
            work = Path(tmp)
            app = work / "NovaGame.app"
            app.mkdir()
            path = work / "external.plist"
            profile = work / "profile"
            profile.write_bytes(b"fixture")
            options = {"entitlements": path, "signing_identity": "fixture-identity", "provisioning_profile": profile}
            for dev in (True, False):
                bad = [b"not a plist", plistlib.dumps([]), plistlib.dumps({"get-task-allow": 0})]
                bad.extend(plistlib.dumps({name: True}) for name in forbidden)
                if not dev:
                    bad.append(plistlib.dumps({"get-task-allow": True}, fmt=plistlib.FMT_BINARY))
                for index, raw in enumerate(bad):
                    path.write_bytes(raw)
                    with self.subTest(dev=dev, index=index), self.assertRaises(ValueError):
                        ios._maybe_codesign(app, {}, options, work, {}, development=dev)
            with self.assertRaisesRegex(ValueError, "signing identity"):
                ios._maybe_codesign(app, {}, {"entitlements": path}, work, {}, development=True)
            run.assert_not_called()
            self.assertEqual(list(app.iterdir()), [])
            self.assertFalse((work / "commands.jsonl").exists())

    def test_signer_reads_validated_bytes_and_removes_private_copy_on_failure(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            path = work / "external.plist"
            raw = plistlib.dumps({"get-task-allow": False}, fmt=plistlib.FMT_BINARY)
            path.write_bytes(raw)
            options = {"entitlements": path, "signing_identity": "fixture-identity"}

            def sign(command, **kwargs):
                path.write_bytes(b"replaced")
                checked = Path(command[command.index("--entitlements") + 1])
                self.assertEqual(checked.read_bytes(), raw)
                return subprocess.CompletedProcess(command, 1)

            with mock.patch.object(subprocess, "run", side_effect=sign), self.assertRaisesRegex(RuntimeError, "codesign"):
                ios._maybe_codesign(work / "NovaGame.app", {"tools": {"codesign": "codesign"}}, options, work, {},
                                    development=False)
            self.assertFalse(list(work.glob("nova-sign-*")))

    def test_failed_signature_or_verification_stops_export(self):
        for statuses in ((1,), (0, 1)):
            with self.subTest(statuses=statuses), tempfile.TemporaryDirectory() as tmp:
                work = Path(tmp)
                responses = [subprocess.CompletedProcess([], code) for code in statuses]
                with mock.patch.object(subprocess, "run", side_effect=responses) as run:
                    with self.assertRaisesRegex(RuntimeError, "codesign-.* exited 1"):
                        ios._maybe_codesign(work / "NovaGame.app", {"tools": {"codesign": "codesign"}},
                                            {"signing_identity": "fixture-identity"}, work, {}, development=False)
                    self.assertEqual(run.call_count, len(statuses))
                self.assertNotIn("fixture-identity", (work / "commands.jsonl").read_text())


if __name__ == "__main__":
    if "--dotnet" in sys.argv:
        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument("--dotnet", type=Path, required=True)
        parser.add_argument("--ios-sdk-props", type=Path, required=True)
        args = parser.parse_args()
        print(json.dumps(evaluate(args.dotnet.resolve(strict=True), args.ios_sdk_props.resolve(strict=True)), indent=2))
    else:
        unittest.main()
