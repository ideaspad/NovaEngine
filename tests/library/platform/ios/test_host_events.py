"""Replay the scene event order without claiming Metal or device execution."""
from copy import deepcopy
import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import run_device as rd
import test_run_device as fixture


def scene_events(receipt, hold=False):
    raw = fixture._build_valid_launch_logs(receipt, include_surface_recovery=False, hold_resume_touch=hold)
    log = rd.parse_ios_logs(raw)
    events = log["iosEvents"]
    # A real host emits capabilities just before the first validated readback.
    metal, = log["metalEvents"]
    metal.pop("nvshVersion")
    i = next(i for i, event in enumerate(events)
             if event["event"] == "state" and event["generation"] == 6)
    events[i]["flags"] = rd.FLAG_CANCEL
    events[i + 1]["flags"] = rd.FLAG_VISIBLE | rd.FLAG_CANCEL
    lost = {**events[i + 1], "flags": rd.FLAG_VISIBLE | rd.FLAG_SIZED | rd.FLAG_LOST | rd.FLAG_CANCEL,
            "lost": True}
    for event in events[i + 2:]:
        if event["event"] in ("state", "present"):
            event["device"] += 1
            event["targetGeneration"] += 1
    events.insert(i + 2, lost)
    # Repeated active states are legitimate while the new device warms up.
    events.insert(i + 4, dict(events[i + 3]))
    return events, i + 2, metal


class HostEventTests(unittest.TestCase):
    def test_resume_replaces_the_actual_layer_and_preserves_the_first_tap(self):
        with tempfile.TemporaryDirectory() as tmp:
            for language in ("native", "managed"):
                package, pin, receipt = fixture._make_ios_package(Path(tmp), language=language, tag=language)
                pinned = rd.pin_package(package, pin)
                launch2 = fixture._build_valid_launch_logs(receipt, launch_num=2)
                events, lost, metal = scene_events(receipt, hold=language == "managed")

                def verify(rows):
                    lines = ["NOVA_IOS " + json.dumps(event) for event in rows]
                    first = next(i for i, row in enumerate(rows) if row["event"] == "present")
                    lines.insert(first, "NOVA_METAL " + json.dumps(metal))
                    return rd.verify_device_logs(rd.parse_ios_logs("\n".join(lines) + "\n" + launch2), pinned)

                self.assertTrue(verify(events)["scenarios"]["surfaceRecovery"])
                for offset, invalid in (
                    (0, {"flags": rd.FLAG_LOST}), (0, {"captured": 2}), (0, {"device": 9}),
                    (0, {"generation": 15}), (0, {"lost": False}),
                    (1, {"device": events[lost]["device"]}),
                    (1, {"targetGeneration": events[lost]["targetGeneration"]}),
                    (2, {"generation": 7}), (2, {"device": 19}),
                    (3, {"targetGeneration": 99}), (3, {"device": 42}),
                ):
                    bad = deepcopy(events)
                    bad[lost + offset].update(invalid)
                    with self.subTest(language=language, offset=offset, invalid=invalid), \
                            self.assertRaises(rd.IosDeviceRunError):
                        verify(bad)
                self.assertTrue(verify(events)["scenarios"]["firstResumeTouch"])

    def test_interrupted_without_a_lost_state_cannot_use_zero_as_previous_target(self):
        with tempfile.TemporaryDirectory() as tmp:
            package, pin, receipt = fixture._make_ios_package(Path(tmp))
            pinned = rd.pin_package(package, pin)
            raw = fixture._build_valid_launch_logs(receipt) + fixture._build_valid_launch_logs(receipt, launch_num=2)
            parsed = rd.parse_ios_logs(raw)
            events = parsed["iosEvents"]
            interrupted = next(i for i, item in enumerate(events) if item["event"] == "interrupted")
            old = events.pop(interrupted + 1)
            self.assertTrue(rd.verify_device_logs(parsed, pinned)["scenarios"]["surfaceRecovery"])
            for field in ("targetGeneration", "device"):
                rejected = deepcopy(parsed)
                for row in rejected["iosEvents"][interrupted + 1:interrupted + 3]:
                    row[field] = old[field]
                with self.subTest(field=field), self.assertRaisesRegex(rd.IosDeviceRunError, "stale device"):
                    rd.verify_device_logs(rejected, pinned)

    def test_only_a_captured_release_can_be_outside_the_drawable(self):
        with tempfile.TemporaryDirectory() as tmp:
            package, pin, receipt = fixture._make_ios_package(Path(tmp))
            pinned = rd.pin_package(package, pin)
            raw = fixture._build_valid_launch_logs(receipt) + fixture._build_valid_launch_logs(receipt, launch_num=2)
            parsed = rd.parse_ios_logs(raw)
            down, up = [e for e in parsed["iosEvents"] if e["event"] == "input"][:2]
            up.update(x=-1, y=3000)
            self.assertTrue(rd.verify_device_logs(parsed, pinned)["scenarios"]["firstResumeTouch"])
            for edge, field, value in ((down, "x", -1), (down, "x", 1179), (down, "y", 2556),
                                       (up, "x", -(1 << 31) - 1), (up, "y", 1 << 31), (up, "x", False)):
                old = edge[field]
                edge[field] = value
                with self.subTest(field=field, value=value), self.assertRaises(rd.IosDeviceRunError):
                    rd.verify_device_logs(parsed, pinned)
                edge[field] = old

    def test_host_invalidates_old_touch_before_queueing_edges_after_loss(self):
        source = Path(__file__).resolve().parents[4] / "shells/ios/library/host.mm"
        host = source.read_text("utf-8")
        suspend = host[host.index("Status Suspend()"):host.index("Status StopInput()")]
        self.assertIn("g_host.captureQueued = false", suspend)
        queue = host[host.index("int NovaIosInput("):host.index("int NovaIosTick(")]
        self.assertLess(queue.index("NOVA_IOS_INPUT_UNCAPTURE && !g_host.captureQueued"),
                        queue.index("QueueInput("))
        self.assertGreater(queue.index("g_host.captureQueued = kind"), queue.index("queued == Status::Ok"))
        self.assertIn("touch = kind == NOVA_IOS_INPUT_CAPTURE || kind == NOVA_IOS_INPUT_UNCAPTURE", queue)
        self.assertIn("if (touch) { edge.x = x; edge.y = y; edge.hasPosition = true; }", " ".join(queue.split()))
        self.assertLess(queue.index("edge.hasPosition = true"), queue.index("QueueInput(runtime, edge, serial)"))


if __name__ == "__main__":
    unittest.main()
