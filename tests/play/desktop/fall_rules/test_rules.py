"""Negative controls for the independent receipt and draw checks. No game runtime needed."""
import copy
import unittest

from check import CLAIM, DENIED, EMPTY, FRAMES, check_frame, encode, verify_records


REFUSAL = dict(requestId="a" * 32, won=True, crystals=6, minimum=8, state="rejected")
GRANT = dict(requestId="b" * 32, won=True, crystals=8, minimum=8, state="claimed")


class RuleChecks(unittest.TestCase):
    def test_complete_history_and_one_credit_only(self):
        tickets = [REFUSAL, GRANT]
        records = dict(ledger=encode("ledger", dict(balance=1, requests=tickets)),
                       progress=encode("progress", GRANT), credential=encode("credential", GRANT))
        verify_records(records, tickets, False)
        for requests in ([GRANT], [*tickets, GRANT], [dict(REFUSAL, minimum=6), GRANT]):
            with self.subTest(requests=requests), self.assertRaises(ValueError):
                verify_records(dict(records, ledger=encode("ledger", dict(balance=1, requests=requests))),
                               tickets, False)
        for kind in ("credential", "progress"):
            with self.subTest(kind=kind), self.assertRaises(ValueError):
                verify_records({**records, kind: encode(kind, REFUSAL)}, tickets, False)

    def test_unrecorded_progress_is_distinct_from_a_final_receipt(self):
        for ticket in (REFUSAL, GRANT):
            with self.subTest(result=ticket["state"]):
                ledger = dict(balance=int(ticket == GRANT), requests=[ticket])
                records = dict(ledger=encode("ledger", ledger), progress=encode("progress", EMPTY),
                               credential=encode("credential", dict(ticket, state="pending")))
                verify_records(records, [ticket], True)
                with self.assertRaises(ValueError):
                    verify_records(records, [ticket], False)

    def test_denied_must_still_win_and_never_report_a_credit(self):
        frame = dict(gems=6, won=True, score=950, lives=2)
        for name in FRAMES:
            frame[name] = dict(face=CLAIM if name in ("first", "pressed") else DENIED, stars=0,
                               decision=None, state=dict(credit=False, effect=dict(eventId=0)))
        frame["release"]["decision"] = dict(target="badge", action="claim", accepted=False, reason="rejected",
                                            request=REFUSAL["requestId"], measure="balance", before=0, after=0,
                                            feedback=False)
        for profile in ("preview", "pack"):
            check_frame(profile, frame, 6, False, False, REFUSAL, 1)
            for error in ("lost", "invisible", "particles"):
                bad = copy.deepcopy(frame)
                if error == "lost":
                    bad["won"] = False
                elif error == "invisible":
                    bad["release"]["face"] = 0
                else:
                    bad["repeatUp"]["stars"] = 12
                with self.subTest(profile=profile, error=error), self.assertRaises(ValueError):
                    check_frame(profile, bad, 6, False, False, REFUSAL, 1)
        frame["release"]["decision"]["accepted"] = True
        with self.assertRaises(ValueError):
            check_frame("preview", frame, 6, False, False, REFUSAL, 1)
