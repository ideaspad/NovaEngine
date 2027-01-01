"""No desktop, application process or signing identity is used by these tests."""
from argparse import Namespace
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import pair
import receipt


class Pair(unittest.TestCase):
    def setUp(self):
        self.folder = Path(self.enterContext(TemporaryDirectory()))
        self.template = pair.bundle.tool_bytes(pair.HERE.parent / "receipt/receipt.py")

    def test_only_batch_and_diagnostics_change(self):
        target = "3" * 64
        updated = pair.bind_recipient(self.template, target)
        old = self.template.splitlines()
        new = updated.splitlines()
        self.assertEqual(len(old), len(new))
        different = [(x, y) for x, y in zip(old, new) if x != y]
        self.assertEqual(len(different), 3)
        self.assertEqual(different[1][1], f'PIN = "{target}"'.encode())
        self.assertEqual(self.template, pair.bundle.tool_bytes(pair.HERE.parent / "receipt/receipt.py"))
        self.assertIn(b'require(digest(raw) == PIN,', updated)
        self.assertIn(b'and value.get("mode") == "live"', updated)

    def test_not_a_rebind_or_a_rewrite_of_another_recorder(self):
        update = pair.bind_recipient(self.template, "a" * 64)
        for source in (self.template + self.template, update, b"no recorder"):
            with self.subTest(size=len(source)), self.assertRaises(ValueError):
                pair.bind_recipient(source, "b" * 64)

    def test_wrong_pin_and_original_pin(self):
        for value in ("", "z" * 64, "3" * 63, receipt.PIN):
            with self.subTest(pin=value), self.assertRaises(ValueError):
                pair.bind_recipient(self.template, value)

    def test_refuse_duplicate_missing_or_unknown_application(self):
        inputs = [(g, p, self.folder, "e" * 64) for g in ("Starfall", "Starport") for p in ("pack", "preview")]
        for rows in (inputs[:-1], inputs + inputs[:1],
                     [*inputs[:-1], ("Starfall", "release", self.folder, "a" * 64)]):
            with self.subTest(rows=rows), self.assertRaisesRegex(ValueError, "four distinct"):
                pair.matrix(Namespace(update=rows), {})

    def test_reject_signed_output_recorded_before_seal(self):
        inputs = [(g, p, self.folder, "e" * 64) for g in ("Starfall", "Starport") for p in ("pack", "preview")]
        game, profile, directory, _ = inputs[0]
        digest = pair.write(directory / "update.json", {"version": "B"})
        inputs[0] = (game, profile, directory, digest)
        receipt = dict(entries=[dict(package=dict(name=game, profile=profile))],
                       sealedUtc="9999-01-01T00:00:00+00:00")
        with self.assertRaisesRegex(ValueError, "predates"):
            pair.matrix(Namespace(update=inputs, installs=self.folder), receipt)

    def test_output_is_canonical_and_never_overwritten(self):
        path = self.folder / "release.json"
        target = pair.write(path, {"b": 1, "a": 2})
        with self.assertRaises(FileExistsError):
            pair.write(path, {"b": 0})
        self.assertEqual(pair.read(path, target), b'{"a":2,"b":1}\n')
        with self.assertRaisesRegex(ValueError, "changed"):
            pair.read(path, "4" * 64)


if __name__ == "__main__":
    unittest.main()
