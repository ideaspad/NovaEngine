"""CPU-only evidence fixtures, not an installation, signature or GPU acceptance run."""
import base64
from copy import deepcopy
from hashlib import sha256
import importlib.util
import json
import os
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch
from uuid import UUID


spec = importlib.util.spec_from_file_location("_update", Path(__file__).with_name("update.py"))
update = importlib.util.module_from_spec(spec)
spec.loader.exec_module(update)


class UpdateTests(unittest.TestCase):
    def setUp(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()
        self.app, self.candidate = self.root / "安装 A", self.root / "业务 B"
        self.candidate.mkdir()
        self.saves = self.root / "user" / "Nova" / "demo" / "pack"
        self.out = self.root / "evidence"
        self.baseline = "c" * 64
        self.store = self.saves / "business" / self.baseline
        self.journal = self.store / "selection.json"
        self.trust = base64.b64encode(b"fixture").decode()
        self.sdk = "f" * 64
        self.dotnet, self.issuer = self.root / "dotnet", self.root / "issuer"
        self.dotnet.write_bytes(b"unused runtime")
        self.issuer.write_bytes(b"unused issuer")
        (self.app / "business").mkdir(parents=True)
        files = {}
        for name in ("Demo.exe", "Nova.Desktop.dll", "runtime/core.dll"):
            target = self.app / name
            target.parent.mkdir(exist_ok=True)
            target.write_bytes(name.encode())
            files[name] = update._sha(target)
        for version, folder in (("A", self.app / "business"), ("B", self.candidate)):
            pin = sha256(version.encode()).hexdigest()
            manifest = dict(schema="nova.business.v1", version=version, baselineSha256=self.baseline,
                            entry="Project.Game", moduleSha256=pin, baseline=dict(
                                files=files, application="demo", profile="pack", sdk=self.sdk, trust=self.trust))
            (folder / "Game.Business.dll").write_bytes(version.encode())
            (folder / "manifest.sig").write_bytes(version.encode() * 64)
            (folder / "manifest.json").write_bytes(json.dumps(manifest).encode())
        self.slot = "056a188b-33df-47be-b67a-c50fd62d8e01"
        self.attempt = "0b9b49b3-b90c-423e-82b5-4cbd7fe9c322"
        self.enterContext(patch.dict(os.environ, {"LOCALAPPDATA": str(self.root / "real-user")}))
        self.signature = self.enterContext(patch.object(update, "verify_signature"))
        self.calls = self.enterContext(patch.object(update.Live, "call", autospec=True, side_effect=self.command))
        self.live = update.Live(self.app, self.candidate, self.dotnet, self.issuer, self.trust, self.sdk)
        self.inputs = self.live.inputs

    def command(self, live, command, *args):
        if command == "verify":
            return dict(version="A", manifestSha256=live.inputs["A"]["manifestPin"],
                        moduleSha256=live.inputs["A"]["modulePin"], baselineSha256=self.baseline, trust=self.trust)
        self.assertEqual(command, "stage")
        self.assertEqual(args[:3], ("--save", self.saves, "--candidate"))
        self.assertEqual(args[3], self.out / "delivery")
        shutil.copytree(args[3], self.store / UUID(self.slot).hex)
        self.write_selection(1)
        return dict(ok=True, ready=self.inputs["B"]["manifestPin"])

    def write_selection(self, generation):
        slot = dict(Id=self.slot, Manifest=self.inputs["B"]["manifestPin"])
        value = dict(Generation=generation, Current=slot if generation == 3 else None, Previous=None,
                     Ready=slot if generation < 3 else None,
                     Attempt=self.attempt if generation == 2 else None, Quarantined=[])
        self.journal.write_bytes(json.dumps(value).encode())

    def publish(self):
        return update.publish(self.inputs, self.saves, self.out, self.live)

    def snap(self, name, label):
        return update.snapshot(self.inputs, self.saves, self.out / name, label, self.live)

    def test_fresh_install_attempt_confirmation_and_offline_replay(self):
        ready = self.publish()
        self.assertTrue((self.candidate / "manifest.sig").is_file())
        self.assertFalse((self.out / "delivery").exists())
        self.assertLess(ready["beginNs"], ready["endNs"])
        player_before = self.snap("player", "before")
        self.write_selection(2)
        before = self.snap("preview", "before")
        self.write_selection(3)
        after = self.snap("preview", "after")
        for early in (before, player_before):
            update.verify_chain(self.inputs, ready, early, after)
        update.verify_chain(self.inputs, ready, self.snap("restart", "before"),
                            self.snap("restart", "after"), first=False)
        with self.assertRaisesRegex(ValueError, "sequence"):
            update.verify_chain(self.inputs, ready, before, after, first=False)
        with self.assertRaisesRegex(ValueError, "sequence"):
            update.verify_chain(self.inputs, ready, after, after)
        with self.assertRaisesRegex(ValueError, "fresh A"):
            update.publish(self.inputs, self.saves, self.out / "second", self.live)
        for folder in (self.saves, self.app, self.candidate):
            folder.rename(folder.with_name("moved-" + folder.name))
        self.assertEqual(update.publish(self.inputs, None, self.out), ready)
        self.assertEqual(update.snapshot(self.inputs, None, self.out / "preview", "before"), before)
        self.assertEqual(self.calls.call_count, 2)

    def test_negative_and_recovered_inputs(self):
        for path in (self.app / "business/manifest.sig", self.candidate / "manifest.sig",
                     self.candidate / "Game.Business.dll", self.app / "runtime/core.dll", self.issuer):
            original = path.read_bytes()
            path.write_bytes(b"altered")
            with self.assertRaises(ValueError):
                self.live.check()
            path.write_bytes(original)
            self.live.check()
        self.signature.side_effect = ValueError("test signature rejected")
        with self.assertRaisesRegex(ValueError, "signature rejected"):
            self.publish()
        self.assertFalse(self.journal.exists())
        self.signature.side_effect = None
        self.publish()
        with self.assertRaises(ValueError):
            self.publish()
        retained = self.out / "delivery-retained"
        (retained / "manifest.sig").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "candidate"):
            update.publish(self.inputs, None, self.out)

    def test_wrong_slot_mixed_journal_and_missing_source(self):
        ready = self.publish()
        self.write_selection(2)
        before = self.snap("case", "before")
        self.write_selection(3)
        after = self.snap("case", "after")
        wrong = deepcopy(after)
        wrong["journal"]["Current"]["Id"] = self.attempt
        with self.assertRaisesRegex(ValueError, "history"):
            update.verify_chain(self.inputs, ready, before, wrong)
        for changed in (dict(Generation=True), dict(Attempt=self.attempt), dict(Ready=ready["journal"]["Ready"]),
                        dict(Quarantined=["1"*64]), dict(Current=dict(Id=self.slot, Manifest="0"*64))):
            self.journal.write_bytes(json.dumps(dict(after["journal"], **changed)).encode())
            with self.assertRaises(ValueError):
                self.snap("rejected", "before")
        self.write_selection(3)
        (self.store / UUID(self.slot).hex / "Game.Business.dll").unlink()
        with self.assertRaisesRegex(ValueError, "incomplete"):
            self.snap("missing", "after")
        self.assertFalse((self.out / "missing").exists())

    def test_replay_rejects_unpinned_stage_data_and_source_reappearance(self):
        ready = self.publish()
        path = self.out / "stage.json"
        data = json.loads(path.read_bytes())
        for change in (dict(journal={}), dict(ok=False), dict(beginNs=True), dict(endNs=0),
                       dict(ready=self.inputs["A"]["manifestPin"])):
            path.write_bytes(json.dumps(dict(data, **change)).encode())
            with self.assertRaisesRegex(ValueError, "stage receipt"):
                update.publish(self.inputs, None, self.out)
        path.write_bytes(json.dumps(data).encode())
        self.assertEqual(update.publish(self.inputs, None, self.out), ready)
        (self.out / "delivery").mkdir()
        with self.assertRaisesRegex(ValueError, "stage receipt"):
            update.publish(self.inputs, None, self.out)

    def test_health_distinguishes_attempt_and_confirmed_cold_start(self):
        for version, first, generation in (("A", False, 0), ("B", True, 2), ("B", False, 3)):
            _, module, manifest = update.expected(self.inputs, version)
            receipt = dict(schema="nova.business.health.v1", application="demo", profile="pack", version=version,
                           entry="Project.Game", pid=1, submission=8, generation=generation, recovery=None,
                           baselineSha256=self.baseline, moduleSha256=module, manifestSha256=manifest,
                           attempt=self.attempt if first else None)
            destination = self.root / "health.json"
            destination.write_bytes(json.dumps(receipt).encode())
            self.assertEqual(update.health(self.inputs, self.root, version, first), receipt)
            for change in (dict(attempt=None if first else self.attempt), dict(recovery="confirmed_changed"),
                           dict(application="other"), dict(profile="preview"), dict(moduleSha256="e"*64),
                           dict(pid=False), dict(submission=0), dict(generation=1)):
                destination.write_bytes(json.dumps(dict(receipt, **change)).encode())
                with self.assertRaises(ValueError):
                    update.health(self.inputs, self.root, version, first)

    def test_staging_must_target_isolated_saves_in_the_right_project(self):
        for root in (self.saves.parent / "preview", self.root / "real-user" / "Nova/demo/pack",
                     self.root / "user" / "Nova/notdemo/pack"):
            with self.assertRaisesRegex(ValueError, "private save"):
                update.publish(self.inputs, root, self.out, self.live)
        self.assertFalse(self.out.exists())
        self.assertEqual(self.calls.call_count, 1)


if __name__ == "__main__":
    unittest.main()
