"""Black-box checks for exporting the exact original input from one dual-entry game."""
from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]


def snapshot(directory):
    return {p.relative_to(directory).as_posix(): sha256(p.read_bytes()).hexdigest()
            for p in directory.rglob("*") if p.is_file()}


class ExportOriginal(unittest.TestCase):
    def setUp(self):
        self.work = Path(self.enterContext(TemporaryDirectory(prefix="原作 导出 "))).resolve()
        self.assertFalse(self.work.is_relative_to(ROOT))

    def game(self, name="Starport"):
        source = ROOT / "games" / name
        project = self.work / name
        project.mkdir()
        for folder in ("Scripts", "Assets"):
            shutil.copytree(source / folder, project / folder)
        for path in ("nova.project.json", name + ".csproj", "README.md"):
            shutil.copyfile(source / path, project / path)
        return project

    def run_cli(self, project, output=None, error=None):
        args = [sys.executable, "-I", "-B", "-S", "-X", "utf8",
                HERE / ("export_original.py" if output else "check.py"),
                "--game", project.name, "--project", project]
        if output:
            args.extend(["--out", output])
        proc = subprocess.run(args, cwd=self.work, capture_output=True, timeout=30)
        self.assertEqual(proc.returncode, 2 if error else 0, (proc.stdout, proc.stderr))
        self.assertEqual(proc.stderr, b"")
        response = json.loads(proc.stdout)
        self.assertEqual(response["stage"], "export-original" if output else "origin")
        self.assertIs(response["ok"], error is None)
        if error:
            self.assertEqual(response["error"]["code"], error, response)
            return response["error"]["reason"]
        return response["result"]

    def test_only_top_level_application_is_excluded(self):
        for game, count in (("Starfall", 40), ("Starport", 36)):
            with self.subTest(game=game):
                project = self.game(game)
                expected = snapshot(project)
                original = self.run_cli(project)
                plain = self.work / "plain" / game
                self.assertEqual(self.run_cli(project, plain)["excluded"], [])
                self.assertEqual(snapshot(plain), expected)
                application = project / "Application"
                application.mkdir()
                (application / "Game.cs").write_bytes(b"different game entry")
                before = snapshot(project)
                self.assertIn("Application", self.run_cli(project, error="unexpected_input"))
                out = self.work / "独立 副本" / game
                report = self.run_cli(project, out)
                self.assertEqual(report["excluded"], ["Application"])
                self.assertEqual(report["files"], count)
                self.assertEqual(report["projectSha256"], original["projectSha256"])
                self.assertEqual(snapshot(project), before)
                self.assertEqual(snapshot(out), expected)
                self.assertEqual(self.run_cli(out), original)

    def test_no_other_exclusions_and_failed_exports_can_retry(self):
        project = self.game()
        out = self.work / "original"
        for name, error in (("application", "unexpected_input"), ("obj", "unexpected_input"),
                            ("Scripts/Application", "unexpected_input"),
                            ("Assets/p/Application", "unexpected_input")):
            with self.subTest(name=name):
                (project / name).mkdir()
                self.assertIn(name, self.run_cli(project, out, error))
                self.assertFalse(out.exists())
                (project / name).rmdir()
        (project / "Application").write_bytes(b"not a directory")
        self.run_cli(project, out, "linked_or_special_input")
        self.assertFalse(out.exists())
        (project / "Application").unlink()
        (project / "Application").mkdir()
        entry = project / "Scripts/Game.cs"
        original = entry.read_bytes()
        entry.unlink()
        self.run_cli(project, out, "missing_input")
        entry.write_bytes(b"unreviewed entry")
        self.run_cli(project, out, "text_mismatch")
        self.assertFalse(out.exists())
        entry.write_bytes(original)
        self.run_cli(project, out)

    def test_refuse_linked_application_and_shared_source(self):
        project = self.game()
        out = self.work / "copy"
        shared = self.work / "shared.cs"
        shared.hardlink_to(project / "Scripts/Game.cs")
        self.run_cli(project, out, "linked_or_special_input")
        shared.unlink()
        other = self.work / "other"
        other.mkdir()
        link = project / "Application"
        try:
            link.symlink_to(other, target_is_directory=True)
        except OSError as exc:
            if getattr(exc, "winerror", None) != 1314:
                raise
            self.skipTest("Windows account lacks symbolic-link privileges")
        self.assertIn("Application", self.run_cli(project, out, "linked_or_special_input"))
        other.rmdir()
        self.run_cli(project, out, "linked_or_special_input")
        self.assertFalse(out.exists())

    def test_output_cannot_overwrite_or_modify_the_checkout_or_source(self):
        project = self.game()
        before = snapshot(project)
        self.run_cli(project, project / "Application", "output_overlap")
        self.run_cli(project, ROOT / self.work.name, "output_overlap")
        self.run_cli(project, project, "output_exists")
        self.assertEqual(snapshot(project), before)


if __name__ == "__main__":
    unittest.main()
