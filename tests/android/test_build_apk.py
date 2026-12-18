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


if __name__ == "__main__":
    unittest.main()
