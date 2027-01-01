"""Offline RFPORT-04 Chrome regression tests. No ADB, browser, network or new signatures."""

import argparse
import copy
import json
import shutil
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch
from uuid import uuid4

sys.path.insert(0, str(Path(__file__).resolve().parent))
import capture
import evidence
import page
from service import Capture
from shipment import (
    ARCHIVED_EVENTS,
    ROOT,
    cdp,
    check_tools,
    freeze,
    signatures,
    snapshot_tools,
    vm,
)


class Policy(unittest.TestCase):
    def setUp(self):
        self.serial = "fixture000"
        self.options = argparse.Namespace(
            owner="tester",
            lease="test",
            model="handset",
            device_tag="fixture",
            launcher="brand.home",
            host=40101,
            phone=40102,
            forward=40103,
            adb_port=5000,
            out=ROOT.parent / f"test-{uuid4()}",
            desktop=ROOT,
        )
        self.claim = {
            "owner": "tester",
            "task": "test",
            "state": "Active",
            "resources": sorted(capture.reservations(self.options, self.serial)),
        }

    def test_device_and_every_port_required(self):
        capture.approval([self.claim], self.options, self.serial)
        for i, key in enumerate(self.claim["resources"]):
            row = copy.deepcopy(self.claim)
            row["resources"].pop(i)
            with self.subTest(missing=key), self.assertRaises(ValueError):
                capture.approval([row], self.options, self.serial)
        for change in ({"state": "Released"}, {"task": "other"}, {"owner": "other"}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                capture.approval([{**self.claim, **change}], self.options, self.serial)

    def test_no_automatic_device_or_resource_selection(self):
        for serial in ("", "-s", "emulator-5554", "a b", "example:5555"):
            with self.subTest(serial=serial), self.assertRaises(ValueError):
                capture.reservations(self.options, serial)
        for key, value in [("host", 40103), ("adb_port", 40102), ("out", ROOT), ("lease", self.serial)]:
            changed = copy.copy(self.options)
            setattr(changed, key, value)
            with self.subTest(key=key), self.assertRaises(ValueError):
                capture.reservations(changed, self.serial)

    def test_mapping_round_trip_after_exception(self):
        answer = f"{self.serial} tcp:40103 {capture.CHROME}"
        fake = Mock(side_effect=["", "", answer, answer, "", ""])
        with (
            self.assertRaisesRegex(RuntimeError, "interrupted"),
            capture.mapped(fake, "forward", self.serial, 40103, capture.CHROME, Mock()),
        ):
            raise RuntimeError("interrupted")
        self.assertEqual(fake.call_args_list[1].args, ("forward", "--no-rebind", "tcp:40103", capture.CHROME))
        self.assertEqual(fake.call_args_list[-2].args, ("forward", "--remove", "tcp:40103"))

    def test_unconfirmed_or_foreign_mapping_never_removed(self):
        expected = "usb tcp:40102 tcp:40101"
        for answers in (
            [expected],
            ["", OSError("no acknowledgement")],
            ["", "", expected, "usb tcp:40102 tcp:49999"],
        ):
            fake = Mock(side_effect=answers)
            with (
                self.subTest(answers=answers),
                self.assertRaises((ValueError, OSError)),
                capture.mapped(fake, "reverse", self.serial, 40102, "tcp:40101", Mock()),
            ):
                pass
            self.assertFalse(any("--remove" in call.args for call in fake.call_args_list))

    def test_storage_must_be_empty(self):
        fake = Mock()
        for total, detail in [(1, 0), (0, 1), (0, False)]:
            fake.send_command.return_value = {
                "usage": total,
                "quota": 100,
                "usageBreakdown": [{"usage": detail}],
            }
            with self.subTest(total=total, detail=detail), self.assertRaises(ValueError):
                page.no_previous_storage(fake, "http://127.0.0.1:40102")

    def test_new_temporary_context(self):
        fake = Mock()
        fake.send_command.side_effect = [{"browserContextId": "ours"}, {"targetId": "new"}]
        self.assertEqual(page.make(fake, page.marker(), False, Mock(), "warm"), ("new", "ours"))
        self.assertEqual(fake.send_command.call_args_list[1].args[1]["browserContextId"], "ours")

    def test_fallback_requires_explicit_permission_and_response(self):
        fake = Mock()
        rejected = cdp.CdpCaptureError(
            "CDP command Target.createBrowserContext failed: {'code': -32000, 'message': 'Failed to create browser context.'}"
        )
        fake.send_command.side_effect = rejected
        with self.assertRaises(cdp.CdpCaptureError):
            page.make(fake, page.marker(), False, Mock(), "warm")
        self.assertEqual(page.make(fake, page.marker(), True, Mock(), "warm"), ("warm", None))
        fake.send_command.side_effect = cdp.CdpCaptureError("timeout")
        with self.assertRaises(cdp.CdpCaptureError):
            page.make(fake, page.marker(), True, Mock(), "warm")

    def test_unrelated_tab_or_redirect_refused(self):
        own = {"url": page.marker(), "targetId": "ours", "type": "page", "browserContextId": "context"}
        fake = Mock()
        for key, val in [
            ("url", "about:blank"),
            ("targetId", "other"),
            ("type", "worker"),
            ("browserContextId", "foreign"),
        ]:
            fake.send_command.return_value = {"targetInfo": {**own, key: val}}
            with self.subTest(field=key), self.assertRaises(ValueError):
                page.belongs(fake, "ours", "context", (own["url"],))
        with (
            patch.object(page, "marked", return_value="different"),
            patch.object(page, "HTTPConnection") as connection,
            self.assertRaises(ValueError),
        ):
            page.close_marked(40103, own["url"], "ours")
        connection.assert_not_called()

    def test_metadata_used_only_to_match_unique_test_url(self):
        url = page.marker()
        items = [
            {"id": "prior", "type": "page", "url": "about:blank"},
            {"id": "new", "type": "page", "url": url},
        ]
        with patch.object(page, "HTTPConnection") as connection:
            response = connection.return_value.getresponse.return_value
            response.status = 200
            response.read.return_value = json.dumps(items).encode()
            self.assertEqual(page.marked(40103, url), "new")
            items.append({"id": "second", "type": "page", "url": url})
            response.read.return_value = json.dumps(items).encode()
            with self.assertRaises(ValueError):
                page.marked(40103, url)

    def test_touch_once_on_exact_application_frame(self):
        url = "http://127.0.0.1:40102/index.html?gesture#marker"
        run = Mock(ready=True, phase=6, input=False, warm_in_use=True, url=url)
        client = Mock()
        frame = {"frameTree": {"frame": {"url": url}}}
        client.send_command.side_effect = [
            frame,
            {"root": {"nodeId": 1}},
            {"nodeId": 2},
            {"model": {"border": [10, 10, 60, 10, 60, 40, 10, 40]}},
            {"cssVisualViewport": {"clientWidth": 300, "clientHeight": 600}},
            frame,
            {},
            {},
        ]
        tab = page.Tab(run, Mock(), client, "ours", "unused", None)
        tab.press()
        inputs = [
            c.args[1]["type"]
            for c in client.send_command.call_args_list
            if c.args[0] == "Input.dispatchTouchEvent"
        ]
        self.assertEqual(inputs, ["touchStart", "touchEnd"])
        with self.assertRaises(ValueError):
            tab.press()
        run.input = False
        client.reset_mock()
        client.send_command.side_effect = [{"frameTree": {"frame": {"url": "about:blank"}}}]
        with self.assertRaises(ValueError):
            tab.press()
        client.send_command.assert_called_once_with("Page.getFrameTree")

    def test_exact_own_popup_only(self):
        url = "http://127.0.0.1:40102/index.html?gesture#marker"
        run = Mock(warm_in_use=True, url=url)
        client = Mock()
        client.send_command.return_value = {"frameTree": {"frame": {"url": url}}}
        opening = {"method": "Page.windowOpen", "params": {"userGesture": True, "url": url + ".rival"}}
        client.raw_messages = [opening]
        tab = page.Tab(run, Mock(), client, "ours", "unused", None)
        tab.confirm()
        for messages in (
            [],
            [opening, opening],
            [{"method": "Page.windowOpen", "params": {"userGesture": True, "url": "about:blank"}}],
        ):
            client.raw_messages = messages
            with self.subTest(messages=messages), self.assertRaises(ValueError):
                tab.confirm()

    def test_current_driver_snapshot(self):
        with tempfile.TemporaryDirectory() as d:
            path = Path(d)
            pins = snapshot_tools(path)
            check_tools(path, pins, False)
            with (path / "tools/capture.py").open("ab") as f:
                f.write(b" ")
            with self.assertRaises(ValueError):
                check_tools(path, pins, False)


class Original(unittest.TestCase):
    options = None

    @classmethod
    def setUpClass(cls):
        if cls.options is None:
            raise unittest.SkipTest("use test_chrome.py with the external receipt parameters")
        args = cls.options
        cls.source = freeze(args.desktop, args.desktop_pin, args.archive)
        cls.rows = [vm.document(s) for s in (args.out / "events.jsonl").read_bytes().splitlines()]
        cls.startup = (args.out / "warmup.jsonl").read_bytes()
        cls.summary = evidence.verify(args)

    def test_valid_receipts(self):
        self.assertEqual(self.summary["events"], self.options.pin)
        self.assertEqual(self.summary["metrics"]["instances"], 9)
        self.assertEqual(self.summary["metrics"]["frames"], 10)
        self.assertEqual(self.summary["metrics"]["late"], "stale_health")
        self.assertEqual(self.summary["metrics"]["confirmed"], 12)
        self.assertTrue(self.summary["homeReturned"])
        self.assertFalse(self.summary["activation"]["human"])

    def test_original_anchor_and_captured_sources(self):
        wrong = copy.copy(self.options)
        wrong.pin = "0" * 64
        with self.assertRaises(ValueError):
            evidence.verify(wrong)
        if self.options.pin == ARCHIVED_EVENTS:
            wrong = copy.copy(self.options)
            wrong.archive = None
            with self.assertRaises(ValueError):
                evidence.verify(wrong)
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            shutil.copytree(self.options.out / "tools", root / "tools")
            first = next((root / "tools").glob("*.py"))
            with first.open("ab") as f:
                f.write(b" ")
            with self.assertRaises(ValueError):
                check_tools(root, self.rows[0]["scripts"], self.options.pin == ARCHIVED_EVENTS)

    def test_changed_signature(self):
        blobs = dict(self.source.blobs)
        path = "/packages/B4/manifest.sig"
        pin, original = blobs[path]
        blobs[path] = (pin, original + b" ")
        with self.assertRaises(ValueError):
            signatures(blobs, ["A", "B", "B2", "B3", "B4", "Wrong"])

    def test_immutable_stage_routing(self):
        run = Capture(self.options.out, self.source, "a" * 32, 40101, 40102, 40103)
        run.log = Mock()
        with self.assertRaises(ValueError):
            run.get("/index.html?gesture")
        run.application = True
        self.assertEqual(run.get("/index.html?gesture")[0], 200)
        self.assertEqual(run.get("/worker.js?pin=" + self.source.identity["site"])[0], 200)
        for route in ("/packages/B/Rule.dll", "/worker.js?pin=wrong", "/index.html?extra", "/../checks.json"):
            with self.subTest(route=route), self.assertRaises(ValueError):
                run.get(route)
        run.phase = 1
        self.assertEqual(run.get("/packages/B/Rule.dll")[0], 200)
        with self.assertRaises(ValueError):
            run.get("/packages/B4/Rule.dll")
        raw = vm.canonical(next(r["report"] for r in self.rows if r["action"] == "ready")).encode()
        with self.assertRaises(ValueError):
            run.report(raw)
        run.phase = 6
        self.assertEqual(run.report(raw), "ready")
        with self.assertRaises(ValueError):
            run.report(raw)

    def test_original_not_reusable_as_another_device(self):
        with self.assertRaises(ValueError):
            evidence.audit(self.rows, self.source, "other", "other", self.options.chrome_version)
        with self.assertRaises(ValueError):
            evidence.brand("Mozilla/5.0 (Linux; Android 12; wv) Chrome/151.0", "Linux armv8l", "151.0.0.0")

    def test_startup_or_cleanup_substitution(self):
        with self.assertRaises(ValueError):
            evidence.startup(self.rows, self.startup + b" ")
        for key in ("allocated", "forwardOwned", "retired"):
            modified = copy.deepcopy(self.rows)
            row = next(r for r in modified if r["action"] == key)
            row["timeNs"] = 0
            with self.subTest(action=key), self.assertRaises(ValueError):
                evidence.startup(modified, self.startup)

    def test_business_and_handset_rejections(self):
        # These checks run below the outer SHA-256 gate. The original files are never written.
        cases = [
            ("frozen", "identity.publicKey", "bad"),
            ("frozen", "identity.producer", "bad"),
            ("device", "identity.package", "com.android.webview"),
            ("device", "identity.abi", "x86"),
            ("reverseMapped", "to", "tcp:1"),
            ("forwardOwned", "port", 1),
            ("bound", "address", "other"),
            ("allocated", "profile", "not-owned"),
            ("empty", "usage", 1),
            ("empty", "quota", 0),
            ("get", "sha256", "bad"),
            ("get", "path", "/packages/B4/Rule.dll"),
            ("first", "browser", "Chrome/151 Windows NT"),
            ("first", "receipt.site", "bad"),
            ("first", "receipt.host", "bad"),
            ("first", "receipt.result.module", "bad"),
            ("mixed", "second.instance", "other"),
            ("mixed", "old", "bad"),
            ("mixed", "faults.signature", "accepted"),
            ("retry", "blocked", "accepted"),
            ("disconnect", "confirmed", 4),
            ("closed", "reserved", False),
            ("reopen", "tickNs", 1),
            ("offline", "receipt.transfer", 1),
            ("offline", "offlineEnd", 1),
            ("lost", "receipt.reason", "ignore"),
            ("ready", "receipt.generation", 5),
            ("touch", "count", True),
            ("touch", "human", True),
            ("touch", "point", [-1, -1]),
            ("late", "activation.visible", False),
            ("late", "activation.trusted", False),
            ("late", "activation.clickMs", 1),
            ("late", "activation.matched", False),
            ("late", "rival.version", "B3"),
            ("late", "rejection", "accepted"),
            ("recovered", "receipt.version", "B"),
            ("complete", "confirmed", 11),
            ("popup", "userGesture", False),
            ("popup", "urlSha256", "bad"),
            ("retired", "main", "other"),
            ("released", "host", 123),
            ("finished", "siteClosed", False),
        ]
        original = copy.deepcopy(self.rows)
        for event, path, value in cases:
            rows = copy.deepcopy(original)
            row = next(r for r in rows if r["action"] == event or r.get("report", {}).get("event") == event)
            target = row.get("report", row)
            *parents, leaf = path.split(".")
            for key in parents:
                target = target[key]
            target[leaf] = value
            with self.subTest(event=event, field=path), self.assertRaises(ValueError):
                evidence.audit(
                    rows,
                    self.source,
                    self.options.model,
                    self.options.device_tag,
                    self.options.chrome_version,
                )
        self.assertEqual(self.rows, original)
        self.assertEqual(evidence.verify(self.options), self.summary)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    evidence.arguments(p)
    Original.options, extra = p.parse_known_args()
    unittest.main(argv=[__file__, *extra])
