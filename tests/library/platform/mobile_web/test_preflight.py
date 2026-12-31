"""Unit, mock-ADB/iOS, security, and live-b3 preflight tests for run_preflight.py."""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import socket
import stat
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

_HERE = Path(__file__).resolve().parent
for _path in (_HERE, _HERE.parents[1] / "audit"):
    if str(_path) not in sys.path:
        sys.path.insert(0, str(_path))

import check_mobile_matrix as cmm
import run_preflight as pf
import test_mobile_matrix as tmm
from historical_inputs import web_inputs

_REAL_MATRIX, _REAL_MATRIX_PIN = web_inputs()


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _write_json(path: Path, obj: dict) -> str:
    path.parent.mkdir(parents=True, exist_ok=True)
    raw = (json.dumps(obj, sort_keys=True, separators=(",", ":")) + "\n").encode("utf-8")
    path.write_bytes(raw)
    return _sha(raw)


def _completed(args: list[str], stdout: str = "", stderr: str = "", rc: int = 0) -> subprocess.CompletedProcess[str]:
    return subprocess.CompletedProcess(args=args, returncode=rc, stdout=stdout, stderr=stderr)


class AdbAndIosDiscoveryTests(unittest.TestCase):
    def test_adb_missing_reports_blocked(self):
        with tempfile.TemporaryDirectory() as tmp:
            missing = Path(tmp) / "no_such_adb.exe"
            res = pf.check_adb_devices(adb_path=missing)
            self.assertEqual(res["status"], "BLOCKED")
            self.assertFalse(res["adbAvailable"])
            self.assertEqual(res["physicalDevices"], [])

    def test_adb_filters_emulators_qemu_and_unauthorized_vs_physical(self):
        with tempfile.TemporaryDirectory() as tmp:
            fake_adb = Path(tmp) / "adb.exe"
            fake_adb.write_bytes(b"mock")

            devices_out = "\n".join([
                "List of devices attached",
                "emulator-5554          device product:sdk_gphone64 model:Pixel_7_Pro",
                "127.0.0.1:5555         device product:vbox86p model:Android_SDK",
                "unauth99               unauthorized usb:1-2",
                "be9phys01              device product:rubens model:22041216C device:rubens",
                "",
            ])

            props = {
                ("127.0.0.1:5555", "ro.kernel.qemu"): "1",
                ("127.0.0.1:5555", "ro.product.model"): "Android SDK built for arm64",
                ("be9phys01", "ro.kernel.qemu"): "0",
                ("be9phys01", "ro.product.model"): "22041216C",
                ("be9phys01", "ro.build.version.release"): "14",
                ("be9phys01", "ro.product.cpu.abi"): "arm64-v8a",
            }

            def fake_runner(cmd, **kwargs):
                if "devices" in cmd:
                    return _completed(cmd, stdout=devices_out)
                if "getprop" in cmd:
                    serial = cmd[cmd.index("-s") + 1]
                    prop = cmd[-1]
                    return _completed(cmd, stdout=props.get((serial, prop), "") + "\n")
                return _completed(cmd, rc=1, stderr="unexpected command")

            res = pf.check_adb_devices(adb_path=fake_adb, runner=fake_runner)
            self.assertEqual(res["status"], "READY")
            self.assertEqual(len(res["physicalDevices"]), 1)
            self.assertEqual(res["physicalDevices"][0]["serial"], "be9phys01")
            self.assertEqual(res["physicalDevices"][0]["osVersion"], "Android 14")
            self.assertEqual(res["physicalDevices"][0]["abi"], "arm64-v8a")
            self.assertEqual([e["serial"] for e in res["emulators"]], ["127.0.0.1:5555", "emulator-5554"])
            self.assertEqual([n["serial"] for n in res["nonReady"]], ["unauth99"])

    def test_adb_requires_physical_arm64_and_successful_property_reads(self):
        with tempfile.TemporaryDirectory() as tmp:
            adb = Path(tmp) / "adb.exe"
            adb.write_bytes(b"mock")
            props = {"ro.product.cpu.abi": "arm64-v8a", "ro.product.model": "22041216C",
                     "ro.build.version.release": "14", "ro.hardware": "chip",
                     "ro.kernel.qemu": "0", "ro.boot.qemu": ""}

            def runner(cmd, **kwargs):
                if "devices" in cmd:
                    return _completed(cmd, stdout="List of devices attached\nbe9phys01\tdevice\n")
                value = props[cmd[-1]]
                if value is None:
                    return _completed(cmd, rc=1)
                return _completed(cmd, stdout=value + "\n")

            def probe():
                return pf.check_adb_devices(adb_path=adb, runner=runner)

            for prop, bad in (("ro.kernel.qemu", "YeS"), ("ro.boot.qemu", "1"), ("ro.boot.qemu", "TRUE"),
                              ("ro.hardware", "RANCHU"), ("ro.product.model", "sdk_gphone64_arm64")):
                with self.subTest(prop=prop, bad=bad), mock.patch.dict(props, {prop: bad}):
                    res = probe()
                    self.assertEqual(res["status"], "BLOCKED")
                    self.assertEqual(res["physicalDevices"], [])
                    self.assertEqual(len(res["emulators"]), 1)
            for prop, bad in (("ro.product.cpu.abi", "x86_64"), ("ro.product.cpu.abi", ""),
                              ("ro.boot.qemu", None), ("ro.kernel.qemu", None), ("ro.hardware", None),
                              ("ro.product.model", ""), ("ro.build.version.release", "")):
                with self.subTest(prop=prop, bad=bad), mock.patch.dict(props, {prop: bad}):
                    res = probe()
                    self.assertEqual(res["status"], "BLOCKED")
                    self.assertEqual(res["physicalDevices"], [])
                    self.assertEqual(res["emulators"], [])
                    self.assertEqual(len(res["nonReady"]), 1)
            self.assertEqual(probe()["status"], "READY")

    def test_adb_only_emulator_or_unauthorized_stays_blocked(self):
        with tempfile.TemporaryDirectory() as tmp:
            fake_adb = Path(tmp) / "adb.exe"
            fake_adb.write_bytes(b"mock")

            emu_only = "List of devices attached\nemulator-5554\tdevice\n"
            res_emu = pf.check_adb_devices(
                adb_path=fake_adb,
                runner=lambda cmd, **kw: _completed(cmd, stdout=emu_only),
            )
            self.assertEqual(res_emu["status"], "BLOCKED")
            self.assertEqual(res_emu["physicalDevices"], [])
            self.assertEqual(len(res_emu["emulators"]), 1)

            unauth_only = "List of devices attached\nbe9phys01\tunauthorized\n"
            res_unauth = pf.check_adb_devices(
                adb_path=fake_adb,
                runner=lambda cmd, **kw: _completed(cmd, stdout=unauth_only),
            )
            self.assertEqual(res_unauth["status"], "BLOCKED")
            self.assertEqual(len(res_unauth["nonReady"]), 1)

            res_fail = pf.check_adb_devices(
                adb_path=fake_adb,
                runner=lambda cmd, **kw: _completed(cmd, rc=1, stderr="daemon failed"),
            )
            self.assertEqual(res_fail["status"], "BLOCKED")
            self.assertIn("exited 1", res_fail["reason"])

    def test_ios_device_probe_ready_and_blocked(self):
        with tempfile.TemporaryDirectory() as tmp:
            fake_tool = Path(tmp) / "idevice_id"
            fake_tool.write_bytes(b"mock")

            res_ready = pf.check_ios_devices(
                idevice_id_path=fake_tool,
                runner=lambda cmd, **kw: _completed(cmd, stdout="00008120-00AABBCCDDEEFF01\n"),
            )
            self.assertEqual(res_ready["status"], "READY")
            self.assertEqual(res_ready["physicalDevices"], ["00008120-00AABBCCDDEEFF01"])

            res_sim = pf.check_ios_devices(
                idevice_id_path=fake_tool,
                runner=lambda cmd, **kw: _completed(cmd, stdout="iPhone-Simulator-18\n"),
            )
            self.assertEqual(res_sim["status"], "BLOCKED")
            self.assertEqual(res_sim["physicalDevices"], [])

            res_missing = pf.check_ios_devices(idevice_id_path=Path(tmp) / "missing_tool")
            self.assertEqual(res_missing["status"], "BLOCKED")
            self.assertFalse(res_missing["probeToolAvailable"])

    def test_ios_discovery_requires_physical_udids_and_clean_list_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            tool = Path(tmp) / "idevice_id"
            tool.write_bytes(b"mock")
            physical = "00008130-0011223344556677"
            legacy = "a7" * 20

            def probe(lines: str, rc: int = 0):
                def invoke(cmd, **kw):
                    self.assertEqual(cmd, [str(tool), "-l"])
                    return _completed(cmd, stdout=lines, rc=rc)
                return pf.check_ios_devices(idevice_id_path=tool, runner=invoke)

            for invalid in ("No devices found", "ERROR: Unable to retrieve device list!",
                            "00008120-00AABBCCDD", "0" * 40, "00000000-0000000000000000",
                            "11111111-2222-3333-4444-555555555555", "z" * 40,
                            physical + " (Network)", " " + physical, physical + "\nwarning"):
                with self.subTest(invalid=invalid):
                    result = probe(invalid + "\n")
                    self.assertEqual(result["status"], "BLOCKED")
                    self.assertEqual(result["physicalDevices"], [])
                    self.assertTrue(result["probeToolAvailable"])
                    self.assertIn("UDID", result["reason"])
            self.assertEqual(probe(physical, rc=1)["status"], "BLOCKED")
            self.assertEqual(probe("\n")["reason"], "no physical iOS device attached")
            ready = probe(f"{legacy}\r\n{physical}\r\n{legacy}\r\n")
            self.assertEqual(ready["physicalDevices"], sorted([legacy, physical]))
            self.assertEqual(ready["status"], "READY")


class PreflightCoreAndSecurityTests(unittest.TestCase):
    def test_loopback_bind_passes_and_handles_oserror(self):
        ok = pf.check_loopback_bind()
        self.assertEqual(ok["status"], "PASSED")
        self.assertTrue(ok["ephemeralBindOk"])
        self.assertTrue(ok["roundtripOk"])
        self.assertTrue(ok["closedCleanly"])
        # Ensure no random port leaks into canonical output
        self.assertNotIn("port", ok)

        with mock.patch.object(socket.socket, "bind", side_effect=OSError("address unavailable")):
            bad = pf.check_loopback_bind()
            self.assertEqual(bad["status"], "FAILED")
            self.assertFalse(bad["ephemeralBindOk"])

    def test_preflight_blocked_without_devices_ready_with_mock_devices_and_passed_with_8cells(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            fx = tmm._build_full_8cell_fixture(root)
            missing_adb = root / "no_adb"
            missing_ios = root / "no_ios"

            # 1. Host tooling passes, 0 devices, 0 runs -> BLOCKED_NO_PHYSICAL_DEVICES
            rep1 = pf.run_preflight(
                matrix_path=fx["matrix_path"],
                matrix_pin=fx["matrix_pin"],
                adb_path=missing_adb,
                idevice_id_path=missing_ios,
            )
            rep1_again = pf.run_preflight(
                matrix_path=fx["matrix_path"],
                matrix_pin=fx["matrix_pin"],
                adb_path=missing_adb,
                idevice_id_path=missing_ios,
            )
            self.assertEqual(rep1, rep1_again, "preflight report must be deterministic")
            self.assertEqual(pf.format_preflight_text(rep1), pf.format_preflight_text(rep1_again))
            self.assertEqual(rep1["verdict"], "BLOCKED")
            self.assertEqual(rep1["preflightStatus"], "BLOCKED_NO_PHYSICAL_DEVICES")
            self.assertTrue(rep1["hostToolingReady"])
            self.assertFalse(rep1["physicalDevicesReady"])
            self.assertEqual(rep1["checks"]["frozenMatrix"]["status"], "PASSED")
            self.assertEqual(rep1["checks"]["loopbackBind"]["status"], "PASSED")
            self.assertEqual(rep1["checks"]["screenshotsVerifier"]["status"], "PASSED")
            self.assertEqual(rep1["checks"]["webgl2Capabilities"]["status"], "PASSED")
            self.assertEqual(rep1["checks"]["mobileMatrix"]["status"], "BLOCKED")
            self.assertEqual(rep1["checks"]["mobileMatrix"]["notRunCells"], 8)

            # 2. Both physical Android & iOS devices mocked as connected, 0 runs -> READY_FOR_DEVICE_RUNS but still BLOCKED
            fake_adb = root / "adb.exe"
            fake_adb.write_bytes(b"mock")
            fake_ios = root / "idevice_id"
            fake_ios.write_bytes(b"mock")

            def dual_device_runner(cmd, **kw):
                exe = Path(cmd[0]).name
                if exe == "idevice_id":
                    return _completed(cmd, stdout="00008120-00AABBCCDDEEFF01\n")
                if "devices" in cmd:
                    return _completed(cmd, stdout="List of devices attached\nbe9phys01\tdevice model:22041216C\n")
                if "getprop" in cmd:
                    p = cmd[-1]
                    vals = {"ro.kernel.qemu": "0", "ro.product.model": "22041216C", "ro.build.version.release": "14", "ro.product.cpu.abi": "arm64-v8a"}
                    return _completed(cmd, stdout=vals.get(p, "") + "\n")
                return _completed(cmd, rc=1)

            rep2 = pf.run_preflight(
                matrix_path=fx["matrix_path"],
                matrix_pin=fx["matrix_pin"],
                adb_path=fake_adb,
                idevice_id_path=fake_ios,
                subprocess_runner=dual_device_runner,
            )
            self.assertEqual(rep2["verdict"], "BLOCKED")
            self.assertEqual(rep2["preflightStatus"], "READY_FOR_DEVICE_RUNS")
            self.assertTrue(rep2["hostToolingReady"])
            self.assertTrue(rep2["physicalDevicesReady"])
            self.assertEqual(rep2["targetReadiness"], {"android-chrome": "READY", "ios-safari": "READY"})

            # 3. All 8/8 verified cells + valid WebGL2 report -> PASSED (exit 0)
            wgl_report = pf._build_self_check_webgl2_report(
                {"matrixPin": fx["matrix_pin"], "builds": fx["builds"]}
            )
            wgl_path = root / "webgl2.json"
            wgl_pin = _write_json(wgl_path, wgl_report)

            rep3 = pf.run_preflight(
                matrix_path=fx["matrix_path"],
                matrix_pin=fx["matrix_pin"],
                adb_path=missing_adb,
                idevice_id_path=missing_ios,
                session_specs=fx["sessions"],
                screenshot_specs=fx["screenshots"],
                webgl2_report_specs=[(wgl_path, wgl_pin)],
            )
            self.assertEqual(rep3["verdict"], "PASSED")
            self.assertEqual(rep3["preflightStatus"], "PASSED")
            self.assertEqual(rep3["blockers"], [])
            self.assertEqual(rep3["checks"]["mobileMatrix"]["passedCells"], 8)
            self.assertEqual(rep3["checks"]["webgl2Capabilities"]["verifiedExternalReports"], 1)

            # 4. Tampered WebGL2 report -> FAILED
            bad_wgl = json.loads(json.dumps(wgl_report))
            bad_wgl["environment"]["webglRenderer"] = "Google SwiftShader"
            bad_wgl_path = root / "bad_webgl2.json"
            bad_wgl_pin = _write_json(bad_wgl_path, bad_wgl)
            rep_bad_wgl = pf.run_preflight(
                matrix_path=fx["matrix_path"],
                matrix_pin=fx["matrix_pin"],
                adb_path=missing_adb,
                idevice_id_path=missing_ios,
                webgl2_report_specs=[(bad_wgl_path, bad_wgl_pin)],
            )
            self.assertEqual(rep_bad_wgl["verdict"], "FAILED")
            self.assertEqual(rep_bad_wgl["checks"]["webgl2Capabilities"]["status"], "FAILED")

    def test_cli_exit_codes_and_security_guards(self):
        script = _HERE / "run_preflight.py"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            fx = tmm._build_full_8cell_fixture(root)

            # Bad matrix pin -> exit 1
            r_bad = subprocess.run(
                [
                    sys.executable, "-B", str(script),
                    "--matrix", str(fx["matrix_path"]),
                    "--matrix-pin", "0" * 64,
                    "--json",
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_bad.returncode, 1)
            self.assertEqual(json.loads(r_bad.stdout)["verdict"], "FAILED")

            # Valid matrix, no physical evidence -> exit 2 (BLOCKED) in both text and --json
            out_json = root / "preflight.json"
            r_blk = subprocess.run(
                [
                    sys.executable, "-B", str(script),
                    "--matrix", str(fx["matrix_path"]),
                    "--matrix-pin", fx["matrix_pin"],
                    "--adb", str(root / "no_adb"),
                    "--idevice-id", str(root / "no_ios"),
                    "--out", str(out_json),
                    "--json",
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_blk.returncode, 2, r_blk.stderr)
            self.assertEqual(json.loads(r_blk.stdout)["verdict"], "BLOCKED")
            self.assertTrue(out_json.is_file())

            # Refusing to overwrite existing --out -> exit 1
            r_ow = subprocess.run(
                [
                    sys.executable, "-B", str(script),
                    "--matrix", str(fx["matrix_path"]),
                    "--matrix-pin", fx["matrix_pin"],
                    "--adb", str(root / "no_adb"),
                    "--idevice-id", str(root / "no_ios"),
                    "--out", str(out_json),
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_ow.returncode, 1)

            # Full 8-cell bundle -> exit 0 (PASSED)
            bundle = {
                "schema": cmm.MATRIX_INPUTS_SCHEMA,
                "matrixPin": fx["matrix_pin"],
                "sessions": [{"file": sp.relative_to(root).as_posix(), "sha256": spin} for sp, spin in fx["sessions"]],
                "screenshots": [{"file": mp.relative_to(root).as_posix(), "sha256": mpin} for mp, mpin in fx["screenshots"]],
            }
            bundle_path = root / "inputs.json"
            bundle_pin = _write_json(bundle_path, bundle)
            r_pass = subprocess.run(
                [
                    sys.executable, "-B", str(script),
                    "--matrix", str(fx["matrix_path"]),
                    "--matrix-pin", fx["matrix_pin"],
                    "--adb", str(root / "no_adb"),
                    "--idevice-id", str(root / "no_ios"),
                    "--inputs", str(bundle_path),
                    "--inputs-pin", bundle_pin,
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_pass.returncode, 0, r_pass.stderr)
            self.assertIn("Verdict: PASSED (PASSED)", r_pass.stdout)

            # Drive-relative paths rejected
            with self.assertRaises(pf.PreflightError):
                pf._reject_drive_relative(Path("C:rel_matrix.json"), "--matrix")

            # Dangling symlink on --out rejected BEFORE Path.resolve()
            dangling = root / "dangling_out.json"
            order: list[str] = []
            orig_lexists = os.path.lexists
            orig_resolve = Path.resolve

            def fake_lexists(p):
                if Path(p) == dangling:
                    order.append("lexists")
                    return True
                return orig_lexists(p)

            def fake_resolve(self, *a, **kw):
                if self == dangling:
                    order.append("resolve")
                return orig_resolve(self, *a, **kw)

            with mock.patch("os.path.lexists", side_effect=fake_lexists), \
                 mock.patch.object(Path, "resolve", fake_resolve):
                with self.assertRaises(pf.PreflightError):
                    pf.write_output_exclusive(dangling, {"verdict": "BLOCKED"})
                self.assertEqual(order, ["lexists"])

            # Symlink input rejected BEFORE .resolve()
            fake_link = root / "link_matrix.json"
            seen_lstat: list[Path] = []
            orig_lstat = Path.lstat

            def fake_lstat(self):
                seen_lstat.append(self)
                if self == fake_link:
                    return os.stat_result((stat.S_IFLNK | 0o777, 0, 0, 1, 0, 0, 0, 0, 0, 0))
                return orig_lstat(self)

            with mock.patch.object(Path, "lstat", fake_lstat):
                chk, info = pf.check_frozen_matrix(fake_link, fx["matrix_pin"])
                self.assertEqual(chk["status"], "FAILED")
                self.assertIsNone(info)
                self.assertIn(fake_link, seen_lstat)


class LiveFrozenB3PreflightTests(unittest.TestCase):
    def test_readonly_live_preflight_against_frozen_b3_matrix(self):
        if not _REAL_MATRIX.is_file():
            self.skipTest("frozen desktop-w2-b3 matrix not present on this host")

        script = _HERE / "run_preflight.py"
        r_json = subprocess.run(
            [
                sys.executable, "-B", str(script),
                "--matrix", str(_REAL_MATRIX),
                "--matrix-pin", _REAL_MATRIX_PIN,
                "--json",
            ],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(r_json.returncode, 2, r_json.stderr)
        data = json.loads(r_json.stdout)
        self.assertEqual(data["schema"], pf.PREFLIGHT_SCHEMA)
        self.assertEqual(data["verdict"], "BLOCKED")
        self.assertTrue(data["hostToolingReady"])
        self.assertEqual(data["matrixPin"], _REAL_MATRIX_PIN)
        self.assertEqual(data["checks"]["frozenMatrix"]["status"], "PASSED")
        self.assertEqual(data["checks"]["frozenMatrix"]["packageCount"], 4)
        self.assertEqual(data["checks"]["loopbackBind"]["status"], "PASSED")
        self.assertEqual(data["checks"]["screenshotsVerifier"]["status"], "PASSED")
        self.assertEqual(data["checks"]["webgl2Capabilities"]["status"], "PASSED")
        self.assertEqual(data["checks"]["mobileMatrix"]["status"], "BLOCKED")
        self.assertEqual(data["checks"]["mobileMatrix"]["notRunCells"], 8)

        r_text = subprocess.run(
            [
                sys.executable, "-B", str(script),
                "--matrix", str(_REAL_MATRIX),
                "--matrix-pin", _REAL_MATRIX_PIN,
            ],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(r_text.returncode, 2, r_text.stderr)
        self.assertIn("Verdict: BLOCKED", r_text.stdout)
        self.assertIn("[frozenMatrix]        PASSED", r_text.stdout)
        self.assertIn("[mobileMatrix]        BLOCKED", r_text.stdout)


if __name__ == "__main__":
    unittest.main()
