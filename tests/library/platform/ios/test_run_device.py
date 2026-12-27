"""Offline mock-devicectl unit, negative, and restore tests for LBSHIP-02 iOS run_device.py."""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import plistlib
import subprocess
import sys
import tempfile
import unittest
import zipfile

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import run_device as rd
import test_ios_platform as tip


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _make_ios_package(
    root: Path,
    *,
    profile: str = "shipping",
    language: str = "native",
    pkg_format: str = "ipa",
    tag: str = "",
) -> tuple[Path, str, dict]:
    pkg, pin = tip._make_package(
        root,
        profile=profile,
        language=language,
        backend="metal",
        pkg_format=pkg_format,
        plist_fmt=plistlib.FMT_BINARY if pkg_format == "app" else plistlib.FMT_XML,
        tag=tag,
    )
    receipt = json.loads((pkg / "receipt.json").read_text(encoding="utf-8"))
    return pkg, pin, receipt


def _device_record(
    *,
    udid: str = "00008130-001A2B3C4D5E6F78",
    name: str = "Nova iPhone 15 Pro",
    marketing_name: str = "iPhone 15 Pro",
    product_type: str = "iPhone16,1",
    platform_name: str = "iOS",
    os_version: str = "18.2",
    cpu_name: str = "arm64e",
    reality: str = "physical",
    pairing_state: str = "paired",
    gpu_family: str | int | None = "Apple9",
    is_simulator: bool | None = False,
) -> dict:
    hw: dict = {
        "udid": udid,
        "reality": reality,
        "platform": platform_name,
        "productType": product_type,
        "marketingName": marketing_name,
        "deviceType": "iPad" if platform_name == "iPadOS" else "iPhone",
        "cpuType": {"name": cpu_name},
    }
    if gpu_family is not None:
        hw["appleGpuFamily"] = gpu_family
    if is_simulator is not None:
        hw["isSimulator"] = is_simulator
    return {
        "identifier": udid,
        "hardwareProperties": hw,
        "deviceProperties": {
            "name": name,
            "osVersionNumber": os_version,
            "osBuildUpdate": "22C152",
        },
        "connectionProperties": {
            "pairingState": pairing_state,
            "transportType": "wired",
        },
    }


def _build_valid_launch_logs(
    receipt: dict,
    *,
    launch_num: int = 1,
    os_version: str = "18.2",
    gpu_family: str | int = "Apple9",
    msl_version: str = "2.4",
    device_name: str = "Apple A17 Pro GPU",
    nvsh_version: int = 2,
    backend: str = "metal",
    metal_ready: bool = True,
    metal_simulator: bool = False,
    include_touch_switch: bool = True,
    include_cancel: bool = True,
    leak_cancel_captured: bool = False,
    include_rotate: bool = True,
    include_interruption: bool = True,
    include_pause_resume: bool = True,
    include_surface_recovery: bool = True,
    include_release: bool = True,
    release_source_refs: int = 0,
    event_after_release: bool = False,
    corrupt_p_color: bool = False,
    static_violation: str | None = None,
) -> str:
    managed = receipt["language"] == "managed"
    dev = receipt["profile"] == "development"
    abi = 1 if dev else 3
    build_id = receipt["buildId"]
    p_rev = receipt["files"]["p/catalog.json"]
    q_rev = receipt["files"]["q/catalog.json"]
    content_build = _sha(b"ios-content-build")
    lines: list[str] = []

    def emit(prefix: str, obj: dict) -> None:
        lines.append(f"2026-12-27 22:10:00.000 NovaGame[1234:5678] {prefix} " + json.dumps(obj, separators=(",", ":")))

    if static_violation is not None:
        emit("NOVA_IOS", {"event": "staticPolicyViolation", "backend": backend, "reason": static_violation})

    emit(
        "NOVA_METAL",
        {
            "ready": metal_ready,
            "backend": backend,
            "gpuFamily": gpu_family,
            "mslVersion": msl_version,
            "osVersion": os_version,
            "deviceName": device_name,
            "nvshVersion": nvsh_version,
            "simulator": metal_simulator,
            "readbackSupported": False,
        },
    )

    emit(
        "NOVA_IOS",
        {
            "event": "application",
            "backend": backend,
            "appBuildId": build_id,
            "runtime": launch_num,
            "generation": 1,
            "abi": abi,
            "managed": managed,
            "development": dev,
            "status": 0,
        },
    )

    frame = 0
    dev_id = 1
    tgen = 1
    w, h = 1179, 2556

    def state(
        flags: int,
        *,
        active: bool,
        suspended: bool,
        focused: bool,
        lost: bool = False,
        interrupted: bool = False,
        captured: int = 0,
        pressed: int = 0,
        gen: int = 1,
    ) -> None:
        emit(
            "NOVA_IOS",
            {
                "event": "state",
                "backend": backend,
                "frame": frame,
                "flags": flags,
                "active": active,
                "suspended": suspended,
                "focused": focused,
                "lost": lost,
                "interrupted": interrupted,
                "generation": gen,
                "pressed": pressed,
                "captured": captured,
                "width": w,
                "height": h,
                "device": dev_id,
                "targetGeneration": tgen,
                "gpuState": 1 if not lost else 2,
                "vendor": "0x106b",
                "adapter": "0x0",
            },
        )

    def present(*, outfit: int, desired: int) -> None:
        nonlocal frame
        frame += 1
        rev = p_rev if outfit == 0 else q_rev
        if outfit == 0:
            r, g, b, a = (0, 255, 0, 255) if corrupt_p_color else (255, 0, 0, 255)
        else:
            r, g, b, a = (0, 255, 0, 255)
        emit(
            "NOVA_IOS",
            {
                "event": "present",
                "backend": backend,
                "frame": frame,
                "width": w,
                "height": h,
                "elapsedNs": 16666667,
                "mount": outfit + 1,
                "build": content_build,
                "revision": rev,
                "device": dev_id,
                "targetGeneration": tgen,
                "submission": frame,
                "present": frame,
                "outfit": outfit,
                "desired": desired,
                "r": r,
                "g": g,
                "b": b,
                "a": a,
                "managed": managed,
                "sdkCalls": 8 if managed else 0,
                "batched": 3,
                "copiedBytes": 24,
                "managedBytes": 0,
                "gc0": 0,
                "gc1": 0,
                "gc2": 0,
                "callbacks": frame,
                "settled": frame,
                "generation": 1,
                "pressed": 0,
                "captured": 0,
            },
        )

    # Initial active state + p/red present
    state(rd.FLAG_ACTIVE, active=True, suspended=False, focused=True)
    present(outfit=0, desired=0)

    if launch_num == 1:
        # 1. Touch tap -> p -> q switch
        if include_touch_switch:
            emit("NOVA_IOS", {"event": "input", "frame": frame, "serial": 1, "kind": 2, "code": 1, "x": 500, "y": 900, "generation": 1})
            emit("NOVA_IOS", {"event": "input", "frame": frame, "serial": 2, "kind": 3, "code": 1, "x": 500, "y": 900, "generation": 1})
            emit("NOVA_IOS", {"event": "receipt", "frame": frame + 1, "serial": 1, "result": rd.INPUT_RESULT_GAME, "deliveredFrame": frame + 1})
            emit("NOVA_IOS", {"event": "receipt", "frame": frame + 1, "serial": 2, "result": rd.INPUT_RESULT_GAME, "deliveredFrame": frame + 1})
            present(outfit=1, desired=1)

        # 2. Touch cancel -> FLAG_CANCEL clears capture
        if include_cancel:
            emit("NOVA_IOS", {"event": "input", "frame": frame, "serial": 3, "kind": 2, "code": 1, "x": 520, "y": 920, "generation": 1})
            state(
                rd.FLAG_ACTIVE | rd.FLAG_CANCEL,
                active=True,
                suspended=False,
                focused=True,
                captured=1 if leak_cancel_captured else 0,
                gen=2,
            )
            emit("NOVA_IOS", {"event": "receipt", "frame": frame, "serial": 3, "result": rd.INPUT_RESULT_CANCELLED, "deliveredFrame": 0})

        # 3. Orientation rotation -> landscape + incremented targetGeneration
        if include_rotate:
            w, h = 2556, 1179
            tgen += 1
            state(rd.FLAG_ACTIVE, active=True, suspended=False, focused=True, gen=3)
            present(outfit=1 if include_touch_switch else 0, desired=1 if include_touch_switch else 0)

        # 4. System/audio interruption -> recovery -> present
        if include_interruption:
            state(rd.FLAG_VISIBLE | rd.FLAG_SIZED | rd.FLAG_CANCEL | rd.FLAG_INTERRUPTED,
                  active=False, suspended=True, focused=False, interrupted=True, gen=4)
            state(rd.FLAG_ACTIVE, active=True, suspended=False, focused=True, interrupted=False, gen=5)
            present(outfit=1 if include_touch_switch else 0, desired=1 if include_touch_switch else 0)

        # 5. Background / pause -> resume -> present
        if include_pause_resume:
            state(rd.FLAG_SIZED | rd.FLAG_CANCEL, active=False, suspended=True, focused=False, gen=6)
            state(rd.FLAG_ACTIVE, active=True, suspended=False, focused=True, gen=7)
            present(outfit=1 if include_touch_switch else 0, desired=1 if include_touch_switch else 0)

        # 6. Metal surface/device loss -> recovery (new device & targetGeneration) -> present
        if include_surface_recovery:
            emit("NOVA_IOS", {"event": "interrupted", "backend": backend, "frame": frame, "device": dev_id, "consumed": False, "submitted": False, "status": 3})
            state(rd.FLAG_VISIBLE | rd.FLAG_SIZED | rd.FLAG_LOST | rd.FLAG_CANCEL,
                  active=False, suspended=True, focused=False, lost=True, gen=8)
            dev_id += 1
            tgen += 1
            state(rd.FLAG_ACTIVE, active=True, suspended=False, focused=True, lost=False, gen=9)
            present(outfit=1 if include_touch_switch else 0, desired=1 if include_touch_switch else 0)

    if include_release:
        emit(
            "NOVA_IOS",
            {
                "event": "release",
                "backend": backend,
                "frame": frame,
                "status": 0,
                "runtime": 0,
                "display": False,
                "state": False,
                "gameFrames": frame,
                "callbacks": frame,
                "settled": frame,
                "cancelled": 0,
                "sourceReferences": release_source_refs,
            },
        )
        if event_after_release:
            state(rd.FLAG_ACTIVE, active=True, suspended=False, focused=True, gen=99)

    return "\n".join(lines) + "\n"


def _make_mock_devicectl_runner(
    *,
    xcode_output: str = "Xcode 27.0\nBuild version 27A100\n",
    devices: list[dict],
    launch_logs: list[str],
    uninstall_rc: int = 0,
    launch_rc: int = 0,
):
    calls: list[list[str]] = []
    launch_idx = 0

    def runner(cmd: list[str], *, timeout: float | None = None) -> subprocess.CompletedProcess[str]:
        nonlocal launch_idx
        calls.append(list(cmd))
        if "xcodebuild" in cmd and "-version" in cmd:
            return subprocess.CompletedProcess(cmd, 0, stdout=xcode_output, stderr="")
        if "list" in cmd and "devices" in cmd:
            payload = {"result": {"devices": devices}}
            if "--json-output" in cmd:
                out_idx = cmd.index("--json-output") + 1
                Path(cmd[out_idx]).write_text(json.dumps(payload), encoding="utf-8")
            return subprocess.CompletedProcess(cmd, 0, stdout=json.dumps(payload), stderr="")
        if "install" in cmd and "app" in cmd:
            return subprocess.CompletedProcess(cmd, 0, stdout="App installed.\n", stderr="")
        if "process" in cmd and "launch" in cmd:
            out = launch_logs[min(launch_idx, len(launch_logs) - 1)] if launch_logs else ""
            launch_idx += 1
            return subprocess.CompletedProcess(cmd, launch_rc, stdout=out, stderr="" if launch_rc == 0 else "launch failed")
        if "uninstall" in cmd and "app" in cmd:
            return subprocess.CompletedProcess(cmd, uninstall_rc, stdout="Uninstalled.\n" if uninstall_rc == 0 else "", stderr="" if uninstall_rc == 0 else "uninstall error")
        return subprocess.CompletedProcess(cmd, 1, stdout="", stderr=f"unexpected cmd: {cmd}")

    return runner, calls


class IosDeviceRunnerTests(unittest.TestCase):
    def test_01_fail_closed_on_non_macos_and_non_arm64_and_xcode26(self):
        with tempfile.TemporaryDirectory() as tmp:
            pkg, pin, receipt = _make_ios_package(Path(tmp), tag="host")
            dev = _device_record()
            logs = [_build_valid_launch_logs(receipt, launch_num=1), _build_valid_launch_logs(receipt, launch_num=2)]
            runner, calls = _make_mock_devicectl_runner(devices=[dev], launch_logs=logs)

            # Windows / Linux hosts fail closed BEFORE invoking devicectl
            for bad_plat in ("win32", "linux"):
                with self.assertRaisesRegex(rd.IosHostRequirementError, "MAC-HANDOFF-REQUIRED"):
                    rd.run_device(
                        package_dir=pkg, pin=pin, udid=dev["identifier"],
                        runner=runner, sleep_fn=lambda _: None, sys_platform=bad_plat, machine="AMD64",
                    )
            self.assertEqual(calls, [])

            # Intel macOS fails closed
            with self.assertRaisesRegex(rd.IosHostRequirementError, "Apple Silicon"):
                rd.run_device(
                    package_dir=pkg, pin=pin, udid=dev["identifier"],
                    runner=runner, sleep_fn=lambda _: None, sys_platform="darwin", machine="x86_64",
                )
            self.assertEqual(calls, [])

            # Xcode 26.4 fails closed (ADR-0031 requires >= 27.0)
            old_xcode_runner, _ = _make_mock_devicectl_runner(
                xcode_output="Xcode 26.4\nBuild version 26E100\n", devices=[dev], launch_logs=logs,
            )
            with self.assertRaisesRegex(rd.IosHostRequirementError, "Xcode >= 27.0"):
                rd.run_device(
                    package_dir=pkg, pin=pin, udid=dev["identifier"],
                    runner=old_xcode_runner, sleep_fn=lambda _: None, sys_platform="darwin", machine="arm64",
                )

    def test_02_pin_package_before_devicectl_and_reject_drive_relative(self):
        with tempfile.TemporaryDirectory() as tmp:
            pkg, _pin, receipt = _make_ios_package(Path(tmp), tag="badpin")
            dev = _device_record()
            logs = [_build_valid_launch_logs(receipt, launch_num=1), _build_valid_launch_logs(receipt, launch_num=2)]
            runner, calls = _make_mock_devicectl_runner(devices=[dev], launch_logs=logs)

            with self.assertRaisesRegex(rd.IosDeviceRunError, "digest mismatch"):
                rd.run_device(
                    package_dir=pkg, pin="0" * 64, udid=dev["identifier"],
                    runner=runner, sleep_fn=lambda _: None, sys_platform="darwin", machine="arm64",
                )
            self.assertEqual(calls, [], "devicectl must never be invoked when receipt pin fails")

            # Drive-relative path rejected before .resolve()
            with self.assertRaisesRegex(rd.IosDeviceRunError, "drive-relative"):
                rd.pin_package(Path("C:relative/pkg"), "a" * 64)

            # Symlink / NTFS directory junction rejected before .resolve()
            if sys.platform == "win32":
                junc = Path(tmp) / "pkg_junction"
                mk = subprocess.run(["cmd", "/c", "mklink", "/J", str(junc), str(pkg)],
                                    capture_output=True, text=True, check=False)
                if mk.returncode == 0:
                    with self.assertRaisesRegex(rd.IosDeviceRunError, "symlink or reparse"):
                        rd.pin_package(junc, "a" * 64)

    def test_03_live_mock_devicectl_run_native_ipa_and_managed_app(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for profile, language, pkg_format in (
                ("shipping", "native", "ipa"),
                ("development", "managed", "app"),
            ):
                pkg, pin, receipt = _make_ios_package(
                    root, profile=profile, language=language, pkg_format=pkg_format, tag=f"{profile}_{language}"
                )
                dev = _device_record(os_version="18.2", gpu_family="Apple9")
                l1 = _build_valid_launch_logs(receipt, launch_num=1, os_version="18.2", gpu_family="Apple9")
                l2 = _build_valid_launch_logs(receipt, launch_num=2, os_version="18.2", gpu_family="Apple9")
                runner, calls = _make_mock_devicectl_runner(devices=[dev], launch_logs=[l1, l2])

                report, raw = rd.run_device(
                    package_dir=pkg,
                    pin=pin,
                    udid=dev["identifier"],
                    runner=runner,
                    sleep_fn=lambda _: None,
                    sys_platform="darwin",
                    machine="arm64",
                )
                self.assertEqual(report["schema"], "nova.platform.ios.device_run.v1")
                self.assertEqual(report["status"], "PASSED")
                self.assertEqual(report["deviceExecution"], "physical_arm64_devicectl")
                self.assertEqual(report["backend"], "metal")
                self.assertEqual(report["profile"], profile)
                self.assertEqual(report["language"], language)
                self.assertEqual(report["metal"]["gpuFamily"], "Apple9")
                self.assertEqual(report["metal"]["mslVersion"], "2.4")
                self.assertTrue(all(report["scenarios"].values()))
                self.assertEqual(len(report["launches"]), 2)
                self.assertEqual(report["logSha256"], _sha(raw.encode("utf-8")))
                # Verify exact cleanup uninstall happened
                self.assertTrue(any("uninstall" in c for c in calls))

    def test_04_reject_simulator_apple2_ipad_mini_4_and_invalid_udids(self):
        # Bad UDIDs
        for bad_udid in ("", "   ", "booted", "auto", "simulator-1234", "bad udid with spaces", "short"):
            with self.assertRaises(rd.IosDeviceRunError):
                rd.validate_udid(bad_udid)

        udid = "00008130-001A2B3C4D5E6F78"
        bad_records = [
            ("virtual_reality", _device_record(udid=udid, reality="virtual"), "physical hardware"),
            ("is_simulator_flag", _device_record(udid=udid, is_simulator=True), "simulator rejected"),
            ("simulator_platform", _device_record(udid=udid, platform_name="iPhoneSimulator"), "simulator"),
            ("simulator_name", _device_record(udid=udid, marketing_name="iPhone 15 Simulator"), "simulator"),
            ("non_arm64_cpu", _device_record(udid=udid, cpu_name="x86_64"), "arm64"),
            ("unpaired_device", _device_record(udid=udid, pairing_state="unpaired"), "not paired"),
            ("ios_14_below_floor", _device_record(udid=udid, os_version="14.8.1"), "below ADR-0031 minimum 15.0"),
            ("macos_platform", _device_record(udid=udid, platform_name="macOS"), "iOS' or 'iPadOS"),
            ("ipad_mini_4_wifi", _device_record(udid=udid, product_type="iPad5,1", marketing_name="iPad mini 4", platform_name="iPadOS", os_version="15.8.3", gpu_family=None), "Apple3"),
            ("ipad_mini_4_cell", _device_record(udid=udid, product_type="iPad5,2", marketing_name="iPad mini 4 (Cellular)", platform_name="iPadOS", os_version="15.8.3", gpu_family=None), "Apple3"),
            ("ipad_air_2", _device_record(udid=udid, product_type="iPad5,3", marketing_name="iPad Air 2", platform_name="iPadOS", os_version="15.8.3", gpu_family=None), "Apple3"),
            ("iphone_6_a8", _device_record(udid=udid, product_type="iPhone7,2", marketing_name="iPhone 6", os_version="15.0", gpu_family=None), "Apple3"),
            ("marketing_ipad_mini_4", _device_record(udid=udid, product_type="iPad99,1", marketing_name="iPad mini 4", platform_name="iPadOS", os_version="15.8.3", gpu_family=None), "pre-Apple3"),
            ("explicit_apple2", _device_record(udid=udid, gpu_family="Apple2"), "minimum Apple3"),
            ("explicit_apple2_int", _device_record(udid=udid, gpu_family=2), "minimum Apple3"),
        ]
        for label, rec, pattern in bad_records:
            with self.subTest(case=label):
                with self.assertRaisesRegex(rd.IosDeviceRunError, pattern):
                    rd.validate_physical_ios_device_record(rec, udid)

    def test_05_ios_15_iphone_6s_signed_distribution_vs_devicectl_direct_boundary(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pkg, pin, receipt = _make_ios_package(root, profile="shipping", language="native", tag="ios15")
            # iPhone 6s (A9 / Apple3 / iOS 15.8.3) is VALID per ADR-0031, but NOT direct-devicectl (requires >= 17.0)
            iphone6s = _device_record(
                udid="00008000-0011223344556677",
                name="Nova iPhone 6s",
                marketing_name="iPhone 6s",
                product_type="iPhone8,1",
                os_version="15.8.3",
                gpu_family="Apple3",
            )
            validated = rd.validate_physical_ios_device_record(iphone6s, iphone6s["identifier"])
            self.assertEqual(validated["debugMode"], "signed_distribution_log_verify")
            self.assertFalse(validated["directDevicectlSupported"])

            l1 = _build_valid_launch_logs(receipt, launch_num=1, os_version="15.8.3", gpu_family="Apple3", device_name="Apple A9 GPU")
            l2 = _build_valid_launch_logs(receipt, launch_num=2, os_version="15.8.3", gpu_family="Apple3", device_name="Apple A9 GPU")
            runner, calls = _make_mock_devicectl_runner(devices=[iphone6s], launch_logs=[l1, l2])

            # Direct devicectl run must fail closed with clear ADR-0031 guidance to use --logs
            with self.assertRaisesRegex(rd.IosDeviceRunError, "requires iOS 17\\+"):
                rd.run_device(
                    package_dir=pkg, pin=pin, udid=iphone6s["identifier"],
                    runner=runner, sleep_fn=lambda _: None, sys_platform="darwin", machine="arm64",
                )
            # Must NOT attempt install on iOS 15 direct path
            self.assertFalse(any("install" in c for c in calls))

            # Signed-distribution --logs verification PASSES cleanly for iOS 15.8.3 Apple3
            log_file = root / "ios15_device.log"
            log_file.write_text(l1 + l2, encoding="utf-8")
            dev_file = root / "iphone6s.json"
            dev_file.write_text(json.dumps(iphone6s), encoding="utf-8")
            report = rd.verify_captured_device_logs(
                package_dir=pkg, pin=pin, logs_path=log_file, device_json_path=dev_file,
            )
            self.assertEqual(report["status"], "PASSED_LOG_VERIFY_ONLY")
            self.assertEqual(report["deviceExecution"], "signed_distribution_log_verify")
            self.assertEqual(report["metal"]["gpuFamily"], "Apple3")
            self.assertTrue(all(report["scenarios"].values()))

            # Signed-distribution --logs verification REJECTS iPad mini 4 device JSON
            mini4_file = root / "mini4.json"
            mini4_file.write_text(json.dumps(_device_record(
                udid="00007000-0011223344556677", product_type="iPad5,1",
                marketing_name="iPad mini 4", platform_name="iPadOS", os_version="15.8.3", gpu_family=None,
            )), encoding="utf-8")
            with self.assertRaisesRegex(rd.IosDeviceRunError, "Apple3"):
                rd.verify_captured_device_logs(
                    package_dir=pkg, pin=pin, logs_path=log_file, device_json_path=mini4_file,
                )

    def test_06_clean_uninstall_runs_on_failure_and_uninstall_error_fails_run(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pkg, pin, receipt = _make_ios_package(root, tag="cleanup")
            dev = _device_record()
            # Failure during log verification (missing launch 2) must still uninstall
            l1 = _build_valid_launch_logs(receipt, launch_num=1)
            runner_fail, calls_fail = _make_mock_devicectl_runner(devices=[dev], launch_logs=[l1, ""])
            with self.assertRaisesRegex(rd.IosDeviceRunError, "at least 2 application launches"):
                rd.run_device(
                    package_dir=pkg, pin=pin, udid=dev["identifier"],
                    runner=runner_fail, sleep_fn=lambda _: None, sys_platform="darwin", machine="arm64",
                )
            self.assertTrue(any("uninstall" in c for c in calls_fail), "finally must uninstall app on failure")

            # Passing logs + failing uninstall must fail the run
            l2 = _build_valid_launch_logs(receipt, launch_num=2)
            runner_uninst, _ = _make_mock_devicectl_runner(devices=[dev], launch_logs=[l1, l2], uninstall_rc=1)
            with self.assertRaisesRegex(rd.IosDeviceRunError, "clean uninstall"):
                rd.run_device(
                    package_dir=pkg, pin=pin, udid=dev["identifier"],
                    runner=runner_uninst, sleep_fn=lambda _: None, sys_platform="darwin", machine="arm64",
                )

    def test_07_negative_json_strictness_duplicate_nan_and_bool_as_int(self):
        with tempfile.TemporaryDirectory() as tmp:
            pkg, pin, receipt = _make_ios_package(Path(tmp), tag="json")
            pin_info = rd.pin_package(pkg, pin)

            # Duplicate JSON key in NOVA_IOS
            with self.assertRaisesRegex(rd.IosDeviceRunError, "duplicate JSON key"):
                rd.parse_ios_logs('NOVA_IOS {"event":"application","backend":"metal","backend":"metal"}\n')

            # Duplicate JSON key in NOVA_METAL
            with self.assertRaisesRegex(rd.IosDeviceRunError, "duplicate JSON key"):
                rd.parse_ios_logs('NOVA_METAL {"ready":true,"ready":true}\n')

            # Non-finite NaN / Infinity constants
            with self.assertRaisesRegex(rd.IosDeviceRunError, "non-finite JSON"):
                rd.parse_ios_logs('NOVA_IOS {"event":"application","status":NaN}\n')
            with self.assertRaisesRegex(rd.IosDeviceRunError, "non-finite JSON"):
                rd.parse_ios_logs('NOVA_METAL {"ready":true,"nvshVersion":Infinity}\n')

            # Bool-as-int trap in status field (false == 0 in Python if unchecked)
            full_raw = _build_valid_launch_logs(receipt, launch_num=1) + _build_valid_launch_logs(receipt, launch_num=2)
            bad_status = full_raw.replace('"status":0', '"status":false', 1)
            with self.assertRaisesRegex(rd.IosDeviceRunError, "application status"):
                rd.verify_device_logs(rd.parse_ios_logs(bad_status), pin_info)

            # Bool-as-int trap in NOVA_METAL nvshVersion
            bad_nvsh = full_raw.replace('"nvshVersion":2', '"nvshVersion":true', 1)
            with self.assertRaisesRegex(rd.IosDeviceRunError, "nvshVersion=2"):
                rd.verify_device_logs(rd.parse_ios_logs(bad_nvsh), pin_info)

    def test_08_negative_metal_capabilities_fallback_and_static_violation(self):
        with tempfile.TemporaryDirectory() as tmp:
            pkg, pin, receipt = _make_ios_package(Path(tmp), tag="metal")
            pin_info = rd.pin_package(pkg, pin)

            cases = [
                ("metal_not_ready", {"metal_ready": False}, "ready=false"),
                ("gles3_fallback", {"backend": "gles3"}, "forbidden non-Metal backend"),
                ("moltenvk_fallback", {"backend": "moltenvk"}, "forbidden non-Metal backend"),
                ("apple2_gpu", {"gpu_family": "Apple2"}, "requires >= Apple3"),
                ("msl_2_3", {"msl_version": "2.3"}, "below ADR-0031 minimum 2.4"),
                ("os_14_8", {"os_version": "14.8"}, "below ADR-0031 minimum 15.0"),
                ("metal_simulator", {"metal_simulator": True}, "simulator execution rejected"),
                ("metal_ipad_mini4_name", {"device_name": "iPad mini 4 (Apple A8)"}, "unsupported/simulator GPU"),
                ("nvsh_v1", {"nvsh_version": 1}, "nvshVersion=2"),
                ("static_policy_dylib", {"static_violation": "dynamicImage"}, "staticPolicyViolation"),
                ("static_policy_vm", {"static_violation": "vmInNativeBuild"}, "staticPolicyViolation"),
            ]
            for label, kwargs, pattern in cases:
                with self.subTest(case=label):
                    raw = (
                        _build_valid_launch_logs(receipt, launch_num=1, **kwargs)
                        + _build_valid_launch_logs(receipt, launch_num=2, **kwargs)
                    )
                    parsed = rd.parse_ios_logs(raw)
                    with self.assertRaisesRegex(rd.IosDeviceRunError, pattern):
                        rd.verify_device_logs(parsed, pin_info)

    def test_09_negative_scenarios_and_clean_restore(self):
        with tempfile.TemporaryDirectory() as tmp:
            pkg, pin, receipt = _make_ios_package(Path(tmp), tag="scenarios")
            pin_info = rd.pin_package(pkg, pin)
            l2 = _build_valid_launch_logs(receipt, launch_num=2)

            cases = [
                ("missing_touch", {"include_touch_switch": False}, "touch input"),
                ("missing_cancel", {"include_cancel": False}, "touch cancel"),
                ("leaked_capture_on_cancel", {"leak_cancel_captured": True}, "leaked captured=1"),
                ("missing_rotate", {"include_rotate": False}, "orientation rotation"),
                ("missing_interruption", {"include_interruption": False}, "system interruption"),
                ("missing_pause_resume", {"include_pause_resume": False}, "background/resume"),
                ("missing_surface_recovery", {"include_surface_recovery": False}, "Metal surface/device recovery"),
                ("missing_release", {"include_release": False}, "missing clean release"),
                ("leaked_source_refs", {"release_source_refs": 2}, "sourceReferences leaked"),
                ("event_after_release", {"event_after_release": True}, "emitted after release"),
                ("wrong_p_pixel_color", {"corrupt_p_color": True}, "p revision must render red"),
            ]
            for label, kwargs, pattern in cases:
                with self.subTest(case=label):
                    raw = _build_valid_launch_logs(receipt, launch_num=1, **kwargs) + l2
                    parsed = rd.parse_ios_logs(raw)
                    with self.assertRaisesRegex(rd.IosDeviceRunError, pattern):
                        rd.verify_device_logs(parsed, pin_info)

            # Restore clean logs -> passes 100%
            ok_raw = _build_valid_launch_logs(receipt, launch_num=1) + l2
            ok_res = rd.verify_device_logs(rd.parse_ios_logs(ok_raw), pin_info)
            self.assertTrue(all(ok_res["scenarios"].values()))

    def test_10_cli_macos_handoff_guard_and_logs_mode(self):
        script = _HERE / "run_device.py"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pkg, pin, receipt = _make_ios_package(root, tag="cli")
            l1 = _build_valid_launch_logs(receipt, launch_num=1)
            l2 = _build_valid_launch_logs(receipt, launch_num=2)
            log_file = root / "captured.log"
            log_file.write_text(l1 + l2, encoding="utf-8")
            out_file = root / "report.json"

            # 1. --logs mode works offline on Windows/Linux/macOS and writes deterministic JSON report
            ok = subprocess.run(
                [sys.executable, "-B", str(script), "--package", str(pkg), "--pin", pin,
                 "--logs", str(log_file), "--out", str(out_file)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(ok.returncode, 0, ok.stderr)
            parsed_out = json.loads(out_file.read_text(encoding="utf-8"))
            self.assertEqual(parsed_out["status"], "PASSED_LOG_VERIFY_ONLY")
            self.assertTrue(all(parsed_out["scenarios"].values()))

            # 2. Refuses to overwrite existing --out
            dup = subprocess.run(
                [sys.executable, "-B", str(script), "--package", str(pkg), "--pin", pin,
                 "--logs", str(log_file), "--out", str(out_file)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(dup.returncode, 1)
            self.assertIn("refusing to overwrite", dup.stderr)

            # 3. Live mode on non-macOS fails closed with MAC-HANDOFF-REQUIRED
            if sys.platform != "darwin":
                live = subprocess.run(
                    [sys.executable, "-B", str(script), "--package", str(pkg), "--pin", pin,
                     "--udid", "00008130-001A2B3C4D5E6F78"],
                    capture_output=True, text=True, check=False,
                )
                self.assertEqual(live.returncode, 1)
                self.assertIn("MAC-HANDOFF-REQUIRED", live.stderr)


if __name__ == "__main__":
    unittest.main()
