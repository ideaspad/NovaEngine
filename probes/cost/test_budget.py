import unittest

from budget import judge


class BudgetTests(unittest.TestCase):
    def setUp(self):
        self.rows = [dict(name=f"C41-cold-{i:02d}", ms=1499.9, navigation=100)
                     for i in range(1, 21)]

    def test_inclusive_size_and_strict_process(self):
        good = judge("C41", 1200000, self.rows)
        self.assertTrue(good["wasmPass"] and good["processPass"])
        self.rows[6].update(ms=1500, withinReference=True)
        bad = judge("C41", 1200001, self.rows)
        self.assertFalse(bad["wasmPass"])
        self.assertFalse(bad["processPass"])
        self.assertEqual(bad["processMisses"], ["C41-cold-07"])
        self.assertEqual(bad["processUnder1500"], 19)

    def test_no_dropped_duplicate_or_mixed_samples(self):
        for rows in (self.rows[:-1], self.rows[:-1] + self.rows[:1],
                     [dict(self.rows[0], name="C11-cold-01")] + self.rows[1:]):
            with self.assertRaises(ValueError):
                judge("C41", 800885, rows)

    def test_invalid_measurement(self):
        for ms in (float("nan"), float("inf"), -1, 0, True, None):
            self.rows[0]["ms"] = ms
            with self.assertRaises(ValueError):
                judge("C41", 800885, self.rows)
