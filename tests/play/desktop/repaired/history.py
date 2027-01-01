"""Read-only validation of correction D over an already isolated B or C selection."""
from __future__ import annotations

from base64 import b64decode
from hashlib import sha256
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "recovery"))
from recovery_proof import MANIFEST, MODULE, SIGNATURE, ZERO, identifier, inventory, require, signature


def correction(package, original, files, pin, trust):
    table = inventory(package)
    require(set(table) == {MANIFEST, MODULE, SIGNATURE} and table[MANIFEST] == pin, "untrusted D")
    require(table[MODULE] not in {files[v][MODULE] for v in "ABC"}, "D must use its own signed assembly")
    raw = (package / MANIFEST).read_bytes()
    signature.verify_signature(sha256(b64decode(trust, validate=True)).hexdigest(), trust, raw,
                               (package / SIGNATURE).read_bytes())
    require(json.loads(raw) == dict(original, version="D", moduleSha256=table[MODULE]),
            "D replaced another part of A")
    return table


class History:
    """Independently predict all permitted changes from the last quarantined journal."""

    def __init__(self, original, files, later, earlier_attempts=()):
        self.files, self.original = files, original
        old = json.loads(original["journal"])
        self.base = 5 if later else 3
        self.prior = old["Current"] if later else None
        self.refused = "C" if later else "B"
        self.bad = files[self.refused][MANIFEST]
        require(old == dict(Generation=self.base, Current=self.prior, Previous=None, Ready=None, Attempt=None,
                            Quarantined=[self.bad]) and original["permit"] == ZERO, "wrong predecessor")
        if later:
            require(self.prior is not None and self.prior["Manifest"] == files["B"][MANIFEST]
                    and original["slots"][identifier(self.prior["Id"]).hex] == files["B"], "confirmed B is missing")
        expected = [files["B"], files["C"]] if later else [files["B"]]
        require(len(original["slots"]) == len(expected)
                and all(item in original["slots"].values() for item in expected), "earlier slots changed")
        self.ready = self.slot = self.attempt = None
        self.earlier_attempts = {identifier(value) for value in earlier_attempts}
        self.last = original["journal"]
        self.index = -1

    def check(self, row, name):
        order = ("prior", "stage", "attempt", "confirmed", "cold", "restage", "lose-d", "back-b",
                 "lose-b", "back-a", "restored", "isolated")
        i = self.index + 1
        require(i < len(order) and name == order[i], "missing or reordered checkpoint")
        require(row["pending"] == self.original["pending"], "previous fault evidence was rewritten")
        slots = dict(self.original["slots"])
        state = json.loads(row["journal"])
        if name == "prior":
            require(all(row[k] == self.original[k] for k in ("journal", "permit", "health", "slots")),
                    "profile is not the original quarantined profile")
            self.index = i
            return
        if name == "stage":
            self.ready = state["Ready"]
            self.slot = identifier(self.ready["Id"])
            require(self.slot.hex not in slots and self.slot not in self.earlier_attempts
                    and self.ready == dict(Id=str(self.slot), Manifest=self.files["D"][MANIFEST]),
                    "reused or incorrect D slot")
        if name == "attempt":
            self.attempt = identifier(state["Attempt"])
            require(self.attempt.hex not in slots and self.attempt != self.slot
                    and self.attempt not in self.earlier_attempts, "invalid attempt binding")
        if name in ("cold", "restage", "lose-d", "lose-b", "restored", "isolated"):
            require(row["journal"] == self.last, "journal changed without a commit")
        slots[self.slot.hex] = dict(self.files["D"])
        if 6 <= i <= 9:
            require(self.prior is not None, "no B for an additional fallback")
            del slots[self.slot.hex][MODULE]
            if i >= 8:
                uid = identifier(self.prior["Id"]).hex
                slots[uid] = dict(slots[uid])
                del slots[uid][MODULE]
        require(row["slots"] == slots, "missing or mixed D or changed prior files")
        generation = self.base + min(i, 3) + int(i >= 7) + int(i >= 9)
        current = self.prior if i < 3 or 7 <= i < 9 else (self.ready if i < 7 else None)
        previous = self.prior if 3 <= i < 7 else None
        quarantined = [self.bad]
        if i >= 7:
            quarantined.append(self.files["D"][MANIFEST])
        if i >= 9:
            quarantined.append(self.files["B"][MANIFEST])
        expected = dict(Generation=generation, Current=current, Previous=previous, Ready=self.ready if i < 3 else None,
                        Attempt=str(self.attempt) if i == 2 else None, Quarantined=quarantined)
        require(type(state["Generation"]) is int and state == expected, "wrong correction selection or quarantine")
        require(row["permit"] == (self.slot if i == 1 else self.attempt).bytes_le.hex(), "unexpected D grant")
        self.last = row["journal"]
        self.index = i


def tickets(rows):
    # The report sorts keys, the game's checksums cover the original record order.
    fields = ("requestId", "won", "crystals", "minimum", "state")
    require(all(set(row) == set(fields) for row in rows), "unexpected predecessor ticket fields")
    return [{key: row[key] for key in fields} for row in rows]


def verify_reward(result, prior):
    """A recovered application still owes exactly one badge per player/activity."""
    require(result["screen"] == "Won" and result["gems"] == 8 and result["opening"] == prior
            and result["balance"] == 1, "not the same player or eight-gem win")
    actual = result["requests"]
    if prior and prior[-1]["state"] == "claimed":
        require(actual == prior and result["outcome"] == "owned", "already owned, no new request allowed")
    else:
        require(len(actual) == len(prior) + 1 and actual[:-1] == prior and actual[-1]["crystals"] == 8
                and actual[-1]["minimum"] == 8 and actual[-1]["state"] == result["outcome"] == "claimed",
                "corrected eight-gem claim failed")
    return actual
