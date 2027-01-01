"""Business overlays, install identity and read-only verification without running a game."""
from __future__ import annotations

from contextlib import redirect_stderr
import io
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import unittest
from unittest.mock import patch


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path[:0] = [str(ROOT / "tools/cli/verify/round"), str(HERE.parent / "seal")]
import update
from fixtures import encode, fixtures, write


class Overlay(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.name = "Application/Game/Rules.cs"
        self.info = dict(files={self.name: update.sha(b"old")}, application=dict(sourceRoots=["Game"]))

    def test_new_and_replaced_files(self):
        second = "Application/Game/Hud/Label.cs"
        expected = {self.name: write(self.root / self.name, b"new"), second: write(self.root / second, b"label")}
        self.assertEqual(update.changes(self.root, self.info), expected)

    def test_unrelated_inputs(self):
        for name in ("Scripts/Game.cs", "Application/Business.csproj", "Application/Project/Types/T.cs",
                     "Application/Game/not-a-source.dll", "Application/Other/Game.cs", "Other.cs"):
            with self.subTest(name=name), tempfile.TemporaryDirectory() as folder:
                root = Path(folder)
                write(root / name, b"invalid")
                with self.assertRaises(ValueError):
                    update.changes(root, self.info)

    def test_empty_unchanged_and_ambiguous(self):
        with self.assertRaisesRegex(ValueError, "empty"):
            update.changes(self.root, self.info)
        write(self.root / self.name, b"old")
        with self.assertRaisesRegex(ValueError, "unchanged"):
            update.changes(self.root, self.info)
        (self.root / self.name).unlink()
        write(self.root / "Application/Game/rules.cs", b"new")
        with self.assertRaisesRegex(ValueError, "ambiguous"):
            update.changes(self.root, self.info)

    def test_hard_link_rejected(self):
        write(self.root / self.name, b"new")
        os.link(self.root / self.name, self.root / "Application/Game/Copy.cs")
        with self.assertRaisesRegex(ValueError, "independent"):
            update.changes(self.root, self.info)

    def test_arguments_keep_check_separate_from_issuance(self):
        base = "--project p --overlay o --app a --receipt r --receipt-pin p --sdk-pin s".split()
        for mode in ("--version A --compile-only --dotnet n --out o", "--version B --dotnet n --out o",
                     "--version B --compile-only --dotnet n --out o --signer s",
                     "--version B --check o --pin i --dotnet n", "--version B --check o --pin i --issuer t",
                     "--version B --check o --pin i --version C"):
            with self.subTest(mode=mode), redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                update.arguments(base + mode.split())


@unittest.skipUnless(sys.platform == "win32" and shutil.which("pwsh"), "Windows CNG and PowerShell 7")
class Installed(unittest.TestCase):
    """The four synthetic packages contain no game code. Their manifests carry real signatures."""

    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.root = Path(temp.name)
        cls.index = fixtures(cls.root)
        index = cls.root / "index.json"
        input_pin = write(index, encode(cls.index))
        saved = cls.root / "receipt"
        cls.pin = update.seal.main(["create", "--index", str(index), "--pin", input_pin,
                                    "--out", str(saved)])["pin"]
        cls.receipt = saved / "receipt.json"
        cls.sdk = cls.index["sdkPin"]
        source = cls.index["entries"][0]
        cls.app = Path(source["install"])
        build = json.loads(Path(source["build"]).read_bytes())
        cls.info = dict(business="A", name=build["name"], namespace=build["project"], pin=build["sourceRevision"],
                        files=build["inputs"], application=dict(sourceRoots=["Game"]))

    def test_signed_a_and_readback(self):
        package, manifest, trust, _ = update.baseline(self.app, self.receipt, self.pin, self.sdk, self.info)
        self.assertEqual(package["version"], "A")
        original = self.app / "business"
        files = update.validate_candidate(original, manifest, trust, "A", package["modulePin"])
        self.assertEqual(files["manifest.json"], package["manifestPin"])
        with self.assertRaisesRegex(ValueError, "sealed combination"):
            update.validate_candidate(original, manifest, trust, "B", package["modulePin"])
        with self.assertRaisesRegex(ValueError, "unexpected candidate"):
            update.validate_candidate(original, manifest, trust, "A", "0" * 64)

    def test_sdk_receipt_and_project_mismatch(self):
        for pin, sdk, info in [(self.pin, "0" * 64, self.info), ("1" * 64, self.sdk, self.info),
                               (self.pin, self.sdk, dict(self.info, pin="0" * 64)),
                               (self.pin, self.sdk, dict(self.info, namespace="another"))]:
            with self.subTest(pin=pin, sdk=sdk), self.assertRaises(ValueError):
                update.baseline(self.app, self.receipt, pin, sdk, info)

    def test_changed_installation_and_recovery(self):
        with tempfile.TemporaryDirectory() as folder:
            clone = Path(folder) / "copy"
            shutil.copytree(self.app, clone)
            for name in ("Nova.Desktop.dll", "business/manifest.sig", "business/Game.Business.dll", "art/0.png"):
                path = clone / name
                previous = path.read_bytes()
                path.write_bytes(b"changed")
                with self.subTest(name=name), self.assertRaises(ValueError):
                    update.baseline(clone, self.receipt, self.pin, self.sdk, self.info)
                path.write_bytes(previous)
                update.baseline(clone, self.receipt, self.pin, self.sdk, self.info)

    def test_check_rejects_altered_module_or_overlay(self):
        with tempfile.TemporaryDirectory() as folder, patch.object(update, "inspect", return_value=self.info):
            root = Path(folder)
            out, overlay = root / "build", root / "overlay"
            module, change = out / update.UNSIGNED, overlay / "Application/Game/Rule.cs"
            write(module, b"compiled input")
            write(change, b"next")
            project = root / "project"
            project.mkdir()
            common = ["--app", str(self.app), "--project", str(project), "--overlay", str(overlay),
                      "--receipt", str(self.receipt), "--receipt-pin", self.pin, "--sdk-pin", self.sdk,
                      "--version", "B", "--check", str(out), "--pin"]
            args = update.arguments(common + ["0" * 64])
            base = update.baseline(self.app, self.receipt, self.pin, self.sdk, self.info)
            receipt = write(out / "update.json", encode(update.result(args, out, base, False)))
            self.assertFalse(update.run(common + [receipt])["signed"])
            for path in (module, change):
                original = path.read_bytes()
                path.write_bytes(b"wrong")
                with self.assertRaisesRegex(ValueError, "changed update"):
                    update.run(common + [receipt])
                path.write_bytes(original)
            (out / "candidate").mkdir()
            with self.assertRaisesRegex(ValueError, "unexpected signed"):
                update.run(common + [receipt])
