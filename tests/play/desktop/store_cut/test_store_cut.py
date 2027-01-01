"""Fast checks plus optional rejection checks against an independent pinned CPU run."""
from contextlib import contextmanager
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import audit
import capture


class Contracts(unittest.TestCase):
    def test_exactly_one_commit_point(self):
        move = b"        File.Move(temp, Journal, overwrite: true);"
        for raw in (b"", move + move):
            with self.assertRaises(ValueError):
                capture.instrument(raw)
        for newline in (b"\n", b"\r\n"):
            original = b"before" + newline + move + newline + b"after"
            output = capture.instrument(original).splitlines(keepends=True)
            self.assertIn(b'"before"', output[1])
            self.assertIn(b'"after"', output[3])
            self.assertEqual(output[0] + output[2] + output[4], original)

    def test_guid_storage_order(self):
        self.assertEqual(audit.guid("00112233-4455-6677-8899-aabbccddeeff").bytes_le.hex(),
                         "33221100554477668899aabbccddeeff")
        for value in ("00000000-0000-0000-0000-000000000000", "x", None, "00112233445566778899aabbccddeeff"):
            with self.assertRaises(ValueError):
                audit.guid(value)

    def test_no_current_before_confirmation(self):
        slot = dict(Id="slot", Manifest="candidate")
        for step in (1, 2, 3):
            state = json.loads(audit.journal(step, slot, "attempt"))
            self.assertEqual(state["Attempt"], "attempt" if step == 2 else None)
            self.assertEqual(state["Ready"], slot if step < 3 else None)
            self.assertEqual(state["Current"], slot if step == 3 else None)
        denied = json.loads(audit.journal(3, slot, "attempt", rejected=True))
        self.assertIsNone(denied["Current"])
        self.assertIsNone(denied["Ready"])
        self.assertEqual(denied["Quarantined"], ["candidate"])


if "NOVA_STORE_CUT_RESULT" in os.environ:
    class Captured(unittest.TestCase):
        @classmethod
        def setUpClass(cls):
            cls.root = Path(os.environ["NOVA_STORE_CUT_RESULT"])
            raw = capture.read(cls.root / "result.json", os.environ["NOVA_STORE_CUT_PIN"])
            cls.reports = capture.parse(raw)["records"]
            assert len(cls.reports) == 4

        @contextmanager
        def copy(self, cut):
            with tempfile.TemporaryDirectory() as temp:
                label = "Starfall-preview"
                data = self.reports[label]
                folder = Path(temp) / "copy"
                shutil.copytree(self.root / label / cut, folder)
                self.assertEqual(audit.observations(folder, cut, data["inputs"]), data["cuts"][cut])
                yield folder, data["inputs"]

        def test_recover_all_originals(self):
            for label, report in self.reports.items():
                for cut in capture.CUTS:
                    folder = self.root / label / cut
                    self.assertEqual(audit.observations(folder, cut, report["inputs"]), report["cuts"][cut])

        def test_exit_or_marker_changed(self):
            with self.copy("ready-before") as (folder, inputs):
                for name, field, value in [("processes", "exit", 0), ("ready-before", "cut", "ready-after")]:
                    path = folder / (name + ".json")
                    raw = path.read_bytes()
                    data = json.loads(raw)
                    (data[0] if name == "processes" else data)[field] = value
                    path.write_text(json.dumps(data), encoding="utf-8")
                    with self.assertRaises(ValueError):
                        audit.observations(folder, "ready-before", inputs)
                    path.write_bytes(raw)

        def test_wrong_permit_or_truncated_flushed_file(self):
            with self.copy("attempt-before") as (folder, inputs):
                for path in (folder / "killed/writer.lock", next((folder / "paused").glob("*.next")),
                             folder / "first/selection.json"):
                    raw = path.read_bytes()
                    path.write_bytes(raw[:-1])
                    with self.assertRaisesRegex(ValueError, "persisted state"):
                        audit.observations(folder, "attempt-before", inputs)
                    path.write_bytes(raw)

        def test_wrong_recovery_is_not_accepted(self):
            with self.copy("confirm-before") as (folder, inputs):
                path = folder / "first.json"
                previous = json.loads(path.read_bytes())
                for key, value in [("reason", None), ("cpuConfirm", True), ("version", "B"),
                                   ("generation", 2), ("hostPin", "0" * 64)]:
                    path.write_text(json.dumps({**previous, key: value}), encoding="utf-8")
                    with self.assertRaisesRegex(ValueError, "recovery choice"):
                        audit.observations(folder, "confirm-before", inputs)

        def test_cross_game_or_changed_slot_is_not_accepted(self):
            with self.copy("confirm-after") as (folder, inputs):
                with self.assertRaises(ValueError):
                    audit.observations(folder, "confirm-after", self.reports["Starport-preview"]["inputs"])
                next((folder / "save").rglob("Game.Business.dll")).write_bytes(b"wrong")
                with self.assertRaisesRegex(ValueError, "slot or journal"):
                    audit.observations(folder, "confirm-after", inputs)
