"""Pure metadata, synthetic clocks and mock COM. Never call DXGI or acquire the desktop."""
from contextlib import nullcontext
import ctypes as c
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
from threading import Event
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import output_timing as timing
from output_timing import dxgi

CLIENT = (1010, 240, 1550, 1140)


class Tests(unittest.TestCase):
    def test_sdk_layout(self):
        self.assertEqual(c.sizeof(dxgi.Rect), 16)
        self.assertEqual(c.sizeof(dxgi.Info), 48)
        self.assertEqual(dxgi.Info.metadata.offset, 40)
        self.assertEqual(dxgi.Output.monitor.offset, 88)

    def test_output_local_coordinates(self):
        self.assertEqual(dxgi.on_output(CLIENT, (1000, 200, 2500, 1600)), (10, 40, 550, 940))
        self.assertIsNone(dxgi.on_output(CLIENT, (1050, 200, 2500, 1600)))

    def test_region_ownership(self):
        outside = (0, 5, 1010, 900)
        clipped = (1010, 240, 1510, 900)
        too_large = (0, 0, 2560, 1440)
        self.assertEqual(timing.region(CLIENT, [outside, CLIENT]), "client")
        self.assertEqual(timing.region(CLIENT, [outside]), "outside")
        self.assertEqual(timing.region(CLIENT, [clipped]), "partial")
        self.assertEqual(timing.region(CLIENT, [too_large]), "boundary")
        self.assertEqual(timing.region(CLIENT, [CLIENT, too_large]), "boundary")
        self.assertEqual(timing.region(CLIENT, None), "move")
        with self.assertRaises(ValueError):
            timing.region(CLIENT, [CLIENT, CLIENT])

    def test_metadata_filters(self):
        with patch.object(dxgi, "dirty", return_value=[CLIENT]) as read:
            def classify(**fields):
                info = dxgi.Info(**{"present": 40, "accumulated": 1, **fields})
                return timing.classify(1, info, CLIENT, 3950, 4100, 10**7)

            for reason, change in (("stale", dict(present=39)), ("pointer", dict(present=0)),
                                   ("accumulated", dict(accumulated=2)), ("pointer", dict(mouse=20)),
                                   ("coalesced", dict(coalesced=1)), ("protected", dict(protected=1))):
                self.assertEqual(classify(**change), reason)
            with self.assertRaises(ValueError):
                classify(present=42)
            read.assert_not_called()
            self.assertEqual(classify(), "client")
            read.assert_called_once()

    def test_releases_without_inspecting_surface_on_failure(self):
        calls = []
        def invoke(obj, slot, *args, **kwargs):
            calls.append((obj.value, slot))
            if slot == 8:
                args[-1][0] = 37
            return 0

        with patch.object(dxgi, "invoke", side_effect=invoke), self.assertRaises(ValueError):
            with dxgi.acquire(dxgi.Ptr(4)):
                raise ValueError("occluded")
        self.assertEqual(calls, [(4, 8), (37, 2), (4, 14)])

    def test_lost_foreground_skips_metadata(self):
        window = Mock(_origin=(1010, 240), size=(540, 900), trace={"steps": []})
        window._visible.side_effect = [None, None, ValueError("occluded")]
        raw = dict(excluded=dict.fromkeys(timing.REASONS, 0), frames=[])
        with (patch.object(dxgi, "duplicate", return_value=nullcontext((1, CLIENT))),
              patch.object(dxgi, "acquire", return_value=nullcontext((dxgi.Info(), 5))),
              patch.object(dxgi, "dirty") as read):
            timing.observe(window, Event(), Event(), raw)
        read.assert_not_called()
        self.assertEqual(raw["error"], "occluded")
        self.assertFalse(raw["frames"])

    def test_do_not_join_across_skips_or_pauses(self):
        samples = [(0, 10), (0, 20), (0, 55), (1, 100), (1, 125)]
        result = timing.window_summary(samples, 0, 150, [[25, 50]])
        self.assertEqual(result["intervals"], 2)
        self.assertEqual(result["excludedPairs"], 2)
        self.assertEqual(result["observedMs"], 35 / 1e6)

    def test_readback(self):
        root = Path(self.enterContext(TemporaryDirectory()))
        capture = root / "capture.json"
        shared = dict(pid=12, hwnd=22, healthPin="h", exePin="e", size=[540, 900],
                      canvas=[1080, 1800], origin=[1010, 240], divisor=2)
        raw = dict(shared, frequency=1000, initNs=1100000000, startNs=1300000000,
                   endNs=1800000000, client=CLIENT, excluded=dict.fromkeys(timing.REASONS, 0),
                   frames=[[0, 1400000000, 1401, 1402000000], [0, 1419000000, 1421, 1422000000]])
        trace = dict(shared, schema="nova.play.player.v1", argv=["Starport.exe"], profile="pack", ok=True,
                     exitCode=0, closeRequested=True, ready=1.0, closeTime=2.0,
                     steps=[dict(name="zh-down", op="down", start=1.38),
                            dict(name="settled", op="capture", observedNs=1600000000)],
                     health=dict(pid=12, application="starport", version="B", profile="pack"))
        timing.save(capture, trace)

        def replay(**change):
            (root / "output.json").write_text(json.dumps({**raw, **change}))
            return timing.report(root, capture)

        report = replay()
        self.assertIsNone(report["physicalDisplay"])
        self.assertEqual(report["matched"]["outputUpdate"]["p99Ms"], 20)
        self.assertEqual(report["matched"]["headMs"], 21)
        for change in (dict(pid=42), dict(hwnd=1), dict(healthPin="fake"), dict(endNs=2100000000),
                       dict(client=(0, 0, 100, 100)), dict(frames=raw["frames"][::-1]),
                       dict(frames=[[0, 1395000000, 1401, 1396000000]])):
            with self.subTest(change=change), self.assertRaises(ValueError):
                replay(**change)

        trace.update(profile="preview", schema="nova.play.realtime-preview.v1")
        trace["health"]["profile"] = "preview"
        capture.write_text(json.dumps(trace))
        with self.assertRaises(ValueError):
            replay()
        with self.assertRaises(ValueError):
            timing.report(root, capture, profile="preview")
        with self.assertRaises(ValueError):
            replay(profile="preview")
        preview = timing.report(root, capture, profile="preview")
        self.assertEqual(preview["profile"], "preview")
        self.assertEqual(preview["playerSchema"], trace["schema"])
        self.assertEqual(preview["measured"], report["measured"])


if __name__ == "__main__":
    unittest.main()
