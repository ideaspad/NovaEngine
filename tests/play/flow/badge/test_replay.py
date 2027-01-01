"""Negative controls for the isolated A receipt checker. No game is launched."""
import importlib.util
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

MODULE = importlib.util.spec_from_file_location("starfall_badge_replay", Path(__file__).with_name("replay.py"))
replay = importlib.util.module_from_spec(MODULE)
MODULE.loader.exec_module(replay)


class TestReplay(unittest.TestCase):
    def setUp(self):
        self.request = "a" * 32
        self.ticket = dict(requestId=self.request, won=True, crystals=6, minimum=6, state="claimed")
        self.docs = self.signed(self.ticket)

    @staticmethod
    def signed(ticket, *, app="starfall", count=1, copies=1):
        data = dict(balance=count, requests=[ticket] * copies)
        return {kind: replay.encode(kind, data if kind == "ledger" else ticket, app) for kind in replay.KINDS}

    def test_a_receipt(self):
        for crystals in (6, 7, 8):
            ticket = dict(self.ticket, crystals=crystals)
            self.assertEqual(ticket, replay.verify(self.signed(ticket), self.request))

    def test_matching_client_cannot_substitute_for_book(self):
        for missing in self.docs:
            with self.subTest(missing=missing), self.assertRaises((ValueError, KeyError)):
                replay.verify({k: v for k, v in self.docs.items() if k != missing}, self.request)

    def test_reject_bad_credit(self):
        for docs in (self.signed(self.ticket, app="fake"), self.signed(self.ticket, count=0),
                     self.signed(self.ticket, copies=2), self.signed(dict(self.ticket, won=False)),
                     self.signed(dict(self.ticket, state="pending")), self.signed(dict(self.ticket, crystals=5)),
                     self.signed(dict(self.ticket, crystals=9)), self.signed(dict(self.ticket, crystals=6.0)),
                     self.signed(dict(self.ticket, requestId="b" * 32)),
                     dict(self.docs, progress=self.docs["credential"])):
            with self.subTest(ledger=docs["ledger"]), self.assertRaises(ValueError):
                replay.verify(docs, self.request)

    def test_reject_ambiguity_in_query_or_json(self):
        for bad in ("-", self.request + "\n", self.request.upper(), "b" * 32):
            with self.subTest(request=bad), self.assertRaises(ValueError):
                replay.verify(self.docs, bad)
        for old, new in ((b'"balance":', b'"balance":0,"balance":'), (b'checksum', b'checksum0')):
            data = dict(self.docs, ledger=self.docs["ledger"].replace(old, new))
            with self.subTest(new=new), self.assertRaises(ValueError):
                replay.verify(data, self.request)

    def test_replay_only_looks_up_separate_copies(self):
        with TemporaryDirectory() as temp:
            root = Path(temp)
            original, out = root / "profile", root / "copy"
            replay.stage(original, self.docs)
            reads = []

            def take(_, __, profile, save, request):
                reads.append(profile)
                self.assertTrue(save.is_relative_to(out))
                self.assertEqual(request, self.request)
                self.assertEqual(replay.snapshot(save), self.docs)
                return dict(status="claimed", requestId=request, requests=1, balance=1, credited=False)

            def run(output):
                return replay.replay(original, self.request, root / "check", "-", root / "sdk/dotnet", output)

            with patch.object(replay, "load", return_value=("preview", "pack")), \
                    patch.object(replay, "read_twice", side_effect=take):
                with self.assertRaises(ValueError):
                    run(original / "nested")
                self.assertEqual(run(out), json.loads((out / "replay.json").read_bytes()))
                with self.assertRaises(ValueError):
                    run(out)
            self.assertEqual(reads, ["preview", "pack"])
            self.assertEqual(self.docs, replay.snapshot(original))


if __name__ == "__main__":
    unittest.main()
