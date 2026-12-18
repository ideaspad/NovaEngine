"""Android NDK release inputs. Synthetic reports only exercise validation."""
from hashlib import sha256
import json
from pathlib import Path
import tempfile
import unittest

import android_ndk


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
