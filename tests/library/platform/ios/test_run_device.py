"""Offline mock-devicectl unit, negative, and restore tests for LBSHIP-02 iOS run_device.py."""
from __future__ import annotations

from contextlib import redirect_stderr, redirect_stdout
import hashlib
import io
import json
import os
from pathlib import Path
import plistlib
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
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
    include_resume_touch: bool = True,
    hold_resume_touch: bool = False,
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
            "readbackSupported": True,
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
    generation = 1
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
        nonlocal generation
        generation = gen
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

    def present(*, outfit: int, desired: int, captured: int = 0) -> None:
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
                "generation": generation,
                "pressed": 0,
                "captured": captured,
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
            state(rd.FLAG_VISIBLE | rd.FLAG_CANCEL | rd.FLAG_INTERRUPTED,
                  active=False, suspended=True, focused=False, interrupted=True, gen=4)
            state(rd.FLAG_ACTIVE, active=True, suspended=False, focused=True, interrupted=False, gen=5)
            present(outfit=1 if include_touch_switch else 0, desired=1 if include_touch_switch else 0)

        # 5. Background -> foreground -> first tap (quick tap or held across ticks).
        current = int(include_touch_switch)
        if include_pause_resume:
            state(rd.FLAG_CANCEL, active=False, suspended=True, focused=False, gen=6)
            state(rd.FLAG_VISIBLE | rd.FLAG_CANCEL, active=False, suspended=True, focused=False, gen=6)
            if include_surface_recovery:
                state(rd.FLAG_VISIBLE | rd.FLAG_SIZED | rd.FLAG_LOST | rd.FLAG_CANCEL,
                      active=False, suspended=True, focused=False, lost=True, gen=6)
                dev_id += 1
                tgen += 1
            state(rd.FLAG_ACTIVE, active=True, suspended=False, focused=True, gen=6)
            present(outfit=current, desired=current)
            if include_resume_touch and include_touch_switch:
                def input_edge(serial: int, kind: int) -> None:
                    emit("NOVA_IOS", {"event": "input", "frame": frame, "serial": serial, "kind": kind,
                                      "code": 1, "x": 500, "y": 900, "generation": generation})

                def game_receipt(serial: int) -> None:
                    emit("NOVA_IOS", {"event": "receipt", "frame": frame + 1, "serial": serial,
                                      "result": rd.INPUT_RESULT_GAME, "deliveredFrame": frame + 1})

                input_edge(4, rd.KIND_CAPTURE)
                if hold_resume_touch:
                    game_receipt(4)
                    present(outfit=current, desired=1 - current, captured=2)
                    present(outfit=1 - current, desired=1 - current, captured=2)
                input_edge(5, rd.KIND_UNCAPTURE)
                if not hold_resume_touch:
                    game_receipt(4)
                game_receipt(5)
                current = 1 - current
                present(outfit=current, desired=current)

        # 6. Metal surface/device loss -> recovery (new device & targetGeneration) -> present
        if include_surface_recovery:
            emit("NOVA_IOS", {"event": "interrupted", "backend": backend, "frame": frame, "device": dev_id, "consumed": False, "submitted": False, "status": 3})
            state(rd.FLAG_VISIBLE | rd.FLAG_SIZED | rd.FLAG_LOST | rd.FLAG_CANCEL,
                  active=False, suspended=True, focused=False, lost=True, gen=8)
            dev_id += 1
            tgen += 1
            state(rd.FLAG_ACTIVE, active=True, suspended=False, focused=True, lost=False, gen=9)
            present(outfit=current, desired=current)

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
    install_rc: int = 0,
    existing: bool = False,
    broken_inventory: bool = False,
    keep_after_uninstall: bool = False,
):
    calls: list[list[str]] = []
    launch_idx = 0

    def runner(cmd: list[str], *, timeout: float | None = None) -> subprocess.CompletedProcess[str]:
        nonlocal launch_idx, existing
        calls.append(list(cmd))
        if "xcodebuild" in cmd and "-version" in cmd:
            return subprocess.CompletedProcess(cmd, 0, stdout=xcode_output, stderr="")
        if "list" in cmd and "devices" in cmd:
            payload = {"result": {"devices": devices}}
            if "--json-output" in cmd:
                out_idx = cmd.index("--json-output") + 1
                Path(cmd[out_idx]).write_text(json.dumps(payload), encoding="utf-8")
            return subprocess.CompletedProcess(cmd, 0, stdout=json.dumps(payload), stderr="")
        if "info" in cmd and "apps" in cmd:
            bundle = cmd[cmd.index("--bundle-id") + 1]
            apps = [{"bundleIdentifier": bundle}] if existing else []
            payload = {"result": {} if broken_inventory else {"apps": apps}}
            Path(cmd[cmd.index("--json-output") + 1]).write_text(json.dumps(payload), "utf-8")
            return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
        if "install" in cmd and "app" in cmd:
            existing = install_rc == 0
            return subprocess.CompletedProcess(cmd, install_rc, stdout="App installed.\n" if existing else "",
                                               stderr="" if existing else "install rejected")
        if "process" in cmd and "launch" in cmd:
            out = launch_logs[min(launch_idx, len(launch_logs) - 1)] if launch_logs else ""
            launch_idx += 1
            return subprocess.CompletedProcess(cmd, launch_rc, stdout=out, stderr="" if launch_rc == 0 else "launch failed")
        if "uninstall" in cmd and "app" in cmd:
            existing = keep_after_uninstall or uninstall_rc != 0
            return subprocess.CompletedProcess(cmd, uninstall_rc, stdout="Uninstalled.\n" if uninstall_rc == 0 else "", stderr="" if uninstall_rc == 0 else "uninstall error")
        return subprocess.CompletedProcess(cmd, 1, stdout="", stderr=f"unexpected cmd: {cmd}")

    return runner, calls


class IosDeviceRunnerTests(unittest.TestCase):
    def test_install_bundle_is_private_pinned_and_removed_on_failure(self):
        with tempfile.TemporaryDirectory() as tmp:
            pkg, pin, _ = _make_ios_package(Path(tmp), tag="extract")
            pinned = rd.pin_package(pkg, pin)
            ipa = pinned["entryPath"]
            original = ipa.read_bytes()
            with self.assertRaisesRegex(RuntimeError, "interrupted"):
                with rd._install_bundle(pinned) as app:
                    self.assertEqual(app.name, "NovaGame.app")
                    with zipfile.ZipFile(ipa) as archive:
                        for member in archive.infolist():
                            if not member.is_dir():
                                rel = member.filename.removeprefix("Payload/NovaGame.app/")
                                self.assertEqual((app / rel).read_bytes(), archive.read(member))
                    if os.name != "nt":
                        self.assertTrue((app / pinned["executable"]).stat().st_mode & 0o111)
                    raise RuntimeError("interrupted")
            self.assertFalse(app.parent.exists())
            self.assertEqual(ipa.read_bytes(), original)
            ipa.write_bytes(original + b"changed")
            with self.assertRaisesRegex(rd.IosDeviceRunError, "IPA changed"), rd._install_bundle(pinned):
                self.fail("a changed IPA cannot be installed")

    def test_app_inventory_install_failure_and_verified_cleanup(self):
        with tempfile.TemporaryDirectory() as tmp:
            package, pin, receipt = _make_ios_package(Path(tmp), tag="existing")
            dev = _device_record()
            logs = [_build_valid_launch_logs(receipt, launch_num=i) for i in (1, 2)]
            for options, reason, changes in (
                ({"existing": True}, "refusing to replace", []),
                ({"broken_inventory": True}, "app inventory", []),
                ({"install_rc": 1}, "install rejected", ["install"]),
                ({"keep_after_uninstall": True}, "still installed", ["install", "uninstall"]),
                ({"launch_rc": 1}, "launch failed", ["install", "uninstall"]),
            ):
                mock, calls = _make_mock_devicectl_runner(devices=[dev], launch_logs=logs, **options)
                with self.subTest(reason=reason), self.assertRaisesRegex(rd.IosDeviceRunError, reason):
                    rd.run_device(package_dir=package, pin=pin, udid=dev["identifier"], runner=mock,
                                  sleep_fn=lambda _: None, sys_platform="darwin", machine="arm64")
                self.assertEqual([arg for call in calls for arg in call if arg in ("install", "uninstall")], changes)

    def test_live_console_stops_at_release_and_rejects_timeouts(self):
        # A scene can be disconnected while UIKit remains alive. Exercise real
        # subprocess I/O without launching any Apple tooling.
        line = 'NOVA_IOS {"event":"release","status":0}'
        cmd = [sys.executable, "-I", "-B", "-c",
               f"import time;print({line!r},flush=True);time.sleep(60)"]
        self.assertEqual(rd._console_until_release(cmd, 8).stdout.strip(), line)
        cmd[-1] = """import time
print('private device name NOVA_IOS {"event":"state","frame":2,"path":"private"}', flush=True)
time.sleep(60)"""
        diagnostics = []
        with self.assertRaisesRegex(rd.IosDeviceRunError, "without a release"):
            rd._observe_commands(None, diagnostics)([*cmd, "--console"], timeout=1)
        self.assertEqual(diagnostics, [{"phase": "launch", "timedOut": True,
                                        "events": [{"event": "state", "frame": 2}]}])

    def test_failure_diagnostic_is_private_exclusive_and_separate_from_evidence(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            pkg, pin, receipt = _make_ios_package(root, tag="diagnostics")
            dev = _device_record(name="private phone")
            base = ["--package", str(pkg), "--pin", pin, "--udid", dev["identifier"]]
            success = [root / "success.json", root / "console.log", root / "device.json"]
            live = [*base, "--out", str(success[0]), "--log-out", str(success[1]), "--device-out", str(success[2])]
            valid = [_build_valid_launch_logs(receipt, launch_num=i) for i in (1, 2)]
            original = rd.run_device

            def run(path, logs, expected, **options):
                runner, _ = _make_mock_devicectl_runner(devices=[dev], launch_logs=logs, **options)

                def simulated(**kwargs):
                    return original(**kwargs, runner=runner, sleep_fn=lambda _: None,
                                    sys_platform="darwin", machine="arm64")

                with patch.object(rd, "run_device", side_effect=simulated), redirect_stdout(io.StringIO()), \
                        redirect_stderr(io.StringIO()):
                    self.assertEqual(rd.main([*live, "--failure-log-out", str(path)]), expected)

            partial = "\n".join((dev["identifier"], "private phone", 'NOVA_METAL {"deviceName":"private"}',
                                 'NOVA_IOS {"event":"private"}', 'NOVA_IOS {"event":"state","frame":"private"}',
                                 'NOVA_IOS {"event":', 'NOVA_IOS {"event":"release","status":1,"note":"private"}'))
            for label, options, logs, phases in (
                ("install", {"install_rc": 2}, valid, ["install"]),
                ("launch", {"launch_rc": 3}, [partial], ["install", "launch", "uninstall"]),
                ("incomplete", {}, [valid[0], partial], ["install", "launch", "launch", "uninstall"]),
                ("cleanup", {"uninstall_rc": 4}, valid, ["install", "launch", "launch", "uninstall"]),
                ("still-installed", {"keep_after_uninstall": True}, valid,
                 ["install", "launch", "launch", "uninstall"]),
            ):
                with self.subTest(label=label):
                    path = root / f"{label}.json"
                    run(path, logs, 1, **options)
                    text = path.read_text("utf-8")
                    data = json.loads(text)
                    self.assertIs(data["diagnosticOnly"], True)
                    self.assertEqual([r["phase"] for r in data["commands"]], phases)
                    if label == "still-installed":
                        self.assertIs(data["commands"][-1]["removalConfirmed"], False)
                    if label == "cleanup":
                        self.assertEqual(data["commands"][-1]["returncode"], 4)
                    if partial in logs:
                        self.assertEqual(data["commands"][-2]["events"], [
                            {"event": "metal"}, {"event": "unknown"}, {"event": "state"},
                            {"event": "malformed"}, {"event": "release", "status": 1}])
                    for token in (dev["identifier"], "private", "NOVA_IOS", "NOVA_METAL", receipt["buildId"]):
                        self.assertNotIn(token, text)
                    self.assertFalse(any(p.exists() for p in success))
                    with self.assertRaises(rd.IosDeviceRunError):
                        rd.verify_captured_device_logs(package_dir=pkg, pin=pin, logs_path=path)

            saved = path.read_bytes()
            for invalid in (path, *success, root / "absent/diagnostic", pkg / "diagnostic", _HERE / "diagnostic"):
                with self.subTest(target=invalid), patch.object(rd, "run_device") as invoke, redirect_stderr(io.StringIO()):
                    self.assertEqual(rd.main([*live, "--failure-log-out", str(invalid)]), 1)
                    invoke.assert_not_called()
            self.assertEqual(path.read_bytes(), saved)
            unused = root / "unused.json"
            run(unused, valid, 1, existing=True)
            self.assertFalse(unused.exists())
            with redirect_stderr(io.StringIO()):
                self.assertEqual(rd.main([*base, "--logs", str(path), "--failure-log-out", str(unused)]), 1)
            run(unused, valid, 0)
            self.assertFalse(unused.exists())
            self.assertTrue(all(p.is_file() for p in success))

    def test_diagnostic_tail_retains_only_last_64_events(self):
        lines = [f'NOVA_IOS {{"event":"present","frame":{i}}}' for i in range(100)]
        tail = rd._diagnostic_tail("\n".join(lines))
        self.assertEqual(len(tail), 64)
        self.assertEqual(tail[0], {"event": "present", "frame": 36})
        self.assertEqual(tail[-1], {"event": "present", "frame": 99})

    def test_missing_first_release_cannot_be_supplied_by_second_launch(self):
        with tempfile.TemporaryDirectory() as tmp:
            package, pin, receipt = _make_ios_package(Path(tmp), tag="no-release")
            dev = _device_record()
            logs = [_build_valid_launch_logs(receipt, include_release=False),
                    _build_valid_launch_logs(receipt, launch_num=2)]
            mock, calls = _make_mock_devicectl_runner(devices=[dev], launch_logs=logs)
            with self.assertRaisesRegex(rd.IosDeviceRunError, "launch 1 did not reach"):
                rd.run_device(package_dir=package, pin=pin, udid=dev["identifier"], runner=mock,
                              sleep_fn=lambda _: None, sys_platform="darwin", machine="arm64")
            self.assertEqual(sum("--console" in call for call in calls), 1)
            self.assertEqual(sum("uninstall" in call for call in calls), 1)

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
                installed, = [Path(c[-1]) for c in calls if "install" in c]
                self.assertEqual(installed.name, "NovaGame.app")
                self.assertEqual(installed.exists(), pkg_format == "app")

    def test_04_reject_simulator_apple2_ipad_mini_4_and_invalid_udids(self):
        # Bad UDIDs
        for bad_udid in ("", "   ", "booted", "auto", "simulator-1234", "bad udid with spaces", "short",
                         "12345678", "00000000-0000-0000-0000-000000000000", "0" * 40, "00000000-0000000000000000"):
            with self.assertRaises(rd.IosDeviceRunError):
                rd.validate_udid(bad_udid)
            with self.assertRaises(rd.IosDeviceRunError):
                rd.validate_physical_ios_device_record(_device_record(udid=bad_udid), bad_udid)

        legacy = "a1" * 20
        record = _device_record(udid=legacy, product_type="iPad6,3", marketing_name="iPad Pro",
                                cpu_name="arm64", gpu_family=None)
        record["identifier"] = "EABA7AD5-1111-2222-3333-000011112222"
        self.assertEqual(rd.validate_physical_ios_device_record(record, legacy)["udid"], legacy)

        udid = "00008130-001A2B3C4D5E6F78"
        bad_records = [
            ("virtual_reality", _device_record(udid=udid, reality="virtual"), "physical hardware"),
            ("is_simulator_flag", _device_record(udid=udid, is_simulator=True), "simulator rejected"),
            ("simulator_platform", _device_record(udid=udid, platform_name="iPhoneSimulator"), "simulator"),
            ("simulator_name", _device_record(udid=udid, marketing_name="iPhone 15 Simulator"), "simulator"),
            ("non_arm64_cpu", _device_record(udid=udid, cpu_name="x86_64"), "arm64"),
            ("simulator_cpu", _device_record(udid=udid, cpu_name="arm64_simulator"), "arm64"),
            ("noncanonical_type", _device_record(udid=udid, product_type="iPad5,1 Extra"), "productType"),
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

    def test_metal_capability_bound_to_each_launch_and_readback(self):
        with tempfile.TemporaryDirectory() as tmp:
            pkg, pin, receipt = _make_ios_package(Path(tmp), tag="metal-binding")
            pin_info = rd.pin_package(pkg, pin)
            first = _build_valid_launch_logs(receipt, launch_num=1)
            second = _build_valid_launch_logs(receipt, launch_num=2)
            lines = second.splitlines(keepends=True)
            record = next(line for line in lines if "NOVA_METAL " in line)
            with self.assertRaisesRegex(rd.IosDeviceRunError, "missing NOVA_METAL"):
                rd.verify_device_logs(rd.parse_ios_logs(record + first + second.replace(record, "")), pin_info)
            rejected = (first + second).replace('"readbackSupported":true', '"readbackSupported":false', 1)
            with self.assertRaisesRegex(rd.IosDeviceRunError, "readbackSupported"):
                rd.verify_device_logs(rd.parse_ios_logs(rejected), pin_info)
            # The LIB quad uses an embedded metallib. Absent NVSH data must stay absent.
            raw = (first + second).replace('"nvshVersion":2,', "")
            summary = rd.verify_device_logs(rd.parse_ios_logs(raw), pin_info)
            self.assertIsNone(summary["metal"]["nvshVersion"])
            self.assertIs(summary["metal"]["readbackSupported"], True)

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
                ("pre_pause_touch_only", {"include_resume_touch": False}, "first touch after background/resume"),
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

    def test_live_device_export_round_trip_and_separate_byte_pins(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pkg, pin, receipt = _make_ios_package(root, tag="records")
            selected = _device_record(name="探针 手机")
            other = _device_record(udid="00008000-0011223344556677", name="Other paired device")
            launches = [_build_valid_launch_logs(receipt, launch_num=i) for i in (1, 2)]
            runner, _ = _make_mock_devicectl_runner(devices=[other, selected], launch_logs=launches)
            record, log = root / "采集 设备.json", root / "two.log"
            base = ["--package", str(pkg), "--pin", pin, "--udid", selected["identifier"]]
            live = [*base, "--device-out", str(record), "--log-out", str(log)]
            stdout = io.StringIO()
            original = rd.run_device

            def simulated(**kwargs):
                return original(**kwargs, runner=runner, sleep_fn=lambda _: None,
                                sys_platform="darwin", machine="arm64")

            with patch.object(rd, "run_device", side_effect=simulated), redirect_stdout(stdout):
                self.assertEqual(rd.main(live), 0)
            result = json.loads(stdout.getvalue())
            self.assertEqual(json.loads(record.read_bytes()), selected)
            self.assertNotIn(other["identifier"].encode(), record.read_bytes())
            self.assertEqual(result["deviceSha256"], _sha(record.read_bytes()))
            self.assertEqual(result["logSha256"], _sha(log.read_bytes()))
            replay = [*base, "--logs", str(log), "--log-pin", result["logSha256"],
                      "--device-json", str(record), "--device-pin", result["deviceSha256"]]
            stdout = io.StringIO()
            with redirect_stdout(stdout):
                self.assertEqual(rd.main(replay), 0)
            verified = json.loads(stdout.getvalue())
            self.assertTrue(verified["devicePinVerified"] and verified["logPinVerified"])
            self.assertEqual(verified["device"], result["device"])
            self.assertEqual(verified["deviceSha256"], result["deviceSha256"])
            self.assertEqual(verified["status"], "PASSED_LOG_VERIFY_ONLY")

            original_bytes = record.read_bytes()
            record.write_bytes(original_bytes + b" ")
            with redirect_stderr(io.StringIO()) as err:
                self.assertEqual(rd.main(replay), 1)
                self.assertIn("device metadata SHA-256 mismatch", err.getvalue())
            record.write_bytes(original_bytes)
            target = root / "new"
            for args in (live, [*base, "--device-json", str(record)], [*replay, "--device-out", str(target)],
                         [*base, "--device-out", str(target), "--out", str(target)],
                         [*base, "--device-out", str(target), "--log-out", str(target / "nested")],
                         [*base, "--device-out", str(pkg / "device.json")],
                         [*base, "--logs", str(log), "--device-pin", result["deviceSha256"]]):
                with self.subTest(args=args), patch.object(rd, "run_device") as invoke, redirect_stderr(io.StringIO()):
                    self.assertEqual(rd.main(args), 1)
                    invoke.assert_not_called()
            self.assertEqual(record.read_bytes(), original_bytes)
            self.assertFalse(target.exists())

    def test_live_hardware_must_match_full_os_and_known_gpu_before_export(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pkg, pin, receipt = _make_ios_package(root, tag="mismatch")
            device = _device_record()
            record = root / "device.json"
            for os_ver, gpu, reason in (("18.2.9", "Apple9", "OS version disagree"),
                                        ("18.2", "Apple3", "GPU family disagree")):
                logs = [_build_valid_launch_logs(receipt, launch_num=i, os_version=os_ver, gpu_family=gpu)
                        for i in (1, 2)]
                mock, calls = _make_mock_devicectl_runner(devices=[device], launch_logs=logs)
                with self.subTest(reason=reason), self.assertRaisesRegex(rd.IosDeviceRunError, reason):
                    rd.run_device(package_dir=pkg, pin=pin, udid=device["identifier"], runner=mock,
                                  sleep_fn=lambda _: None, sys_platform="darwin", machine="arm64", device_out=record)
                self.assertTrue(any("uninstall" in cmd for cmd in calls))
                self.assertFalse(record.exists())

            for group, field, value in (("deviceProperties", "osBuildUpdate", 123),
                                       ("deviceProperties", "osBuildUpdate", " "),
                                       ("hardwareProperties", "productType", "HostMac")):
                damaged = _device_record()
                damaged[group][field] = value
                with self.assertRaisesRegex(rd.IosDeviceRunError, field):
                    rd.validate_physical_ios_device_record(damaged, device["identifier"])
            unknown = _device_record(gpu_family=None)
            logs = [_build_valid_launch_logs(receipt, launch_num=i, os_version="18.2.0", gpu_family="Apple9")
                    for i in (1, 2)]
            mock, _ = _make_mock_devicectl_runner(devices=[unknown], launch_logs=logs)
            result, _ = rd.run_device(package_dir=pkg, pin=pin, udid=device["identifier"], runner=mock,
                                      sleep_fn=lambda _: None, sys_platform="darwin", machine="arm64", device_out=record)
            self.assertEqual(result["metal"]["gpuFamily"], "Apple9")
            self.assertEqual(json.loads(record.read_bytes()), unknown)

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
            collision = subprocess.run(
                [sys.executable, "-B", str(script), "--package", str(pkg), "--pin", pin,
                 "--out", str(out_file), "--log-out", str(out_file)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(collision.returncode, 1)
            self.assertIn("distinct files", collision.stderr)
            self.assertFalse(out_file.exists())

            # 1. --logs mode works offline on Windows/Linux/macOS and writes deterministic JSON report
            ok = subprocess.run(
                [sys.executable, "-B", str(script), "--package", str(pkg), "--pin", pin,
                 "--logs", str(log_file), "--out", str(out_file)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(ok.returncode, 0, ok.stderr)
            parsed_out = json.loads(out_file.read_text(encoding="utf-8"))
            self.assertEqual(parsed_out["status"], "PASSED_LOG_VERIFY_ONLY")
            self.assertFalse(parsed_out["logPinVerified"])
            self.assertEqual(parsed_out["logSha256"], _sha(log_file.read_bytes()))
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

    def test_11_first_resume_touch_requires_its_own_generation_receipts_and_pixels(self):
        with tempfile.TemporaryDirectory() as tmp:
            pkg, pin, receipt = _make_ios_package(Path(tmp), tag="resume")
            pin_info = rd.pin_package(pkg, pin)
            raw = _build_valid_launch_logs(receipt) + _build_valid_launch_logs(receipt, launch_num=2)
            events = rd.parse_ios_logs(raw)["iosEvents"]
            down = next(i for i, e in enumerate(events) if e["event"] == "input" and e["serial"] == 4)
            bg, foreground, before = down - 5, down - 2, down - 1
            up, game_down, game_up, after = range(down + 1, down + 5)
            for label, index, changes in (
                ("resigned only", bg, {"flags": rd.FLAG_VISIBLE | rd.FLAG_SIZED | rd.FLAG_CANCEL}),
                ("stale suspension", bg, {"generation": 5}),
                ("retained pointer", bg + 1, {"captured": 2}),
                ("dirty foreground", foreground, {"captured": 2}),
                ("unfocused", foreground, {"focused": False}),
                ("wrong foreground generation", foreground, {"generation": 7}),
                ("pending previous change", before, {"desired": 0}),
                ("replayed input", down, {"serial": 1}),
                ("old capture", down, {"generation": 5}),
                ("old uncapture", up, {"generation": 5}),
                ("duplicate edge", up, {"kind": rd.KIND_CAPTURE}),
                ("uncapture first", down, {"kind": rd.KIND_UNCAPTURE}),
                ("duplicate serial", up, {"serial": 4}),
                ("wrong receipt", game_down, {"serial": 1}),
                ("ui stole tap", game_down, {"result": rd.INPUT_RESULT_UI}),
                ("uncapture cancelled", game_up, {"result": rd.INPUT_RESULT_CANCELLED, "deliveredFrame": 0}),
                ("replayed delivery", game_up, {"deliveredFrame": 1}),
                ("stale present", after, {"generation": 5}),
                ("bool desired", after, {"desired": False}),
                ("unchanged desired", after, {"desired": 1}),
                ("uncleared pressed", after, {"pressed": 1}),
                ("uncleared pointer", after, {"captured": 2}),
                ("unchanged actual pixels", after, {k: events[before][k] for k in ("revision", "outfit", "r", "g")}),
            ):
                with self.subTest(case=label):
                    parsed = rd.parse_ios_logs(raw)
                    parsed["iosEvents"][index].update(changes)
                    reason = ("leaked captured=2" if label == "retained pointer"
                              else "first touch after background/resume")
                    with self.assertRaisesRegex(rd.IosDeviceRunError, reason):
                        rd.verify_device_logs(parsed, pin_info)

            for index in (bg + 2, down, up, game_down, game_up, after):
                with self.subTest(missing=index):
                    parsed = rd.parse_ios_logs(raw)
                    del parsed["iosEvents"][index]
                    with self.assertRaisesRegex(rd.IosDeviceRunError, "first touch after background/resume"):
                        rd.verify_device_logs(parsed, pin_info)

            # A second successful tap cannot hide a failed first one.
            parsed = rd.parse_ios_logs(raw)
            parsed["iosEvents"][down:down] = [
                events[down], events[up],
                dict(events[game_down], result=rd.INPUT_RESULT_IGNORED),
                dict(events[game_up], result=rd.INPUT_RESULT_IGNORED),
            ]
            with self.assertRaisesRegex(rd.IosDeviceRunError, "not delivered to Game"):
                rd.verify_device_logs(parsed, pin_info)

            parsed = rd.parse_ios_logs(raw)
            parsed["iosEvents"].insert(after + 1, events[game_up])
            with self.assertRaisesRegex(rd.IosDeviceRunError, "replayed input or receipt"):
                rd.verify_device_logs(parsed, pin_info)

            # First touch may precede the first resumed display-link tick.
            parsed = rd.parse_ios_logs(raw)
            del parsed["iosEvents"][before]
            self.assertTrue(rd.verify_device_logs(parsed, pin_info)["scenarios"]["firstResumeTouch"])
            for hold in (True, False):
                restored = (_build_valid_launch_logs(receipt, hold_resume_touch=hold)
                            + _build_valid_launch_logs(receipt, launch_num=2))
                report = rd.verify_device_logs(rd.parse_ios_logs(restored), pin_info)
                detail = report["launches"][0]["firstResumeTouch"]
                self.assertEqual((detail["generation"], detail["captureSerial"], detail["uncaptureSerial"]), (6, 4, 5))
                self.assertEqual(detail["revision"], pin_info["pRevision"])
                self.assertTrue(report["scenarios"]["firstResumeTouch"])

    def test_interruption_bits_and_release_frames_are_observed_per_launch(self):
        with tempfile.TemporaryDirectory() as tmp:
            pkg, pin, receipt = _make_ios_package(Path(tmp), tag="interrupt")
            info = rd.pin_package(pkg, pin)
            raw = _build_valid_launch_logs(receipt) + _build_valid_launch_logs(receipt, launch_num=2)
            events = rd.parse_ios_logs(raw)["iosEvents"]
            interrupted = next(i for i, event in enumerate(events) if event.get("interrupted"))
            for change in ({"interrupted": False}, {"flags": rd.FLAG_VISIBLE | rd.FLAG_CANCEL},
                           {"focused": True}, {"suspended": False},
                           {"flags": events[interrupted]["flags"] | rd.FLAG_FOCUS}):
                parsed = rd.parse_ios_logs(raw)
                parsed["iosEvents"][interrupted].update(change)
                with self.subTest(change=change), self.assertRaisesRegex(rd.IosDeviceRunError, "interrupt"):
                    rd.verify_device_logs(parsed, info)
            releases = [i for i, e in enumerate(events) if e["event"] == "release"]
            self.assertEqual(len(releases), 2)
            for i in releases:
                for change in ({"gameFrames": False}, {"gameFrames": 0}, {"frame": 0, "gameFrames": 0}):
                    parsed = rd.parse_ios_logs(raw)
                    parsed["iosEvents"][i].update(change)
                    with self.subTest(index=i, change=change), self.assertRaisesRegex(
                            rd.IosDeviceRunError, "release frame"):
                        rd.verify_device_logs(parsed, info)
            self.assertTrue(all(rd.verify_device_logs(rd.parse_ios_logs(raw), info)["scenarios"].values()))

    def test_12_cli_pins_exact_bytes_before_decoding_and_restores(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pkg, pin, receipt = _make_ios_package(root, tag="raw")
            lf = (_build_valid_launch_logs(receipt) + _build_valid_launch_logs(receipt, launch_num=2)).encode("utf-8")
            crlf = lf.replace(b"\n", b"\r\n")
            log_file = root / "captured.log"
            report_file = root / "out.json"
            cmd = [sys.executable, "-B", str(_HERE / "run_device.py"), "--package", str(pkg), "--pin", pin,
                   "--out", str(report_file)]
            for data, digest, reason in (
                (lf, _sha(crlf), "SHA-256 mismatch"),
                (crlf, _sha(lf), "SHA-256 mismatch"),
                (crlf, "bad", "lowercase SHA-256"),
                (b"\xff", _sha(crlf), "SHA-256 mismatch"),
                (b"\xff", _sha(b"\xff"), "UTF-8"),
                (None, _sha(crlf), "--log-pin requires --logs"),
            ):
                with self.subTest(reason=reason, pin=digest):
                    args = cmd + ["--log-pin", digest]
                    if data is not None:
                        log_file.write_bytes(data)
                        args += ["--logs", str(log_file)]
                    failure = subprocess.run(args, capture_output=True, text=True, check=False)
                    self.assertEqual(failure.returncode, 1)
                    self.assertIn(reason, failure.stderr)
                    self.assertNotIn("Traceback", failure.stderr)
                    self.assertFalse(report_file.exists())

            log_file.write_bytes(crlf)
            ok = subprocess.run(cmd + ["--logs", str(log_file), "--log-pin", _sha(crlf)],
                                capture_output=True, text=True, check=False)
            self.assertEqual(ok.returncode, 0, ok.stderr)
            report = json.loads(report_file.read_bytes())
            self.assertEqual(report["status"], "PASSED_LOG_VERIFY_ONLY")
            self.assertTrue(report["logPinVerified"])
            self.assertEqual(report["logSha256"], _sha(crlf))
            self.assertNotEqual(report["logSha256"], _sha(lf))


if __name__ == "__main__":
    unittest.main()
