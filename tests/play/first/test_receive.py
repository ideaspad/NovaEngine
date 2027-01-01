"""Protect recipient copies and the link between the IDE, source and debugger."""
from argparse import Namespace
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest


sys.path.insert(0, str(Path(__file__).resolve().parent))
import receive


class Recipient(unittest.TestCase):
    def setUp(self):
        self.dir = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.assertFalse(self.dir.is_relative_to(Path(__file__).resolve().parents[3]))
        self.sdk = self.dir / "SDK"
        self.sdk.mkdir()
        (self.sdk / "sdk.json").write_bytes(b"{}")
        (self.sdk / "nova.py").touch()
        self.pin = receive.digest(self.sdk / "sdk.json")
        self.base = self.dir / "原版"
        self.trial = self.dir / "试改"
        for folder in (self.base, self.trial):
            (folder / "Scripts").mkdir(parents=True)
            (folder / "Scripts/Game.cs").write_text(folder.name, encoding="utf-8")
            (folder / "nova.project.json").write_text("{}", encoding="utf-8")
        (self.trial / "Scripts/Features").mkdir()
        (self.trial / receive.FEATURE).write_bytes(b"feature")
        self.args = Namespace(project=self.base, trial=self.trial, sdk=self.sdk, sdk_pin=self.pin,
                              out=self.dir / "fresh", dotnet=Path(sys.executable), debugger=None)

    def test_no_overlapping_work_or_unpinned_sdk(self):
        for dest in (self.base, self.trial / "folder", self.sdk / "out", self.dir):
            with self.subTest(dest=dest), self.assertRaises(ValueError):
                receive.validate(Namespace(**{**vars(self.args), "out": dest}))
        self.args.sdk_pin = "c" * 64
        with self.assertRaisesRegex(ValueError, "pin"):
            receive.validate(self.args)
        self.args.sdk_pin = self.pin
        receive.validate(self.args)
        self.assertFalse(self.args.out.exists())

    def test_unrelated_business_or_art_changes_are_rejected(self):
        before = receive.snapshot(self.base)
        after = receive.snapshot(self.trial)
        self.assertEqual(receive.check_edit(before, after, "starport"), ("Scripts/Game.cs", 46))
        for changed in (before, dict(after, other="new"), {**after, "nova.project.json": "bad"}):
            with self.assertRaises(ValueError):
                receive.check_edit(before, changed, "starport")
        with self.assertRaises(ValueError):
            receive.check_edit(before, after, "starfall")

    def test_ide_must_include_nested_source_and_only_one_sdk(self):
        language = self.sdk / "kit/sdk/language/share/NovaLanguage"
        info = dict(sources=["Scripts/Game.cs", receive.FEATURE], namespace="starport")
        ide = dict(info, languageDir=str(language))
        actual = [self.trial / path for path in info["sources"]]
        actual += [language / f"Nova.{name}.cs" for name in receive.LANGUAGE]
        rows = [dict(FullPath=str(p)) for p in actual]
        items = dict(Items=dict(Compile=rows), Properties=dict(NovaLanguageDir=str(language)))
        receive.check_ide(info, ide, items, self.trial, self.sdk)
        for f in (self.base / "Scripts/Game.cs", self.trial / "Scripts/Game.cs", self.dir / "other/Nova.Game.cs"):
            rows[1] = dict(FullPath=str(f))
            with self.assertRaisesRegex(ValueError, "MSBuild"):
                receive.check_ide(info, ide, items, self.trial, self.sdk)

    def test_debugger_cannot_reuse_a_stale_breakpoint_or_foreign_binary(self):
        root = self.dir / "package"
        staged = root / "src/project/Features/TrialChange.cs"
        staged.parent.mkdir(parents=True)
        staged.write_bytes(b"feature")
        (root / "app").mkdir()
        (root / "app/Game.dll").write_bytes(b"dll")
        (root / "app/Game.pdb").write_bytes(b"pdb")
        build = dict(package=str(root), receipt="pin", buildId="id")
        stop = dict(reason="breakpoint", breakpoint=dict(verified=True), source=receive.FEATURE, line=10,
                    stackTrace=[dict(line=10, source=dict(path=str(staged)), moduleId="m")],
                    module=dict(id="m", name="Game.dll"), receipt="pin", buildId="id",
                    sourceSha256=receive.digest(staged), assemblySha256=receive.digest(root / "app/Game.dll"),
                    symbolsSha256=receive.digest(root / "app/Game.pdb"), continued=True, presented=1,
                    exitCode=0, shutdown="WM_CLOSE")
        args = (build, self.trial, receive.FEATURE, 10)
        receive.check_stop(stop, *args)
        for change in (dict(line=11), dict(assemblySha256="other"), dict(symbolsSha256="other"),
                       dict(continued=False), dict(presented=0), dict(receipt="other")):
            with self.assertRaises(ValueError):
                receive.check_stop({**stop, **change}, *args)
        staged.write_bytes(b"stale")
        with self.assertRaises(ValueError):
            receive.check_stop(stop, *args)


if __name__ == "__main__":
    unittest.main()
