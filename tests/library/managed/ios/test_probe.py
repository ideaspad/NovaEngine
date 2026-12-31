"""Self-contained offline unit, negative, and restore tests for LBPORT-03 check_probe.py.

Uses temporary fixtures and the actual probe callback when PowerShell 7 is available.
Verifies:
  - NativeAOT / static-only .csproj enforcement (PublishAot=true, UseInterpreter=false,
    ios-arm64, SupportedOSPlatformVersion=15.0, no simulator, no dynamic libs)
  - Program.cs transport/UnmanagedCallersOnly/stale-callback & no-JIT contract
  - README.md MAC-HANDOFF-REQUIRED & relative link validation
  - Receipt schema nova.library.managed.ios.probe.v1: physical-device-only
    enforcement (rejecting Simulator, Apple2, iOS < 15.0, Xcode < 27.0), V04
    64-bit arm64 numeric parity, stale-callback rejection, strict JSON
    duplicate-key & non-finite constant rejection, and SHA-256 pinning
  - Pre-.resolve() symlink / Windows NTFS junction & drive-relative path guards
  - CLI exit codes and exclusive --out writes
"""
from __future__ import annotations

import copy
import hashlib
import json
import os
import plistlib
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import check_probe as cp


def _sha_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


_GOOD_CSPROJ = """<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <TargetFramework>net10.0-ios</TargetFramework>
    <RuntimeIdentifier>ios-arm64</RuntimeIdentifier>
    <OutputType>Exe</OutputType>
    <SupportedOSPlatformVersion>15.0</SupportedOSPlatformVersion>
    <ApplicationId>org.novaengine.lbport03</ApplicationId>
    <PublishAot>true</PublishAot>
    <PublishTrimmed>true</PublishTrimmed>
    <UseInterpreter>false</UseInterpreter>
    <InvariantGlobalization>true</InvariantGlobalization>
    <AllowUnsafeBlocks>true</AllowUnsafeBlocks>
    <Nullable>enable</Nullable>
  </PropertyGroup>
  <ItemGroup>
    <Compile Include="Program.cs" />
    <None Include="Info.plist" LogicalName="Info.plist" />
    <Compile Include="../shared/Transport.cs" Link="Transport.cs" />
    <DirectPInvoke Include="nova_transport" />
    <DirectPInvoke Include="__Internal" />
    <NativeReference Include="$(NovaProbeLibrary)" Condition="'$(NovaProbeLibrary)' != ''">
      <Kind>Static</Kind>
      <ForceLoad>True</ForceLoad>
      <SmartLink>False</SmartLink>
      <IsCxx>True</IsCxx>
    </NativeReference>
  </ItemGroup>
</Project>
"""

_GOOD_PROGRAM_CS = """using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Runtime.Versioning;

[assembly: SupportedOSPlatform("ios15.0")]

namespace Nova.Probe;

[Register("ProbeSceneDelegate")]
public sealed class ProbeSceneDelegate : UIWindowSceneDelegate
{
    [DynamicDependency(DynamicallyAccessedMemberTypes.All, typeof(ProbeSceneDelegate))]
    public override void WillConnect(UIScene scene, UISceneSession session, UISceneConnectionOptions options)
    {
        if (scene is UIWindowScene windowScene) Window = new UIWindow(windowScene);
    }
    public override void DidBecomeActive(UIScene scene) {}
    public override void WillResignActive(UIScene scene) {}
    public override void DidEnterBackground(UIScene scene) => OnBackground();
    public void OnBackground() => Report("scene background");
    public void Bind(UIView view) => view.AddGestureRecognizer(new UILongPressGestureRecognizer(g => {}));
    public override void DidDisconnect(UIScene scene) {}
}

public static unsafe class Program
{
    [DllImport("nova_transport", CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaProbeOpen(out uint id, out uint generation);
    [DllImport("nova_transport", CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaProbeClose(uint id, uint generation);
    [DllImport("nova_transport", CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaProbeDispatch(uint id, uint generation, uint serial, nint cookie, nint callback);

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint OnComplete(nint cookie, uint id, uint generation, uint serial)
    {
        ++*(uint*)cookie;
        return serial == 1 ? 0u : 3u;
    }

    public static int RunProbe()
    {
        int rc = Transport.Run();
        if (rc != 0) return rc;
        if (NovaProbeOpen(out uint id, out uint gen) != 0) return 2;
        if (NovaProbeClose(id, gen) != 0) return 3;
        if (NovaProbeOpen(out uint nextId, out uint nextGen) != 0) return 4;
        uint count = 0;
        delegate* unmanaged[Cdecl]<nint, uint, uint, uint, uint> cb = &OnComplete;
        _ = NovaProbeDispatch(id, gen, 1, (nint)(&count), (nint)cb);
        _ = NovaProbeDispatch(nextId, nextGen, 1, (nint)(&count), (nint)cb);
        _ = NovaProbeClose(nextId, nextGen);
        return 0;
    }
}
"""

_GOOD_README = """# LBPORT-03 iOS Managed Probe

HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED.
Follows ADR-0031 (Xcode 27+, iOS 15.0+, arm64 NativeAOT static-only).
See [Program.cs](Program.cs).
"""


def _write_probe_dir(
    root: Path,
    name: str = "probe",
    *,
    csproj: str = _GOOD_CSPROJ,
    program: str = _GOOD_PROGRAM_CS,
    readme: str = _GOOD_README,
) -> Path:
    d = root / name
    d.mkdir(parents=True, exist_ok=True)
    (d / "NovaIosProbe.csproj").write_text(csproj, encoding="utf-8", newline="\n")
    (d / "Program.cs").write_text(program, encoding="utf-8", newline="\n")
    (d / "Info.plist").write_bytes(plistlib.dumps({"UIApplicationSceneManifest": {
        "UIApplicationSupportsMultipleScenes": False, "UISceneConfigurations": {
            "UIWindowSceneSessionRoleApplication": [{"UISceneDelegateClassName": "ProbeSceneDelegate"}]}}}))
    (d / "README.md").write_text(readme, encoding="utf-8", newline="\n")
    return d


def _sample_receipt() -> dict:
    return {
        "schema": cp.RECEIPT_SCHEMA,
        "task": "LBPORT-03",
        "target": "ios",
        "build": {
            "targetFramework": "net10.0-ios",
            "runtimeIdentifier": "ios-arm64",
            "supportedOSPlatformVersion": "15.0",
            "publishAot": True,
            "useInterpreter": False,
            "publishTrimmed": True,
            "staticOnly": True,
            "xcodeVersion": "27.1",
        },
        "device": {
            "isPhysical": True,
            "isSimulator": False,
            "platform": "iOS",
            "architecture": "arm64",
            "osVersion": "15.8.3",
            "modelIdentifier": "iPhone13,2",
            "gpuFamily": "Apple7",
            "udid": "00008101-001A2B3C4D5E6F78",
        },
        "transport": {
            "vectors": 22,
            "pointerBits": 64,
            "batchBytes": 48,
            "resultBytes": 12,
            "staleCallbacks": 0,
            "callbacks": 1,
            "oldToken": [1, 1],
            "newToken": [1, 2],
            "outputLine": (
                "V04 OK vectors=22 staleCallbacks=0 callbacks=1 "
                "pointerBits=64 batch=48 result=12 instance=1/1->1/2"
            ),
        },
        "lifecycle": {
            "paused": True,
            "resumed": True,
            "destroyed": True,
            "sameProcess": True,
            "initialToken": "1/3",
            "resumedToken": "1/6",
            "staleReplaysAttempted": 2,
            "staleReplaysRejected": 2,
            "staleCallbacksDelivered": 0,
            "liveCallbacksDelivered": 1,
        },
    }


def _write_receipt(path: Path, data: dict) -> str:
    raw = (json.dumps(data, sort_keys=True, separators=(",", ":")) + "\n").encode("utf-8")
    path.write_bytes(raw)
    return _sha_bytes(raw)


class ProbeDirectoryChecksTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_valid_probe_dir_passes_offline_only(self):
        probe = _write_probe_dir(self.root, "valid-probe")
        res = cp.run_check(probe_dir=probe)
        self.assertEqual(res["schema"], cp.REPORT_SCHEMA)
        self.assertEqual(res["status"], "PASSED_OFFLINE_ONLY")
        self.assertEqual(res["deviceExecution"], "not_run")
        self.assertTrue(res["macHandoffRequired"])
        self.assertEqual(res["probe"]["csproj"]["runtimeIdentifier"], "ios-arm64")
        self.assertTrue(res["probe"]["csproj"]["publishAot"])
        self.assertFalse(res["probe"]["csproj"]["useInterpreter"])

    def test_single_scene_manifest_rejects_wrong_delegate_duplicate_or_corrupt_input(self):
        probe = _write_probe_dir(self.root, "manifest")
        manifest = probe / "Info.plist"
        original = manifest.read_bytes()
        data = plistlib.loads(original)
        scene = data["UIApplicationSceneManifest"]
        configs = scene["UISceneConfigurations"]["UIWindowSceneSessionRoleApplication"]
        bad = [b"<?xml version='1.0'?><plist>", b"bplist00", plistlib.dumps({})]
        scene["UIApplicationSupportsMultipleScenes"] = True
        bad.append(plistlib.dumps(data))
        scene["UIApplicationSupportsMultipleScenes"] = False
        configs.append(dict(configs[0]))
        bad.append(plistlib.dumps(data))
        configs.pop()
        configs[0]["UISceneDelegateClassName"] = "AppDelegate"
        bad.append(plistlib.dumps(data))
        for i, content in enumerate(bad):
            with self.subTest(i=i), self.assertRaisesRegex(cp.IosProbeCheckError, "Info.plist"):
                manifest.write_bytes(content)
                cp.run_check(probe_dir=probe)
        manifest.write_bytes(original)
        self.assertEqual(cp.run_check(probe_dir=probe)["probe"]["scene"]["delegate"], "ProbeSceneDelegate")

    def test_csproj_negative_mutations_and_restore(self):
        mutations = [
            ("missing_manifest", 'Include="Info.plist"', 'Include="Other.plist"'),
            ("publish_aot_false", "<PublishAot>true</PublishAot>", "<PublishAot>false</PublishAot>"),
            ("interpreter_true", "<UseInterpreter>false</UseInterpreter>", "<UseInterpreter>true</UseInterpreter>"),
            ("simulator_rid", "<RuntimeIdentifier>ios-arm64</RuntimeIdentifier>", "<RuntimeIdentifier>iossimulator-arm64</RuntimeIdentifier>"),
            ("os_14", "<SupportedOSPlatformVersion>15.0</SupportedOSPlatformVersion>", "<SupportedOSPlatformVersion>14.0</SupportedOSPlatformVersion>"),
            ("os_17_drift", "<SupportedOSPlatformVersion>15.0</SupportedOSPlatformVersion>", "<SupportedOSPlatformVersion>17.0</SupportedOSPlatformVersion>"),
            ("wrong_tfm", "<TargetFramework>net10.0-ios</TargetFramework>", "<TargetFramework>net9.0-ios</TargetFramework>"),
            ("trimmed_false", "<PublishTrimmed>true</PublishTrimmed>", "<PublishTrimmed>false</PublishTrimmed>"),
            ("dynamic_framework", "<Kind>Static</Kind>", "<Kind>Framework</Kind>"),
            ("dylib_ref", "$(NovaProbeLibrary)", "libnova_transport.dylib"),
            ("mtouch_interp", "<Nullable>enable</Nullable>", "<Nullable>enable</Nullable><MtouchInterpreter>all</MtouchInterpreter>"),
            ("no_transport", '<Compile Include="../shared/Transport.cs" Link="Transport.cs" />', ""),
            ("no_direct_pinvoke", '<DirectPInvoke Include="nova_transport" />\n    <DirectPInvoke Include="__Internal" />', ""),
            ("no_transport_binding", '<DirectPInvoke Include="nova_transport" />', ""),
            ("no_internal_binding", '<DirectPInvoke Include="__Internal" />', ""),
        ]
        probe = _write_probe_dir(self.root, "mut-csproj")
        for tag, old, new in mutations:
            with self.subTest(tag=tag):
                mutated = _GOOD_CSPROJ.replace(old, new)
                self.assertNotEqual(mutated, _GOOD_CSPROJ, f"mutation {tag} did not apply")
                (probe / "NovaIosProbe.csproj").write_text(mutated, encoding="utf-8")
                with self.assertRaises(cp.IosProbeCheckError):
                    cp.check_probe_dir(probe)
                # Restore and confirm clean pass
                (probe / "NovaIosProbe.csproj").write_text(_GOOD_CSPROJ, encoding="utf-8")
                cp.check_probe_dir(probe)

    def test_program_cs_and_readme_negative_mutations_and_restore(self):
        probe = _write_probe_dir(self.root, "mut-prog")
        for tag, replacement in (
            ("missing_transport_run", _GOOD_PROGRAM_CS.replace("Transport.Run()", "0")),
            ("missing_unmanaged_attr", _GOOD_PROGRAM_CS.replace("[UnmanagedCallersOnly", "// removed")),
            ("missing_dispatch", _GOOD_PROGRAM_CS.replace("NovaProbeDispatch", "OtherFn")),
            ("reflection_emit", _GOOD_PROGRAM_CS + "\n// ok\nvar x = typeof(System.Reflection.Emit.DynamicMethod);\n"),
            ("assembly_load", _GOOD_PROGRAM_CS + "\nvar a = System.Reflection.Assembly.LoadFrom(\"x.dll\");\n"),
            ("dlopen_call", _GOOD_PROGRAM_CS + "\nvar h = dlopen(\"libfoo.dylib\");\n"),
        ):
            with self.subTest(tag=tag):
                (probe / "Program.cs").write_text(replacement, encoding="utf-8")
                with self.assertRaises(cp.IosProbeCheckError):
                    cp.check_probe_dir(probe)
                (probe / "Program.cs").write_text(_GOOD_PROGRAM_CS, encoding="utf-8")
                cp.check_probe_dir(probe)

        # Stray .dylib in probe dir rejected
        stray = probe / "libbad.dylib"
        stray.write_bytes(b"bad")
        with self.assertRaisesRegex(cp.IosProbeCheckError, "forbidden dynamic artifact"):
            cp.check_probe_dir(probe)
        stray.unlink()

        # README missing MAC-HANDOFF-REQUIRED or broken relative link rejected
        (probe / "README.md").write_text("# LBPORT-03\nADR-0031\n", encoding="utf-8")
        with self.assertRaisesRegex(cp.IosProbeCheckError, "MAC-HANDOFF-REQUIRED"):
            cp.check_probe_dir(probe)
        (probe / "README.md").write_text(_GOOD_README + "\n[broken](does_not_exist.md)\n", encoding="utf-8")
        with self.assertRaisesRegex(cp.IosProbeCheckError, "broken relative link"):
            cp.check_probe_dir(probe)
        (probe / "README.md").write_text(_GOOD_README, encoding="utf-8")
        cp.check_probe_dir(probe)


class ProbeReceiptVerificationTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_valid_receipt_with_pin_passes(self):
        rpath = self.root / "receipt.json"
        pin = _write_receipt(rpath, _sample_receipt())
        res = cp.check_probe_receipt(rpath, pin=pin)
        self.assertEqual(res["schema"], cp.RECEIPT_SCHEMA)
        self.assertEqual(res["vectors"], 22)
        self.assertEqual(res["staleCallbacksDelivered"], 0)
        self.assertEqual(res["liveCallbacksDelivered"], 1)

    def test_strict_json_pin_duplicate_keys_and_non_finite_rejected(self):
        rpath = self.root / "bad.json"
        pin = _write_receipt(rpath, _sample_receipt())
        with self.assertRaisesRegex(cp.IosProbeCheckError, "SHA-256 mismatch"):
            cp.check_probe_receipt(rpath, pin="0" * 64)

        rpath.write_text('{"schema":"nova.library.managed.ios.probe.v1","schema":"dup"}', encoding="utf-8")
        with self.assertRaisesRegex(cp.IosProbeCheckError, "duplicate JSON key"):
            cp.check_probe_receipt(rpath)

        rpath.write_text('{"schema":"nova.library.managed.ios.probe.v1","x":NaN}', encoding="utf-8")
        with self.assertRaisesRegex(cp.IosProbeCheckError, "non-finite JSON constant"):
            cp.check_probe_receipt(rpath)

        # Restore
        pin2 = _write_receipt(rpath, _sample_receipt())
        self.assertEqual(pin, pin2)
        cp.check_probe_receipt(rpath, pin=pin2)

    def test_build_and_physical_device_policy_rejections_and_restore(self):
        rpath = self.root / "policy.json"

        def mutate_and_reject(label: str, mutator):
            data = copy.deepcopy(_sample_receipt())
            mutator(data)
            _write_receipt(rpath, data)
            with self.subTest(label=label), self.assertRaises(cp.IosProbeCheckError):
                cp.check_probe_receipt(rpath)
            _write_receipt(rpath, _sample_receipt())
            cp.check_probe_receipt(rpath)

        mutate_and_reject("publishAot_false", lambda d: d["build"].__setitem__("publishAot", False))
        mutate_and_reject("publishAot_int", lambda d: d["build"].__setitem__("publishAot", 1))
        mutate_and_reject("useInterpreter_true", lambda d: d["build"].__setitem__("useInterpreter", True))
        mutate_and_reject("rid_simulator", lambda d: d["build"].__setitem__("runtimeIdentifier", "iossimulator-arm64"))
        mutate_and_reject("min_os_14", lambda d: d["build"].__setitem__("supportedOSPlatformVersion", "14.0"))
        mutate_and_reject("xcode_26", lambda d: d["build"].__setitem__("xcodeVersion", "26.4"))
        mutate_and_reject("static_false", lambda d: d["build"].__setitem__("staticOnly", False))

        mutate_and_reject("isSimulator_true", lambda d: d["device"].__setitem__("isSimulator", True))
        mutate_and_reject("isPhysical_false", lambda d: d["device"].__setitem__("isPhysical", False))
        mutate_and_reject("platform_simulator", lambda d: d["device"].__setitem__("platform", "iPhoneSimulator"))
        mutate_and_reject("arch_x64", lambda d: d["device"].__setitem__("architecture", "x86_64"))
        mutate_and_reject("ios_14_8", lambda d: d["device"].__setitem__("osVersion", "14.8"))
        mutate_and_reject("ipad_mini_4_apple2", lambda d: d["device"].__setitem__("modelIdentifier", "iPad5,1"))
        mutate_and_reject("gpu_apple2", lambda d: d["device"].__setitem__("gpuFamily", "Apple2"))
        mutate_and_reject("udid_booted", lambda d: d["device"].__setitem__("udid", "booted"))
        mutate_and_reject("udid_sim", lambda d: d["device"].__setitem__("udid", "00000000-0000-0000-0000-000000000000"))
        for value in ("iPad Air 2", "iPhone6,1", "iPad4,9", "iPad5,1 Extra", "MacBookPro18,1"):
            mutate_and_reject(value, lambda d: d["device"].__setitem__("modelIdentifier", value))
        for value in ("<实际设备标识>", "00000000", "0" * 40, "00000000-0000000000000000"):
            mutate_and_reject(value, lambda d: d["device"].__setitem__("udid", value))
        legacy = _sample_receipt()
        legacy["device"].update(udid="a1" * 20, modelIdentifier="iPad6,3", gpuFamily="Apple3")
        cp.check_probe_receipt(rpath, pin=_write_receipt(rpath, legacy))

    def test_v04_transport_parity_and_stale_callback_rejections(self):
        rpath = self.root / "v04.json"

        def mutate_and_reject(label: str, mutator):
            data = copy.deepcopy(_sample_receipt())
            mutator(data)
            _write_receipt(rpath, data)
            with self.subTest(label=label), self.assertRaises(cp.IosProbeCheckError):
                cp.check_probe_receipt(rpath)

        mutate_and_reject("vectors_21", lambda d: d["transport"].__setitem__("vectors", 21))
        mutate_and_reject("pointer_32", lambda d: d["transport"].__setitem__("pointerBits", 32))
        mutate_and_reject("batch_40", lambda d: d["transport"].__setitem__("batchBytes", 40))
        mutate_and_reject("result_16", lambda d: d["transport"].__setitem__("resultBytes", 16))
        mutate_and_reject("stale_cb_1", lambda d: d["transport"].__setitem__("staleCallbacks", 1))
        mutate_and_reject("live_cb_0", lambda d: d["transport"].__setitem__("callbacks", 0))
        mutate_and_reject("live_cb_bool", lambda d: d["transport"].__setitem__("callbacks", True))
        mutate_and_reject("same_token", lambda d: d["transport"].__setitem__("newToken", [1, 1]))
        mutate_and_reject("zero_token", lambda d: d["transport"].__setitem__("oldToken", [0, 1]))
        mutate_and_reject("overflow_token", lambda d: d["transport"].__setitem__("newToken", [1, 4294967296]))
        mutate_and_reject(
            "line_token_mismatch",
            lambda d: d["transport"].__setitem__(
                "outputLine",
                "V04 OK vectors=22 staleCallbacks=0 callbacks=1 pointerBits=64 batch=48 result=12 instance=1/1->1/9",
            ),
        )
        mutate_and_reject(
            "line_prefix_tamper",
            lambda d: d["transport"].__setitem__("outputLine", "FAIL " + d["transport"]["outputLine"]),
        )

        # Lifecycle stale-callback rejections
        mutate_and_reject("lifecycle_stale_leaked", lambda d: d["lifecycle"].__setitem__("staleCallbacksDelivered", 1))
        mutate_and_reject("lifecycle_replay_unrejected", lambda d: d["lifecycle"].__setitem__("staleReplaysRejected", 1))
        mutate_and_reject("lifecycle_replays_lt_2", lambda d: (
            d["lifecycle"].__setitem__("staleReplaysAttempted", 1),
            d["lifecycle"].__setitem__("staleReplaysRejected", 1),
        ))
        mutate_and_reject("lifecycle_same_token", lambda d: d["lifecycle"].__setitem__("resumedToken", "1/3"))
        mutate_and_reject("lifecycle_live_0", lambda d: d["lifecycle"].__setitem__("liveCallbacksDelivered", 0))
        mutate_and_reject("lifecycle_not_destroyed", lambda d: d["lifecycle"].__setitem__("destroyed", False))
        mutate_and_reject("lifecycle_diff_process", lambda d: d["lifecycle"].__setitem__("sameProcess", False))


class DeviceLogTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.log = self.root / "device.log"
        self.metadata = self.root / "metadata.json"
        self.receipt = self.root / "receipt.json"
        sample = _sample_receipt()
        self.build = dict(sample["build"], applicationId="org.novaengine.lbport03")
        _write_receipt(self.metadata, {"build": self.build, "device": sample["device"]})
        first = sample["transport"]["outputLine"]
        self.messages = [
            "create .NET 10.0.1 Arm64 ptrBits=64",
            first,
            "ready V04 token=1/3",
            "paused token=1/3",
            first.replace("1/1->1/2", "1/4->1/5"),
            "resumed V04 token=1/6 stale=0 callbacks=1 attempted=2 rejected=2",
            "paused token=1/6",
            "destroyed",
        ]
        self.lines = [f"[console] NOVA_LB03 org.novaengine.lbport03 123 {msg}" for msg in self.messages]
        self.lines.insert(4, "[console] NOVA_LB03 org.novaengine.lbport03 123 scene background")
        self.write_log(self.lines)

    def write_log(self, lines):
        self.log.write_bytes("\r\n".join(["launching", *lines, ""]).encode())

    def cli(self, *args, expected=0):
        proc = subprocess.run(
            [sys.executable, "-B", str(_HERE / "check_probe.py"), "--json", *map(str, args)],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(proc.returncode, expected, proc.stderr)
        return json.loads(proc.stderr if expected else proc.stdout)

    @unittest.skipUnless(shutil.which("pwsh"), "PowerShell 7 required for isolated C# callback test")
    def test_wrong_serial_does_not_consume_live_callback(self):
        # Compile the actual UCO callback without UIKit and call it through its Cdecl pointer.
        source = (_HERE.parents[3] / "probes/library_managed/ios/Program.cs").read_text("utf-8")
        method = re.search(r"    \[UnmanagedCallersOnly.*?private static uint Count\(.*?\n    }", source, re.S)
        self.assertIsNotNone(method)
        constants = re.findall(r"private const uint (?:Ok|Stale) = \d+;", source)
        harness = """
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
public static unsafe class CallbackTest {
""" + "\n".join(constants) + method.group() + """
    public static string Run() {
        delegate* unmanaged[Cdecl]<nint, uint, uint, uint, uint> dispatch = &Count;
        uint calls = 0;
        uint wrong = dispatch((nint)(&calls), 1, 6, 2);
        uint afterWrong = calls;
        uint live = dispatch((nint)(&calls), 1, 6, 1);
        return $"{wrong}/{afterWrong} {live}/{calls}";
    }
}
"""
        proc = subprocess.run(
            ["pwsh", "-NoProfile", "-NonInteractive", "-Command",
             "$ErrorActionPreference='Stop'; Add-Type -TypeDefinition ([Console]::In.ReadToEnd()) "
             "-CompilerOptions '/unsafe'; [CallbackTest]::Run()"],
            input=harness, capture_output=True, text=True, check=False,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(proc.stdout.strip(), "3/0 0/1")

    def test_emit_and_replay_pinned_receipt(self):
        args = ("--metadata", self.metadata, "--device-log", self.log, "--emit-receipt", self.receipt)
        result = self.cli(*args)
        data = json.loads(self.receipt.read_bytes())
        self.assertEqual(data["transport"], _sample_receipt()["transport"])
        self.assertEqual(data["lifecycle"], _sample_receipt()["lifecycle"])
        self.assertEqual(data["capture"]["resumedTransport"]["outputLine"], self.messages[4])
        self.assertEqual(data["capture"]["logSha256"], _sha_bytes(self.log.read_bytes()))
        self.assertEqual(data["capture"]["pid"], 123)
        pin = _sha_bytes(self.receipt.read_bytes())
        self.assertEqual(result["receipt"]["receiptSha256"], pin)
        replay = ("--receipt", self.receipt, "--pin", pin, "--device-log", self.log)
        self.assertEqual(self.cli(*replay), result)
        self.assertEqual(result["status"], "PASSED_OFFLINE_ONLY")
        self.assertTrue(result["macHandoffRequired"])
        self.assertNotIn(data["device"]["udid"], json.dumps(result))
        self.cli(*args, expected=1)
        self.cli("--receipt", self.receipt, expected=1)
        self.write_log(["different prefix", *self.lines])
        self.cli(*replay, expected=1)
        self.write_log(self.lines)
        self.assertEqual(self.cli(*replay), result)
        data["capture"]["resumedTransport"]["callbacks"] = True
        _write_receipt(self.receipt, data)
        self.cli("--receipt", self.receipt, "--device-log", self.log, expected=1)

    def test_host_transcript_cannot_be_device_evidence(self):
        # The transport body is shared. The device reader still requires its own header and identity.
        host = ["create .NET 11.0.1 X64 ptrBits=64", *self.messages[1:]]
        self.write_log(["HOST " + line for line in host])
        with self.assertRaises(cp.IosProbeCheckError):
            cp.read_device_log(self.log, self.build["applicationId"])
        self.write_log([self.lines[0].replace(self.messages[0], host[0]), *self.lines[1:]])
        with self.assertRaises(cp.IosProbeCheckError):
            cp.read_device_log(self.log, self.build["applicationId"])
        self.assertEqual(cp.parse_lifecycle(host[1:])["lifecycle"], _sample_receipt()["lifecycle"])
        with self.assertRaises(cp.IosProbeCheckError):
            cp.parse_lifecycle(host[1:-1])

    def test_early_termination_requires_an_independent_session_token(self):
        import run_host

        def transcript(token):
            return "\n".join([
                "HOST create .NET 10.0.1 X64 ptrBits=64", "HOST " + self.messages[1],
                f"HOST ready V04 token={token}", f"HOST paused token={token}",
                "HOST FAIL incomplete lifetime", "HOST capacity restored=64",
            ])

        for retired in ("1/1", "1/2"):
            with self.subTest(token=retired), self.assertRaisesRegex(ValueError, "retired"):
                run_host.verify_transcript("incomplete", transcript(retired))
        self.assertEqual(run_host.verify_transcript("incomplete", transcript("1/3"))["rejected"],
                         "FAIL incomplete lifetime")

    def test_reject_incomplete_or_mixed_capture_then_recover(self):
        for index, old, new in (
            (0, "Arm64", "X64"), (0, ".NET 10.0.1", ".NET 9.0.1"),
            (0, ".NET 10.0.1", "arbitrary"), (1, "vectors=22", "vectors=21"),
            (2, "123", "124"), (3, "1/3", "1/4"), (4, "background", "inactive"),
            (4, "123", "124"), (5, "1/4", "1/2"), (5, "batch=48", "batch=40"),
            (6, "1/6", "1/3"), (6, "stale=0", "stale=1"), (6, "callbacks=1", "callbacks=0"),
            (6, "attempted=2", "attempted=3"), (6, "rejected=2", "rejected=1"),
            (6, " attempted=2 rejected=2", ""), (7, "1/6", "1/3"),
            (8, "lbport03", "other"), (8, "destroyed", "FAIL incomplete lifetime"),
        ):
            lines = self.lines.copy()
            lines[index] = lines[index].replace(old, new)
            with self.subTest(index=index, replacement=new), self.assertRaises(cp.IosProbeCheckError):
                self.write_log(lines)
                cp.read_device_log(self.log, self.build["applicationId"])
        for lines in (self.lines[:-1], self.lines * 2, self.lines[::-1],
                      self.lines + ["NOVA_LB03 FAIL"], self.lines[:4] + self.lines[5:],
                      self.lines[:4] + self.lines[4:6][::-1] + self.lines[6:],
                      self.lines[:4] + self.lines[4:5] + self.lines[4:]):
            self.write_log(lines)
            with self.assertRaises(cp.IosProbeCheckError):
                cp.read_device_log(self.log, self.build["applicationId"])
        args = ("--metadata", self.metadata, "--device-log", self.log, "--emit-receipt", self.receipt)
        self.cli(*args, expected=1)
        self.assertFalse(self.receipt.exists())
        self.write_log(self.lines)
        self.cli(*args)


class PathSafetyAndCliTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_drive_relative_paths_rejected(self):
        for bad in ("C:receipt.json", "D:probe", "subdir/C:bad.json"):
            with self.subTest(bad=bad):
                with self.assertRaisesRegex(cp.IosProbeCheckError, "drive-relative|colon"):
                    cp.check_safe_path(bad, label="test-path")

    def test_pre_resolve_symlink_or_ntfs_junction_rejected(self):
        real_probe = _write_probe_dir(self.root, "real-probe")
        alias_dir = self.root / "alias-probe"
        created = False
        if sys.platform == "win32":
            proc = subprocess.run(
                ["cmd", "/c", "mklink", "/J", str(alias_dir), str(real_probe)],
                capture_output=True, text=True, check=False,
            )
            created = proc.returncode == 0
        else:
            os.symlink(real_probe, alias_dir, target_is_directory=True)
            created = True

        self.assertTrue(created, "failed to create test junction/symlink")
        with self.assertRaisesRegex(cp.IosProbeCheckError, "symlink or reparse point"):
            cp.check_probe_dir(alias_dir)
        # Also rejected as an ancestor of --receipt and --out
        rpath = real_probe / "r.json"
        _write_receipt(rpath, _sample_receipt())
        with self.assertRaisesRegex(cp.IosProbeCheckError, "symlink or reparse point"):
            cp.check_probe_receipt(alias_dir / "r.json")
        with self.assertRaisesRegex(cp.IosProbeCheckError, "symlink or reparse point"):
            cp._write_exclusive_json(alias_dir / "out.json", {"ok": True})

    def test_cli_probe_dir_receipt_and_exclusive_out(self):
        probe = _write_probe_dir(self.root, "cli-probe")
        rpath = self.root / "cli-receipt.json"
        pin = _write_receipt(rpath, _sample_receipt())
        out_json = self.root / "report.json"

        proc = subprocess.run(
            [
                sys.executable, "-B", str(_HERE / "check_probe.py"),
                "--probe-dir", str(probe),
                "--receipt", str(rpath),
                "--pin", pin,
                "--out", str(out_json),
                "--json",
            ],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        payload = json.loads(proc.stdout)
        self.assertEqual(payload["status"], "PASSED_OFFLINE_ONLY")
        self.assertEqual(payload["deviceExecution"], "receipt_verified_offline")
        self.assertEqual(json.loads(out_json.read_text("utf-8")), payload)

        # Exclusive write refuses overwriting an existing --out file
        proc2 = subprocess.run(
            [
                sys.executable, "-B", str(_HERE / "check_probe.py"),
                "--probe-dir", str(probe),
                "--out", str(out_json),
            ],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(proc2.returncode, 1)
        self.assertIn("already exists", proc2.stderr)

        # Bad pin returns exit 1
        proc3 = subprocess.run(
            [
                sys.executable, "-B", str(_HERE / "check_probe.py"),
                "--receipt", str(rpath),
                "--pin", "f" * 64,
            ],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(proc3.returncode, 1)


if __name__ == "__main__":
    unittest.main()
