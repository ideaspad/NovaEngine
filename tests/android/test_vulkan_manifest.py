"""Host checks for the Android release feature declarations and launch log."""
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "shells/android"))
sys.path.insert(0, str(ROOT / "tests/android"))
import game_smoke
import package_game


def template(backend):
    xml = (ROOT / "templates/android/AndroidManifest.xml.tmpl").read_text(encoding="utf-8")
    return xml.replace("${requireVulkan}", str(backend == "Vulkan").lower()).replace(
        "${requireGles}", str(backend == "GLES3").lower())


class AndroidFeatures(unittest.TestCase):
    def test_bundletool_manifest_with_jvm_stderr(self):
        notice = "Picked up JAVA_TOOL_OPTIONS: -Duser.home=project/home -Djava.io.tmpdir=project/tmp -XX:-UsePerfData"
        script = "import sys; print(sys.argv[1], file=sys.stderr, flush=True); print(sys.argv[2])"
        with tempfile.TemporaryDirectory() as directory:
            log = Path(directory) / "commands.log"
            for backend in ("GLES3", "Vulkan"):
                manifest = template(backend).split("\n", 1)[1]
                with self.subTest(backend=backend):
                    output = package_game.command_output(
                        [sys.executable, "-B", "-c", script, notice, manifest], directory, None, log)
                    self.assertEqual(output.strip(), manifest.strip())
                    self.assertIn("[stderr]\n" + notice, log.read_text(encoding="utf-8"))
                    package_game.validate_features(package_game.bundle_features(output), backend)
                    old = output.replace("0x00401000", "0x00403000")
                    with self.assertRaisesRegex(ValueError, "Vulkan manifest version"):
                        package_game.validate_features(package_game.bundle_features(old), backend)

    def test_manifest_requires_only_the_selected_driver(self):
        for backend in ("GLES3", "Vulkan"):
            with self.subTest(backend=backend):
                features = package_game.bundle_features(template(backend))
                self.assertEqual(next(f["version"] for f in features if "version" in f), "0x00401000")
                package_game.validate_features(features, backend)
                with self.assertRaisesRegex(ValueError, "required flag"):
                    package_game.validate_features(features, "Vulkan" if backend == "GLES3" else "GLES3")

    def test_apk_binary_manifest(self):
        tree = """
    E: uses-feature (line=11)
      A: android:glEsVersion(0x01010281)=(type 0x11)0x30000
      A: android:required(0x0101028e)=(type 0x12)0x0
    E: uses-feature (line=14)
      A: android:name(0x01010003)="android.hardware.vulkan.version" (Raw: "android.hardware.vulkan.version")
      A: android:required(0x0101028e)=(type 0x12)0xffffffff
      A: android:version(0x01010519)=(type 0x11)0x401000
    E: application (line=20)
      A: android:name(0x01010003)="game"
"""
        package_game.validate_features(package_game.apk_features(tree), "Vulkan")
        for value in ("0x400000", "0x401001", "0x402000", "0x403000"):
            with self.subTest(value=value), self.assertRaisesRegex(ValueError, "Vulkan manifest version"):
                package_game.validate_features(package_game.apk_features(tree.replace("0x401000", value)), "Vulkan")

    def test_missing_duplicated_or_extra_requirements(self):
        features = package_game.bundle_features(template("Vulkan"))
        level = {"name": "android.hardware.vulkan.level", "required": "true"}
        for bad in (features[:1], features * 2, features + [level]):
            with self.subTest(features=bad), self.assertRaises(ValueError):
                package_game.validate_features(bad, "Vulkan")


class AndroidLaunch(unittest.TestCase):
    report = {"backend": "Vulkan", "nativePackageSha256": "a" * 64, "buildId": "nova-1234"}
    identity = "Native package SHA256=" + "a" * 64 + "\n"
    presented = "Presented nova-1234\n"

    def ready(self, version="401000", path="classic"):
        instance = "403000" if int(version, 16) >= 0x00403000 else "401000"
        enabled = instance if path in ("modern", "enhanced") else "401000"
        return (f"Vulkan stage=8 loader={version} instanceMissing=0 instance={instance} selected=0 "
                f"deviceAPI={version} enabled={enabled} path={path} driver=100 vendor=1 device=1 gpu=test\n")

    def test_exact_11_floor_and_enhanced_path(self):
        for version, path in (("401000", "classic"), ("402000", "classic"),
                              ("403000", "classic"), ("403000", "modern"), ("403000", "enhanced")):
            with self.subTest(version=version, path=path):
                game_smoke.check_launch(self.report, self.identity + self.ready(version, path) + self.presented)

    def test_path_requires_matching_enabled_version(self):
        for bad in (self.ready("401000", "modern"), self.ready("402000", "modern"),
                    self.ready("403000", "classic").replace("enabled=401000", "enabled=403000"),
                    self.ready("403000", "modern").replace("enabled=403000", "enabled=401000"),
                    self.ready("403000", "enhanced").replace("enabled=403000", "enabled=401000"),
                    self.ready("403000", "unknown"), self.ready("403000", "classic-other")):
            with self.subTest(log=bad), self.assertRaises(RuntimeError):
                game_smoke.check_launch(self.report, self.identity + bad + self.presented)

    def test_instance_must_be_one_of_the_negotiated_versions(self):
        # The platform can cap a newer loader. Patch numbers belong to the loader or device.
        ready = self.ready("403007", "classic")
        for valid in ("401000", "403000"):
            log = ready.replace("instance=403000", "instance=" + valid)
            game_smoke.check_launch(self.report, self.identity + log + self.presented)
        for impossible in ("401001", "402000", "403007"):
            with self.subTest(instance=impossible), self.assertRaisesRegex(RuntimeError, "version negotiation"):
                bad = ready.replace("instance=403000", "instance=" + impossible)
                game_smoke.check_launch(self.report, self.identity + bad + self.presented)

    def test_pre_11_rejection_only(self):
        logs = (self.identity + "Vulkan stage=0 loader=400fff instanceMissing=20000 instance=0 "
                "selected=4294967295 deviceAPI=0 enabled=0 path=none\nAndroid requires Vulkan loader 1.1 or newer\n")
        self.assertEqual(game_smoke.check_launch(self.report, logs, True), "400fff")
        for bad in (logs.replace("400fff", "401000"), logs.replace("1.1", "1.3"),
                    logs.replace("instanceMissing=20000", "instanceMissing=1"), logs + self.presented):
            with self.subTest(log=bad), self.assertRaises(RuntimeError):
                game_smoke.check_launch(self.report, bad, True)

    def test_wrong_driver_or_missing_evidence(self):
        gles = dict(self.report, backend="GLES3")
        game_smoke.check_launch(gles, self.identity + self.presented)
        with self.assertRaises(RuntimeError):
            game_smoke.check_launch(gles, self.identity + self.ready() + self.presented)
        for bad in ("", self.ready(path="enhanced"), self.ready().replace("deviceAPI=401000", "deviceAPI=400000"),
                    self.ready().replace("loader=401000", "loader=400000"),
                    self.ready().replace("loader=401000", "loader=20401000"),
                    self.ready().replace("selected=0", "selected=4294967295")):
            with self.subTest(log=bad), self.assertRaises(RuntimeError):
                game_smoke.check_launch(self.report, self.identity + bad + self.presented)
        with self.assertRaises(RuntimeError):
            game_smoke.check_launch(self.report, self.identity + self.presented + self.ready())

    def test_first_present_followed_by_frame_failure_is_not_success(self):
        prefix = "12-18 08:56:13.548 15107 15107 "
        first = (self.identity + self.ready() + "swapchain 2340x1036 density 2.75\n"
                 + prefix + "I NovaGame: " + self.presented)
        failed = (prefix + "E NovaGame: frame failed at stage 5\n"
                  + prefix + "E NovaGame: RHI.Vulkan [8] invalid image transition at 0\n")
        recreated = self.ready() + "swapchain 2340x1036 density 2.75\n" + self.presented
        with self.assertRaisesRegex(RuntimeError, "frame failed at stage 5"):
            game_smoke.check_launch(self.report, first + failed + (recreated + failed) * 28)
        for message in ("E NovaGame: rejected input", "F NovaGame: unexpected failure",
                        "E/NovaGame(15107): device lost", "frame failed at stage 5",
                        "RHI.Vulkan [8] invalid image transition at 0"):
            with self.subTest(message=message), self.assertRaisesRegex(RuntimeError, "game error"):
                game_smoke.check_launch(self.report, first + prefix + message + "\n")

    def test_no_silent_device_recreation_in_a_cold_start(self):
        first = self.identity + self.ready() + "swapchain 2340x1036 density 2.75\n" + self.presented
        game_smoke.check_launch(self.report, first)
        for extra in (self.ready(), self.presented, "swapchain 2340x1036 density 2.75\n", self.identity):
            with self.subTest(extra=extra), self.assertRaisesRegex(RuntimeError, "unexpected"):
                game_smoke.check_launch(self.report, first + extra)

    def test_late_interaction_error_is_saved_and_rejected(self):
        report = dict(self.report, backend="GLES3")
        first = self.identity + self.presented
        late = first + "12-18 08:56:14.015 15107 15107 E NovaGame: frame failed at stage 4\n"
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory)
            game_smoke.review_log(report, first, out / "game.log")
            for name in ("interaction.log", "final.log"):
                with self.subTest(name=name), self.assertRaisesRegex(RuntimeError, "frame failed"):
                    game_smoke.review_log(report, late, out / name)
                self.assertEqual((out / name).read_text(encoding="utf-8"), late)
            self.assertEqual((out / "game.log").read_text(encoding="utf-8"), first)


if __name__ == "__main__":
    unittest.main()
