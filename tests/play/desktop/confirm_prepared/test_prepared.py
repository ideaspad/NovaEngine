"""Off-screen contract tests and optional tamper checks on a pinned CPU run."""
from contextlib import contextmanager
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE.parent), str(HERE)]
try:
    from confirm_prepared import run
    import prepared_proof as proof
finally:
    del sys.path[:2]

FIRST = "confirm-" + "a" * 32 + ".next"
SECOND = "confirm-" + "b" * 32 + ".next"


def events(name, *labels):
    return [dict(point=label, file=name) for label in labels]


class Contracts(unittest.TestCase):
    def test_normal_reuse_and_mutations(self):
        steps = events(FIRST, "prepare", "prepared", "before", "after")
        self.assertEqual(proof.sequence("reuse", steps), FIRST)
        for wrong in ([], steps[1:], steps[:-1], steps[::-1], steps + steps[-1:],
                      steps[:2] + events(SECOND, "before", "after"),
                      [dict(item, file="../" + FIRST) for item in steps]):
            with self.assertRaises(ValueError):
                proof.sequence("reuse", wrong)

    def test_retry_requires_a_new_file_and_flush(self):
        initial = events(FIRST, "prepare", "prepared")
        fallback = events(SECOND, "write", "flushed", "before", "after")
        for case in proof.FALLBACK:
            start = initial
            if case in proof.FAILED:
                start = events(FIRST, "occupied" if case == "occupied" else "prepare")
            self.assertEqual(proof.sequence(case, start + fallback), FIRST)
            for invalid in (start, start + fallback[2:], start + [dict(e, file=FIRST) for e in fallback]):
                with self.assertRaises(ValueError):
                    proof.sequence(case, invalid)

    def test_quarantine_and_confirmation_both_advance_generation(self):
        slot = dict(Id="slot", Manifest="B")
        attempts, committed, rejected = map(json.loads, proof.records(slot, "ticket"))
        self.assertEqual((attempts["Generation"], attempts["Ready"], attempts["Attempt"]), (2, slot, "ticket"))
        for row in (committed, rejected):
            self.assertEqual(row["Generation"], 3)
            self.assertIsNone(row["Ready"])
            self.assertIsNone(row["Attempt"])
        self.assertEqual(committed["Current"], slot)
        self.assertIsNone(rejected["Current"])
        self.assertEqual(rejected["Quarantined"], ["B"])

    def test_instrumentation_is_unambiguous_and_retains_real_operations(self):
        for name in run.capture.SOURCES:
            raw = run.read(run.BOOT / name)
            store = name == "BusinessStore.cs"
            source = run.instrument(raw, store)
            ops = [b'Probe.Flush(path, "prepare");', b"file.Flush(flushToDisk: true);",
                   b'Probe.Flush(path, "prepared");', b'Probe.Move(step, temp, "before");',
                   b"File.Move(temp, Journal, overwrite: true);", b'Probe.Move(step, temp, "after");'] if store else [
                       b'Probe.Flush(path, "write");', b"file.Flush(flushToDisk: true);",
                       b'Probe.Flush(path, "flushed");']
            self.assertEqual(ops, sorted(ops, key=source.index))
            for bad in (raw + raw, raw.replace(b"file.Flush(flushToDisk: true);", b"")):
                with self.assertRaises(ValueError):
                    run.instrument(bad, store)

    def test_unconfirmed_draft_never_counts_as_activation(self):
        self.assertEqual(set(proof.CUTS), {"confirm-before", "confirm-after"})
        self.assertEqual(set(proof.CASES) - set(proof.COMMITTED),
                         {"discard", "stale", "revoked", "changed", "error-before", "confirm-before"})
        for denied in (*proof.REJECTED, "discard"):
            steps = events(FIRST, "prepare", "prepared")
            self.assertEqual(proof.sequence(denied, steps), FIRST)
            with self.assertRaises(ValueError):
                proof.sequence(denied, steps + events(FIRST, "before"))


if "NOVA_CONFIRM_PREPARED_RESULT" in os.environ:
    class Captured(unittest.TestCase):
        @classmethod
        def setUpClass(cls):
            cls.root = Path(os.environ["NOVA_CONFIRM_PREPARED_RESULT"])
            raw = run.read(cls.root / "result.json", os.environ["NOVA_CONFIRM_PREPARED_PIN"])
            cls.records = run.archive.parse(raw)["records"]

        @contextmanager
        def copy(self, case):
            label = "Starfall-pack"
            with tempfile.TemporaryDirectory() as tmp:
                folder = Path(tmp) / "case"
                data = self.records[label]
                shutil.copytree(self.root / label / case, folder)
                self.assertEqual(proof.review(folder, case, data["inputs"]), data["cases"][case])
                yield folder
                with self.assertRaises(ValueError):
                    proof.review(folder, case, data["inputs"])

        def test_originals(self):
            self.assertEqual(len(self.records), 4)
            for label, data in self.records.items():
                for case in proof.CASES:
                    self.assertEqual(proof.review(self.root / label / case, case, data["inputs"]),
                                     data["cases"][case])

        def test_reject_premature_publication_and_copied_permit(self):
            with self.copy("reuse") as root:
                shutil.copyfile(root / "first/selection.json", root / "prepared/selection.json")
            with self.copy("revoked") as root:
                shutil.copyfile(root / "attempted/writer.lock", root / "pending/writer.lock")

        def test_reject_overwriting_someone_elses_draft_and_misreported_errors(self):
            with self.copy("occupied") as root:
                next((root / "first").glob("*.next")).write_bytes(b"")
            with self.copy("error-after") as root:
                file = root / "error-after.json"
                info = json.loads(file.read_bytes())
                info["error"] = None
                file.write_text(json.dumps(info))

        def test_reject_false_barrier_and_changed_cold_choice(self):
            with self.copy("confirm-before") as root:
                next((root / "paused").glob("*.next")).write_bytes(b"{}")
            with self.copy("confirm-after") as root:
                file = root / "second.json"
                info = json.loads(file.read_bytes())
                info["pin"] = "0" * 64
                file.write_text(json.dumps(info))


if __name__ == "__main__":
    unittest.main()
