"""Packager boundary tests. Native builds and window tests run independently."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT))
from sdk.packaging import package_windows as producer
from tests.play.kit.test_sdk_manifest import export, fixture, inventory


class PackageWindows(unittest.TestCase):
    def setUp(self):
        self.work = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.assertFalse(self.work.is_relative_to(ROOT), "use an external temporary directory")
        self.kit = self.work / "producer/kit"
        self.out = self.work / "游戏 团队/NovaSDK"

    def seed(self):
        fixture(self.kit.parent)
        for name, origin in producer.platform._templates("windows"):
            target = self.kit / name
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(origin, target)
        return export(self.kit)

    def pack(self, pin):
        return producer.package(kit=self.kit, kit_pin=pin, out=self.out, jobs=2)

    def test_bad_arguments_produce_one_json_error_and_no_install(self):
        command = [sys.executable, "-I", "-B", "-S", "-X", "utf8", producer.__file__,
                   "--kit", self.kit, "--kit-pin", "a" * 64, "--out", self.out]
        for tail in (["--jobs", "0"], ["--out", self.out], ["--kit", "other"], ["--jobs", "2", "--jobs", "1"]):
            result = subprocess.run([*command, *tail], cwd=self.work, capture_output=True, timeout=20)
            self.assertEqual(result.returncode, 2, result)
            self.assertFalse(result.stderr, result)
            reply = json.loads(result.stdout)
            self.assertEqual(reply["error"]["code"], "invalid_arguments")
            self.assertFalse(reply["ok"])
            self.assertFalse(self.out.exists())

    def test_stale_template_even_with_a_new_pin_is_rejected_before_compilation(self):
        pin = self.seed()
        (self.kit / "src/windows/window.hpp").write_bytes(b"old host")
        with patch.object(producer.install_direct, "install") as install:
            with self.assertRaisesRegex(ValueError, "window.hpp"):
                self.pack(pin)
            updated = export(self.kit)
            with self.assertRaisesRegex(ValueError, "window.hpp"):
                self.pack(updated)
            with self.assertRaisesRegex(ValueError, "digest mismatch"):
                self.pack(pin)
            install.assert_not_called()
        self.assertFalse(self.out.exists())

    def test_keep_existing_files_and_other_installations(self):
        self.out.mkdir(parents=True)
        marker = self.out / "sdk.json"
        marker.write_bytes(b"other installation")
        with self.assertRaises(ValueError):
            self.pack("0" * 64)
        self.out /= "my install"
        with self.assertRaisesRegex(ValueError, "sdk.json"):
            self.pack("0" * 64)
        self.assertEqual(marker.read_bytes(), b"other installation")
        self.assertFalse(self.out.exists())

    def test_native_failure_preserves_diagnostic_path_and_allows_recovery(self):
        def fail(**args):
            args["work"].mkdir()
            log = args["work"] / "configure.log"
            log.write_bytes(b"test compiler error")
            raise RuntimeError(f"see {log}")

        pin = self.seed()
        before = inventory(self.kit)
        with patch.object(producer.install_direct, "install", side_effect=fail):
            with self.assertRaisesRegex(RuntimeError, "native build logs") as caught:
                self.pack(pin)
        self.assertFalse(self.out.exists())
        log, = self.out.parent.glob(".nova-sdk-*-logs/configure.log")
        self.assertEqual(log.read_bytes(), b"test compiler error")
        self.assertIn(str(log), str(caught.exception))

        # Real template checks, file collection and manifest generation. The
        # metadata fixture intentionally omits the separately tested native libs.
        with patch.object(producer.install_direct, "install", return_value={"files": 0}), \
                patch.object(producer.subprocess, "run") as generate:
            result = self.pack(pin)
        generate.assert_called_once()
        self.assertEqual(inventory(self.kit), before)
        manifest = producer.sdk_manifest.verify(self.out, result["installPin"])
        self.assertEqual(result["files"], len(manifest["files"]))
        self.assertEqual(manifest["kitPin"], pin)
        for name, origin in producer._layout().items():
            self.assertEqual((self.out / name).read_bytes(), origin.read_bytes())

    def test_source_changing_during_install_does_not_publish(self):
        pin = self.seed()
        changing = self.work / "readme.md"
        changing.write_bytes(b"before")
        layout = dict(producer._layout(), **{"README.md": changing})

        def mutate(**kwargs):
            changing.write_bytes(b"changed")
            return {"files": 0}

        with patch.object(producer, "_layout", return_value=layout), \
                patch.object(producer.install_direct, "install", side_effect=mutate), \
                patch.object(producer.subprocess, "run"):
            with self.assertRaisesRegex(ValueError, "README.md"):
                self.pack(pin)
        self.assertFalse(self.out.exists())


if __name__ == "__main__":
    unittest.main()
