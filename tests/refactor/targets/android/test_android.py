"""Offline RFPORT-02 tests. Set RFPORT02_BUILD and RFPORT02_PIN for artifact checks."""
from __future__ import annotations

from copy import deepcopy
import json
import os
from pathlib import Path
import secrets
import shutil
import subprocess
import sys
import time
import unittest
import uuid
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from device import GENERATIONS, SEQUENCE, check_build, check_timeline, digest, document, replay, snapshot, unique
from build import BCL_ROOTS, managed_assemblies, require_roots
from run import EXPECTED, POINTS, ROOT

# Exercise the exact private resolver from the frozen assembly without adding a
# synthetic platform selector to the host or changing the machine environment.
TARGET_PROBE = r"""
using System.Reflection;
using System.Reflection.Metadata;
using System.Reflection.PortableExecutable;
using System.Runtime.InteropServices;

var host = Assembly.LoadFrom(args[0]);
var type = host.GetType("Startup.VerifiedPackage", true)!;
var lookup = BindingFlags.Static | BindingFlags.NonPublic;
var resolve = type.GetMethod("ResolveExecutionTarget", lookup)!;
if ((string)type.GetProperty("ExecutionTarget", lookup)!.GetValue(null)! != "win-x64")
    throw new InvalidDataException("companion identity");

int accepted = 0, rejected = 0;
void Check(string? expected, string rid = "unknown", bool android = true, bool platform = true,
           bool linux = false, Architecture os = Architecture.Arm64, Architecture process = Architecture.Arm64)
{
    try
    {
        var actual = (string)resolve.Invoke(null, [rid, android, platform, linux, os, process])!;
        if (expected == null || actual != expected) throw new InvalidDataException("unexpected target");
        accepted++;
    }
    catch (TargetInvocationException ex) when (expected == null &&
           ex.InnerException is InvalidDataException { Message: "target" })
    {
        rejected++;
    }
}

Check("android-arm64");
Check("android-arm64", "android-arm64");
Check("win-x64", "win-x64", false, false, false, Architecture.X64, Architecture.X64);
Check("ios-arm64", "ios-arm64", false, false);
Check(null, android: false, platform: false);
Check(null, "android-arm64", false, false);
Check(null, android: false);
Check(null, platform: false);
Check(null, linux: true);
Check(null, os: Architecture.X64);
Check(null, process: Architecture.Arm);
Check(null, "android-arm64", os: Architecture.X64);
Check(null, "android-arm64", process: Architecture.Arm);
Check(null, "linux-arm64");
Check(null, "win-x64");
Check(null, "android-x64");
Check(null, "");
Console.WriteLine($"accepted={accepted} rejected={rejected}");
foreach (var path in args)
{
    using var file = File.OpenRead(path);
    using var pe = new PEReader(file);
    var metadata = pe.GetMetadataReader();
    var names = metadata.AssemblyReferences.Select(handle =>
        metadata.GetString(metadata.GetAssemblyReference(handle).Name));
    Console.WriteLine(string.Join(" ", names.Order(StringComparer.Ordinal)));
}
"""


def fixture():
    rows = []
    pid = 100
    for index, (version, step, reason, staged, error) in enumerate(SEQUENCE):
        if step not in ("pause", "resume"):
            pid += 1
        rows.append(dict(nonce=f"{pid:024x}", pid=pid, step=step, reason=reason, staged=staged, error=error,
                         rawRid="unknown", os="Android (API level 34)", android=True, androidPlatform=True, linux=False,
                         osArchitecture="Arm64", processArchitecture="Arm64", framework=".NET 10.0.16",
                         entry="Business.Reward", version=version, module=version, target="android-arm64",
                         runtime="10.0.16", points=POINTS, generation=GENERATIONS[index], attempt=(
                             str(uuid.uuid4()) if step in ("entry_failed", "cut") or index == len(SEQUENCE)-2 else None),
                         allowed=[] if version == "Missing" else EXPECTED["A" if version == "A" else "B"]))
    return rows


class TimelineTests(unittest.TestCase):
    def check(self, timeline):
        ids = {name: name for name in ("A", "Missing", "B", "B2")}
        return check_timeline(timeline, ids, ids, "android-arm64", "10.0.16")

    def test_reference_timeline(self):
        self.assertEqual(self.check(fixture()), 9)
        self.assertEqual(self.check([row | {"rawRid": "android-arm64"} for row in fixture()]), 9)

    def test_platform_identity(self):
        for changes in (dict(target="unknown"), dict(android=False, androidPlatform=False),
                        dict(rawRid="linux-arm64"), dict(rawRid="win-x64"), dict(android=False),
                        dict(androidPlatform=False), dict(linux=True), dict(android=1),
                        dict(osArchitecture="X64"), dict(processArchitecture="Arm"),
                        dict(os="Android (API level 33)"), dict(framework=".NET 11.0.0")):
            with self.subTest(changes=changes), self.assertRaises(AssertionError):
                self.check([row | changes for row in fixture()])
        mixed = fixture()
        mixed[-1]["rawRid"] = "android-arm64"
        with self.assertRaises(AssertionError):
            self.check(mixed)

    def test_mixed_receipts(self):
        valid = fixture()
        for index, changes in [(1, {"pid": 99}), (2, {"allowed": EXPECTED["B"]}),
                               (3, {"nonce": valid[0]["nonce"]}), (5, {"staged": "B"}),
                               (6, {"attempt": None}), (7, {"reason": None}),
                               (10, {"attempt": valid[6]["attempt"]}), (13, {"error": None}),
                               (7, {"generation": 2}), (10, {"attempt": "-" * 36}),
                               (-2, {"module": "A"}), (-1, {"allowed": [0, 0, 0, 1]}),
                               (-1, {"target": "win-x64"}), (-1, {"runtime": "11.0.1"}),
                               (-1, {"entry": "Other"}), (-1, {"points": [9, 12]}),
                               (-1, {"attempt": str(uuid.uuid4())}), (-1, {"version": "A"})]:
            with self.subTest(index=index, changes=changes), self.assertRaises(AssertionError):
                candidate = deepcopy(valid)
                candidate[index].update(changes)
                self.check(candidate)
        with self.assertRaises(AssertionError):
            self.check(valid[:-1])

    def test_duplicate_field(self):
        with self.assertRaises(AssertionError):
            json.loads('{"pid":2,"pid":2}', object_pairs_hook=unique)

    def test_missing_framework_assembly(self):
        expected = {name + ".dll" for name in BCL_ROOTS}
        self.assertIn("System.Threading.Thread.dll", expected)
        for name in expected:
            with self.subTest(missing=name), self.assertRaises(AssertionError):
                require_roots(expected - {name})


@unittest.skipUnless(os.environ.get("RFPORT02_BUILD"), "provide a fresh RFPORT-02-PREP bundle")
class OfflineBundleTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.root = Path(os.environ["RFPORT02_BUILD"]).resolve()
        cls.pin = os.environ["RFPORT02_PIN"]
        cls.build = check_build(cls.root, cls.pin)
        cls.scratch = Path(os.environ["RFPORT02_SCRATCH"]).resolve()
        if cls.scratch.is_relative_to(ROOT.resolve()) or cls.scratch.is_relative_to(cls.root):
            raise ValueError("use a fresh external scratch directory")
        cls.scratch.mkdir(parents=True, exist_ok=False)

    def test_frozen_target_resolver(self):
        folder = self.scratch / "identity"
        folder.mkdir()
        dotnet = Path(os.environ["RFPORT02_DOTNET"])
        env = dict(os.environ, DOTNET_ROOT=str(dotnet.parent), DOTNET_CLI_HOME=str(folder / "home"),
                   DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true",
                   DOTNET_GENERATE_ASPNET_CERTIFICATE="false", DOTNET_NOLOGO="1", TMP=str(folder), TEMP=str(folder),
                   NUGET_PACKAGES=str(folder / "packages"))
        (folder / "NuGet.Config").write_text(
            "<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf-8")
        (folder / "Program.cs").write_text(TARGET_PROBE, encoding="utf-8")
        (folder / "Identity.csproj").write_text(
            '<Project Sdk="Microsoft.NET.Sdk"><PropertyGroup><OutputType>Exe</OutputType>'
            '<TargetFramework>net10.0</TargetFramework><ImplicitUsings>enable</ImplicitUsings>'
            '<Nullable>enable</Nullable><TreatWarningsAsErrors>true</TreatWarningsAsErrors>'
            '</PropertyGroup></Project>', encoding="utf-8")
        with (folder / "build.log").open("wb") as log:
            subprocess.run([dotnet, "build", "Identity.csproj", "-c", "Release", "-m:1",
                            "--disable-build-servers", "-p:UseSharedCompilation=false"],
                           cwd=folder, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=120, check=True)
        files = ["install/Host.dll", "install/Binding.dll", "install/baseline/Rule.dll"]
        files.extend("offers/" + key for key in sorted(self.build["offers"]) if key.endswith(".dll"))
        for name in files:
            source, key = name.split("/", 1)
            expected = self.build["fixed" if source == "install" else "offers"][key]
            self.assertEqual(digest(self.root / name), expected)
        output = subprocess.check_output([dotnet, "bin/Release/net10.0/Identity.dll",
                                          *(self.root / name for name in files)], cwd=folder, env=env, timeout=30)
        (folder / "result.txt").write_bytes(output)
        counts, *references = output.decode().splitlines()
        self.assertEqual(counts, "accepted=4 rejected=13")
        inputs = {name: row.split() for name, row in zip(files, references, strict=True)}
        (folder / "references.json").write_text(json.dumps(inputs, indent=2), encoding="utf-8")
        self.assertIn("System.Threading.Thread", inputs["install/Host.dll"])
        for name, refs in inputs.items():
            self.assertTrue(refs)
            self.assertLessEqual(set(refs), BCL_ROOTS | {"Binding", "Eligibility"}, name)

    def test_assembly_store_rejects_missing_or_empty_thread(self):
        with zipfile.ZipFile(self.root / "client.apk") as archive:
            blob = archive.read("lib/arm64-v8a/libassemblies.arm64-v8a.blob.so")
        packed = managed_assemblies(blob)
        self.assertIn("System.Threading.Thread.dll", packed)
        self.assertNotIn("System.Threading.Thread.ni.dll", packed)
        broken = blob.replace(b"System.Threading.Thread.dll", b"System.Threading.Thread.dlx")
        with self.assertRaisesRegex(AssertionError, "System.Threading.Thread"):
            require_roots(managed_assemblies(broken))
        with self.assertRaises(AssertionError):
            managed_assemblies(blob[:2048])

    def test_apk_and_source_order(self):
        self.assertEqual(replay(self.root, self.pin)["deviceExecution"], "not_run")
        for item, expected in self.build["inputs"].items():
            self.assertEqual(digest(ROOT / item), expected)
        with self.assertRaises(AssertionError):
            check_build(self.root, "0" * 64)
        with self.assertRaises(AssertionError):
            replay(self.root, self.pin, self.root / "build.json")

    def test_desktop_host(self):
        # These win-x64 manifests are signed separately from Android's. The
        # in-process host, public binding, content and all module DLLs are identical.
        source = self.root / "desktop"
        self.assertEqual(snapshot(source), self.build["desktop"])
        out = self.scratch
        fixed = out / "fixed"
        shutil.copytree(source / "fixed", fixed)
        for name in ("Host.dll", "Binding.dll", "scores.json", "baseline/Rule.dll"):
            self.assertEqual(digest(fixed / name), self.build["fixed"][name])
        modules = {"A": self.build["fixed"]["baseline/Rule.dll"]}
        manifests = {}
        for version in ("B", "B2", "Missing"):
            folder = source / version
            for name in ("Rule.dll", "Eligibility.dll"):
                self.assertEqual(digest(folder / name), self.build["offers"][version + "/" + name])
            modules[version] = digest(folder / "Rule.dll")
            manifests[version] = digest(folder / "manifest.json")
        dotnet = Path(os.environ["RFPORT02_DOTNET"])
        env = dict(os.environ, DOTNET_ROOT=str(dotnet.parent), DOTNET_CLI_HOME=str(out / "home"),
                   DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true",
                   DOTNET_GENERATE_ASPNET_CERTIFICATE="false", DOTNET_NOLOGO="1", TMP=str(out), TEMP=str(out))
        receipts = []

        def launch(*steps, offer=None, missing=False):
            nonce = secrets.token_hex(12)
            if offer:
                shutil.copytree(source / offer, out / "inbox",
                                ignore=shutil.ignore_patterns("Eligibility.dll") if missing else None)
            with subprocess.Popen([dotnet, fixed / "Host.dll", out, nonce, *steps], cwd=out, env=env) as host:
                try:
                    if steps == ("hold",):
                        end = time.monotonic() + 25
                        while not (out / (nonce + ".cut.json")).exists() and time.monotonic() < end:
                            self.assertIsNone(host.poll())
                            time.sleep(.02)
                        self.assertTrue((out / "slots/confirmed.next").is_file())
                        self.assertIsNotNone(document(out / "slots/selection.json")["Attempt"])
                        host.kill()
                        self.assertNotEqual(host.wait(timeout=15), 0)
                        steps = ("cut",)
                    else:
                        self.assertEqual(host.wait(timeout=25), 0)
                        if (out / (nonce + ".entry_failed.json")).exists():
                            steps = ("entry_failed",)
                    for step in steps:
                        row = document(out / f"{nonce}.{step}.json")
                        self.assertEqual(row["pid"], host.pid)
                        self.assertEqual(row["nonce"], nonce)
                        receipts.append(row)
                finally:
                    if host.poll() is None:
                        host.kill()

        launch("boot", "pause", "resume", offer="B", missing=True)
        launch("boot", "pause", "resume", offer="Missing")
        launch("boot")
        launch("boot", "pause", "resume", offer="B")
        launch("hold")
        launch("boot", "pause", "resume", offer="B")
        launch("boot", "pause", "resume", offer="B2")
        launch("boot")
        self.assertFalse((out / "inbox").exists())
        launch("boot")
        self.assertEqual(check_timeline(receipts, modules, manifests, "win-x64", self.build["runtime"]), 9)
        self.assertEqual(document(out / "slots/selection.json")["Current"]["Manifest"], manifests["B2"])
        self.assertEqual(snapshot(fixed), snapshot(source / "fixed"))
        (out / "windows.json").write_text(json.dumps(dict(deviceExecution="not_run", events=receipts),
                                                    indent=2), encoding="utf-8")


if __name__ == "__main__":
    unittest.main()
