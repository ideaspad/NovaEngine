"""Run with python -B -m unittest discover -s tests/play/first/transfer."""
from hashlib import sha256
import json
from pathlib import Path, PureWindowsPath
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


def recorded(game, session):
    source = PureWindowsPath("D:/原件 01")
    package = source / (game + "-Player")
    work = PureWindowsPath("D:/现场 01") / session / game
    restored = work / "恢复 玩家包"
    path = r"C:\Windows\System32;C:\Windows"
    temp, home = str(work / "temp"), work / "home"
    env = dict(SystemRoot=r"C:\Windows", WINDIR=r"C:\Windows", SystemDrive="C:",
               ProgramData=str(work / "ProgramData"), PATH=path, TEMP=temp, TMP=temp, TMPDIR=temp,
               USERPROFILE=str(home), APPDATA=str(home / "Roaming"), LOCALAPPDATA=str(home / "Local"),
               DOTNET_MULTILEVEL_LOOKUP="0", DOTNET_CLI_TELEMETRY_OPTOUT="1")
    child = dict(PATH=path, TEMP=str(work / "play/cwd"), TMP=str(work / "play/cwd"), DOTNET_MULTILEVEL_LOOKUP="0")
    args = [r"C:\Python\python.exe", "-I", "-B", "-S", "-X", "utf8", str(source / "acceptance/play.py"),
            "--game", game, "--package", str(restored), "--pin", field.RECEIPTS[game],
            "--out", str(work / "play"), "--variant", "changed"]
    return dict(package=str(package), recovered=str(restored),
                play=dict(argv=args, cwd=str(work / "cwd"), report=str(work / "play/play.json"),
                          env=env, childEnv=child))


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

    def test_relocated_recovery_must_match_every_file(self):
        original, returned = self.temp / "source", self.temp / "独立 收件"
        for folder in (original, returned):
            (folder / "app").mkdir(parents=True)
            (folder / "app/Game.dll").write_bytes(b"game")
            (folder / "receipt.json").write_bytes(b"receipt")
        field.recovered(original, returned)
        (returned / "receipt.json").unlink()
        with self.assertRaisesRegex(ValueError, "inventory"):
            field.recovered(original, returned)
        (returned / "receipt.json").write_bytes(b"receipt")
        (returned / "app/Game.dll").write_bytes(b"GAME")
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            field.recovered(original, returned)
        (returned / "app/Game.dll").write_bytes(b"game")
        field.recovered(original, returned)
        (returned / "app/Game.pdb").touch()
        with self.assertRaisesRegex(ValueError, "inventory"):
            field.recovered(original, returned)

    def test_old_run_wrong_game_and_incomplete_rejection(self):
        log = dict(capture(), scope="same-machine")
        for game, entry in log["games"].items():
            entry.update(recorded(game, "A"))
            entry["rejections"][0].update(file="receipt.json", pin=entry["pin"], sha256="f"*64)
        expected = json.loads(json.dumps(log["games"]))
        field.verify_pair(log, expected)
        record = log["games"]["Starfall"]
        record.update(recorded("Starfall", "B"))
        with self.assertRaisesRegex(ValueError, "different recorded runs"):
            field.verify_pair(log, expected)
        record.update(recorded("Starfall", "A"))
        record["play"]["argv"] = log["games"]["Starport"]["play"]["argv"]
        with self.assertRaisesRegex(ValueError, "command"):
            field.verify_pair(log, expected)
        record.update(recorded("Starfall", "A"))
        record["play"]["childEnv"]["TEMP"] = "unrelated"
        with self.assertRaisesRegex(ValueError, "environment"):
            field.verify_pair(log, expected)
        record.update(recorded("Starfall", "A"))
        del record["rejections"][0]["sha256"]
        with self.assertRaisesRegex(ValueError, "rejections"):
            field.verify_pair(log, expected)
        record["rejections"] = expected["Starfall"]["rejections"]
        del record["identity"]["variant"]
        with self.assertRaisesRegex(ValueError, "identity"):
            field.verify_pair(log, expected)

    def test_relocated_sidecar_binds_original_report(self):
        doc = dict(report=r"D:\原机 01\Starport\play\play.json", playSha256="a"*64)
        file = self.temp / "input-review.json"
        file.write_text(json.dumps(dict(ok=True, stage="recheck", result=doc)), encoding="utf8")
        field.sidecar(self.temp, file.name, "recheck", doc)
        with self.assertRaisesRegex(ValueError, "inconsistent"):
            field.sidecar(self.temp, file.name, "recheck", dict(doc, playSha256="b"*64))


if __name__ == "__main__":
    unittest.main()
