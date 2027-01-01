"""CPU-only checks. All slots, permits and rewards here are synthetic."""
from __future__ import annotations

from copy import deepcopy
import json
from pathlib import Path
import sys
import unittest
from uuid import UUID

sys.path.insert(0, str(Path(__file__).resolve().parent))
from history import History, MANIFEST, MODULE, SIGNATURE, ZERO, tickets, verify_reward

PACKAGES = {k: {MANIFEST: k.lower() * 64, MODULE: "module-" + k, SIGNATURE: "signature-" + k} for k in "ABCD"}
B, C, D, ATTEMPT = [UUID(int=i) for i in range(1, 5)]


def slot(version, uid):
    return dict(Id=str(uid), Manifest=PACKAGES[version][MANIFEST])


def evidence(later=True):
    base = 5 if later else 3
    prior = slot("B", B) if later else None
    fault = "C" if later else "B"
    slots = {B.hex: PACKAGES["B"]}
    if later:
        slots[C.hex] = PACKAGES["C"]
    ready = slot("D", D)
    history = []

    def step(name, num, current=None, previous=None, pending=None, attempt=None, denied="", lost=""):
        files = deepcopy(slots)
        for version in lost:
            del files[{"B": B, "D": D}[version].hex][MODULE]
        permit = ZERO if not num else (D if name == "stage" else ATTEMPT).bytes_le.hex()
        journal = dict(Generation=base + num, Current=current, Previous=previous, Ready=pending,
                       Attempt=attempt, Quarantined=[PACKAGES[v][MANIFEST] for v in fault + denied])
        history.append((dict(journal=json.dumps(journal), slots=files, health={}, permit=permit,
                             pending={"quarantine-first.next": "failed bytes"}), name))

    step("prior", 0, prior)
    slots[D.hex] = PACKAGES["D"]
    step("stage", 1, prior, pending=ready)
    step("attempt", 2, prior, pending=ready, attempt=str(ATTEMPT))
    for label in ("confirmed", "cold", "restage"):
        step(label, 3, ready, prior)
    if later:
        step("lose-d", 3, ready, prior, lost="D")
        step("back-b", 4, prior, denied="D", lost="D")
        step("lose-b", 4, prior, denied="D", lost="DB")
        step("back-a", 5, denied="DB", lost="DB")
        step("restored", 5, denied="DB")
        step("isolated", 5, denied="DB")
    return history


class CorrectionTests(unittest.TestCase):
    @staticmethod
    def audit(rows, later=True):
        history = History(rows[0][0], PACKAGES, later)
        for row, name in rows:
            history.check(row, name)

    def test_unconfirmed_b_and_failed_c(self):
        for later in (False, True):
            self.audit(evidence(later), later)

    def test_previous_is_required(self):
        for index, key, bad in ((3, "Previous", None), (4, "Quarantined", []), (5, "Generation", 9),
                                (7, "Current", None), (9, "Previous", slot("D", D)),
                                (10, "Quarantined", []), (11, "Current", slot("D", D))):
            with self.subTest(index=index, key=key), self.assertRaises(ValueError):
                rows = evidence()
                row, _ = rows[index]
                row["journal"] = json.dumps(dict(json.loads(row["journal"]), **{key: bad}))
                self.audit(rows)

    def test_lost_slot_or_mutated_residue(self):
        for field, value in (("pending", {}), ("permit", ZERO), ("slots", {})):
            with self.subTest(field=field), self.assertRaises(ValueError):
                rows = evidence()
                rows[3][0][field] = value
                self.audit(rows)

    def test_reject_stale_permit(self):
        rows = evidence()
        rows[2][0]["permit"] = D.bytes_le.hex()
        with self.assertRaises(ValueError):
            self.audit(rows)

    def test_cannot_reuse_a_previous_attempt_or_its_grant(self):
        rows = evidence()
        for uid in (D, ATTEMPT):
            history = History(rows[0][0], PACKAGES, True, [str(uid)])
            with self.subTest(uid=uid), self.assertRaises(ValueError):
                for row, name in rows:
                    history.check(row, name)

    def test_cold_restart_may_not_rewrite_the_journal(self):
        rows = evidence()
        rows[4][0]["journal"] += " "
        with self.assertRaises(ValueError):
            self.audit(rows)

    def test_missing_checkpoint(self):
        rows = evidence()
        del rows[4]
        with self.assertRaises(ValueError):
            self.audit(rows)

    def test_claim_once_even_after_old_rejections(self):
        old = [dict(crystals=6, minimum=8, state="rejected")]
        new = old + [dict(crystals=8, minimum=8, state="claimed")]
        result = dict(screen="Won", gems=8, opening=old, balance=1, outcome="claimed", requests=new)
        self.assertEqual(verify_reward(result, old), new)
        paid = dict(result, opening=new, outcome="owned")
        self.assertEqual(verify_reward(paid, new), new)
        for row in (dict(result, requests=new[1:]), dict(result, opening=[]), dict(result, balance=0),
                    dict(result, outcome="owned"), dict(result, gems=6)):
            with self.assertRaises(ValueError):
                verify_reward(row, old)
        with self.assertRaises(ValueError):
            verify_reward(dict(paid, requests=new + new[-1:]), new)

    def test_report_sorting_does_not_change_the_account_checksum_input(self):
        rows = [dict(requestId="e" * 32, won=True, crystals=6, minimum=8, state="rejected")]
        parsed = json.loads(json.dumps(rows, sort_keys=True))
        self.assertEqual(json.dumps(tickets(parsed)), json.dumps(rows))
        with self.assertRaises(ValueError):
            tickets([dict(rows[0], other="x")])


if __name__ == "__main__":
    unittest.main()
