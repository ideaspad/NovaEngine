"""Installation isolation, with a fake transport only."""
import os
from pathlib import Path
import tempfile
import unittest
from unittest import mock

import verify
import build_apk


class ProbeDeploymentTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.probe = mock.Mock()
        self.probe.application_id = "com.novaengine.probe.c26test"
        self.probe.apk = Path(tmp.name) / "probe.apk"
        self.probe.apk.write_bytes(b"reviewed synthetic file")
        self.audit = dict(application_id=self.probe.application_id, activity=build_apk.ACTIVITY,
                          **build_apk.digest(self.probe.apk))
        self.device = [verify.ADB, "-s", "testDevice"]
        self.path = f"/data/app/~~testAddr==/{self.probe.application_id}-foo_Bar==/base.apk"
        self.proof = ["package:" + self.path, self.audit["sha256"] + "  " + self.path]

    def install(self):
        return verify.install_fresh_probe(self.probe, self.device, 0, self.audit)

    def test_drawing_probe_rejects_scene_or_missing_renderer(self):
        folder = self.probe.apk.parent
        for module in ("android_core", "renderer_2d", "render_core", "camera_2d", "rhi", "rhi_gles3",
                       "foundation", "platform_core", "kernel", "jobs"):
            (folder / f"libnova_{module}.a").touch()
        self.assertEqual(len(verify.probe_archives(folder)), 10)
        for name in ("scene", "scene_extract_2d"):
            extra = folder / f"libnova_{name}.a"
            extra.touch()
            with self.assertRaisesRegex(ValueError, "unexpected archive"):
                verify.probe_archives(folder)
            extra.unlink()
        (folder / "libnova_renderer_2d.a").unlink()
        with self.assertRaisesRegex(ValueError, "libnova_renderer_2d"):
            verify.probe_archives(folder)

    def test_generated_ids_are_isolated_and_keep_the_java_class(self):
        first, second = build_apk.isolated_application_id(), build_apk.isolated_application_id()
        self.assertNotEqual(first, second)
        self.assertEqual(build_apk.ACTIVITY, "com.novaengine.android.NovaActivity")
        good = (f"package: name='{first}' versionCode='1'\nminSdkVersion:'29'\ntargetSdkVersion:'35'\n"
                f"launchable-activity: name='{build_apk.ACTIVITY}'\nuses-gl-es: '0x30000'\n")
        verify.audit_badging(good, first)
        for output in (good.replace(first, build_apk.JAVA_PACKAGE), good + good,
                       good.replace(build_apk.ACTIVITY, first + ".NovaActivity")):
            with self.assertRaises(ValueError):
                verify.audit_badging(output, first)

    def test_existing_probe_or_uncertain_query_stops_before_install(self):
        for output in ("", "Error: device offline", "NOVA_QUERY_OK\nerror",
                       "package:com.novaengine.probe.c26test\nNOVA_QUERY_OK\n"):
            with self.subTest(output=output):
                self.probe.run.reset_mock()
                self.probe.run.return_value = output
                with self.assertRaisesRegex(ValueError, "package exists or query failed"):
                    self.install()
                self.probe.run.assert_called_once_with("package-check-0", *self.device, "shell",
                        "pm list packages -u com.novaengine.probe.c26test && echo NOVA_QUERY_OK")

    def test_rejects_legacy_and_unrelated_ids_before_probe_commands(self):
        for value in (build_apk.JAVA_PACKAGE, "other.app", "", "com.novaengine.probe.1",
                      "com.novaengine.probe.name;id", "com.novaengine.probe.name\n"):
            with self.subTest(value=value), self.assertRaises(ValueError):
                self.probe.application_id = value
                self.audit["application_id"] = value
                self.install()
        self.probe.run.assert_not_called()

    def test_race_or_replaced_apk_cannot_fall_back_to_overwrite(self):
        self.probe.run.side_effect = ["NOVA_QUERY_OK", "Failure [INSTALL_FAILED_ALREADY_EXISTS]"]
        with self.assertRaises(ValueError):
            self.install()
        self.assertEqual(self.probe.run.call_count, 2)
        self.assertEqual(self.probe.run.call_args, mock.call("install-0", *self.device, "install", "-R", self.probe.apk))
        self.probe.apk.write_bytes(b"other")
        self.probe.run.side_effect = ["NOVA_QUERY_OK"]
        with self.assertRaisesRegex(ValueError, "APK changed"):
            self.install()
        self.assertEqual(self.probe.run.call_count, 3)

    def test_deploy_targets_fresh_package_and_original_java_activity(self):
        class StopAfterLaunch(Exception):
            pass

        self.probe.run.side_effect = ["List of devices attached\ntestDevice device\n", "wakefulness=Awake",
                                      "NOVA_QUERY_OK", "Performing Streamed Install\nSuccess\n", *self.proof,
                                      "100", StopAfterLaunch(), *self.proof, "Success", "NOVA_QUERY_OK"]
        with mock.patch.dict(os.environ, ANDROID_SERIAL="testDevice"), self.assertRaises(StopAfterLaunch):
            verify.deploy(self.probe, self.audit)
        calls = self.probe.run.call_args_list
        self.assertEqual([call.args[0] for call in calls], ["adb-devices", "device-props-0", "package-check-0",
                                                           "install-0", "installed-0-path", "installed-0-digest",
                                                           "device-time-0", "launch-0", "cleanup-0-path",
                                                           "cleanup-0-digest", "remove-probe-0", "removed-0"])
        self.assertEqual(calls[3], mock.call("install-0", *self.device, "install", "-R", self.probe.apk))
        self.assertEqual(calls[7].args[-1], "com.novaengine.probe.c26test/com.novaengine.android.NovaActivity")
        self.assertEqual(calls[-2], mock.call("remove-probe-0", *self.device, "uninstall", self.probe.application_id))

    def test_cleanup_refuses_missing_renamed_reinstalled_or_changed_package(self):
        moved = [s.replace("foo_Bar", "other") for s in self.proof]
        for response in ([""], [self.proof[0] + "\npackage:/data/app/split.apk"],
                         [self.proof[0].replace(self.probe.application_id, build_apk.JAVA_PACKAGE)],
                         [self.proof[0], "unknown"], moved, [self.proof[0], "e"*64 + "  " + self.path]):
            with self.subTest(response=response):
                self.probe.run.reset_mock()
                self.probe.run.side_effect = ["NOVA_QUERY_OK", "Success", *self.proof, *response]
                package, path = self.install()
                with self.assertRaises(ValueError):
                    verify.remove_own_probe(self.probe, self.device, 0, package, path, self.audit)
                self.assertFalse(any("uninstall" in c.args for c in self.probe.run.call_args_list))
