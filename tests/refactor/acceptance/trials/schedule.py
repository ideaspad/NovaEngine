"""RFFLOW-03 paired trials. Only anonymous IDs and the study seed enter the draw."""
from hashlib import sha256
import re


_ID = re.compile("[0-9a-f]{32}")
_LIMIT = 2_147_483_000


def make_schedule(case_ids: list[str], seed: int) -> list[dict]:
    """Return five rounds in execution order, independent of input enumeration order."""
    if type(seed) is not int or not 1 <= seed <= _LIMIT:
        raise ValueError("invalid study seed")
    if (type(case_ids) is not list or len(case_ids) != 12
            or any(type(key) is not str or not _ID.fullmatch(key) for key in case_ids)
            or len(set(case_ids)) != 12):
        raise ValueError("expected 12 distinct lowercase 32-digit hexadecimal case IDs")

    # A versioned, fixed-width roster makes the same experiment reproducible
    # across Python releases and independent of the process-wide PRNG.
    roster = sorted(case_ids)
    namespace = sha256(f"RFFLOW-03/v1:{seed}:{''.join(roster)}".encode("ascii")).hexdigest()

    def draw(label):
        return sha256(f"{namespace}:{label}".encode("ascii")).hexdigest()

    def unique(label, used, convert):
        retry = 0
        while True:
            value = convert(draw(f"{label}:{retry}"))
            if value not in used:
                used.add(value)
                return value
            retry += 1

    # Keep the two cohorts stable, reshuffle each independently every round,
    # and swap their starting arms. Each adjacent pair has opposite arms.
    ranked = sorted(roster, key=lambda key: draw("cohort:" + key))
    groups = [ranked[:6], ranked[6:]]
    seeds, run_ids = set(), set(roster)
    rows = []
    for repeat in range(1, 6):
        base, plus = [sorted(group, key=lambda key: draw(f"round:{repeat}:{key}")) for group in groups]
        if rows and base[0] == rows[-1]["case_id"]:
            base[0], base[1] = base[1], base[0]
        for left, right in zip(base, plus):
            for case_id, arms in ((left, ("base", "plus")), (right, ("plus", "base"))):
                pair = len(rows) // 2 + 1
                pair_seed = unique(f"seed:{pair}", seeds, lambda h: int(h, 16) % _LIMIT + 1)
                for order, arm in enumerate(arms, 1):
                    run_id = unique(f"run:{pair}:{order}", run_ids, lambda h: h[:32])
                    rows.append(dict(run_id=run_id, case_id=case_id, arm=arm, repeat=repeat,
                                     pair=pair, order=order, seed=pair_seed))
        groups.reverse()
    return rows


def validate_schedule(rows: list[dict], case_ids: list[str], seed: int) -> None:
    """Reject missing, reordered or altered trials without echoing the input."""
    expected = make_schedule(case_ids, seed)
    if type(rows) is not list or len(rows) != len(expected):
        raise ValueError("expected 120 trials in execution order")
    for index, (row, trial) in enumerate(zip(rows, expected), 1):
        if (type(row) is not dict or any(type(key) is not str for key in row)
                or row.keys() != trial.keys()):
            raise ValueError(f"trial {index} has invalid fields")
        for field, value in trial.items():
            # Dict equality alone accepts True and 1.0 in place of 1.
            if type(row[field]) is not type(value) or row[field] != value:
                raise ValueError(f"trial {index} differs in {field}")
