"""Offline acceptance boundaries. The real game and issuer are checked separately."""
from datetime import datetime, timedelta, timezone
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch
from uuid import uuid4
from zipfile import ZipFile

TOOL = Path(__file__).resolve().parents[4] / "tools/cli/verify/round/delivery"
sys.path.insert(0, str(TOOL))
import prepare
import receive as r


class Delivery(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.game = dict(name="Starport", profile="pack", project="starport", sdkPin="1" * 64,
                         baselinePin="2" * 64, manifestPin="3" * 64, modulePin="4" * 64,
                         version="A", entry="Project.Game")
        self.when = datetime(2027, 1, 1, tzinfo=timezone.utc)
        self.health = dict(schema="nova.business.health.v1", pid=1968, startUtc=self.when.isoformat(),
                           confirmUtc=self.when.isoformat(), application="starport", profile="pack",
                           version="A", entry="Project.Game", submission=1, generation=0,
                           attempt=None, recovery=None, baselineSha256="2" * 64,
                           manifestSha256="3" * 64, moduleSha256="4" * 64)
        self.store = self.root / "business"
        self.store.mkdir()

    def test_receipt_selects_one_pack(self):
        item = dict(package=self.game)
        receipt = dict(schema="nova.application.installed.v1", sdkPin=self.game["sdkPin"],
                       entries=[item, dict(package=dict(self.game, profile="preview"))])
        self.assertEqual(r.player(receipt, "Starport"), self.game)
        with self.assertRaises(ValueError):
            r.player(receipt, "Starfall")
        receipt["entries"].append(item)
        with self.assertRaises(ValueError):
            r.player(receipt, "Starport")

    def test_workspace_does_not_reuse_files_or_default_data(self):
        local = self.root / "AppData"
        local.mkdir()
        with patch.dict(os.environ, LOCALAPPDATA=str(local)):
            self.assertEqual(r.workspace(self.root / "separate", fresh=True), self.root / "separate")
            for folder in (self.store, local, local / "Nova"):
                with self.subTest(folder=folder), self.assertRaises(ValueError):
                    r.workspace(folder, fresh=True)
            with self.assertRaises(ValueError):
                r.workspace(local, fresh=False)

    def test_archive_determinism_and_closed_members(self):
        payload = {key: key.encode() for key in r.BUSINESS}
        a, b = self.root / "A.zip", self.root / "B.zip"
        prepare.archive(a, payload)
        prepare.archive(b, dict(reversed(list(payload.items()))))
        self.assertEqual(a.read_bytes(), b.read_bytes())
        self.assertEqual(r.incoming(b), payload)
        with ZipFile(a, "a") as z:
            z.writestr("unexpected", b"X")
        with self.assertRaises(ValueError):
            r.incoming(a)
        with self.assertRaises(FileExistsError):
            prepare.archive(a, payload)
        c = self.root / "C.zip"
        prepare.archive(c, {"../manifest.json": b"bad", "manifest.sig": b"bad", "Game.Business.dll": b"bad"})
        with self.assertRaises(ValueError):
            r.incoming(c)

    def test_stage_needs_an_observed_a(self):
        path = self.store / "health-01.json"
        raw = r.canonical(self.health)
        path.write_bytes(raw)
        with self.assertRaisesRegex(ValueError, "play A first"):
            r.require_first(self.root, self.store, self.game)
        proof = self.root / "first.json"
        proof.write_bytes(r.canonical(dict(pid=1968, start=self.when.isoformat(), pin=r.sha(raw))))
        r.require_first(self.root, self.store, self.game)
        path.write_bytes(raw + b" ")
        with self.assertRaises(ValueError):
            r.require_first(self.root, self.store, self.game)

    @unittest.skipUnless(sys.platform == "win32", "Windows process timestamps")
    def test_live_pid_alone_does_not_identify_an_installation(self):
        with subprocess.Popen([sys.executable, "-I", "-S", "-c", "import sys; sys.stdin.read()"],
                              stdin=subprocess.PIPE, creationflags=subprocess.CREATE_NO_WINDOW) as process:
            when = r.birth_time(process._handle)
            self.assertTrue(r.running(process.pid, when, Path(sys.executable)))
            self.assertFalse(r.running(process.pid, when + timedelta(seconds=1), Path(sys.executable)))
            self.assertFalse(r.running(process.pid, when, Path(__file__)))
            process.communicate(timeout=10)
            self.assertFalse(r.running(process.pid, when, Path(sys.executable)))

    def test_duplicate_health_slots_do_not_identify_one_session(self):
        raw = r.canonical(self.health)
        path = self.store / "health-01.json"
        (self.root / "first.json").write_bytes(r.canonical(dict(pid=1968, start=self.when.isoformat(), pin=r.sha(raw))))
        path.write_bytes(raw)
        (self.store / "health-02.json").write_bytes(raw)
        with self.assertRaises(ValueError):
            r.require_first(self.root, self.store, self.game)

    def test_other_process_installation_or_other_game_rejected(self):
        expected = ("3" * 64, "4" * 64)
        for field, value in (
                ("pid", 1970), ("application", "starfall"), ("profile", "preview"),
                ("manifestSha256", "f" * 64), ("moduleSha256", "d" * 64), ("version", "B"),
                ("generation", 1), ("baselineSha256", "0" * 64), ("submission", 0),
                ("submission", True), ("attempt", str(uuid4())), ("recovery", "unconfirmed"),
                ("startUtc", "2026-01-01T00:00:00+00:00")):
            with self.subTest(field=field), self.assertRaises(ValueError):
                r.observed(self.game, dict(self.health, **{field: value}), "A", expected, 1968, self.when)

    def test_first_and_subsequent_b_are_distinct(self):
        expected = ("6" * 64, "7" * 64)
        b = dict(self.health, generation=2, attempt=str(uuid4()), version="B",
                 manifestSha256=expected[0], moduleSha256=expected[1])
        r.observed(self.game, b, "B", expected, 1968, self.when)
        with self.assertRaises(ValueError):
            r.observed(self.game, dict(b, generation=3), "B", expected, 1968, self.when)
        r.observed(self.game, dict(b, generation=3, attempt=None), "B", expected, 1968, self.when)

    def test_mismatched_external_pin_precedes_local_verification(self):
        with self.assertRaisesRegex(ValueError, "B manifest"):
            r.candidate({k: b"wrong" for k in r.BUSINESS}, {}, "8" * 64, "1" * 64)

    def test_record_in_progress_is_not_a_completed_update(self):
        path = self.store / "selection.json"
        state = dict(Generation=2, Attempt=str(uuid4()), Current=None, Previous=None,
                     Ready={"Id": str(uuid4()), "Manifest": "3" * 64}, Quarantined=[])
        path.write_bytes(r.canonical(state))
        with self.assertRaisesRegex(ValueError, "unexpected selection"):
            r.check_selected(self.store, "3" * 64, {}, "1" * 64)
        path.write_bytes(r.canonical(dict(state, Generation=1, Attempt=None)))
        with self.assertRaisesRegex(ValueError, "different staged"):
            r.check_selected(self.store, "f" * 64, {}, "1" * 64)
        path.write_bytes(r.canonical(dict(state, Generation=True, Attempt=None)))
        with self.assertRaisesRegex(ValueError, "unexpected selection"):
            r.check_selected(self.store, "3" * 64, {}, "1" * 64)
        path.write_bytes(r.canonical(dict(state, Generation=1, Attempt=None)))
        (self.store / "writer.lock").write_bytes(bytes(16))
        with self.assertRaisesRegex(ValueError, "stage permit"):
            r.check_selected(self.store, "3" * 64, {}, "1" * 64)


if __name__ == "__main__":
    unittest.main()
