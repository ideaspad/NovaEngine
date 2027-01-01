"""Recovery recorder contract tests. Synthetic records are never used for an application verdict."""
from concurrent.futures import ThreadPoolExecutor
from copy import deepcopy
from hashlib import sha256
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from uuid import UUID

sys.path.insert(0, str(Path(__file__).resolve().parent))
from recovery_proof import Journal, MANIFEST, MODULE, SIGNATURE, ZERO, review_capture, digest, load_module


def pin(label):
    return sha256(label.encode()).hexdigest()


FILES = {v: {name: pin(v + name) for name in (MANIFEST, MODULE, SIGNATURE)} for v in "ABC"}
B, C, FIRST, SECOND = [UUID(int=n) for n in range(1, 5)]
SLOT = {v: dict(Id=str(uid), Manifest=FILES[v][MANIFEST]) for v, uid in (("B", B), ("C", C))}


def state(n, current=None, ready=None, attempt=None, denied=""):
    return dict(Generation=n, Current=SLOT.get(current), Previous=None, Ready=SLOT.get(ready),
                Attempt=str(attempt) if attempt else None, Quarantined=[FILES[v][MANIFEST] for v in denied])


def record(journal, permit, *, later=False, **pending):
    slots = {B.hex: FILES["B"]}
    if later:
        slots[C.hex] = FILES["C"]
    return dict(journal=json.dumps(journal), permit=permit.bytes_le.hex() if permit else ZERO,
                slots=deepcopy(slots), pending={k + "-temp.next": json.dumps(v) for k, v in pending.items()})


class SelectionTests(unittest.TestCase):
    def setUp(self):
        self.reader = Journal(FILES)
        self.first = record(state(1, ready="B"), B)
        self.reader.check(self.first, 1, ready="B")

    def enter(self):
        self.reader.check(record(state(2, ready="B", attempt=FIRST), FIRST), 2, ready="B", trying=True)

    def confirmed(self):
        self.enter()
        self.reader.check(record(state(3, current="B"), FIRST), 3, current="B")

    def test_attempt_failure_keeps_confirmed_b(self):
        self.confirmed()
        ready = state(4, "B", "C")
        self.reader.check(record(ready, C, later=True), 4, current="B", ready="C")
        changes = dict(attempt=state(5, "B", "C", SECOND), quarantine=state(5, "B", denied="C"))
        self.reader.check(record(ready, None, later=True, **changes), 4, current="B", ready="C",
                          unchanged=True, revoked=True, pending=("attempt", "quarantine"))
        self.reader.check(record(changes["quarantine"], None, later=True, **changes), 5,
                          current="B", denied="C", revoked=True)

    def test_changed_journal_under_failed_write_is_not_a_rollback(self):
        self.first["journal"] += " "
        with self.assertRaisesRegex(ValueError, "changed during aborted"):
            self.reader.check(self.first, 1, ready="B", unchanged=True)

    def test_lost_file_must_be_the_module(self):
        del self.first["slots"][B.hex][SIGNATURE]
        with self.assertRaisesRegex(ValueError, "persisted files"):
            self.reader.check(self.first, 1, ready="B", lost="B")

    def test_other_slot_may_not_take_over(self):
        item = record(state(1, ready="B"), B, later=True)
        with self.assertRaisesRegex(ValueError, "extra or reused"):
            self.reader.check(item, 1, ready="B")

    def test_uncommitted_confirmation_is_distinct_from_confirmed_state(self):
        self.enter()
        held = state(2, ready="B", attempt=FIRST)
        proposal = dict(confirm=state(3, "B"))
        self.reader.check(record(held, FIRST, **proposal), 2, ready="B", trying=True,
                          unchanged=True, pending=("confirm",))
        self.reader.check(record(state(3, denied="B"), None, **proposal), 3, denied="B", revoked=True)

    def test_attempt_replaced_after_quarantine_is_rejected(self):
        self.enter()
        item = record(state(2, ready="B", attempt=SECOND), None)
        with self.assertRaisesRegex(ValueError, "stale or replaced"):
            self.reader.check(item, 2, ready="B", trying=True, revoked=True)

    def test_late_confirm_needs_separate_revocation(self):
        self.enter()
        item = record(state(2, ready="B", attempt=FIRST), FIRST)
        with self.assertRaisesRegex(ValueError, "permit"):
            self.reader.check(item, 2, ready="B", trying=True, revoked=True)

    def test_wrong_proposal_before_failed_move_is_detected(self):
        item = record(state(1, ready="B"), None, quarantine=state(2, denied="C"))
        with self.assertRaisesRegex(ValueError, "residue"):
            self.reader.check(item, 1, ready="B", revoked=True, pending=("quarantine",))

    def test_no_false_promotion_of_prior_good_b_on_c_fault(self):
        self.confirmed()
        self.reader.check(record(state(4, "B", "C"), C, later=True), 4, current="B", ready="C")
        snapshot = record(state(5, "B", "C", SECOND), SECOND, later=True)
        self.reader.check(snapshot, 5, current="B", ready="C", trying=True)
        item = record(state(6, denied="C"), None, later=True)
        with self.assertRaisesRegex(ValueError, "Current binding"):
            self.reader.check(item, 6, current="B", denied="C", revoked=True)


class ConfirmationTests(unittest.TestCase):
    def setUp(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)
        self.original = dict(baselineSha256="base", baseline=dict(application="starport",
                             files={"Nova.Desktop.dll": "host"}))
        start = dict(ok=True, pid=34, profile="preview", application="starport", version="B", recovery=None,
                     session="session", identity=dict(runtimeId=34, buildId="manifest", session="session"),
                     host=dict(sha256="host", moduleSha256="logic", manifestSha256="manifest", baselineSha256="base"))
        self.denied = dict(ok=False, stage="run", type="InvalidDataException", reason="stale_health")
        command = dict(op="step", number=1, elapsed=0, sample=False, dropReadback=False, disconnect=False)
        self.report = dict(start=start, pid=34, refused=self.denied, returncode=2, frames=[], logs={})
        (self.folder / "commands.txt").write_text(json.dumps(command) + "\n", encoding="utf-8")

    def verify(self, refusal="stale"):
        raw = [self.report["start"], self.denied]
        (self.folder / "replies.jsonl").write_text("\n".join(map(json.dumps, raw)) + "\n", encoding="utf-8")
        for file in ("commands.txt", "replies.jsonl"):
            self.report["logs"][file] = digest(self.folder / file)
        (self.folder / "capture.json").write_text(json.dumps(self.report), encoding="utf-8")
        review_capture(self.folder, self.original, ("B", "logic", "manifest"), None, 2, str(FIRST), refusal=refusal)

    def test_stale_after_invalidating_writer(self):
        self.verify()

    @unittest.skipUnless(sys.platform == "win32", "Windows preview driver")
    def test_denied_process_exit_is_saved_by_the_window_driver(self):
        # Exercise the recorder with a console child. No host, GPU or game verdict.
        driver = load_module("_test_preview_recovery", Path(__file__).with_name("run.py"))
        script = "input(); print(" + repr(json.dumps(self.denied)) + "); raise SystemExit(2)"
        with subprocess.Popen([sys.executable, "-I", "-B", "-S", "-c", script],
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE) as child:
            window = object.__new__(driver.Interrupted)
            window._visible = lambda: None
            window._child, window._reader = child, ThreadPoolExecutor(max_workers=1)
            window._api = SimpleNamespace(awareness=lambda dpi: 1)
            window._stderr = window._old_dpi = window.returncode = None
            window.work, window.trace = self.folder, {}
            try:
                window.refuse_first()
            finally:
                window.__exit__(*sys.exc_info())
        result = json.loads((self.folder / "capture.json").read_bytes())
        self.assertEqual(result["returncode"], 2)
        self.assertEqual(result["refused"], self.denied)
        self.assertNotIn("exit", result)

    def test_generic_error_is_not_stale_confirmation(self):
        self.denied["reason"] = "unknown"
        with self.assertRaisesRegex(ValueError, "late confirmation"):
            self.verify()

    def test_file_move_can_fail_with_denied_access_or_sharing_violation(self):
        for kind in ("IOException", "UnauthorizedAccessException"):
            self.denied.update(type=kind, reason="Access to the path is denied.")
            self.verify("locked")
            with self.assertRaisesRegex(ValueError, "late confirmation"):
                self.verify("stale")

    def test_locked_confirmation_is_not_a_stale_receipt(self):
        with self.assertRaisesRegex(ValueError, "wrong confirmation fault"):
            self.verify("locked")
        self.denied.update(type="IOException")
        with self.assertRaisesRegex(ValueError, "wrong confirmation fault"):
            self.verify("locked")

    def test_refusal_cannot_have_early_receipt(self):
        (self.folder / "health.json").write_text("{}", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "first-frame"):
            self.verify()

    def test_mixed_host_or_bad_exit_invalidates_refusal(self):
        self.report["returncode"] = 0
        with self.assertRaisesRegex(ValueError, "first-frame"):
            self.verify()
        self.report["returncode"] = 2
        self.report["start"]["host"]["manifestSha256"] = "unrelated"
        with self.assertRaisesRegex(ValueError, "startup"):
            self.verify()


if __name__ == "__main__":
    unittest.main()
