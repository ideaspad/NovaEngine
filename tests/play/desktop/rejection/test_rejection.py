"""CPU-only checks of the rejection harness. Fixture files are deliberately not runnable."""
import importlib.util
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

SPEC = importlib.util.spec_from_file_location("nova_rejection", Path(__file__).with_name("run.py"))
qa = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = qa
SPEC.loader.exec_module(qa)


def fixture(root, key):
    game, profile = key.split("-")
    name = qa.GAMES[game]
    common = (name + ".exe", "Nova.Desktop.dll", "declarations/application.json",
              "Game.Factory.dll", "Nova.Assets.dll", "Nova.SceneAssets.dll", "NovaSurface.dll")
    preview = ("project/Assets/ship.json", "project/types.json", "authoring.json", "NovaDirectPreview.dll")
    pack = ("art/startup.pack", "delivery/catalog.json")
    for file in common + (preview if profile == "preview" else pack):
        target = root / file
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(f"non-executable {key}/{file}".encode())
    files = qa.inventory(root)
    (root / "business").mkdir()
    (root / qa.MODULE).write_bytes(key.encode())
    (root / qa.SIGNATURE).write_bytes(key.encode().ljust(64, b"0"))
    base = dict(application=name.lower(), profile=profile, target="win-x64", backend="CoreCLR",
                sdk="fixture", trust="unit-only", files=files)
    qa.save(root / qa.MANIFEST, dict(schema="nova.business.v1", version="A", entry="Project.Game",
                                    moduleSha256=qa.digest(root / qa.MODULE), baseline=base))
    return root, qa.digest(root / qa.MANIFEST)


def simulate(exe, case, folder):
    # No process, CLR, game, display or SDK. The result tests our offline re-reader only.
    (folder / "local").mkdir()
    if case.source == "args":
        (folder / "session").mkdir()
        (folder / "scratch").mkdir()
        qa.save(folder / "scratch/session.json", dict(out=str(folder / "session"), passive=True, control=True))
    qa.save(folder / "stdout.log", dict(ok=False, reason=case.reason,
            stage="arguments" if case.source == "args" else "installation",
            type="ArgumentException" if case.source == "args" else "InvalidDataException"))
    (folder / "stderr.log").write_bytes(b"")
    qa.save(folder / "process.json", dict(executable=exe.name, pid=1, timeout=False, exit=2, durationNs=10,
                                         arguments=["--session", "session.json"] if case.source == "args" else []))


class RejectionTests(unittest.TestCase):
    def setUp(self):
        self.tmp = TemporaryDirectory(prefix="星港 星潮 ")
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name).resolve()
        self.inputs = {key: fixture(self.root / key, key) for key in qa.APP_KEYS}
        self.out = self.root / "proof"

    def exercise(self, action=simulate):
        with patch.object(qa, "execute", action), patch.object(qa.sys, "platform", "win32"):
            return qa.run(self.inputs, self.out)

    def test_exact_plan_and_copy_restoration(self):
        original = qa.matrix(self.inputs)
        expected = []
        for key in qa.APP_KEYS:
            for case in qa.cases(key):
                expected.append((key, case.name))
        self.assertEqual(len(expected), 56)
        self.assertEqual(len(set(expected)), 56)
        observed = []

        def examine(exe, case, folder):
            target = exe.parent
            key = target.name
            self.assertEqual(target.parent, self.out / "restored")
            if case.source == "link":
                link = target / case.paths[0]
                self.assertTrue(link.is_symlink())
                self.assertEqual(link.resolve(), folder / "external")
                ref = original[key].root / case.paths[0]
                self.assertEqual(qa.inventory(ref), qa.inventory(link.resolve()))
            else:
                files = qa.inventory(target)
                pristine = original[key].files
                names = set(files) | set(pristine)
                changed = {n for n in names if pristine.get(n) != files.get(n)}
                self.assertEqual(changed, set(case.paths))
            observed.append((key, case.name))
            simulate(exe, case, folder)

        result = self.exercise(examine)
        self.assertEqual(result["rejected"], 56)
        self.assertEqual(observed, expected)
        self.assertEqual(qa.matrix(self.inputs), original)
        for key, app in original.items():
            self.assertEqual(qa.inventory(self.out / "restored" / key), app.files)
        self.assertEqual(qa.verify(self.out, result["pin"]), result)

    def test_partial_run_restores_target_and_preserves_first_failure(self):
        def fail_at(exe, case, folder):
            simulate(exe, case, folder)
            if case.source == "link":
                raise RuntimeError("interrupted")

        with self.assertRaisesRegex(RuntimeError, "interrupted"):
            self.exercise(fail_at)
        self.assertFalse((self.out / "report.json").exists())
        self.assertTrue((self.out / "logs/fall-preview/source-link/delta.json").is_file())
        self.assertEqual(qa.inventory(self.out / "restored/fall-preview"), qa.inventory(self.inputs["fall-preview"][0]))

    def test_report_does_not_hide_crash_timeout_or_incomplete_data(self):
        pin = self.exercise()["pin"]
        folder = self.out / "logs/fall-pack/session"
        (folder / "local/Nova").mkdir(parents=True)
        state = folder / "local/Nova/selection.json"
        state.write_bytes(b"{}")
        with self.assertRaisesRegex(ValueError, "unexpected saved"):
            qa.verify(self.out, pin)
        state.unlink()
        status = folder / "process.json"
        raw = status.read_bytes()
        for fields in (dict(exit=0), dict(exit=0xc0000005), dict(timeout=True), dict(arguments=[])):
            status.write_text(json.dumps(json.loads(raw) | fields), "utf-8")
            with self.assertRaises(ValueError):
                qa.verify(self.out, pin)
        status.write_bytes(raw)
        report = self.out / "report.json"
        data = json.loads(report.read_bytes())
        data["samples"].pop()
        report.write_text(json.dumps(data), "utf-8")
        with self.assertRaisesRegex(ValueError, "report mismatch"):
            qa.verify(self.out, pin)
        with self.assertRaisesRegex(ValueError, "incomplete or changed"):
            qa.verify(self.out, qa.digest(report))

    def test_wrong_message_stderr_and_spurious_success_are_failures(self):
        case = next(qa.cases("fall-pack"))
        correct = dict(ok=False, reason=case.reason, stage="installation", type="InvalidDataException")
        for row in (dict(ok=True), correct | dict(ok=True), correct | dict(hwnd=1), correct | dict(stage="run"),
                    correct | dict(reason="file_missing:Game.Factory.dll")):
            with self.assertRaises(ValueError):
                qa.assert_rejection(case, 2, json.dumps(row).encode(), b"")
        with self.assertRaisesRegex(ValueError, "stderr"):
            qa.assert_rejection(case, 2, json.dumps(correct).encode(), b"abnormal termination")

    def test_pins_input_identity_and_workspace_isolation(self):
        bad = dict(self.inputs)
        bad["fall-preview"] = self.inputs["port-preview"]
        with self.assertRaisesRegex(ValueError, "wrong application"):
            qa.matrix(bad)
        bad["fall-preview"] = (self.inputs["fall-preview"][0], "0"*64)
        with self.assertRaisesRegex(ValueError, "pin mismatch"):
            qa.matrix(bad)
        self.out = bad["fall-preview"][0] / "nested"
        with self.assertRaisesRegex(ValueError, "fresh independent"):
            self.exercise()
        (self.inputs["port-pack"][0] / "undeclared.exe").write_bytes(b"")
        with self.assertRaisesRegex(ValueError, "dirty installation"):
            qa.matrix(self.inputs)

    def test_unexpected_inputs_do_not_get_rewritten(self):
        input_root = self.inputs["fall-pack"][0]
        assets = input_root / "art"
        backup = self.root / "borrowed"
        assets.rename(backup)
        assets.symlink_to(backup, target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "linked input"):
            self.exercise()
        self.assertFalse(self.out.exists())
        self.assertEqual(assets.resolve(), backup)
