"""Fault checks for the CPU badge test itself. No SDK, game or window needed."""
from importlib.util import module_from_spec, spec_from_file_location
import json
from pathlib import Path
import tempfile
import unittest

spec = spec_from_file_location("badge_latency_check", Path(__file__).with_name("check.py"))
check = module_from_spec(spec)
spec.loader.exec_module(check)


class ReceiptChecks(unittest.TestCase):
    def setUp(self):
        self.save = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.pending = dict(requestId="a" * 32, won=True, crystals=7, minimum=8, state="pending")
        self.ticket = dict(self.pending, state="rejected")
        self.write("ledger", dict(balance=0, requests=[self.ticket]))
        self.write("credential", self.pending)
        self.write("progress", check.EMPTY)

    def write(self, key, value):
        folder = self.save / "badge" / ("ledger" if key == "ledger" else "client")
        folder.mkdir(parents=True, exist_ok=True)
        path = folder / (key + ".json")
        path.write_bytes(check.encode(key, value))
        return path

    def test_original_threshold(self):
        self.assertEqual(check.validate(self.save, 8, 7, 3), self.ticket["requestId"])
        with self.assertRaises(ValueError):
            check.validate(self.save, 6, 7, 3)

    def test_bad_order(self):
        self.write("credential", self.ticket)
        for step in range(6):
            with self.subTest(step=step), self.assertRaises(ValueError):
                check.validate(self.save, 8, 7, step)

    def test_credit_on_denial(self):
        self.write("ledger", dict(balance=1, requests=[self.ticket]))
        with self.assertRaises(ValueError):
            check.validate(self.save, 8, 7, 3)

    def test_mixing_players(self):
        self.write("credential", dict(self.pending, requestId="b" * 32))
        with self.assertRaises(ValueError):
            check.validate(self.save, 8, 7, 3)

    def test_corrupt_checksum(self):
        path = self.write("progress", self.ticket)
        check.validate(self.save, 8, 7, 4)
        path.write_bytes(check.dump(dict(json.loads(path.read_bytes()), checksum="0" * 64)))
        with self.assertRaises(ValueError):
            check.validate(self.save, 8, 7, 4)

    def test_ambiguous_hook(self):
        with self.assertRaises(ValueError):
            check.instrument(b"stream.Flush(flushToDisk: true);" * 2, False)


if __name__ == "__main__":
    unittest.main()
