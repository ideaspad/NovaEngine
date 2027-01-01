"""CPU checks of the Starfall pack witnesses. The optional archived A input is read only."""
from copy import deepcopy
import os
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
from time import monotonic
import unittest
from uuid import uuid4

sys.path.insert(0, str(Path(__file__).resolve().parent))
import accounts as book
import battle
import run
import rollback


def documents(rows):
    return {key: book.expected(key, rows) for key in book.BOOKS}


OLD = book.ticket("1" * 32, 6, 6)
DENIED = book.ticket("2" * 32, 6, 8)
PAID = book.ticket("3" * 32, 8, 8)


class Witness(unittest.TestCase):
    def test_distinct_fresh_accounts_and_persistent_histories(self):
        fresh = [c for c in run.CASES if len(c.name) == 2]
        self.assertEqual(len({c.account for c in fresh}), 8)
        self.assertEqual({(c.version, c.gems) for c in fresh},
                         {(v, g) for v in "AB" for g in range(5, 9)})
        for name, history in (("legacy", ["a6", "b8-from-a6"]),
                              ("retry", ["b6", "b8-from-b6", "b8-reopen", "a6-rollback"])):
            self.assertEqual([c.name for c in run.CASES if c.account == name], history)

    def test_rejection_then_settlement_and_different_minimum(self):
        first = book.check_documents(documents([DENIED]), [], 6, 8, submitted=True)
        paid = book.check_documents(documents([DENIED, PAID]), first, 8, 8, submitted=True)
        self.assertEqual(paid, [DENIED, PAID])
        self.assertEqual(book.check_documents(documents([OLD]), [OLD], 8, 8, submitted=False), [OLD])
        with self.assertRaises(ValueError):
            book.check_documents(documents([OLD]), [], 6, 8, submitted=True)
        with self.assertRaises(ValueError):
            book.check_documents(documents([PAID]), [OLD], 8, 8, submitted=False)

    def test_recycled_request_or_omitted_refusal(self):
        for rows in ([DENIED, dict(PAID, requestId=DENIED["requestId"])], [PAID], [OLD, PAID]):
            with self.subTest(rows=rows), self.assertRaises(ValueError):
                book.check_documents(documents(rows), [DENIED], 8, 8, submitted=True)

    def test_ledger_progress_and_credential_must_agree(self):
        for field in book.BOOKS:
            for data in (documents([])[field], documents([DENIED])[field] + b" "):
                with self.subTest(field=field), self.assertRaises(ValueError):
                    raw = documents([DENIED])
                    raw[field] = data
                    book.check_documents(raw, [], 6, 8, submitted=True)

    def test_receipt_windows_and_unexpected_automatic_reward(self):
        with TemporaryDirectory() as t:
            folder = Path(t).resolve()
            frames = {"hangar": {"time": 10}, "won": {"time": 30}, "owned": {"time": 40}, "retry": {"time": 50}}
            taps = {"launch": {"down": 20}, "claim": {"down": 35}, "play-again": {"down": 45}}
            evidence = {}
            for i, name in enumerate(book.TIMES):
                raw = documents([DENIED] if i >= 2 else [])
                for field, data in raw.items():
                    (folder / f"{name}-{field}.json").write_bytes(data)
                start = [11, 31, 41, 51][i]
                evidence[name] = dict(start=start, end=start+1, pins={k: book.sha(v) for k, v in raw.items()})

            def audit(rows):
                return book.audit(folder, rows, frames, taps, 55, [], 6, "B")

            self.assertEqual(audit(evidence), [DENIED])
            wrong = deepcopy(evidence)
            wrong["before"]["end"] = 36
            with self.assertRaises(ValueError):
                audit(wrong)
            for kind, raw in documents([DENIED]).items():
                (folder / f"before-{kind}.json").write_bytes(raw)
                evidence["before"]["pins"][kind] = book.sha(raw)
            with self.assertRaises(ValueError):
                audit(evidence)

    def test_denial_requires_visible_change_no_earned_feedback(self):
        samples = [("a", .05, "PRESSED", b"abc"), ("b", .15, "DENIED", b"abc")]
        self.assertEqual(battle.refusal(b"abc", samples)["deniedAfterSeconds"], .15)
        for wrong in (samples[:-1], samples + [("x", .2, "CLAIM", b"abc")],
                      [("x", .1, "DENIED", b"abd")], [("x", .1, "OWNED", b"abc")],
                      [("x", .9, "DENIED", b"abc")]):
            with self.subTest(wrong=wrong), self.assertRaises(ValueError):
                battle.refusal(b"abc", wrong)

    def test_button_does_not_replace_account_check(self):
        prior = [DENIED]
        proof = dict(before=prior, version="B", after=[DENIED, PAID],
                     outcome=dict(gems=8, won=True, before="CLAIM", after="OWNED"))
        case = next(c for c in run.CASES if c.name == "b8-from-b6")
        run.check_transition(case, proof, prior)
        with self.assertRaises(ValueError):
            run.check_transition(case, dict(proof, after=[DENIED]), prior)
        proof["outcome"]["after"] = "DENIED"
        with self.assertRaises(ValueError):
            run.check_transition(case, proof, prior)

    def test_stage_between_first_frame_and_launch(self):
        receipt = dict(beginNs=20_000_000_000, endNs=21_000_000_000)
        proof = dict(start=1., hangarTime=10., suspendTime=22., restoreTime=23., launchTime=30.)
        run.check_stage(run.CASES[0], receipt, proof)
        for patch in (dict(hangarTime=21.), dict(suspendTime=20.), dict(launchTime=19.)):
            with self.assertRaises(ValueError):
                run.check_stage(run.CASES[0], receipt, dict(proof, **patch))
        with self.assertRaises(ValueError):
            run.check_stage(run.CASES[1], receipt, proof)


class Rollback(unittest.TestCase):
    def test_fail_closed_on_wrong_quarantine_receipt_or_slot(self):
        with TemporaryDirectory() as t:
            path = Path(t)
            id_ = uuid4()
            before = dict(journal=dict(Current=dict(Id=str(id_))))
            inputs = dict(baselinePin="0"*64, B=dict(modulePin="1"*64, manifestPin="2"*64))
            health = dict(version="A", baselineSha256=inputs["baselinePin"], generation=4,
                          attempt=None, recovery="confirmed_changed")
            proof = dict(start=20, end=30)
            documents = {
                "quarantine.json": dict(Generation=4, Current=None, Ready=None, Attempt=None, Previous=None,
                                        Quarantined=["2"*64]),
                "health.json": health,
                "hold.json": dict(start=15, end=35, error=32, slot=id_.hex, modulePin="1"*64),
            }
            for name, doc in documents.items():
                run.write(path / name, doc)
            self.assertEqual(rollback.verify(battle.read, path, path, inputs, before, proof), health)
            for name, change in (("hold.json", dict(error=5)), ("hold.json", dict(slot=uuid4().hex)),
                                 ("hold.json", dict(start=21)), ("health.json", dict(recovery=None)),
                                 ("quarantine.json", dict(Quarantined=[]))):
                with self.subTest(name=name, change=change):
                    file = path / name
                    file.write_text(json.dumps(dict(documents[name], **change)), encoding="utf8")
                    with self.assertRaises(ValueError):
                        rollback.verify(battle.read, path, path, inputs, before, proof)
                    file.write_text(json.dumps(documents[name]), encoding="utf8")

    @unittest.skipUnless(os.name == "nt", "Windows sharing test")
    def test_read_only_lock_is_released_after_interruption(self):
        with TemporaryDirectory() as t:
            file = Path(t) / "module"
            file.write_bytes(b"private test input")
            start = monotonic()
            with self.assertRaises(InterruptedError):
                with rollback.hold(file) as error:
                    self.assertEqual(error, 32)
                    with self.assertRaises(PermissionError):
                        file.read_bytes()
                    raise InterruptedError
            self.assertGreaterEqual(monotonic(), start)
            self.assertEqual(file.read_bytes(), b"private test input")


if os.environ.get("NOVA_STARFALL_PACK_A"):
    class OriginalPlayer(unittest.TestCase):
        def test_original_pack_topology_and_pixel_replay(self):
            folder = Path(os.environ["NOVA_STARFALL_PACK_A"]).resolve(strict=True)
            self.assertEqual(battle.pin(folder / "report.json"),
                             "c0c5c9aa245ffa65f7f82ec64f76ec5ac4a6cb680650b9a99401900723c2c233")
            report = battle.read(folder / "report.json")
            courses = battle.load_cards()
            for key in "5678":
                with self.subTest(key=key):
                    work = folder / key
                    envelope = battle.verify_capture(work)
                    self.assertEqual(envelope["pin"], report["cases"][key]["captureSha256"])
                    frames, taps = battle.timeline(battle.read(work / "capture.json"), courses[key][0], False)
                    result = battle.inspect_images(work, frames, taps, courses[key][1], "A", [])
                    self.assertEqual(result["outcome"]["after"], None if key == "5" else "OWNED")
                    save = work / "local/Nova/starfall/pack/badge"
                    raw = {kind: (save / sub / (kind + ".json")).read_bytes() for kind, sub in book.BOOKS.items()}
                    self.assertEqual(book.sha(raw["ledger"]), report["cases"][key]["ledger"]["after"]["sha256"])
                    book.check_documents(raw, [], int(key), 6, submitted=key != "5")


if __name__ == "__main__":
    unittest.main()
