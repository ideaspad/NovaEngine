"""Android probe driver regressions. Never open a connection to a device."""
import json
import os
from pathlib import Path
import runpy
import sys
import tempfile
import unittest
from unittest import mock

import verify
import build_apk


class AndroidProbeTest(unittest.TestCase):
    def test_toolchain_roots(self):
        cases = (
            ({"ANDROID_HOME": "sdk", "JAVA_HOME": "jdk"}, "sdk/ndk/28.2.13676358"),
            ({"ANDROID_SDK_ROOT": "sdk", "ANDROID_NDK_ROOT": "ndk", "JAVA_HOME": "jdk"}, "ndk"),
            ({"ANDROID_HOME": "sdk", "ANDROID_NDK_HOME": "ndk", "ANDROID_NDK": "other",
              "JAVA_HOME": "jdk"}, "ndk"),
        )
        for env, ndk in cases:
            with self.subTest(env=env), mock.patch.dict(os.environ, env, clear=True):
                config = runpy.run_path(build_apk.__file__)
                self.assertEqual(config["NDK"], Path(ndk).resolve())
                self.assertEqual(config["JAR"], Path("sdk/platforms/android-35/android.jar").resolve())
                self.assertEqual(config["D8"][0], Path("jdk/bin/java.exe").resolve())
                self.assertEqual(config["AAPT"], Path("sdk/build-tools/35.0.0/aapt2.exe").resolve())

    def test_output_is_outside_source_and_fresh(self):
        with tempfile.TemporaryDirectory() as temp, mock.patch("shutil.which", return_value="cmake.exe"):
            out = Path(temp) / "probe"
            self.assertEqual(build_apk.Build(out).out, out.resolve())
            with self.assertRaises(FileExistsError):
                build_apk.Build(out)
            for folder in (build_apk.ROOT, build_apk.ROOT / "tests/../shells/android/out"):
                with self.assertRaises(ValueError):
                    build_apk.Build(folder)

    @mock.patch.object(verify, "deploy", side_effect=AssertionError("unexpected ADB invocation"))
    @mock.patch.object(verify, "audit_apk", return_value={"bytes": 1})
    @mock.patch.object(verify, "host", return_value={"replay_equal": 140})
    @mock.patch.object(verify, "Build")
    def test_no_device_only_skips_deployment(self, build, host, audit, deploy):
        for switch, value in (([], "1"), (["--no-device"], "0")):
            with self.subTest(switch=switch), tempfile.TemporaryDirectory() as temp:
                root = Path(temp)
                (root / "source.properties").write_text("Pkg.Revision = 1", encoding="utf-8")
                build.return_value.out = root
                build.return_value.run.return_value = "version"
                with mock.patch.dict(os.environ, NOVA_ANDROID_NO_DEVICE=value), \
                        mock.patch.object(sys, "argv", ["verify.py", "--output", temp, *switch]), \
                        mock.patch.multiple(verify, NDK=root, TOOLS=root):
                    verify.main()
                report = json.loads((root / "verification.json").read_text(encoding="utf-8"))
                self.assertEqual(report["devices"]["status"], "not_run")
                self.assertEqual(report["devices"]["runtime"], "unverified")
                self.assertEqual(report["build_and_host"], "pass")
        for operation in (host, build.return_value.build, audit):
            self.assertEqual(operation.call_count, 2)
        deploy.assert_not_called()

    def test_deploy_android_serial_filtering(self):
        multi_listing = (
            "List of devices attached\n"
            "4875af18               device product:alioth model:M2012K11AC transport_id:1\n"
            "4be26c9c               device product:raphael model:Redmi_K20_Pro transport_id:2\n"
            "offline01              offline transport_id:3\n"
        )
        empty_listing = "List of devices attached\n\n"

        # 1. Unset or blank ANDROID_SERIAL preserves all ready devices.
        for env in ({}, {"ANDROID_SERIAL": "   "}):
            with self.subTest(env=env), mock.patch.dict(os.environ, env, clear=True):
                targets, requested = verify.select_target_devices(["4875af18", "4be26c9c"])
                self.assertEqual(targets, ["4875af18", "4be26c9c"])
                self.assertEqual(requested, "")

                empty_build = mock.Mock()
                empty_build.run.return_value = empty_listing
                report = verify.deploy(empty_build)
                self.assertEqual(report["adb_devices"], 0)
                self.assertEqual(report["runtime"], "unverified")
                self.assertNotIn("android_serial", report)

        # 2. Unset ANDROID_SERIAL with multiple devices targets devices in adb order (starts with first ready).
        class _StopAfterProps(Exception):
            pass

        seen_unset = []
        unset_build = mock.Mock()

        def _fake_run_unset(step, *args):
            if step == "adb-devices":
                return multi_listing
            seen_unset.append((step, args))
            raise _StopAfterProps()

        unset_build.run.side_effect = _fake_run_unset
        with mock.patch.dict(os.environ, {}, clear=True):
            with self.assertRaises(_StopAfterProps):
                verify.deploy(unset_build)
        self.assertEqual(len(seen_unset), 1)
        self.assertEqual(seen_unset[0][0], "device-props-0")
        self.assertEqual(seen_unset[0][1][1:3], ("-s", "4875af18"))

        # 3. Set ANDROID_SERIAL targets ONLY that serial and skips sibling devices.
        seen_filtered = []
        filtered_build = mock.Mock()

        def _fake_run_filtered(step, *args):
            if step == "adb-devices":
                return multi_listing
            seen_filtered.append((step, args))
            raise _StopAfterProps()

        filtered_build.run.side_effect = _fake_run_filtered
        with mock.patch.dict(os.environ, {"ANDROID_SERIAL": " 4be26c9c "}, clear=True):
            targets, requested = verify.select_target_devices(["4875af18", "4be26c9c"])
            self.assertEqual(targets, ["4be26c9c"])
            self.assertEqual(requested, "4be26c9c")
            with self.assertRaises(_StopAfterProps):
                verify.deploy(filtered_build)
        self.assertEqual(len(seen_filtered), 1)
        self.assertEqual(seen_filtered[0][0], "device-props-0")
        self.assertEqual(seen_filtered[0][1][1:3], ("-s", "4be26c9c"))

        # 4. Missing, offline, or no-device ANDROID_SERIAL fails cleanly without running adb -s.
        for serial, listing, expected_hint in (
            ("missing99", multi_listing, "4875af18, 4be26c9c"),
            ("offline01", multi_listing, "4875af18, 4be26c9c"),
            ("4be26c9c", empty_listing, "(none)"),
        ):
            with self.subTest(serial=serial, expected_hint=expected_hint):
                err_build = mock.Mock()
                err_build.run.return_value = listing
                with mock.patch.dict(os.environ, {"ANDROID_SERIAL": serial}, clear=True):
                    with self.assertRaises(RuntimeError) as ctx:
                        verify.deploy(err_build)
                self.assertIn(serial, str(ctx.exception))
                self.assertIn(expected_hint, str(ctx.exception))
                self.assertEqual(err_build.run.call_count, 1)


if __name__ == "__main__":
    unittest.main()
