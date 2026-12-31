"""Offline contract & negative tests for LBPORT-04 Android CoreCLR ARM64 probe.

Audits probes/library_managed/android/{NovaAndroid.csproj,MainActivity.cs},
probes/library_managed/shared/{Transport.cs,nova_transport.cpp},
tests/library/managed/android/run_android.py, and SPEC-010 evidence tables
completely offline. The ledger checks require independent device evidence for
LBPORT-04. The mock runs below cannot supply that evidence.
"""
from __future__ import annotations

import argparse
import contextlib
import hashlib
import importlib.util
import io
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import xml.etree.ElementTree as ET
import zipfile

_HERE = Path(__file__).resolve().parent
_REPO_ROOT = _HERE.parents[3]
_PROBE_ANDROID_DIR = _REPO_ROOT / "probes/library_managed/android"
_PROBE_SHARED_DIR = _REPO_ROOT / "probes/library_managed/shared"
_RUN_ANDROID_PY = _HERE / "run_android.py"
_CHECK_STL_PY = _REPO_ROOT / "scripts/library/check_lib_stl.py"
_CHECK_EVIDENCE_PY = _REPO_ROOT / "scripts/library/check_lib_evidence.py"


def _load_module(mod_name: str, path: Path):
    spec = importlib.util.spec_from_file_location(mod_name, path)
    if spec is None or spec.loader is None:
        raise ImportError(f"cannot load module {mod_name} from {path}")
    module = importlib.util.module_from_spec(spec)
    sys.modules[mod_name] = module
    spec.loader.exec_module(module)
    return module


run_android = _load_module("_nova_lbport04_run_android", _RUN_ANDROID_PY)
evidence = _load_module("_nova_lbport04_evidence", _CHECK_EVIDENCE_PY)


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _make_probe_build_dir(
    root: Path,
    *,
    package: str = "org.novaengine.lbport04.run0123456789ab",
    apk_rel: str | None = None,
    apk_bytes: bytes | None = None,
    override_sha: str | None = None,
) -> tuple[Path, Path, dict]:
    out = root / "probe_run"
    if apk_rel is None:
        apk_rel = f"android/bin/Debug/net10.0-android/android-arm64/{package}-Signed.apk"
    apk_path = out / apk_rel
    apk_path.parent.mkdir(parents=True, exist_ok=True)
    if apk_bytes is None:
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, "w", compression=zipfile.ZIP_STORED) as zf:
            zf.writestr("lib/arm64-v8a/libnova_transport.so", b"\x7fELF\x02\x01" + b"\x00" * 58)
            zf.writestr("lib/arm64-v8a/libcoreclr.so", b"\x7fELF\x02\x01" + b"\x00" * 58)
        apk_bytes = buf.getvalue()
    apk_path.write_bytes(apk_bytes)
    manifest = {
        "package": package,
        "apk": apk_rel,
        "bytes": len(apk_bytes),
        "sha256": override_sha or _sha256_bytes(apk_bytes),
        "native": _sha256_bytes(b"\x7fELF\x02\x01" + b"\x00" * 58),
    }
    (out / "build.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    return out, apk_path, manifest


class _MockProbeAdb:
    """Deterministic offline ADB simulator for run_android.verify()."""

    def __init__(
        self,
        *,
        serial: str = "R5CT_PHYS_ARM64",
        port: str = "5037",
        abi: str = "arm64-v8a",
        qemu: str = "0",
        already_installed: bool = False,
        install_ok: bool = True,
        uninstall_ok: bool = True,
        pid_initial: str = "4321",
        pid_after_resume: str | None = None,
        framework: str = ".NET 10.0.14",
        arch: str = "Arm64",
        ready_token: str = "1/1",
        pause1_token: str | None = None,
        resumed_token: str = "1/2",
        pause2_token: str | None = None,
        stale_callbacks: int = 0,
        live_callbacks: int = 1,
        inject_fail_line: str | None = None,
    ) -> None:
        self.serial = serial
        self.port = port
        self.abi = abi
        self.qemu = qemu
        self.already_installed = already_installed
        self.install_ok = install_ok
        self.uninstall_ok = uninstall_ok
        self.pid_initial = pid_initial
        self.pid_after_resume = pid_after_resume or pid_initial
        self.framework = framework
        self.arch = arch
        self.ready_token = ready_token
        self.pause1_token = pause1_token or ready_token
        self.resumed_token = resumed_token
        self.pause2_token = pause2_token or resumed_token
        self.stale_callbacks = stale_callbacks
        self.live_callbacks = live_callbacks
        self.inject_fail_line = inject_fail_line

        self.commands: list[list[str]] = []
        self.installed = False
        self.uninstalled = False
        self._package = ""
        self._nonce = ""
        self._stage = 0
        self._lines: list[str] = []

    def _emit(self, pid: str, msg: str) -> None:
        self._lines.append(f"{self._package}/{self._nonce} {pid} {msg}")

    def __call__(self, log, *raw_args, timeout=120) -> str:
        cmd = [str(a) for a in raw_args]
        self.commands.append(cmd)
        # Every ADB call must target explicit -P <port> -s <serial>.
        if cmd[1:5] != ["-P", self.port, "-s", self.serial]:
            raise AssertionError(f"missing explicit -P/-s targeting in {cmd}")
        args = cmd[5:]

        if args == ["version"]:
            return "Android Debug Bridge version 1.0.41\n"
        if args == ["get-state"]:
            return "device\n"
        if args[:2] == ["shell", "getprop"]:
            prop = args[2]
            values = {
                "ro.product.model": "22041216C",
                "ro.product.manufacturer": "Redmi",
                "ro.hardware": "mt6895",
                "ro.build.version.release": "14",
                "ro.build.version.sdk": "34",
                "ro.build.fingerprint": "Redmi/xaga/xaga:14/UP1A/1:user/release-keys",
                "ro.product.cpu.abi": self.abi,
                "ro.kernel.qemu": self.qemu,
            }
            return values.get(prop, "") + "\n"
        if args[:4] == ["shell", "pm", "list", "packages"]:
            pkg = args[4]
            self._package = pkg
            return f"package:{pkg}\n" if self.already_installed else ""
        if args[:2] == ["install", "-t"]:
            if self.install_ok:
                self.installed = True
                return "Performing Streamed Install\nSuccess\n"
            return "Failure [INSTALL_FAILED_TEST_ONLY]\n"
        if args[0] == "uninstall":
            self.uninstalled = True
            return "Success\n" if self.uninstall_ok else "Failure [DELETE_FAILED_INTERNAL_ERROR]\n"
        if args[-1] == "android.intent.category.HOME":
            self._stage = 2
            self._emit(self.pid_initial, f"paused token={self.pause1_token}")
            return "Status: ok\nComplete\n"
        if args[:3] == ["shell", "am", "start"]:
            if "--es" in args:
                nonce_idx = args.index("--es") + 2
                self._nonce = args[nonce_idx]
                self._stage = 1
                self._emit(self.pid_initial, f"create {self.framework} {self.arch}")
                self._emit(self.pid_initial, f"ready V04 token={self.ready_token}")
                if self.inject_fail_line:
                    self._emit(self.pid_initial, self.inject_fail_line)
            else:
                self._stage = 3
                self._emit(
                    self.pid_after_resume,
                    f"resumed V04 token={self.resumed_token} stale={self.stale_callbacks} callbacks={self.live_callbacks}",
                )
                self._emit(self.pid_after_resume, f"paused token={self.pause2_token}")
                self._emit(self.pid_after_resume, "destroyed")
            return "Status: ok\nComplete\n"
        if args[:2] == ["shell", "pidof"]:
            return f"{self.pid_initial}\n"
        if args[:3] == ["shell", "input", "keyevent"] and args[3] == "KEYCODE_HOME":
            self._stage = 2
            self._emit(self.pid_initial, f"paused token={self.pause1_token}")
            return ""
        if args[:2] == ["logcat", "-d"]:
            return "\n".join(self._lines) + ("\n" if self._lines else "")

        raise AssertionError(f"unexpected mock adb args: {args}")


class CoreClrAndroidProbeConfigTests(unittest.TestCase):
    """Verify CoreCLR ARM64 .csproj config, offline NuGet isolation, and ADR-0012 zero-STL."""

    def test_nova_android_csproj_coreclr_arm64_settings(self):
        csproj_path = _PROBE_ANDROID_DIR / "NovaAndroid.csproj"
        self.assertTrue(csproj_path.is_file())
        tree = ET.parse(csproj_path)
        root = tree.getroot()
        self.assertEqual(root.tag, "Project")
        self.assertEqual(root.attrib.get("Sdk"), "Microsoft.NET.Sdk")

        props: dict[str, str] = {}
        for pg in root.findall("PropertyGroup"):
            for child in pg:
                props[child.tag] = (child.text or "").strip()

        self.assertEqual(props.get("TargetFramework"), "net10.0-android")
        self.assertEqual(props.get("RuntimeIdentifier"), "android-arm64")
        self.assertEqual(props.get("OutputType"), "Exe")
        self.assertEqual(props.get("SupportedOSPlatformVersion"), "29.0")
        self.assertEqual(props.get("ApplicationId"), "org.novaengine.lbport04")
        # CoreCLR is mandatory; Mono is forbidden for LBPORT-04.
        self.assertEqual(props.get("UseMonoRuntime"), "false")
        self.assertEqual(props.get("AndroidPackageFormats"), "apk")
        self.assertEqual(props.get("EmbedAssembliesIntoApk"), "true")
        self.assertEqual(props.get("AllowUnsafeBlocks"), "true")

        # Shared Transport.cs link & arm64-v8a native probe library binding.
        compile_includes = {el.attrib.get("Include"): el.attrib.get("Link") for el in root.findall(".//Compile")}
        self.assertEqual(compile_includes.get("../shared/Transport.cs"), "Transport.cs")
        self.assertTrue((_PROBE_SHARED_DIR / "Transport.cs").is_file())

        native_libs = root.findall(".//AndroidNativeLibrary")
        self.assertEqual(len(native_libs), 1)
        self.assertEqual(native_libs[0].attrib.get("Include"), "$(NovaProbeLibrary)")
        self.assertEqual(native_libs[0].attrib.get("Abi"), "arm64-v8a")

    def test_run_android_offline_nuget_and_arm64_build_contracts(self):
        src = _RUN_ANDROID_PY.read_text(encoding="utf-8")

        # Offline NuGet & isolated build environment keys.
        for env_key in (
            "NUGET_PACKAGES",
            "NUGET_HTTP_CACHE_PATH",
            "ANDROID_USER_HOME",
            "DOTNET_CLI_HOME",
            "DOTNET_CLI_TELEMETRY_OPTOUT",
            "DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE",
        ):
            self.assertIn(f'"{env_key}"', src, f"missing isolated env key {env_key} in run_android.py")

        # Build server isolation & explicit license/keystore handling.
        self.assertIn("--disable-build-servers", src)
        self.assertIn("-p:AcceptAndroidSdkLicenses=false", src)
        self.assertIn("-p:_ApkDebugKeyStore=", src)
        self.assertIn("-t:SignAndroidPackage", src)

        # Native probe cross-compile ABI & zero-libstdc++/libc++ verification.
        self.assertIn("--target=aarch64-linux-android29", src)
        self.assertIn("-fno-exceptions", src)
        self.assertIn("-fno-rtti", src)
        self.assertIn("-Wl,--no-undefined,--exclude-libs,ALL,-soname,libnova_transport.so", src)
        self.assertIn('"EM_AARCH64" not in elf or "libc++" in elf or "NovaProbeDispatch" not in elf', src)
        self.assertIn('"lib/arm64-v8a/libnova_transport.so"', src)
        self.assertIn('"lib/arm64-v8a/libcoreclr.so"', src)

        # Honest build output never claims device execution.
        self.assertIn("Device evidence still required.", src)

    def test_nova_transport_cpp_zero_stl_compliance(self):
        self.assertTrue(_CHECK_STL_PY.is_file())
        proc = subprocess.run(
            [
                sys.executable, "-B", str(_CHECK_STL_PY), "--json",
                "--root", str(_REPO_ROOT),
                "--target", "probes/library_managed/shared/nova_transport.cpp",
            ],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        report = json.loads(proc.stdout)
        self.assertTrue(report["ok"])
        self.assertEqual(report["files_scanned"], 1)
        self.assertEqual(report["violation_count"], 0)


class ManagedAndroidActivityLifecycleAndInteropTests(unittest.TestCase):
    """Verify MainActivity.cs, Transport.cs, and nova_transport.cpp C ABI & lifecycle invariants."""

    def test_main_activity_pause_resume_and_stale_callback_rejection_contract(self):
        activity_cs = (_PROBE_ANDROID_DIR / "MainActivity.cs").read_text(encoding="utf-8")
        transport_cs = (_PROBE_SHARED_DIR / "Transport.cs").read_text(encoding="utf-8")
        transport_cpp = (_PROBE_SHARED_DIR / "nova_transport.cpp").read_text(encoding="utf-8")

        # Activity registration & SingleTask launch mode.
        self.assertIn('Name = "org.novaengine.lbport04.MainActivity"', activity_cs)
        self.assertIn("MainLauncher = true", activity_cs)
        self.assertIn("LaunchMode = LaunchMode.SingleTask", activity_cs)
        self.assertIn("Exported = true", activity_cs)
        self.assertIn('private const string Library = "nova_transport";', activity_cs)
        self.assertIn("private const uint Stale = 3;", activity_cs)

        # P/Invoke exports match nova_transport.cpp C exports.
        for fn in ("NovaProbeOpen", "NovaProbeClose", "NovaProbeDispatch"):
            self.assertRegex(
                activity_cs,
                rf"\[DllImport\(Library,\s*CallingConvention\s*=\s*CallingConvention\.Cdecl\)\]\s*"
                rf"private\s+static\s+extern\s+uint\s+{fn}\s*\(",
            )
            self.assertRegex(transport_cpp, rf"NOVA_PROBE_EXPORT\s+(?:uint32_t|void)\s+NOVA_CALL\s+{fn}\s*\(")

        for fn in ("NovaProbeLayout", "NovaProbeVector", "NovaProbeOpen", "NovaProbeClose",
                   "NovaProbeBatch", "NovaProbeDispatch"):
            self.assertIn(fn, transport_cs)
            self.assertIn(fn, transport_cpp)

        # Trimming-safe UnmanagedCallersOnly Cdecl callback passed as platform-sized nint.
        self.assertIn("[UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]", activity_cs)
        self.assertIn("delegate* unmanaged[Cdecl]<nint, uint, uint, uint, uint> completion = &Count;", activity_cs)

        # Lifecycle invariants: duplicate resume guard, stale replay x2 before live dispatch,
        # OnPause closes active token, OnDestroy enforces !active && resumed.
        self.assertIn('if (active) throw new InvalidOperationException("duplicate resume");', activity_cs)
        self.assertIn("int result = Transport.Run();", activity_cs)
        self.assertIn("for (int replay = 0; replay < 2; ++replay)", activity_cs)
        self.assertIn(
            "if (NovaProbeDispatch(previousId, previousGeneration, 1, (nint)(&calls), (nint)completion) != Stale || calls != 0)",
            activity_cs,
        )
        self.assertIn(
            "if (NovaProbeDispatch(id, generation, 1, (nint)(&calls), (nint)completion) != 0 || calls != 1)",
            activity_cs,
        )
        self.assertIn("if (active && NovaProbeClose(id, generation) == 0)", activity_cs)
        self.assertIn('Report(!active && resumed ? "destroyed" : "FAIL incomplete lifetime");', activity_cs)

        # Native dispatch refuses stale generation before touching callback.
        self.assertIn("if (QueryRuntime({id, generation}, info) != Status::Ok)", transport_cpp)
        self.assertIn("return V04_STALE;", transport_cpp)
        self.assertIn("if (info.state != RuntimeState::Ready || info.stopRequested)", transport_cpp)
        self.assertIn("return V04_NOT_READY;", transport_cpp)


class RunAndroidVerifyMockAdbTests(unittest.TestCase):
    """Exercise run_android.verify() directly with mocked ADB across positive/negative/restore cases."""

    def _run_verify(self, out: Path, mock_adb: _MockProbeAdb, *, serial: str | None = None, port: str = "5037") -> tuple[str, str]:
        args = argparse.Namespace(
            adb=Path("adb"),
            pin=_sha256_bytes((out / "build.json").read_bytes()), pause="keyevent",
            port=port,
            serial=serial if serial is not None else mock_adb.serial,
        )
        log = io.StringIO()
        stdout_buf = io.StringIO()
        with contextlib.redirect_stdout(stdout_buf), \
             mock.patch.object(run_android, "run", side_effect=mock_adb), \
             mock.patch.object(run_android.time, "sleep", return_value=None):
            run_android.verify(args, out, log)
        return log.getvalue(), stdout_buf.getvalue()

    def test_valid_physical_arm64_pause_resume_and_clean_uninstall(self):
        with tempfile.TemporaryDirectory() as tmp:
            out, _, manifest = _make_probe_build_dir(Path(tmp))
            adb = _MockProbeAdb(serial="R5CT_PHYS_01", port="5038")
            log_text, out_text = self._run_verify(out, adb, port="5038")

            self.assertIn("LBPORT-04 PASS", log_text)
            self.assertIn("resumed V04 token=1/2 stale=0 callbacks=1", out_text)
            self.assertIn("destroyed", out_text)
            self.assertTrue(adb.installed)
            self.assertTrue(adb.uninstalled)
            # Confirm pause (KEYCODE_HOME), resume (second am start), and clean uninstall all ran.
            self.assertTrue(any(c[5:9] == ["shell", "input", "keyevent", "KEYCODE_HOME"] for c in adb.commands))
            starts = [c for c in adb.commands if c[5:8] == ["shell", "am", "start"]]
            self.assertEqual(len(starts), 2)
            self.assertEqual(adb.commands[-1][5:], ["uninstall", manifest["package"]])

    def test_preflight_manifest_and_emulator_rejections_before_install(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)

            # 1. Invalid package identity -> rejected before ANY ADB command.
            out_bad_pkg, _, _ = _make_probe_build_dir(root / "bad_pkg", package="org.evil.app")
            adb_pkg = _MockProbeAdb()
            with self.assertRaisesRegex(RuntimeError, "Unexpected probe identity"):
                self._run_verify(out_bad_pkg, adb_pkg)
            self.assertEqual(adb_pkg.commands, [])

            # 2. Path traversal in build.json apk path -> rejected before ANY ADB command.
            out_trav, _, _ = _make_probe_build_dir(root / "trav")
            (root / "outside.apk").write_bytes(b"outside")
            manifest = json.loads((out_trav / "build.json").read_text(encoding="utf-8"))
            manifest["apk"] = "../outside.apk"
            manifest["sha256"] = _sha256_bytes(b"outside")
            (out_trav / "build.json").write_text(json.dumps(manifest), encoding="utf-8")
            adb_trav = _MockProbeAdb()
            with self.assertRaisesRegex(RuntimeError, "APK changed after build"):
                self._run_verify(out_trav, adb_trav)
            self.assertEqual(adb_trav.commands, [])

            # 3. Tampered APK SHA-256 -> rejected before ANY ADB command, then restored -> passes.
            out_tamper, apk_path, _ = _make_probe_build_dir(root / "tamper")
            orig_bytes = apk_path.read_bytes()
            apk_path.write_bytes(orig_bytes + b"X")
            adb_tamper = _MockProbeAdb()
            with self.assertRaisesRegex(RuntimeError, "APK changed after build"):
                self._run_verify(out_tamper, adb_tamper)
            self.assertEqual(adb_tamper.commands, [])

            apk_path.write_bytes(orig_bytes)
            adb_restored = _MockProbeAdb()
            restored_log, _ = self._run_verify(out_tamper, adb_restored)
            self.assertIn("LBPORT-04 PASS", restored_log)

            # 4. Emulator serial, ro.kernel.qemu=1, non-ARM64 ABI, pre-existing package -> rejected BEFORE install.
            pre_install_cases = [
                ("emulator_serial", {"serial": "emulator-5554"}, "Need a reserved physical ARM64 device"),
                ("ro_kernel_qemu", {"qemu": "1"}, "Need a reserved physical ARM64 device"),
                ("x86_64_abi", {"abi": "x86_64"}, "Need a reserved physical ARM64 device"),
                ("armeabi_v7a_abi", {"abi": "armeabi-v7a"}, "Need a reserved physical ARM64 device"),
                ("already_installed", {"already_installed": True}, "Probe already exists"),
                ("install_rejected", {"install_ok": False}, "Install rejected"),
            ]
            for label, kwargs, pattern in pre_install_cases:
                adb_bad = _MockProbeAdb(**kwargs)
                with self.assertRaisesRegex(RuntimeError, pattern, msg=f"case {label}"):
                    self._run_verify(out_tamper, adb_bad)
                self.assertFalse(adb_bad.installed, f"{label}: must not succeed install")
                if label != "install_rejected":
                    self.assertFalse(
                        any(c[5:6] == ["install"] for c in adb_bad.commands),
                        f"{label}: install command must not execute",
                    )

    def test_stale_callback_lifecycle_negative_cases_still_uninstall_and_restore(self):
        with tempfile.TemporaryDirectory() as tmp:
            out, _, _ = _make_probe_build_dir(Path(tmp))

            negative_cases = [
                ("stale_callback_leaked", {"stale_callbacks": 1, "live_callbacks": 1}, "Unexpected activity lifetime"),
                ("zero_live_callbacks", {"stale_callbacks": 0, "live_callbacks": 0}, "Unexpected activity lifetime"),
                ("reused_generation_token", {"ready_token": "1/1", "resumed_token": "1/1"}, "Unexpected activity lifetime"),
                ("pause1_token_mismatch", {"ready_token": "1/1", "pause1_token": "1/9"}, "Unexpected activity lifetime"),
                ("pause2_token_mismatch", {"resumed_token": "1/2", "pause2_token": "1/9"}, "Unexpected activity lifetime"),
                ("pid_changed_during_pause", {"pid_initial": "4321", "pid_after_resume": "9876"}, "Process changed during pause"),
                ("wrong_arch_x64", {"arch": "X64"}, "Unexpected activity lifetime"),
                ("probe_reported_fail", {"inject_fail_line": "FAIL late callback"}, "Android probe reported a failure"),
                ("uninstall_failed", {"uninstall_ok": False}, "Could not remove temporary probe"),
            ]
            for label, kwargs, pattern in negative_cases:
                adb = _MockProbeAdb(**kwargs)
                with self.assertRaisesRegex(RuntimeError, pattern, msg=f"case {label}"):
                    self._run_verify(out, adb)
                # Finally block MUST always attempt clean uninstall once installed.
                self.assertTrue(adb.installed, f"{label}: expected install to have happened")
                self.assertTrue(adb.uninstalled, f"{label}: finally block must always uninstall probe")

            # Clean restore passes after all negative mutations.
            clean_adb = _MockProbeAdb()
            clean_log, _ = self._run_verify(out, clean_adb)
            self.assertIn("LBPORT-04 PASS", clean_log)
            self.assertTrue(clean_adb.uninstalled)

    def test_build_rejects_bad_elf_libc_dependency_and_missing_coreclr_in_apk(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            sdk = root / "sdk"
            ndk = root / "ndk"
            java = root / "java"
            dotnet_dir = root / "dotnet"
            for d in (sdk, ndk, java, dotnet_dir):
                d.mkdir(parents=True)
            dotnet = dotnet_dir / "dotnet.exe"
            dotnet.write_bytes(b"")

            def run_build_case(*, elf_out: str, include_coreclr: bool, nuget_env: str | None = None):
                out = root / f"build_{abs(hash((elf_out, include_coreclr, nuget_env)))}"
                out.mkdir()
                args = argparse.Namespace(
                    sdk=sdk, ndk=ndk, java=java, dotnet=dotnet, provider=_REPO_ROOT,
                )
                seen_cmds: list[list[str]] = []

                def fake_run(log, *raw_args, timeout=120):
                    cmd = [str(a) for a in raw_args]
                    seen_cmds.append(cmd)
                    if cmd[0].endswith("clang++.exe") and "-o" in cmd:
                        out_so = Path(cmd[cmd.index("-o") + 1])
                        out_so.write_bytes(b"\x7fELF\x02\x01" + b"\x00" * 58)
                        return ""
                    if cmd[0].endswith("llvm-readobj.exe"):
                        return elf_out
                    if cmd[0] == str(dotnet) and len(cmd) > 1 and cmd[1] == "build":
                        apk = out / "android/bin/Debug/net10.0-android/android-arm64/org.novaengine.lbport04-Signed.apk"
                        apk.parent.mkdir(parents=True, exist_ok=True)
                        with zipfile.ZipFile(apk, "w", compression=zipfile.ZIP_STORED) as zf:
                            zf.writestr("lib/arm64-v8a/libnova_transport.so", b"\x7fELF")
                            if include_coreclr:
                                zf.writestr("lib/arm64-v8a/libcoreclr.so", b"\x7fELF")
                        return "Build succeeded.\n"
                    return "ok\n"

                import os
                env_snapshot = os.environ.copy()
                if nuget_env is not None:
                    env_snapshot["NUGET_PACKAGES"] = nuget_env
                log = io.StringIO()
                stdout_buf = io.StringIO()
                with mock.patch.dict("os.environ", env_snapshot, clear=True), \
                     contextlib.redirect_stdout(stdout_buf), \
                     mock.patch.object(run_android, "run", side_effect=fake_run):
                    run_android.build(args, out, log)
                    captured_nuget = os.environ.get("NUGET_PACKAGES")
                return out, seen_cmds, stdout_buf.getvalue(), captured_nuget

            # Reject dynamic libc++ dependency
            with self.assertRaisesRegex(RuntimeError, "Unexpected probe ABI or runtime dependency"):
                run_build_case(elf_out="Machine: EM_AARCH64\nNeeded: libc++_shared.so\nNovaProbeDispatch\n", include_coreclr=True)
            # Reject non-AArch64 ELF
            with self.assertRaisesRegex(RuntimeError, "Unexpected probe ABI or runtime dependency"):
                run_build_case(elf_out="Machine: EM_X86_64\nNovaProbeDispatch\n", include_coreclr=True)
            # Reject APK missing libcoreclr.so (e.g. accidental Mono build)
            with self.assertRaisesRegex(RuntimeError, "Expected ARM64 CoreCLR and the probe in this APK"):
                run_build_case(elf_out="Machine: EM_AARCH64\nNovaProbeDispatch\n", include_coreclr=False)

            # Valid offline build succeeds, honors NUGET_PACKAGES, and writes build.json without claiming device execution
            offline_cache = str(root / "offline_nuget_cache")
            out_ok, cmds_ok, stdout_ok, captured_nuget = run_build_case(
                elf_out="Machine: EM_AARCH64\nNeeded: libc.so\nNovaProbeDispatch\n",
                include_coreclr=True,
                nuget_env=offline_cache,
            )
            self.assertEqual(captured_nuget, offline_cache)
            manifest = json.loads((out_ok / "build.json").read_text(encoding="utf-8"))
            self.assertRegex(manifest["package"], r"^org\.novaengine\.lbport04\.run[0-9a-f]{12}$")
            self.assertIn("Device evidence still required.", stdout_ok)
            self.assertTrue(any("--disable-build-servers" in c for c in cmds_ok))

    def test_cli_refuses_in_repo_run_directory(self):
        in_repo_dir = _HERE / "_should_never_be_created_lbport04"
        proc = subprocess.run(
            [
                sys.executable, "-B", str(_RUN_ANDROID_PY),
                "--run", str(in_repo_dir),
                "device", "--adb", "adb", "--serial", "PHYS01", "--pin", "0" * 64,
            ],
            capture_output=True, text=True, check=False,
        )
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("Use a directory outside the source tree", proc.stderr)
        self.assertFalse(in_repo_dir.exists())


class AndroidEvidenceTests(unittest.TestCase):
    def _check_ledger(self, root: Path):
        report = evidence.audit_lib_evidence(root)
        self.assertTrue(report.ok, report.findings)
        unit = {u.id: u for u in report.units}["LBPORT-04"]
        review = report.reviews["evidence/TASK-010-07.md"][unit.id]
        self.assertEqual(unit.environment, "Android-managed")
        self.assertEqual(review.test_id, "TEST-010-07")
        self.assertIn(unit.status, {"Blocked", "Active", "Review", "Done"})
        done = unit.status == "Done"
        self.assertEqual(unit.id in report.checked_done_items, done)
        self.assertEqual(unit.id in {u.id for u in report.physical_device_units}, not done)
        self.assertEqual(review.verdict, "通过" if done else "待复核")
        if done:
            self.assertRegex(review.artifact, r"\b[0-9a-fA-F]{8,64}\b", "missing APK digest")
            self.assertNotRegex(review.artifact, r"(?i)\bweb\b", "Web artifact reused on Android")
        return done

    def test_android_probe_ledger(self):
        done = self._check_ledger(_REPO_ROOT)
        proc = subprocess.run(
            [sys.executable, "-B", "-X", "utf8", str(_CHECK_EVIDENCE_PY), "--json"],
            capture_output=True, text=True, encoding="utf-8", check=False,
        )
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        report = json.loads(proc.stdout)
        self.assertEqual("LBPORT-04" in report["physical_device_unit_ids"], not done)
        self.assertEqual("LBPORT-04" in report["checked_done_items"], done)

    def test_blocked_android_probe_requires_independent_device_review(self):
        # Isolate the original pre-device state from later real sign-offs.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            spec = root / "specs/010-library"
            (spec / "evidence").mkdir(parents=True)
            (spec / "tasks.md").write_text(
                "| 任务 | 需求 | 直接前置 | 责任角色 | 候选写入范围 | 状态 | 负责人 | 证据 |\n"
                "|---|---|---|---|---|---|---|---|\n"
                "| TASK-010-07 | FR-010-07 | - | 托管 | tests/ | Active | lead | - |\n",
                encoding="utf-8",
            )

            def check(status, fields):
                (spec / "work.md").write_text(
                    "| 子项 | 交付 | 附加前置 | 正常用例 | 反例 | 规模 | 环境 | 状态 | 负责人 | 证据 |\n"
                    "|---|---|---|---|---|---|---|---|---|---|\n"
                    f"| LBPORT-04 | Android | - | ok | err | 3 | Android-managed | {status} |"
                    " lib26-android | [本包证据](evidence/TASK-010-07.md) |\n",
                    encoding="utf-8",
                )
                (spec / "evidence/TASK-010-07.md").write_text(
                    "| 复核对象 | 用例 | 源码基线 | 制品标识 | 运行号 | 独立复核人 | 结论 |\n"
                    "|---|---|---|---|---|---|---|\n"
                    f"| LBPORT-04 | TEST-010-07 | {fields} |\n",
                    encoding="utf-8",
                )
                self._check_ledger(root)

            pending = "- | - | - | - | 待复核"
            signed = "fixture | APK abcdef0123456789 | arm64/run-2 | peer | 通过"
            check("Blocked", pending)
            check("Active", pending)
            check("Review", pending)
            check("Done", signed)
            with self.assertRaisesRegex(AssertionError, "premature_passing_verdict"):
                check("Blocked", signed)
            with self.assertRaisesRegex(AssertionError, "missing_reviewer"):
                check("Done", pending)
            for field, invalid, reason in (
                ("fixture", "-", "missing_baseline"),
                ("APK", "Web", "Web artifact reused"),
                ("abcdef0123456789", "unknown", "missing APK digest"),
                ("arm64/run-2", "-", "missing_run_id"),
                ("peer", "lib26-android", "self_review"),
            ):
                with self.subTest(field=field), self.assertRaisesRegex(AssertionError, reason):
                    check("Done", signed.replace(field, invalid))


if __name__ == "__main__":
    unittest.main()
