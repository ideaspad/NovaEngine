"""Offline handoff round trips and rejection before publishing any source tree."""
from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
import warnings
import zipfile

import handoff_source as source


HOST = "tests/library/managed/ios/host/HostProbe.cs"
PROBE = "probes/library_managed/ios/Program.cs"


class SourceHandoffTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        cls.folder = Path(work.name).resolve()
        cls.archive = cls.folder / "source.zip"
        cls.receipt = source.pack(source.v1.DEFAULT_REPO_ROOT, cls.archive)
        cls.pin = cls.receipt["archiveSha256"]

    def test_relocated_repack_and_v1(self):
        tree = self.folder / "tree"
        self.assertEqual(source.verify(self.archive, self.pin, tree), self.receipt)
        legacy = source.v1.verify_manifest(tree, tree / "handoff.json", self.receipt["manifestPin"])
        self.assertEqual(legacy["verifiedFiles"], 51)
        for name in ("templates/library/ios/native_main.mm", "probes/library_managed/ios/Info.plist",
                     "engine/foundation/accounting/allocation_size_histogram.hpp",
                     "templates/library/shared/world_objects.hpp",
                     "sdk/csharp/Nova.Game.cpp", "sdk/csharp/Nova.Game.cs",
                     "sdk/csharp/Nova.UI.cs", "sdk/csharp/Nova.Vfx.cs", "sdk/csharp/Nova.Spatial.cs",
                     "tests/library/platform/ios/native_entry_contract.h",
                     "tests/library/platform/ios/test_managed_scene.py",
                     "tests/library/platform/ios/test_host_events.py",
                     "tests/library/platform/ios/check_device_matrix.py"):
            self.assertTrue((tree / name).is_file(), name)
        self.assertEqual(legacy["deviceExecution"], "not_run")
        self.assertTrue(legacy["macHandoffRequired"])
        (tree / "private.mobileprovision").write_bytes(b"exclude")
        self.assertEqual(source.pack(tree, self.folder / "again.zip"), self.receipt)

    def test_verify_from_checker_pair_without_checkout(self):
        receiver = self.folder / "receiver/tests/library/platform/ios"
        receiver.mkdir(parents=True)
        for script in (source, source.v1):
            shutil.copyfile(script.__file__, receiver / Path(script.__file__).name)
        tree = self.folder / "isolated"
        result = subprocess.run(
            [sys.executable, "-B", "handoff_source.py", "verify", "--archive", self.archive,
             "--pin", self.pin, "--extract", tree],
            cwd=receiver, capture_output=True,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout), self.receipt)
        self.assertTrue((tree / "engine/rendering/rhi/backends/null/null_device.hpp").is_file())
        result = subprocess.run(
            [sys.executable, "-B", "tests/library/managed/ios/test_probe.py"],
            cwd=tree, capture_output=True,
        )
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_relocated_content_rejects_wrong_pin_bad_packs_and_mixed_project(self):
        tree = self.folder / "source for cook"
        source.verify(self.archive, self.pin, tree)
        script = tree / "tests/library/platform/ios/prepare_content.py"

        def run(*args, ok=True):
            result = subprocess.run([sys.executable, "-B", script, *args], cwd=tree, capture_output=True)
            self.assertEqual(result.returncode, 0 if ok else 1, result.stderr)
            if ok:
                return json.loads(result.stdout)
            self.assertNotIn(b"Traceback", result.stderr)

        out = self.folder / "首次 内容"
        report = run("--out", out)
        self.assertEqual(report["deviceExecution"], "not_run")
        self.assertEqual(report["status"], "PASSED_OFFLINE_ONLY")
        run("--out", out, ok=False)
        relocated = self.folder / "relocated inputs"
        shutil.copytree(out / "inputs", relocated)
        pin = report["contentPin"]
        self.assertEqual(pin, sha256((relocated / "content.json").read_bytes()).hexdigest())
        run("--verify", relocated, "--pin", "0" * 64, ok=False)
        verify = ("--verify", relocated, "--pin", pin)
        self.assertEqual(run(*verify), report)
        paths = [relocated / "project/Game.cs"]
        for profile in ("development", "shipping"):
            for slot in ("p", "q"):
                folder = relocated / profile / slot
                self.assertEqual(sha256((folder / "delivery.json").read_bytes()).hexdigest(),
                                 report["profiles"][profile][slot]["delivery"])
                paths.append(folder / "startup.pack")
        for path in paths:
            with self.subTest(file=path):
                data = path.read_bytes()
                path.write_bytes(data[:-1])
                run(*verify, ok=False)
                path.write_bytes(data)
                self.assertEqual(run(*verify), report)

    def test_missing_source_and_retry(self):
        tree = self.folder / "missing"
        source.verify(self.archive, self.pin, tree)
        host = tree / HOST
        before = host.read_bytes()
        host.unlink()
        target = self.folder / "retry.zip"
        with self.assertRaisesRegex(ValueError, "HostProbe.cs"):
            source.pack(tree, target)
        self.assertFalse(target.exists())
        host.write_bytes(before)
        self.assertEqual(source.pack(tree, target), self.receipt)
        with self.assertRaises(ValueError):
            source.pack(tree, tree / "nested.zip")

    def test_pin_and_no_clobber(self):
        target = self.folder / "restore"
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            source.verify(self.archive, "0" * 64, target)
        self.assertFalse(target.exists())
        source.verify(self.archive, self.pin, target)
        with self.assertRaises(ValueError):
            source.verify(self.archive, self.pin, target)
        with self.assertRaises(ValueError):
            source.pack(target, self.archive)
        self.assertEqual(source.verify(self.archive, self.pin), self.receipt)

    def test_repinned_corruption_rejected_and_retry(self):
        target = self.folder / "clean"
        broken = self.folder / "broken.zip"
        for fault in ("omit", "duplicate", "escape", "link", HOST, PROBE, "handoff.json", "sources.json"):
            with self.subTest(fault=fault):
                with zipfile.ZipFile(self.archive) as original, zipfile.ZipFile(broken, "w") as changed:
                    for info in original.infolist():
                        if fault == "omit" and info.filename == HOST:
                            continue
                        data = original.read(info)
                        if fault == info.filename:
                            data += b" "
                        if fault == "link" and info.filename == HOST:
                            info.external_attr = 0o120777 << 16
                        changed.writestr(info, data)
                    if fault == "duplicate":
                        with warnings.catch_warnings():
                            warnings.simplefilter("ignore", UserWarning)
                            changed.writestr(HOST, b"duplicate")
                    if fault == "escape":
                        changed.writestr("../escape", b"unexpected")
                with self.assertRaises(ValueError):
                    source.verify(broken, sha256(broken.read_bytes()).hexdigest(), target)
                self.assertFalse(target.exists())
                self.assertFalse((self.folder / "escape").exists())
        self.assertEqual(source.verify(self.archive, self.pin, target), self.receipt)


if __name__ == "__main__":
    unittest.main()
