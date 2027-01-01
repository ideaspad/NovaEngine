"""Non-runnable fixtures test the cross-checks. They have no signing or boot capability."""
from hashlib import sha256
import importlib.util
from pathlib import Path
import sys
import tempfile
import unittest
from uuid import uuid4


SPEC = importlib.util.spec_from_file_location("desktop_cross", Path(__file__).with_name("run.py"))
qa = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = qa
SPEC.loader.exec_module(qa)


def fixture(root, key):
    game, profile = key.split("-")
    name = qa.base.GAMES[game]
    app, update = root / "app", root / "update"
    app.mkdir(parents=True)
    for file in (name + ".exe", "Nova.Desktop.dll", "Game.Factory.dll"):
        (app / file).write_bytes((file + key).encode())
    base = dict(application=name.lower(), profile=profile, target="win-x64", backend="CoreCLR",
                sdk="fixture", trust="unit", files=qa.inventory(app))
    for folder, version in ((app / "business", "A"), (update, "B")):
        folder.mkdir()
        (folder / qa.MODULE).write_bytes((key + version).encode())
        (folder / qa.SIGNATURE).write_bytes(key.encode().ljust(64, b"0"))
        qa.save(folder / qa.MANIFEST, dict(schema="nova.business.v1", version=version, entry="Project.Game",
                                           moduleSha256=qa.digest(folder / qa.MODULE), baseline=base,
                                           baselineSha256=sha256(key.encode()).hexdigest()))
    return dict(app=str(app), candidate=str(update), aManifestPin=qa.digest(app / qa.base.MANIFEST),
                manifestPin=qa.digest(update / qa.MANIFEST))


class CrossTests(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.entries = {k: fixture(self.root / k, k) for k in qa.KEYS}
        self.matrix = self.root / "matrix.json"
        qa.save(self.matrix, {name: {p: self.entries[game + "-" + p] for p in ("preview", "pack")}
                              for game, name in qa.base.GAMES.items()})
        self.pairs = qa.inputs(self.matrix, "fixture", "unit")

    def test_matrix_is_complete_and_bound(self):
        data = qa.read(self.matrix)
        del data["Starport"]["pack"]
        qa.save(self.root / "incomplete.json", data)
        with self.assertRaisesRegex(ValueError, "both profiles"):
            qa.inputs(self.root / "incomplete.json", "fixture", "unit")
        with self.assertRaisesRegex(ValueError, "duplicate"):
            qa.unique([("manifestPin", "a"), ("manifestPin", "b")])
        for sdk, trust in (("other", "unit"), ("fixture", "other")):
            with self.assertRaisesRegex(ValueError, "SDK or issuer"):
                qa.inputs(self.matrix, sdk, trust)

    def test_candidate_swaps_and_same_version_are_checked(self):
        entry = self.entries["fall-preview"]
        for key in qa.KEYS:
            if key == "fall-preview":
                continue
            other = self.entries[key]
            wrong = {**entry, "candidate": other["candidate"], "manifestPin": other["manifestPin"]}
            with self.assertRaisesRegex(ValueError, "identity"):
                qa.pair("fall-preview", wrong, "fixture", "unit")
        wrong = {**entry, "manifestPin": "0" * 64}
        with self.assertRaisesRegex(ValueError, "wrong candidate"):
            qa.pair("fall-preview", wrong, "fixture", "unit")
        (self.pairs["fall-preview"].update / qa.MODULE).write_bytes(b"bad")
        with self.assertRaisesRegex(ValueError, "identity"):
            qa.pair("fall-preview", entry, "fixture", "unit")

    def test_corrupt_inputs_are_private_and_campaign_covers_all_peers(self):
        for key, original in self.pairs.items():
            cases = list(qa.cases(key))
            self.assertEqual(len(set(c[0] for c in cases)), 10)
            self.assertEqual({src for _, reason, src, _ in cases if reason == "baseline_mismatch"},
                             set(qa.KEYS) - {key})
            for label, _, source, name in cases:
                selected = qa.candidate(self.pairs, key, source, name, self.root / key / label)
                if name and name != qa.FACTORY:
                    self.assertNotEqual(qa.inventory(selected), original.files)
                if name == qa.FACTORY:
                    apps = {k: p.app for k, p in self.pairs.items()}
                    case = qa.base.Case(label, "", (name,), source)
                    copy = qa.prepare(self.root / "copy" / key / label, original, key)
                    with qa.base.damage(apps, key, case, copy.app.root, self.root):
                        self.assertNotEqual(qa.inventory(copy.app.root), original.app.files)
                    self.assertEqual(qa.inventory(copy.app.root), original.app.files)
            self.assertEqual(qa.inputs(self.matrix, "fixture", "unit"), self.pairs)

    def test_journal_and_saved_data_must_match_even_on_ready(self):
        pair = qa.prepare(self.root / "copy", self.pairs["fall-preview"], "fall-preview")
        scope = pair.save / "business" / pair.baseline
        slot = uuid4()
        (scope / "writer.lock").write_bytes(slot.bytes_le)
        qa.shutil.copytree(pair.update, scope / slot.hex)
        state = dict(Generation=1, Current=None, Previous=None, Attempt=None, Quarantined=[],
                     Ready=dict(Id=str(slot), Manifest=pair.files[qa.MANIFEST]))
        qa.save(scope / "selection.json", state)
        qa.check_slot(pair.save, pair, pair.history)
        for path in (scope / "writer.lock", pair.save / "marker", scope / slot.hex / qa.MODULE):
            old = path.read_bytes()
            path.write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "changed"):
                qa.check_slot(pair.save, pair, pair.history)
            path.write_bytes(old)
        state.update(Generation=3, Ready=None, Quarantined=[pair.files[qa.MANIFEST]])
        (scope / "writer.lock").write_bytes(bytes(16))
        (scope / "selection.json").unlink()
        qa.save(scope / "selection.json", state)
        qa.check_slot(pair.save, pair, pair.history, quarantine=True)
        state["Quarantined"] = [self.pairs["fall-pack"].files[qa.MANIFEST]]
        (scope / "selection.json").unlink()
        qa.save(scope / "selection.json", state)
        with self.assertRaisesRegex(ValueError, "journal"):
            qa.check_slot(pair.save, pair, pair.history, quarantine=True)

    def test_exact_exit_stream_and_denial_required(self):
        error = "baseline_mismatch"
        qa.save(self.root / "exit.json", {"code": 2})
        qa.save(self.root / "stderr.log", {"ok": False, "error": error})
        (self.root / "stdout.log").touch()
        qa.reply(self.root, error)
        with self.assertRaisesRegex(ValueError, "wrong denial"):
            qa.reply(self.root, "other")
        (self.root / "stdout.log").write_bytes(b"extra")
        with self.assertRaisesRegex(ValueError, "extra"):
            qa.reply(self.root, error)
        (self.root / "exit.json").write_bytes(b'{"code":1}')
        with self.assertRaisesRegex(ValueError, "wrong exit"):
            qa.reply(self.root, error)

    def test_later_swapped_receipt_and_old_journal_are_not_fresh_a(self):
        key = "port-preview"
        p = self.pairs[key]
        root = self.root / "archive"
        lock = root / "business" / p.baseline / "writer.lock"
        lock.parent.mkdir(parents=True)
        lock.touch()
        pin = p.app.files[qa.base.MANIFEST]
        manifest = qa.read(p.app.root / qa.base.MANIFEST)
        receipt = dict(schema="nova.business.health.v1", application="starport", profile="preview",
                       entry="Project.Game", manifestSha256=pin, moduleSha256=manifest["moduleSha256"],
                       baselineSha256=p.baseline, version="A", submission=1, generation=0, attempt=None)
        qa.save(root / "business/health-00.json", receipt)
        self.assertEqual(qa.history(key, root, manifest, pin), qa.inventory(root))
        other = root / "business/health-01.json"
        qa.save(other, dict(receipt, application="starfall"))
        with self.assertRaisesRegex(ValueError, "wrong historical"):
            qa.history(key, root, manifest, pin)
        other.unlink()
        qa.save(lock.parent / "selection.json", {})
        with self.assertRaisesRegex(ValueError, "not fresh"):
            qa.history(key, root, manifest, pin)

    def test_invalid_report_or_missing_process_evidence_is_not_accepted(self):
        for name in ("runs", "pending", "confirm", "copies"):
            (self.root / name).mkdir()
        event = self.root / "runs/exit.json"
        qa.save(event, {"code": 2})
        report = self.root / "report.json"
        qa.save(report, dict(schema=qa.SCHEMA, inputs={k: {} for k in qa.KEYS},
                             evidence=qa.evidence(self.root)))
        with self.assertRaisesRegex(ValueError, "report mismatch"):
            qa.verify(self.root, "0" * 64)
        event.unlink()
        with self.assertRaisesRegex(ValueError, "changed evidence"):
            qa.verify(self.root, qa.digest(report))


if __name__ == "__main__":
    unittest.main()
