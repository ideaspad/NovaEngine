"""Exercise the detached verifier with the non-executable PLFIRST fixtures."""
from contextlib import redirect_stdout
from io import StringIO
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch
from zipfile import ZipFile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import bundle
from test_offline import make_player


class OfflineBundleTests(unittest.TestCase):
    def setUp(self):
        work = TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.work = Path(work.name)
        self.fall = self.work / "一 星潮"
        self.port = self.work / "二 星港"
        self.a = make_player(self.fall, "Starfall")
        self.b = make_player(self.port, "Starport")
        self.out = self.work / "交接 01"

    def invoke(self, out, *, error=False):
        with redirect_stdout(StringIO()) as log:
            result = bundle.main(["--starfall", str(self.fall), "--starfall-pin", self.a,
                                  "--starport", str(self.port), "--starport-pin", self.b, "--out", str(out)])
        info = json.loads(log.getvalue())
        self.assertEqual(result, 2 if error else 0, info)
        self.assertEqual(info["ok"], not error)
        return info.get("result", info.get("error"))

    def test_repeatable_zip_and_relocated_file_check(self):
        first = self.invoke(self.out)
        self.assertEqual(first["sha256"], self.invoke(self.work / "再来")["sha256"])
        self.assertEqual(first["receipts"], {"Starfall": self.a, "Starport": self.b})
        dest = self.work / "离线 主机"
        with ZipFile(first["archive"]) as archive:
            self.assertIsNone(archive.testzip())
            self.assertEqual(len(archive.namelist()), first["files"])
            archive.extractall(dest)
        kit = dest / bundle.NAME
        self.assertEqual({p.name for p in kit.iterdir()},
                         {"Starfall-Player", "Starport-Player", "README.md", "verify.py", "acceptance", "first"})
        for name in ("README.md", "verify.py"):
            text = (kit / name).read_text(encoding="utf-8")
            self.assertIn(self.a, text)
            self.assertIn(self.b, text)
        out = dest / "复验 01"
        result = subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8", str(kit / "verify.py"),
                                 "--out", str(out)], cwd=dest, capture_output=True, timeout=60)
        self.assertEqual(result.returncode, 0, (result.stdout, result.stderr))
        report = json.loads((out / "offline.json").read_bytes())
        self.assertTrue(report["pairVerified"])
        self.assertFalse(report["playRequested"])
        self.assertEqual([len(v["rejections"]) for v in report["games"].values()], [6, 6])

    def test_wrong_receipt_other_installation_and_original_not_published(self):
        self.b = self.a
        self.invoke(self.out, error=True)
        self.assertFalse(self.out.exists())
        self.b = make_player(self.port, "Starport", kit="f" * 64)
        self.assertIn("mixed player builds", self.invoke(self.out, error=True)["reason"])
        self.assertFalse(self.out.exists())
        self.b = make_player(self.port, "Starport", changed=False)
        self.invoke(self.out, error=True)
        self.assertFalse(self.out.exists())
        self.b = make_player(self.port, "Starport")
        self.invoke(self.out)

    def test_occupied_path_and_nested_outputs_stay_intact(self):
        self.out.mkdir()
        marker = self.out / "keep"
        marker.write_bytes(b"old")
        self.invoke(self.out, error=True)
        self.assertEqual(list(self.out.iterdir()), [marker])
        self.assertEqual(marker.read_bytes(), b"old")
        for root in (self.fall, self.port, bundle.ROOT):
            target = root / "must-not-be-created"
            self.invoke(target, error=True)
            self.assertFalse(target.exists())
        self.invoke(self.work / "recovered")

    def test_game_changes_during_packaging_leave_no_bundle(self):
        original = bundle.inputs
        module = self.fall / "app/Game.dll"
        before = module.read_bytes()

        def change_after_validation(*args):
            yield from original(*args)
            module.write_bytes(b"stale")

        with patch.object(bundle, "inputs", change_after_validation):
            self.assertIn("changed player file", self.invoke(self.out, error=True)["reason"])
        self.assertFalse(self.out.exists())
        module.write_bytes(before)
        self.invoke(self.out)


if __name__ == "__main__":
    unittest.main()
