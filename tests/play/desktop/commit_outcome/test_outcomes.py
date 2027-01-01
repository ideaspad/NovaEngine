"""Offline contract checks plus optional rejection tests on copies of a pinned Windows run."""
from contextlib import contextmanager
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from commit_outcome import proof, run

PINS = dict(module="a" * 64, original="b" * 64, baseline="c" * 64, host="d" * 64,
            files={"manifest.json": "e" * 64, "Game.Business.dll": "f" * 64})
TOKEN = "00112233-4455-6677-8899-aabbccddeeff"


class Contracts(unittest.TestCase):
    def test_only_one_pair_of_operations_can_be_instrumented(self):
        write = b"        Write(temp, bytes);"
        move = b"        File.Move(temp, Journal, overwrite: true);"
        temp = b'        string temp = Path.Combine(root, step + "-" + Guid.NewGuid().ToString("N") + ".next");'
        for nl in (b"\n", b"\r\n"):
            original = nl.join((temp, write, move, b"after"))
            edited = run.instrument(original).splitlines(keepends=True)
            self.assertEqual(b"".join(edited[::2]), original)
            for hook, point in zip(edited[1::2], (b"before-write", b"before-move", b"after-move"), strict=True):
                self.assertIn(point, hook)
            for raw in [original * 2, move, write, nl.join((move, write)),
                        nl.join((temp, b"        if (temp == null)", write, move)),
                        nl.join((b"        if (TakeConfirmation(bytes) == null)", write, move))]:
                with self.assertRaisesRegex(ValueError, "ambiguous"):
                    run.instrument(raw)

    def test_draft_fallback_preserves_braces_and_has_one_common_move(self):
        source = (run.BOOT / "BusinessStore.cs").read_bytes().replace(b"\r\n", b"\n")
        for nl in (b"\n", b"\r\n"):
            raw = source.replace(b"\n", nl)
            lines = run.instrument(raw).splitlines(keepends=True)
            hooks = [i for i, line in enumerate(lines) if b"Outcome.Fault(" in line]
            self.assertEqual(len(hooks), 3)
            pre, before, after = hooks
            self.assertIn(b"before-write", lines[pre])
            self.assertEqual(lines[pre + 1].strip(), b"Write(temp, bytes);")
            self.assertEqual(lines[pre + 2].strip(), b"}")
            self.assertEqual(before, pre + 3)
            self.assertIn(b"before-move", lines[before])
            self.assertIn(b"File.Move(temp, Journal", lines[before + 1])
            self.assertEqual(after, before + 2)
            self.assertIn(b"after-move", lines[after])
            self.assertEqual(b"".join(line for i, line in enumerate(lines) if i not in hooks), raw)
            for changed in (raw * 2, raw.replace(b"if (temp == null)", b"if (temp != null)"),
                            raw.replace(b"Write(temp, bytes);", b"Write(temp, bytes); return;"),
                            raw.replace(b"TakeConfirmation(bytes)", b"null")):
                with self.assertRaisesRegex(ValueError, "ambiguous"):
                    run.instrument(changed)

    def test_unknown_attempt_forbids_same_process_fallback(self):
        event = dict(pid=9, cpuOnly=True, hostPin=PINS["host"], mode="attempt-after-move",
                     installed=False, blocked=False, reached="attempt-after-move", tokenAtFault=TOKEN,
                     choice=None, error="attempt_unknown", loaded=False, entry=None, retry=None)
        proof.check_event(event, PINS, event["mode"], None, "attempt_unknown", TOKEN)
        wrong = proof.choice(PINS, "A", 1, reason="attempt_write")
        for edit in [dict(choice=wrong), dict(installed=True), dict(error=None), dict(loaded=True), dict(cpuOnly=1)]:
            with self.assertRaisesRegex(ValueError, "process outcome"):
                proof.check_event({**event, **edit}, PINS, event["mode"], None, "attempt_unknown", TOKEN)

    def test_attempt_quarantine_and_confirmation_do_not_alias(self):
        slot = dict(Id=TOKEN, Manifest=PINS["files"]["manifest.json"])
        pending = json.loads(proof.journal(slot, "grant", 2))
        confirmed = json.loads(proof.journal(slot, "grant", 3))
        self.assertEqual((pending["Ready"], pending["Attempt"], pending["Current"]), (slot, "grant", None))
        self.assertEqual((confirmed["Current"], confirmed["Ready"], confirmed["Attempt"]), (slot, None, None))
        for generation in (2, 3):
            denied = json.loads(proof.journal(slot, "grant", generation, rejected=True))
            self.assertEqual(denied["Quarantined"], [slot["Manifest"]])
            for key in ("Attempt", "Ready", "Current", "Previous"):
                self.assertIsNone(denied[key])

    def test_diagnostic_requires_explicit_cpu_submission_and_owner(self):
        selected = proof.choice(PINS, "B", 2, token=TOKEN)
        event = dict(pid=23, choice=selected)
        row = dict(schema="nova.business.health.v1", pid=23, startUtc="2027-01-01T00:00:00Z",
                   confirmUtc="2027-01-01T00:00:01Z", application="starport", profile="pack",
                   moduleSha256=selected["module"], manifestSha256=selected["pin"], baselineSha256=PINS["baseline"],
                   version="B", submission=18446744073709551615, entry="Project.Game", generation=2,
                   attempt=TOKEN, recovery=None)
        proof.diagnostic(proof.encode(row), "Starport-pack", PINS, event)
        for edit in [dict(submission=1), dict(pid=25), dict(generation=3), dict(attempt=None), dict(profile="preview")]:
            with self.assertRaisesRegex(ValueError, "CPU diagnostic"):
                proof.diagnostic(proof.encode({**row, **edit}), "Starport-pack", PINS, event)


if "NOVA_COMMIT_OUTCOME_RESULT" in os.environ:
    class Recaptured(unittest.TestCase):
        @classmethod
        def setUpClass(cls):
            cls.out = Path(os.environ["NOVA_COMMIT_OUTCOME_RESULT"])
            raw = run.read(cls.out / "result.json", os.environ["NOVA_COMMIT_OUTCOME_PIN"])
            cls.rows = run.parse(raw)["records"]

        @contextmanager
        def copy(self, case):
            label = "Starfall-preview"
            row = self.rows[label]
            with tempfile.TemporaryDirectory() as temp:
                folder = Path(temp) / "example"
                shutil.copytree(self.out / label / case, folder)

                def observe():
                    return proof.observations(folder, label, case, row["inputs"])

                self.assertEqual(observe(), row["results"][case])
                yield folder, observe

        def test_every_captured_outcome(self):
            self.assertEqual(set(self.rows), {f"{game}-{kind}" for game in run.capture.GAMES
                                             for kind in run.capture.PROFILES})
            for label, row in self.rows.items():
                self.assertEqual(len(row["results"]), 8)
                for case in run.CASES:
                    folder = self.out / label / case
                    self.assertEqual(proof.observations(folder, label, case, row["inputs"]), row["results"][case])

        def test_no_silent_reinterpretation_of_unknown_commit(self):
            with self.copy("attempt-after-move") as (folder, observe):
                for phase, field, value in [("fault", "error", None), ("fault", "installed", True),
                                            ("first", "loaded", True), ("second", "choice", None)]:
                    path = folder / (phase + ".json")
                    raw = path.read_bytes()
                    path.write_bytes(proof.encode({**json.loads(raw), field: value}))
                    with self.assertRaisesRegex(ValueError, "process outcome"):
                        observe()
                    path.write_bytes(raw)

        def test_wrong_draft_permit_or_module_is_rejected(self):
            with self.copy("attempt-lock") as (folder, observe):
                for file in ("writer.lock", "attempt-*.next", "quarantine-*.next", "selection.json",
                             "Game.Business.dll"):
                    path = next((folder / "fault").rglob(file))
                    raw = path.read_bytes()
                    path.write_bytes(raw[:-1])
                    with self.assertRaises(ValueError):
                        observe()
                    path.write_bytes(raw)

        def test_no_retroactive_health_or_rollback(self):
            with self.copy("health-move") as (folder, observe):
                pending = folder / "fault/business/health-00.next"
                for path in [folder / "fault/business/health-00.json", folder / "first/business/health-00.json",
                             next((folder / "save").rglob("selection.json"))]:
                    raw = path.read_bytes()
                    path.write_bytes(pending.read_bytes())
                    with self.assertRaises(ValueError):
                        observe()
                    path.write_bytes(raw)
