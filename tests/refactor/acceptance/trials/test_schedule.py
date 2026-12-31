"""Independent invariants and mutation checks using synthetic IDs only."""
from collections import Counter
from hashlib import sha256
import json
import random
import unittest
from unittest.mock import patch

if __package__:
    from . import schedule
else:
    import schedule


IDS = [f"{i:032x}" for i in range(12)]
SEED = 20261230
LIMIT = 2_147_483_000
FIELDS = {"run_id", "case_id", "arm", "repeat", "pair", "order", "seed"}


class Text(str):
    pass


class ScheduleTests(unittest.TestCase):
    def setUp(self):
        self.rows = schedule.make_schedule(IDS, SEED)

    def test_reference_and_replay(self):
        encoded = json.dumps(self.rows, sort_keys=True, separators=(",", ":")).encode("ascii")
        self.assertEqual(sha256(encoded).hexdigest(),
                         "14e319a9ecf6f6ac9283c60699441d820ac532ea94c6f1030b0da09a7e3d0adf")
        self.assertIsNone(schedule.validate_schedule(json.loads(encoded), IDS, SEED))
        self.assertNotEqual(self.rows, schedule.make_schedule(IDS, SEED + 1))

    def test_input_order_and_independence(self):
        ids = IDS[::-1]
        state = random.getstate()
        again = schedule.make_schedule(ids, SEED)
        self.assertEqual(random.getstate(), state)
        self.assertEqual(ids, IDS[::-1])
        self.assertEqual(self.rows, again)
        self.assertIsNone(schedule.validate_schedule(self.rows, ids, SEED))
        again[0].clear()
        self.assertEqual(len(again[1]), 7)
        self.assertEqual(len(self.rows[0]), 7)
        self.assertEqual(schedule.make_schedule(IDS, SEED), self.rows)

    def test_independent_pair_accounting(self):
        for seed in (1, 2, SEED, LIMIT, *range(170, 190)):
            with self.subTest(seed=seed):
                rows = schedule.make_schedule(IDS, seed)
                self.assertEqual(len(rows), 120)
                self.assertEqual(len({r["run_id"] for r in rows}), 120)
                self.assertEqual(len({r["seed"] for r in rows}), 60)
                for r in rows:
                    self.assertEqual(set(r), FIELDS)
                    self.assertRegex(r["run_id"], r"^[0-9a-f]{32}\Z")
                    self.assertNotIn(r["run_id"], IDS)
                    for field in ("seed", "pair", "order", "repeat"):
                        self.assertIs(type(r[field]), int)
                    self.assertLessEqual(1, r["seed"])
                    self.assertLessEqual(r["seed"], LIMIT)
                starts = {key: [] for key in IDS}
                for n, (left, right) in enumerate(zip(rows[::2], rows[1::2])):
                    self.assertEqual([left["order"], right["order"]], [1, 2])
                    self.assertEqual({left["arm"], right["arm"]}, {"base", "plus"})
                    for field in ("case_id", "seed", "repeat", "pair"):
                        self.assertEqual(left[field], right[field])
                    self.assertEqual(left["repeat"], n // 12 + 1)
                    self.assertEqual(left["pair"], n + 1)
                    starts[left["case_id"]].append(left["arm"])
                    if n:
                        self.assertNotEqual(left["case_id"], rows[n * 2 - 2]["case_id"])
                        self.assertNotEqual(left["arm"], rows[n * 2 - 2]["arm"])
                for offset in range(0, 120, 24):
                    firsts = rows[offset:offset + 24:2]
                    self.assertCountEqual([r["case_id"] for r in firsts], IDS)
                    self.assertEqual(Counter(r["arm"] for r in firsts), {"base": 6, "plus": 6})
                self.assertEqual(Counter(r["arm"] for r in rows[::2]), {"base": 30, "plus": 30})
                for arms in starts.values():
                    self.assertEqual(len(arms), 5)
                    self.assertTrue(all(a != b for a, b in zip(arms, arms[1:])))

    def test_seed_and_id_collisions_are_redrawn(self):
        # Force a duplicate draw without searching the input space for a collision.
        def digest(data):
            if data.endswith(b":seed:2:0"):
                data = data.replace(b":seed:2:0", b":seed:1:0")
            if data.endswith(b":run:1:2:0"):
                data = data.replace(b":run:1:2:0", b":run:1:1:0")
            return sha256(data)

        with patch.object(schedule, "sha256", digest):
            rows = schedule.make_schedule(IDS, SEED)
            self.assertNotEqual(rows[1]["run_id"], self.rows[1]["run_id"])
            self.assertNotEqual(rows[2]["seed"], self.rows[2]["seed"])
            self.assertEqual(len({r["run_id"] for r in rows}), 120)
            self.assertEqual(len({r["seed"] for r in rows}), 60)
            schedule.validate_schedule(rows, IDS, SEED)

    def test_bad_seed(self):
        for seed in (None, True, False, 0, -1, LIMIT + 1, str(SEED), float(SEED)):
            with self.subTest(seed=seed):
                with self.assertRaises(ValueError):
                    schedule.make_schedule(IDS, seed)
                with self.assertRaises(ValueError):
                    schedule.validate_schedule(self.rows, IDS, seed)

    def test_bad_roster(self):
        invalid = (None, 0, [], {}, True, "", "f" * 31, "f" * 33, "A" * 32, "g" * 32, "０" * 32,
                   "f" * 32 + "\n", IDS[0].encode(), Text(IDS[0]), IDS[1])
        for ids in [(), tuple(IDS), IDS[:-1], IDS + ["a" * 32], *([bad] + IDS[1:] for bad in invalid)]:
            with self.subTest(ids=ids):
                with self.assertRaises(ValueError):
                    schedule.make_schedule(ids, SEED)
                with self.assertRaises(ValueError):
                    schedule.validate_schedule(self.rows, ids, SEED)

    def reject(self, rows):
        with self.assertRaises(ValueError):
            schedule.validate_schedule(rows, IDS, SEED)

    def test_reject_changed_seed_or_roster(self):
        self.reject(schedule.make_schedule(IDS, SEED + 1))
        self.reject(schedule.make_schedule(["b" * 32] + IDS[1:], SEED))

    def test_reject_omitted_duplicated_and_reordered_runs(self):
        rows = self.rows
        for altered in (None, tuple(rows), rows[:-1], rows + rows[-1:], [rows[0]] + rows[:-1],
                        [rows[1], rows[0]] + rows[2:], rows[2:4] + rows[:2] + rows[4:],
                        rows[24:] + rows[:24], rows[::-1]):
            self.reject(altered)
        # Even changing both seeds together or just swapping unique IDs must fail.
        self.reject([dict(r, seed=rows[2]["seed"]) for r in rows[:2]] + rows[2:])
        self.reject([dict(rows[i], run_id=rows[1 - i]["run_id"]) for i in range(2)] + rows[2:])

    def test_reject_row_shape_and_type_confusion(self):
        first = self.rows[0]
        for invalid in (None, list(first.items()), dict(first, extra=True), {Text(k): v for k, v in first.items()}):
            self.reject([invalid] + self.rows[1:])
        for field, value in first.items():
            with self.subTest(field=field):
                self.reject([{k: v for k, v in first.items() if k != field}] + self.rows[1:])
                confused = [None, [], {}]
                if type(value) is int:
                    confused.extend((True, False, float(value), str(value), 0, -1, value + 1))
                else:
                    confused.extend((Text(value), value.encode(), "A" * len(value), "bad"))
                for replacement in confused:
                    self.reject([dict(first, **{field: replacement})] + self.rows[1:])


if __name__ == "__main__":
    unittest.main()
