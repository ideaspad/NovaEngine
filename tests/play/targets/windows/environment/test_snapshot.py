"""Offline environment receipt and incomplete-sample checks."""
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import snapshot


def sample():
    return dict(startUtc="2027-01-01T00:00:00+00:00", endUtc="2027-01-01T00:00:01+00:00",
                machine=dict(os=dict(Caption="Windows", Version="10.0", OSArchitecture="64"),
                             cpu=[dict(Name="cpu", NumberOfCores=4, NumberOfLogicalProcessors=8)],
                             video=[dict(Name="adapter", DriverVersion="1")]),
                primary=dict(width=1920, height=1080, nominalHz=60, scalePercent=150,
                             callerSystemDpi=96, callerDpiAware=False, remoteSession=False),
                acLine=0, xinputStatus=[0, 1167, 5, 1167])


class ReceiptTest(unittest.TestCase):
    def test_scope(self):
        report = snapshot.summarize(sample())
        self.assertEqual(report["gamepads"], [True, False, None, False])
        self.assertIs(report["acConnected"], False)
        self.assertEqual(report["primaryScaleDpiEstimate"], 144)
        for key in ("processAdapter", "d3dFeatureLevel", "windowDpi", "physicalPresentHz",
                    "gamepadGameplay", "releaseApproval"):
            self.assertIsNone(report[key])

    def test_missing(self):
        raw = sample()
        raw.update(acLine=255, xinputStatus=None)
        raw["primary"].update(scalePercent=None, nominalHz=1)
        raw["machine"]["video"] = []
        report = snapshot.summarize(raw)
        self.assertEqual(report["gamepads"], [None] * 4)
        for key in ("primaryScaleDpiEstimate", "primaryNominalHz", "acConnected"):
            self.assertIsNone(report[key])

    def test_bad_metadata(self):
        for change in (dict(xinputStatus=[0]), dict(xinputStatus=[False] * 4), dict(acLine=3),
                       dict(hostname="unexpected"), dict(endUtc="2026-12-31T23:59:59+00:00")):
            with self.subTest(change=change), self.assertRaises(ValueError):
                snapshot.summarize(sample() | change)
        raw = sample()
        raw["machine"]["video"][0]["SerialNumber"] = "unexpected"
        with self.assertRaises(ValueError):
            snapshot.summarize(raw)

    @patch.object(snapshot, "capture", side_effect=sample)
    def test_pin_and_recompute(self, capture):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "run"
            pin = snapshot.record(out)
            snapshot.verify(out, pin)
            with self.assertRaises(FileExistsError):
                snapshot.record(out)
            with self.assertRaises(ValueError):
                snapshot.verify(out, "0" * 64)
            data = out / "raw.json"
            data.write_bytes(snapshot.encode(sample() | dict(acLine=1)))
            with self.assertRaises(ValueError):
                snapshot.verify(out, pin)
            data.write_bytes(snapshot.encode(sample()))
            report = snapshot.summarize(sample()) | dict(releaseApproval=True)
            altered = snapshot.encode(report)
            (out / "report.json").write_bytes(altered)
            with self.assertRaises(ValueError):
                snapshot.verify(out, snapshot.digest(altered))
            capture.assert_called_once()

    def test_repo_output_rejected(self):
        with self.assertRaises(ValueError):
            snapshot.record(snapshot.ROOT / "tests" / "play")


if __name__ == "__main__":
    unittest.main()
