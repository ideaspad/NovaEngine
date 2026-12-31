"""LBSHIP-04 host regression for the CoreCLR shipping diagnostics and PDB path fixes.

Run with Python 3.11+, git and a .NET 10 SDK on PATH. MSBuild evaluates the actual
NovaAndroid projects using the host BCL and placeholder C# sources. Set
NOVA_ANDROID_CORECLR_PACK to a local Microsoft.NETCore.App.Runtime.android-arm64
10.0.14 or 10.0.16 nupkg to use its native libraries instead of small offline ELF fixtures.
SDK and APK envelopes remain fixtures. No signing, frozen APKs or device execution.
"""
from __future__ import annotations

import base64
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tests/library/platform/android"))
import build_matrix
import check_assembly_store
import check_exception
import check_managed_footprint
import check_shipping_isolation
import test_android_matrix as fixtures
import test_assembly_store as stores


PROJECT = ROOT / "engine/modules/managed/android/NovaAndroid.csproj"
# a6dc7f8892c2910f661f26d49e459d7969889dba, before the DAC/DBI removal.
OLD_PROJECT_BLOB = "f7e7a369b1ea3d510a73c1406cd56bd9364c3d2b"
OLD_PROJECT_SHA256 = "84e15069ceaa4a651e952acd09c51ae4047fa28ffcf88e7b4afd7a38f6bf1fad"
DIAGNOSTICS = {"libmscordaccore.so", "libmscordbi.so"}
# NuGet x-ms-meta-SHA512 for the historical runtime and the newer host SDK's runtime.
PACK_SHA512 = {
    "10.0.14": "LvqK+5Po0KlKR0ANvpgac0dAlyUG0y2o52hSeJu6DC7dzqTq1r0fv4+S2D2NNSklkcbg5P4Yt9+yTOYrWZH2pw==",
    "10.0.16": "3AgTF0q6bGwtfnhg17XjntUBQfqb8SkPb2NqwBUC1F2SIQ/hvKkA1IWsXJjheJjhE7E7DY/aVqVbvYN5y9h60w==",
}
DIAGNOSTIC_BYTES = {"10.0.14": 4_588_400, "10.0.16": 4_587_512}


def runtime_libraries():
    pack = os.environ.get("NOVA_ANDROID_CORECLR_PACK")
    required = DIAGNOSTICS | {"libcoreclr.so"}
    if not pack:
        libs = {name: fixtures._build_elf64_aarch64(["libc.so"], [name.encode()]) for name in required}
        return libs, sum(len(libs[name]) for name in DIAGNOSTICS)
    with Path(pack).open("rb") as stream:
        digest = base64.b64encode(hashlib.file_digest(stream, "sha512").digest()).decode("ascii")
        version = next((key for key, pin in PACK_SHA512.items() if digest == pin), None)
        if version is None:
            raise ValueError("Android arm64 CoreCLR nupkg SHA-512 mismatch")
        with zipfile.ZipFile(stream) as archive:
            libs = {Path(name).name: archive.read(name) for name in archive.namelist()
                    if re.fullmatch(r"runtimes/android-arm64/native/[^/]+\.so", name)}
    if not required <= libs.keys():
        raise ValueError("incomplete CoreCLR native libraries")
    return libs, DIAGNOSTIC_BYTES[version]


# Simulate only the workload's input items. Do not directly invoke the project's
# strip target; a broken AfterTargets hook must be observable in the result.
TARGETS = """<Project>
  <Target Name="_IncludeNativeSystemLibraries">
    <ItemGroup>
      <FrameworkNativeLibrary Include="fx/*.so" />
      <AndroidNativeLibrary Include="app/libmscordbi.so;app/libmscordaccore.so;app/libkeep.so" />
    </ItemGroup>
  </Target>
  <Target Name="CaptureItems" AfterTargets="Build" DependsOnTargets="_IncludeNativeSystemLibraries">
    <WriteLinesToFile File="framework.txt" Lines="@(FrameworkNativeLibrary)" Overwrite="true" />
    <WriteLinesToFile File="native.txt" Lines="@(AndroidNativeLibrary)" Overwrite="true" />
  </Target>
</Project>
"""


def compile_project(stage, project, profile_arg, dotnet, msbuild):
    (stage / "sdk").mkdir(parents=True)
    (stage / PROJECT.name).write_bytes(project)
    (stage / "Directory.Build.targets").write_text(TARGETS, encoding="utf-8")
    (stage / "NuGet.Config").write_text(
        "<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf-8")
    for name in ("Game.cs", "MainActivity.cs", "sdk/Nova.Language.cs", "sdk/Nova.Language.g.cs"):
        (stage / name).write_text("// Host metadata probe\n", encoding="utf-8")
    env = dict(os.environ, DOTNET_CLI_HOME=str(stage), NUGET_PACKAGES=str(stage / "packages"),
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="1",
               DOTNET_HOST_PATH=dotnet)
    proc = subprocess.run([
        dotnet, msbuild, PROJECT.name, "-restore", "-t:Build", "-nologo", "-v:q", "-nodeReuse:false",
        "-p:UseSharedCompilation=false", "-p:Configuration=Release", "-p:TargetFramework=net10.0",
        "-p:RuntimeIdentifier=", "-p:OutputType=Library", "-p:SupportedOSPlatformVersion=",
        "-p:NovaHostLibrary=libnova_android_host.so", "-p:NovaContentDir=assets",
        profile_arg, "-p:RestoreConfigFile=NuGet.Config",
    ], cwd=stage, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
    if proc.returncode:
        raise AssertionError(proc.stdout.decode(errors="replace"))

    def members(name):
        return {Path(line).name for line in (stage / name).read_text("utf-8-sig").splitlines()}

    image = (stage / "obj/Release/net10.0/NovaAndroid.dll").read_bytes()
    return members("framework.txt"), members("native.txt"), image


class AndroidShippingHistoryTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.libraries, cls.diagnostic_bytes = runtime_libraries()

    def setUp(self):
        self.dotnet = shutil.which("dotnet")
        if not self.dotnet:
            self.skipTest("requires .NET SDK 10")
        sdks = subprocess.check_output([self.dotnet, "--list-sdks"], text=True)
        matches = re.findall(r"^(10\.0\.\d+) \[(.+)\]$", sdks, re.MULTILINE)
        if not matches:
            self.skipTest("requires .NET SDK 10")
        version, folder = matches[-1]
        self.msbuild = Path(folder) / version / "MSBuild.dll"
        temp = tempfile.TemporaryDirectory(prefix="nova-android-history-")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()

    def build(self, label, *, shipping, historical_project=None, shipping_alias=False):
        stage = self.root / label
        (stage / "fx").mkdir(parents=True)
        for name, data in self.libraries.items():
            (stage / "fx" / name).write_bytes(data)
        historical = historical_project is not None
        project = historical_project if historical else PROJECT.read_bytes()
        # platform_android.py passes NovaDevelopment. The project also accepts NovaShipping.
        arg = "-p:NovaShipping=true" if shipping_alias else f"-p:NovaDevelopment={str(not shipping).lower()}"
        framework, native, image = compile_project(stage, project, arg, self.dotnet, self.msbuild)
        expected = set() if shipping and not historical else DIAGNOSTICS
        self.assertEqual(framework, (self.libraries.keys() - DIAGNOSTICS) | expected)
        self.assertEqual(native, {"libnova_android_host.so", "libkeep.so"} | expected)

        meta = check_shipping_isolation._parse_pe(image, "NovaAndroid.dll")
        self.assertEqual(len(meta["pdbPaths"]), 1)
        path = meta["pdbPaths"][0].replace("\\", "/")
        if shipping and not historical:
            self.assertRegex(path, r"^/_\d*/.*NovaAndroid\.pdb$")
            self.assertNotIn(stage.as_posix().casefold(), path.casefold())
        else:
            self.assertEqual(path.casefold(), (stage / "obj/Release/net10.0/NovaAndroid.pdb").as_posix().casefold())

        # Pass the items actually retained by MSBuild to the existing APK fixture.
        extra = {"AndroidManifest.xml": (ROOT / "templates/library/android/AndroidManifest.xml").read_bytes()}
        extra["classes.dex"] = b"dex\n035\x00"
        for name in sorted(framework):
            extra["lib/arm64-v8a/" + name] = (stage / "fx" / name).read_bytes()
        if not shipping:
            # Wrap the host DLL only for the unpacker. It is IL, not an Android R2R image.
            extra[check_assembly_store.STORE] = stores.elf(stores.store(overrides={"NovaAndroid": (image, None)}))
        profile = "shipping" if shipping else "development"
        kit, pin = fixtures._build_android_kit(stage)
        if historical:
            lang = fixtures.builder._read(kit / "kit.json", pin)["languageBuildId"]
            (kit / "src/managed/NovaAndroid.csproj").write_bytes(project)
            pin = fixtures._pin_android_kit(kit, lang)
        p, p_pin, q, q_pin = fixtures._build_v05_content_pair(stage, profile)
        package, receipt_pin = fixtures._build_android_package(
            stage, kit_dir=kit, kit_pin=pin, project_dir=fixtures._PROJECT_DIR,
            p_dir=p, p_pin=p_pin, q_dir=q, q_pin=q_pin, profile=profile,
            backend="vulkan" if shipping else "gles3", language="managed", extra_apk_entries=extra,
            omit_coreclr=True)
        row = fixtures.cam.inspect_android_package(
            package, receipt_pin, pin, fixtures.cam.kit_input(kit, pin, check_templates=not historical),
            fixtures.builder._files(fixtures._PROJECT_DIR))
        self.assertEqual(row["apk"]["vmRuntime"], "coreclr")
        self.assertEqual(row["apk"]["shippingIsolated"], shipping)
        with zipfile.ZipFile(package / "app/NovaGame.apk") as apk:
            for name in framework:
                self.assertEqual(apk.read("lib/arm64-v8a/" + name), self.libraries[name])
        return package, receipt_pin

    def test_development_keeps_diagnostics_without_claiming_android_r2r(self):
        package, pin = self.build("development", shipping=False)
        unpacked = check_exception.unpack_managed_package(package, pin)
        self.assertIn(check_assembly_store.STORE, unpacked["apkEntries"])
        with zipfile.ZipFile(package / "app/NovaGame.apk") as apk:
            blob = apk.read(check_assembly_store.STORE)
        with self.assertRaisesRegex(ValueError, "unsupported ReadyToRun PE"):
            check_assembly_store.scan_store(blob)
        report = check_managed_footprint.audit_package(package, pin, require_dev_diagnostics=True)
        self.assertTrue(report["coreClrDiagnostics"]["developmentDiagnosticsPresent"])
        self.assertEqual(report["coreClrDiagnostics"]["uncompressedBytes"], self.diagnostic_bytes)
        self.assertEqual(report["deviceExecution"], "not_run")

    def test_shipping_alias_strips_both_item_types(self):
        package, pin = self.build("alias", shipping=True, shipping_alias=True)
        report = check_managed_footprint.audit_package(package, pin)
        self.assertEqual(report["coreClrDiagnostics"]["uncompressedBytes"], 0)
        with self.assertRaisesRegex(check_exception.AndroidDiagnosticError, "shipping forbidden"):
            check_exception.unpack_managed_package(package, pin)

    def test_historical_bloat_and_recovery(self):
        if not shutil.which("git"):
            self.skipTest("requires local git history for the pre-fix project")
        old = subprocess.run(["git", "cat-file", "blob", OLD_PROJECT_BLOB], cwd=ROOT,
                             env=dict(os.environ, GIT_NO_LAZY_FETCH="1"), capture_output=True)
        if old.returncode:
            self.skipTest("pre-fix NovaAndroid.csproj is absent from local git history")
        self.assertEqual(hashlib.sha256(old.stdout).hexdigest(), OLD_PROJECT_SHA256)
        before, old_pin = self.build("before", shipping=True, historical_project=old.stdout)
        with self.assertRaisesRegex(check_managed_footprint.ManagedFootprintError, "shipping_coreclr_diag_bloat"):
            check_managed_footprint.audit_package(before, old_pin)
        after, new_pin = self.build("after", shipping=True)
        report = check_managed_footprint.audit_package(after, new_pin)
        self.assertEqual(report["findings"], [])
        self.assertEqual(report["coreClrDiagnostics"]["uncompressedBytes"], 0)
        delta = build_matrix.compare_matrix_dirs(before.parent, after.parent)
        self.assertEqual(delta["deviceExecution"], "not_run")
        self.assertEqual(delta["verdict"], "IMPROVED")
        cell = delta["cells"]["vulkan/shipping/managed"]
        self.assertEqual(cell["baseline"]["footprint"]["findingCodes"], ["shipping_coreclr_diag_bloat"])
        self.assertEqual(cell["candidate"]["footprint"]["findingCodes"], [])
        self.assertEqual(cell["delta"]["hostLibraryBytesDelta"], 0)
        self.assertEqual(cell["delta"]["coreClrRuntimeBytesDelta"], 0)
        self.assertEqual(cell["delta"]["coreClrDiagnosticsBytesDelta"], -self.diagnostic_bytes)
        self.assertEqual(build_matrix.compare_matrix_dirs(after.parent, before.parent)["verdict"], "REGRESSION")


if __name__ == "__main__":
    unittest.main()
