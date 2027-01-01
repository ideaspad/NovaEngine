"""Run with python -B -m unittest discover -s tests/play/first/transfer."""
from hashlib import sha256
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch
from zipfile import ZipFile

import field


def capture():
    records = {}
    for game, pin in field.RECEIPTS.items():
        faults = []
        for index, case in enumerate(field.FAULTS):
            why = "deployed files" if index else "receipt pin"
            faults.append(dict(case=case, reason=why, expected=why))
        identity = dict(receipt=pin, game=game, variant="changed")
        records[game] = dict(pin=pin, identity=identity, originalVerified=True, rejections=faults)
    return dict(ok=True, playRequested=True, pairVerified=True, quick=False, games=records,
                independentMachineVerified=False, networkDisconnectionVerified=False)


class FieldTests(unittest.TestCase):
    def setUp(self):
        self.temp = Path(self.enterContext(TemporaryDirectory())).resolve()

    def test_only_two_selected_inputs_and_tools(self):
        pins = {}
        for name in field.ARCHIVES:
            parent = self.temp if name == field.PLAYERS else self.temp / "original"
            parent.mkdir(exist_ok=True)
            (parent / (name + ".zip")).write_bytes(name.encode())
            pins[name] = sha256(name.encode()).hexdigest()
        (self.temp / "unrelated.zip").write_bytes(b"do not bundle")
        original = self.temp / "one.zip"
        with patch.object(field, "ARCHIVES", pins):
            first = field.pack(self.temp, original)
            self.assertEqual(first["sha256"], field.pack(self.temp, self.temp / "two.zip")["sha256"])
            with ZipFile(original) as kit:
                self.assertEqual(set(kit.namelist()), {"PLFIRST-03/field.py", "PLFIRST-03/README.md",
                                                       "PLFIRST-03/Nova-Offline-S1.zip",
                                                       "PLFIRST-03/Nova-S1-Reference.zip"})
            with self.assertRaises(FileExistsError):
                field.pack(self.temp, original)
            (self.temp / (field.PLAYERS + ".zip")).write_bytes(b"edited")
            with self.assertRaisesRegex(ValueError, "SHA-256"):
                field.pack(self.temp, self.temp / "bad.zip")
            self.assertFalse((self.temp / "bad.zip").exists())

    def test_reject_overwrite_and_checkout(self):
        with self.assertRaises(ValueError):
            field.output(self.temp)
        (self.temp / ".git").touch()
        with self.assertRaises(ValueError):
            field.output(self.temp / "nested" / "players")

    def test_file_only_quick_or_artificial_claims_do_not_count(self):
        for key, value in (("playRequested", False), ("quick", True), ("networkDisconnectionVerified", True),
                           ("independentMachineVerified", True), ("pairVerified", False), ("ok", False)):
            with self.subTest(key=key), self.assertRaises(ValueError):
                field.validate_run(dict(capture(), **{key: value}))
        field.validate_run(capture())

    def test_missing_game_swapped_receipt_and_incomplete_recovery(self):
        log = capture()
        log["games"].pop("Starport")
        with self.assertRaises(ValueError):
            field.validate_run(log)
        log = capture()
        log["games"]["Starport"]["pin"] = field.RECEIPTS["Starfall"]
        with self.assertRaises(ValueError):
            field.validate_run(log)
        for key, value in (("originalVerified", False), ("rejections", [])):
            log = capture()
            log["games"]["Starfall"][key] = value
            with self.assertRaises(ValueError):
                field.validate_run(log)
        log = capture()
        log["games"]["Starport"]["rejections"][1].update(reason="different", expected="different")
        with self.assertRaises(ValueError):
            field.validate_run(log)

    def test_independent_pin_and_unique_fields_before_extraction(self):
        log = self.temp / "offline.json"
        log.write_bytes(b'{"ok":false,"ok":true}')
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            field.review(self.temp, "0" * 64)
        with self.assertRaisesRegex(ValueError, "duplicate"):
            field.review(self.temp, sha256(log.read_bytes()).hexdigest())

    def test_wrong_play_bytes_never_reach_replay(self):
        folder = self.temp / "Starfall" / "play"
        folder.mkdir(parents=True)
        (folder / "play.json").write_text(json.dumps({"ok": True}), encoding="utf8")
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            field.replay(self.temp, self.temp, "Starfall", dict(play=dict(sha256="0"*64)))


if __name__ == "__main__":
    unittest.main()
