"""Offline synthetic tests. No ADB process and no physical-device evidence."""
from __future__ import annotations

import contextlib
from copy import deepcopy
import hashlib
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import check_device_matrix as matrix
from test_android_matrix import _build_full_matrix, _PROJECT_DIR
from test_gles3_log import _context
from test_run_device import DroppedTap, MockAdbDevice


def _pinned(path, data):
    if not isinstance(data, bytes):
        data = json.dumps(data, sort_keys=True).encode()
    path.write_bytes(data)
    return str(path), hashlib.sha256(data).hexdigest()


class _GlesContextDevice(MockAdbDevice):
    def _emit_android(self, payload):
        if payload["event"] == "application":
            self._logged_device = 1
        elif payload["event"] == "state" and payload["device"] != self._logged_device:
            self._logged_device = payload["device"]
        else:
            return super()._emit_android(payload)
        header = f"12-27 22:00:00.100  {self._pid}  {self._pid} I NovaGraphics: NOVA_GLES3 "
        self.logcat_lines.append(header + json.dumps(_context(self._target_gen, self._width, self._height)))
        super()._emit_android(payload)


def _fixture(folder, pin, receipt, tier, *, drop=False, modern=False, device_api=None, context=False):
    serial = "TEST-13" if tier == "vulkan-1.3" else "TEST-11"
    policy = "enhanced" if tier == "vulkan-1.3" else "classic"
    if modern:
        policy = "modern"
    if drop:
        serial = "PHONE"
    device = _GlesContextDevice if context else MockAdbDevice
    mock = device(receipt, serial=serial, vulkan_policy=policy, adb_port=5111, vulkan_device_api=device_api)
    dropped = DroppedTap()

    def simulate(cmd, *, timeout):
        response = dropped(mock, cmd[5:]) if drop else None
        if response is not None:
            return subprocess.CompletedProcess(cmd, *response)
        return mock(cmd, timeout=timeout)

    report, raw = matrix.device.run_device(
        package_dir=folder, pin=pin, serial=serial, adb_path="adb", adb_port=5111,
        adb_runner=simulate, retry_confirmed_drop=drop,
        step_delay_sec=0, timeout_sec=1, sleep_fn=lambda _: None)
    # The runner's mock uses a fixed clock. Give each synthetic command its own interval.
    stamp = 1798434002
    capture = report["capture"]
    windows = iter(capture["windowChecks"][4 if drop else 0:])
    for dispatch in capture["dispatches"][2 if drop else 0:]:
        if dispatch["args"][1] != "CANCEL":
            for _ in range(2):
                next(windows)["time"] = f"{stamp}.100000000"
                stamp += 1
        dispatch.update(start=f"{stamp}.300000000", end=f"{stamp}.500000000")
        stamp += 1
    if drop:
        recovery = capture["recoveryDropCheck"]
        dispatch = capture["dispatches"][recovery["firstDispatch"]]
        recovery["interval"] = [dispatch["start"], dispatch["end"]]
    return report, raw.encode()


class DeviceMatrixTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        root = tempfile.TemporaryDirectory()
        cls.addClassCleanup(root.cleanup)
        cls.base = base = Path(root.name)
        kit, kit_pin, packages = _build_full_matrix(base)
        frozen = matrix.builds.audit_android_matrix(kit, kit_pin, packages, _PROJECT_DIR)
        cls.builds = _pinned(base / "matrix.json", frozen)
        cls.packages = [(str(p), h) for p, h in packages]
        cls.pins = matrix.pin_builds(frozen, cls.packages)
        cls.runs = {}
        for folder, pin in packages:
            receipt = cls.pins[pin]["receipt"]
            for tier in matrix.TIERS[receipt["backend"]]:
                key = "-".join([tier, receipt["profile"], receipt["language"]])
                report, log = _fixture(folder, pin, receipt, tier)
                cls.runs[key] = (*_pinned(base / (key + ".json"), report), *_pinned(base / (key + ".log"), log))

    def invoke(self, runs, code, *, extra=(), name=""):
        path = self.base / (name or self._testMethodName + ".json")
        args = ["--matrix", *self.builds]
        for app in self.packages:
            args.extend(("--app", *app))
        for run in runs:
            args.extend(("--run", *run))
        args.extend((*extra, "--out", str(path)))
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(matrix.main(args), code, err.getvalue())
        if code == 1:
            self.assertFalse(path.exists())
            return None
        return json.loads(path.read_bytes())

    def pair(self, key="vulkan-1.1-development-native"):
        path, _, log, _ = self.runs[key]
        return json.loads(Path(path).read_bytes()), Path(log).read_bytes()

    def test_full_grid_and_no_overwrite(self):
        result = self.invoke(self.runs.values(), 0)
        self.assertEqual((result["verdict"], result["passedCells"], result["notRunCells"]), ("PASSED", 12, []))
        self.assertNotIn("TEST-11", json.dumps(result))
        path = self.base / (self._testMethodName + ".json")
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(matrix.main(["--matrix", *self.builds,
                                          *(arg for p in self.packages for arg in ("--app", *p)),
                                          "--out", str(path)]), 1)
        self.assertEqual(json.loads(path.read_bytes()), result)

    def test_output_inside_package_and_bad_arguments_fail(self):
        dest = Path(self.packages[0][0]) / "should-not-exist.json"
        self.invoke([], 1, name=str(dest))
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(matrix.main(["--matrix", self.builds[0]]), 1)

    def test_missing_caps_mandatory_only_for_vulkan(self):
        self.invoke([self.runs["vulkan-1.1-development-native"]], 1, extra=("--require-vulkan-caps",))
        result = self.invoke([self.runs["gles3-development-native"]], 2, extra=("--require-vulkan-caps",))
        self.assertTrue(result["requireVulkanCaps"])

    def test_gles_contexts_required_on_each_open_and_cold_launch(self):
        flag = ("--require-gles3-context",)
        self.invoke([self.runs["gles3-development-native"]], 1, extra=flag)
        pin, package = next((pin, p) for pin, p in self.pins.items() if p["receipt"]["backend"] == "gles3")
        folder = next(Path(p) for p, h in self.packages if h == pin)
        report, raw = _fixture(folder, pin, package["receipt"], "gles3", context=True)
        lines = raw.splitlines(keepends=True)
        indices = [i for i, line in enumerate(lines) if b"NOVA_GLES3 " in line]
        self.assertEqual(len(indices), 3)
        for index in indices:
            with self.subTest(missing=index):
                log = _pinned(self.base / "broken-gles.log", b"".join(lines[:index] + lines[index + 1:]))
                broken = dict(report, logcatSha256=log[1])
                run = (*_pinned(self.base / "broken-gles.json", broken), *log)
                self.invoke([run], 1)
        run = (*_pinned(self.base / "gles.json", report), *_pinned(self.base / "gles.log", raw))
        result = self.invoke([run], 2, extra=flag)
        self.assertTrue(result["requireGles3Context"])
        cell = next(c for c in result["cells"].values() if c["status"] == "PASSED")
        self.assertTrue(cell["contextVerified"])
        self.assertEqual(cell["gles3Context"]["renderer"], 'Test "GPU"')

    def test_vulkan_caps_required_in_each_of_three_windows(self):
        report, raw = self.pair()
        lines = []
        for line in raw.decode().replace("22:00:00.090", "22:00:00.100").splitlines():
            lines.append(line)
            if "NOVA_VULKAN " in line:
                header, payload = line.split("NOVA_VULKAN ")
                vk = json.loads(payload)
                caps = {k: vk[k] for k in ("policy", "vendor", "device", "driver")}
                caps.update(schema=1, queueFamily=0, queueQuery=1, surfaceQuery=1, width=1080, height=2400,
                            imageCount=3, surfaceTransform=1, format="RGBA8Unorm", colorSpace="SRGB_NONLINEAR",
                            presentMode="FIFO", instanceAvailable="0x20006", deviceAvailable="0x3d8200",
                            instanceExtensions="0x6", deviceExtensions="0x200", enabledFeatures="0x40200",
                            unqueriedFeatures="0x7800", failedFeatures="0x0", restrictions="0x1")
                lines.append(header + "NOVA_VK_CAPS " + json.dumps(caps, separators=(",", ":")))
        self.assertEqual(sum("NOVA_VK_CAPS " in row for row in lines), 3)
        for damage in (False, True):
            with self.subTest(damage=damage):
                if damage:
                    del lines[[i for i, row in enumerate(lines) if "NOVA_VK_CAPS " in row][1]]
                log = _pinned(self.base / "caps.log", ("\n".join(lines) + "\n").encode())
                report["logcatSha256"] = log[1]
                run = (*_pinned(self.base / "caps.json", report), *log)
                result = self.invoke([run], 1 if damage else 2, extra=("--require-vulkan-caps",),
                                     name=f"caps-{damage}.json")
                if not damage:
                    self.assertTrue(result["cells"]["vulkan-1.1/development/native"]["capsVerified"])

    def test_higher_device_on_classic_and_experimental_modern_do_not_count(self):
        for tier, overrides in (("vulkan-1.1", {"device_api": "0x402000"}),
                                ("vulkan-1.1", {"device_api": "0x403000"}),
                                ("vulkan-1.3", {"modern": True})):
            with self.subTest(tier=tier):
                pin = self.pins[self.pair(tier + "-development-native")[0]["receiptPin"]]
                report, raw = _fixture(pin["packageDir"], pin["receiptPin"], pin["receipt"], tier, **overrides)
                with self.assertRaisesRegex(ValueError, "physical Vulkan"):
                    matrix.replay(report, raw, pin, report["logcatSha256"])

    def test_classic_cannot_cover_enhanced(self):
        result = self.invoke([v for k, v in self.runs.items() if not k.startswith("vulkan-1.3")], 2)
        self.assertEqual((result["verdict"], result["passedCells"]), ("BLOCKED", 8))
        self.assertEqual(sorted(result["notRunCells"]), sorted(
            "vulkan-1.3/" + profile + "/" + lang for profile in matrix.builds.PROFILES
            for lang in matrix.builds.LANGUAGES))

    def test_no_runs(self):
        result = self.invoke([], 2)
        self.assertEqual(len(result["notRunCells"]), 12)

    def test_bad_build_or_package_pins(self):
        with self.assertRaises(ValueError):
            matrix.audit((self.builds[0], "0" * 64), self.packages, [])
        with self.assertRaises(ValueError):
            matrix.audit(self.builds, self.packages[:-1] + [self.packages[0]], [])
        with self.assertRaises(ValueError):
            matrix.audit(self.builds, [(self.packages[0][0], self.packages[1][1])] + self.packages[1:], [])

    def test_repinned_matrix_must_match_apk_and_receipt(self):
        for field in ("buildId", "apk", "assets"):
            with self.subTest(field=field):
                frozen = json.loads(Path(self.builds[0]).read_bytes())
                row = next(iter(frozen["builds"].values()))
                if field == "buildId":
                    row["buildId"] = "e" * 64
                elif field == "apk":
                    row["apk"]["apkSha256"] = "f" * 64
                else:
                    for item in frozen["builds"].values():
                        item["assets"]["q"] = {}
                forged = _pinned(self.base / "forged.json", frozen)
                with self.assertRaises(ValueError):
                    matrix.audit(forged, self.packages, [])

    def test_duplicate_including_repackaged_logs(self):
        run = next(iter(self.runs.values()))
        self.invoke([run, run], 1)
        report, raw = self.pair()
        log = _pinned(self.base / "dupe.log", b"\n" + raw)
        report["logcatSha256"] = log[1]
        duplicate = (*_pinned(self.base / "dupe.json", report), *log)
        with self.assertRaisesRegex(ValueError, "duplicate"):
            matrix.audit(self.builds, self.packages, [self.runs["vulkan-1.1-development-native"], duplicate])

    def test_external_pins_and_wrong_log(self):
        a, b = list(self.runs.values())[:2]
        for case in ((a[0], b[1], *a[2:]), (*a[:3], b[3]), (*a[:2], *b[2:])):
            with self.subTest(case=case):
                self.invoke([case], 1)

    def test_contradictory_device_context(self):
        for key, field, value in (("vulkan-1.3-development-native", "serial", "TEST-11"),
                                  ("gles3-shipping-managed", "hardware", "other")):
            with self.subTest(key=key):
                report, _ = self.pair(key)
                report["device"][field] = value
                run = (*_pinned(self.base / "mixed.json", report), *self.runs[key][2:])
                self.invoke([self.runs["vulkan-1.1-development-native"], run], 1)

    def test_repinned_report_disagrees_with_evidence(self):
        original, raw = self.pair()
        changes = (
            ("receiptPin", "0" * 64), ("backend", "gles3"), ("language", "managed"),
            ("profile", "shipping"), ("apkSha256", "0" * 64), ("buildId", "0" * 64),
            ("vulkan.tier", "1.3"), ("vulkan.driver", "0x01"), ("status", "FAILED"),
            ("scenarios.postRecoveryTouch", 1), ("scenarios.cleanUninstall", False),
            ("device.model", "emulator"), ("device.abi", "x86_64"), ("launches", []),
            ("capture.installed.uid", "1000"), ("capture.installed.apkSha256", "0" * 64),
            ("capture.rotationRestored", False), ("capture.steps", []),
            ("capture.strictFirstLaunch.status", "FAILED"), ("capture.dispatches.0.args", ["tap", "0", "0"]),
            ("capture.windowChecks.1.windows.0.pid", 42), ("capture.dispatches.0.focusedBefore", False),
            ("capture.windowChecks.1.windows.0.uid", "10001"), ("capture.dispatches.0.shellCode", False),
        )
        for field, value in changes:
            with self.subTest(field=field):
                report = deepcopy(original)
                obj = report
                *parts, last = field.split(".")
                for part in parts:
                    obj = obj[int(part) if part.isdigit() else part]
                self.assertIn(last, obj)
                obj[last] = value
                with self.assertRaises(ValueError):
                    matrix.replay(report, raw, self.pins[original["receiptPin"]], report["logcatSha256"])

    def test_synthetic_device_facts_reject_ambiguous_or_extra_fields(self):
        # In-memory replay of a synthetic capture, never physical device evidence.
        report, raw = self.pair()
        pin = self.pins[report["receiptPin"]]
        for field, value in (("serial", " emulator-5554"), ("serial", "bad serial"), ("hardware", "ranchu "),
                             ("osVersion", "Android "), ("sdkInt", True), ("displaySize", [True, 2]),
                             ("ro.boot.qemu", "1"), ("physical", False)):
            changed = deepcopy(report)
            changed["device"][field] = value
            with self.subTest(field=field, value=value), self.assertRaises(ValueError):
                matrix.replay(changed, raw, pin, changed["logcatSha256"])
        matrix.replay(report, raw, pin, report["logcatSha256"])

    def test_success_cannot_mix_in_failure_diagnostics(self):
        original, raw = self.pair()
        pin = self.pins[original["receiptPin"]]
        observation = dict(firstEventIndex=5, inputCount=0, receiptCount=0, presentCount=0)
        for scope, key, value in (
            ("success", "error", "fatal app error"), ("success", "error", None),
            ("success", "evidence", {"stage": "install"}), ("success", "evidence", {}),
            ("capture", "hostFailures", ["fatal app error"]), ("capture", "rolledOver", True),
            ("capture", "lastReadError", "missing log"), ("capture", "touchObservation", observation),
            ("capture", "cleanupErrors", ["uninstall failed"]), ("capture", "cleanUninstall", False),
        ):
            with self.subTest(scope=scope, key=key, value=value):
                report = deepcopy(original)
                (report if scope == "success" else report["capture"])[key] = value
                with self.assertRaisesRegex(ValueError, f"{scope} fields"):
                    matrix.replay(report, raw, pin, report["logcatSha256"])

    def test_manual_capture_uses_same_fields_without_dispatches(self):
        # The fixture supplies the application events. No injected input evidence is expected in manual mode.
        report, raw = self.pair("gles3-development-native")
        pin = self.pins[report["receiptPin"]]
        capture = report["capture"]
        capture.update(manualInput=True, dispatches=[], windowChecks=[])
        self.assertEqual(matrix.replay(report, raw, pin, report["logcatSha256"]), "gles3")
        capture["lastReadError"] = "read failed"
        with self.assertRaisesRegex(ValueError, "capture fields"):
            matrix.replay(report, raw, pin, report["logcatSha256"])

    def test_proof_presence_matches_retry_mode_for_each_tap(self):
        automatic, raw = self.pair("gles3-development-native")
        pin = self.pins[automatic["receiptPin"]]
        checked, checked_raw = _fixture(pin["packageDir"], pin["receiptPin"], pin["receipt"], "gles3", drop=True)
        # Both proofs are populated on opt-in. Only the launch tap actually needed a retry.
        self.assertEqual(checked["capture"]["recoveryDropCheck"]["decision"], "app log advanced")
        for case, log, value in ((deepcopy(checked), checked_raw, 1), (deepcopy(automatic), raw, 0)):
            case["capture"]["retryConfirmedDrop"] = value
            with self.assertRaisesRegex(ValueError, "inconsistent retry evidence"):
                matrix.replay(case, log, pin, case["logcatSha256"])
        for key in ("dropCheck", "recoveryDropCheck"):
            for bad in ({}, None, False, True, [], 0, 1):
                with self.subTest(retry=True, key=key, value=bad):
                    case = deepcopy(checked)
                    case["capture"][key] = bad
                    with self.assertRaisesRegex(ValueError, "inconsistent retry evidence"):
                        matrix.replay(case, checked_raw, pin, case["logcatSha256"])
            for manual in (False, True):
                with self.subTest(retry=False, manual=manual, key=key):
                    case = deepcopy(automatic)
                    if manual:
                        case["capture"].update(manualInput=True, dispatches=[], windowChecks=[])
                    self.assertEqual(matrix.replay(case, raw, pin, case["logcatSha256"]), "gles3")
                    case["capture"][key] = checked["capture"][key]
                    with self.assertRaisesRegex(ValueError, "inconsistent retry evidence"):
                        matrix.replay(case, raw, pin, case["logcatSha256"])

    def test_retry_needs_window_identity_os_markers_and_matching_log_prefixes(self):
        pin = self.pins[self.pair("gles3-development-native")[0]["receiptPin"]]
        report, raw = _fixture(pin["packageDir"], pin["receiptPin"], pin["receipt"], "gles3", drop=True)
        self.assertEqual(matrix.replay(report, raw, pin, report["logcatSha256"]), "gles3")
        for key, value in (("retryDispatch", True), ("systemReturnCode", False), ("systemStderrBytes", False)):
            with self.subTest(key=key):
                case = deepcopy(report)
                case["capture"]["dropCheck"][key] = value
                with self.assertRaises(ValueError):
                    matrix.replay(case, raw, pin, case["logcatSha256"])
        for change in ("markers", "appSamples", "window", "recovery"):
            with self.subTest(change=change):
                case = deepcopy(report)
                capture = case["capture"]
                proof = capture["dropCheck"]
                if change == "markers":
                    proof["markers"][1]["priority"] = "E"
                elif change == "appSamples":
                    proof["appSamples"][1] = proof["appSamples"][-1]
                elif change == "window":
                    capture["windowChecks"][3]["windows"][0]["pid"] += 1
                else:
                    capture["recoveryDropCheck"]["interval"] = proof["interval"]
                with self.assertRaises(ValueError):
                    matrix.replay(case, raw, pin, case["logcatSha256"])

    def test_untrusted_paths_and_duplicate_keys(self):
        path = self.base / "duplicated.json"
        report, _ = self.pair()
        duplicate = b'{"status":"PASSED",' + json.dumps(report).encode()[1:]
        with self.assertRaisesRegex(ValueError, "duplicate JSON key"):
            matrix.load_json(path, _pinned(path, duplicate)[1])
        with self.assertRaisesRegex(ValueError, "ambiguous path"):
            matrix.read_pinned(self.base / ".." / self.base.name / path.name, hashlib.sha256(duplicate).hexdigest())

    def test_raw_log_damage_even_after_repinning(self):
        original, raw = self.pair()
        lines = raw.splitlines(keepends=True)
        first_vk = next(i for i, line in enumerate(lines) if b"NOVA_VULKAN " in line)
        with self.subTest("scope"):
            self.assertLess(first_vk, next(i for i, line in enumerate(lines) if b"NOVA_ANDROID " in line))
        for variant in (lines[:-1], lines[:first_vk] + lines[first_vk + 1:],
                        lines + [lines[first_vk]], [line.replace(b"NovaAndroid:", b"Wrong:") for line in lines],
                        lines + [b"NOVA_ANDROID invalid\n"]):
            with self.subTest(size=len(variant)):
                report = deepcopy(original)
                broken = b"".join(variant)
                report["logcatSha256"] = hashlib.sha256(broken).hexdigest()
                with self.assertRaises(ValueError):
                    matrix.replay(report, broken, self.pins[original["receiptPin"]], report["logcatSha256"])


if __name__ == "__main__":
    unittest.main()
