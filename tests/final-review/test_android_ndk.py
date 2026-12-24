"""Android NDK release inputs. Synthetic reports only exercise validation."""
from hashlib import sha256
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True

import android_ndk


def _temp_root():
    base = Path(tempfile.gettempdir()) / "nova-r10-final-review"
    base.mkdir(parents=True, exist_ok=True)
    return tempfile.TemporaryDirectory(dir=base)


def _create_junction(link_path: Path, target_path: Path) -> bool:
    if os.name == "nt":
        proc = subprocess.run(
            ["cmd", "/c", "mklink", "/J", str(link_path), str(target_path)],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            shell=False,
            timeout=15,
        )
        return proc.returncode == 0
    try:
        os.symlink(target_path, link_path, target_is_directory=True)
        return True
    except OSError:
        return False


def _make_valid_run(root: Path, name: str = "rhi_gles3"):
    hashes = {}
    for abi in ("arm64-v8a", "armeabi-v7a"):
        probe = root / f"android-{abi}/lib{android_ndk.SUITES[name][3]}.so"
        probe.parent.mkdir(parents=True, exist_ok=True)
        probe.write_bytes(abi.encode())
        hashes[abi] = sha256(probe.read_bytes()).hexdigest()
    log = f"RESULT PASS {name} {len(android_ndk.EXPECTED)}/{len(android_ndk.EXPECTED)}"
    data = dict(suite=name, target="android-29", checks=len(android_ndk.EXPECTED),
                passed=len(android_ndk.EXPECTED), failed=0,
                details=list(android_ndk.EXPECTED), artifacts=hashes)
    report = root / "summary.json"
    report.write_text(json.dumps(data), encoding="utf-8")
    return report, data, log


class AndroidEvidenceTests(unittest.TestCase):
    def test_vulkan_has_one_instance_and_resolves_new_symbols(self):
        pal = "nova::rhi::VulkanDevice::Open("
        linked = android_ndk.SUITES["vulkan_android"][-1] + " vkGetDeviceProcAddr"
        self.assertTrue(android_ndk.vulkan_link_ok(pal, linked))
        for bad in ("", pal + " vkCreateInstance"):
            self.assertFalse(android_ndk.vulkan_link_ok(bad, linked))
        for bad in (linked + " vkWaitSemaphores", linked.replace("vkQueuePresentKHR", ""),
                    linked.replace("vkGetDeviceProcAddr", "")):
            self.assertFalse(android_ndk.vulkan_link_ok(pal, bad))

    def test_two_abis_and_no_windows_checks(self):
        for name in ("rhi_gles3", "vulkan_android"):
            with self.subTest(name=name), tempfile.TemporaryDirectory() as temp:
                root = Path(temp)
                report = root / "summary.json"
                hashes = {}
                for abi in ("arm64-v8a", "armeabi-v7a"):
                    probe = root / f"android-{abi}/lib{android_ndk.SUITES[name][3]}.so"
                    probe.parent.mkdir()
                    probe.write_bytes(abi.encode())
                    hashes[abi] = sha256(probe.read_bytes()).hexdigest()
                log = f"RESULT PASS {name} 14/14"
                data = dict(suite=name, target="android-29", checks=14, passed=14, failed=0,
                            details=android_ndk.EXPECTED, artifacts=hashes)
                report.write_text(json.dumps(data), encoding="utf-8")
                tracked = []
                self.assertEqual(android_ndk.ndk_metrics(name, root, log, lambda p: tracked.append(p) or p), data)
                self.assertEqual(set(tracked), {report, *root.glob("android-*/*.so")})
                self.assertEqual(len(tracked), 3)
                for changes in (
                    dict(details=[*android_ndk.EXPECTED[:-1], "Windows native configure"]),
                    dict(artifacts={"armeabi-v7a": hashes["armeabi-v7a"]}),
                    dict(artifacts=dict(hashes, native="unexpected")),
                    dict(checks=19, passed=19),
                    dict(target="windows-x64-mingw"),
                ):
                    report.write_text(json.dumps(data | changes), encoding="utf-8")
                    with self.assertRaises(ValueError):
                        android_ndk.ndk_metrics(name, root, log)
                report.write_text(json.dumps(data), encoding="utf-8")
                probe.write_bytes(b"another build")
                with self.assertRaisesRegex(ValueError, "changed"):
                    android_ndk.ndk_metrics(name, root, log)

    def test_strict_json_rejects_nan_infinity_duplicates_and_non_object(self):
        with _temp_root() as temp:
            root = Path(temp)
            report, data, log = _make_valid_run(root)
            base_body = json.dumps(data)[1:-1]
            bad_payloads = [
                '{"extra": NaN, ' + base_body + '}',
                '{"extra": Infinity, ' + base_body + '}',
                '{"extra": -Infinity, ' + base_body + '}',
                '{"failed": 1, ' + base_body + '}',
                '[]',
                'null',
                '123',
                json.dumps(data) + "\x00",
            ]
            for idx, raw in enumerate(bad_payloads):
                with self.subTest(case=idx):
                    report.write_text(raw, encoding="utf-8")
                    with self.assertRaises(ValueError):
                        android_ndk.ndk_metrics("rhi_gles3", root, log)

    def test_path_traversal_symlink_junction_and_nul_guards(self):
        with _temp_root() as temp:
            base = Path(temp)
            root = base / "run"
            root.mkdir()
            report, data, log = _make_valid_run(root)
            for bad_name in ("../rhi_gles3", "unknown", "rhi_gles3\x00"):
                with self.subTest(bad_name=bad_name):
                    with self.assertRaises(ValueError):
                        android_ndk.ndk_metrics(bad_name, root, log)
            with self.assertRaises(ValueError):
                android_ndk.ndk_metrics("rhi_gles3", Path(str(root) + "\x00"), log)
            with self.assertRaises(ValueError):
                android_ndk.ndk_metrics("rhi_gles3", root, log + "\x00")
            # Symlink guard on summary.json and probe .so
            orig_is_symlink = Path.is_symlink
            with mock.patch.object(Path, "is_symlink", lambda self: self == report or orig_is_symlink(self)):
                with self.assertRaises(ValueError):
                    android_ndk.ndk_metrics("rhi_gles3", root, log)
            probe = root / f"android-arm64-v8a/lib{android_ndk.SUITES['rhi_gles3'][3]}.so"
            with mock.patch.object(Path, "is_symlink", lambda self: self == probe or orig_is_symlink(self)):
                with self.assertRaises(ValueError):
                    android_ndk.ndk_metrics("rhi_gles3", root, log)
            # Real directory junction / symlink redirect outside run_dir
            outside = base / "outside-abi"
            outside.mkdir()
            outside_probe = outside / f"lib{android_ndk.SUITES['rhi_gles3'][3]}.so"
            outside_probe.write_bytes(b"arm64-v8a")
            junc_run = base / "junc-run"
            junc_run.mkdir()
            junc_report, junc_data, junc_log = _make_valid_run(junc_run)
            arm64_dir = junc_run / "android-arm64-v8a"
            (arm64_dir / f"lib{android_ndk.SUITES['rhi_gles3'][3]}.so").unlink()
            arm64_dir.rmdir()
            self.assertTrue(_create_junction(arm64_dir, outside))
            with self.assertRaises(ValueError):
                android_ndk.ndk_metrics("rhi_gles3", junc_run, junc_log)
            # verify() path guards
            with self.assertRaises(ValueError):
                android_ndk.verify("../rhi_gles3", base / "out-bad")
            with self.assertRaises(ValueError):
                android_ndk.verify("rhi_gles3", android_ndk.ROOT / "out-inside")
            with self.assertRaises(ValueError):
                android_ndk.verify("rhi_gles3", root)
            with self.assertRaises(ValueError):
                android_ndk.verify("rhi_gles3", Path(str(base / "out-nul") + "\x00"))

    def test_honest_blocked_untested_type_and_symbol_guards(self):
        with _temp_root() as temp:
            root = Path(temp)
            report, data, log = _make_valid_run(root)
            bad_mutations = [
                dict(failed=False),
                dict(checks=14.0),
                dict(passed=14.0),
                dict(artifacts=["arm64-v8a", "armeabi-v7a"]),
                dict(artifacts=dict(data["artifacts"], **{"arm64-v8a": "not-a-hex64"})),
                dict(status="BLOCKED"),
                dict(status="UNTESTED"),
                dict(result="FAIL"),
                dict(blocked=True),
                dict(blockers=["missing NDK"]),
                dict(skipped=["arm64-v8a/probe"]),
                dict(untested=True),
                dict(mock=True),
                dict(extrapolated=True),
                dict(physicalDeviceExecuted=True),
                dict(native={}),
                dict(desktop={}),
                {"windows-x64-mingw": {}},
            ]
            for idx, changes in enumerate(bad_mutations):
                with self.subTest(case=idx, changes=changes):
                    report.write_text(json.dumps(data | changes), encoding="utf-8")
                    with self.assertRaises(ValueError):
                        android_ndk.ndk_metrics("rhi_gles3", root, log)
            # Contradictory log lines must not pass
            report.write_text(json.dumps(data), encoding="utf-8")
            for bad_log in (
                log + "\nRESULT FAIL rhi_gles3 13/14",
                "RESULT BLOCKED rhi_gles3\n" + log,
                "FAIL arm64-v8a/probe\n" + log,
            ):
                with self.subTest(bad_log=bad_log):
                    with self.assertRaises(ValueError):
                        android_ndk.ndk_metrics("rhi_gles3", root, bad_log)
            # Symbol boundary checks in vulkan_link_ok
            pal = "nova::rhi::VulkanDevice::Open("
            linked = android_ndk.SUITES["vulkan_android"][-1] + " vkGetDeviceProcAddr"
            self.assertFalse(android_ndk.vulkan_link_ok(pal, linked.replace("vkQueuePresentKHR", "fake_vkQueuePresentKHR")))
            self.assertFalse(android_ndk.vulkan_link_ok(pal, linked.replace("vkCreateDevice", "vkCreateDevice_mock")))
            self.assertFalse(android_ndk.vulkan_link_ok(None, linked))
            self.assertFalse(android_ndk.vulkan_link_ok(pal, None))
            # Missing NDK reports honest BLOCKED error and never creates summary.json
            out_dir = root / "blocked-out"
            with mock.patch.dict(os.environ, {"ANDROID_NDK_HOME": str(root / "missing-ndk")}, clear=False):
                with self.assertRaisesRegex(ValueError, "BLOCKED"):
                    android_ndk.verify("rhi_gles3", out_dir)
            self.assertFalse((out_dir / "summary.json").exists())

    def test_run_command_enforces_shell_false_and_timeout(self):
        with _temp_root() as temp:
            root = Path(temp)
            log_ok = root / "ok.log"
            captured_kwargs = {}
            real_run = subprocess.run

            def spy_run(*args, **kwargs):
                captured_kwargs.update(kwargs)
                return real_run(*args, **kwargs)

            with mock.patch.object(android_ndk.subprocess, "run", side_effect=spy_run):
                rc, text = android_ndk.run_command(
                    [sys.executable, "-B", "-c", "print('ok')"],
                    dict(os.environ),
                    log_ok,
                    timeout=10,
                )
            self.assertEqual(rc, 0)
            self.assertIn("ok", text)
            self.assertIs(captured_kwargs.get("shell"), False)
            self.assertEqual(captured_kwargs.get("timeout"), 10)
            self.assertTrue(log_ok.is_file())

            log_timeout = root / "timeout.log"
            with self.assertRaisesRegex(ValueError, "timed out"):
                android_ndk.run_command(
                    [sys.executable, "-B", "-c", "import time; time.sleep(5)"],
                    dict(os.environ),
                    log_timeout,
                    timeout=0.15,
                )
            self.assertTrue(log_timeout.is_file())
            self.assertIn("TIMEOUT", log_timeout.read_text(encoding="utf-8"))

            for bad_timeout in (0, -1, False, True, float("nan"), float("inf"), 10**9):
                with self.subTest(bad_timeout=bad_timeout):
                    with self.assertRaises(ValueError):
                        android_ndk.run_command([sys.executable, "-B", "-c", "pass"], dict(os.environ),
                                                root / "bad_t.log", timeout=bad_timeout)
            for bad_cmd in ([], ["echo", "a\x00b"], [""]):
                with self.subTest(bad_cmd=bad_cmd):
                    with self.assertRaises(ValueError):
                        android_ndk.run_command(bad_cmd, dict(os.environ), root / "bad_c.log", timeout=5)

