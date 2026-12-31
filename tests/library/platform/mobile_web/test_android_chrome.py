"""Offline checks. No ADB daemon, TCP listener, Chrome instance or device is required."""
from contextlib import ExitStack, contextmanager
import hashlib
from io import BytesIO
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import run_android_chrome as ac


class SiteTests(unittest.TestCase):
    def setUp(self):
        stack = ExitStack()
        self.addCleanup(stack.close)
        self.root = Path(stack.enter_context(tempfile.TemporaryDirectory()))
        self.out = self.root / "http.json"
        self.side = self.root / "http.lifecycle.json"
        self.pkg = self.root / "package"
        (self.pkg / "app").mkdir(parents=True)
        (self.pkg / "receipt.json").write_bytes(b"receipt")
        (self.pkg / "app/index.html").write_bytes(b"content")
        build = {"buildId": "build", "receipt": hashlib.sha256(b"receipt").hexdigest(),
                 "files": {"index.html": hashlib.sha256(b"content").hexdigest()}}
        self.kw = dict(matrix=self.root / "matrix.json", matrix_pin="pin", package_key="key",
                       package_dir=self.pkg, adb=Path("app-adb"), serial="mobile", adb_port=5049,
                       out=self.out, launch="intent")
        self.server = Mock()
        self.thread = Mock()
        self.thread.is_alive.return_value = False
        self.pages = [{"id": "old", "type": "page", "url": "https://private.invalid/personal"}]
        self.reverse = {}
        self.forward = {"tcp:3022": "localabstract:existing"}
        self.responses = []
        self.launch_id = "new"
        self.chrome_running = True
        self.protocol = {"domains": [{"domain": "Target", "commands": [
            {"name": "createTarget", "parameters": [{"name": "url"}]}]}]}
        self.version = {"Browser": "Chrome/151.0.7922.71",
                        "webSocketDebuggerUrl": "ws://127.0.0.1:2022/devtools/browser"}
        self.new_target = None
        self.created = []
        self.drop_reverse = False
        self.bin = self.root / "http-test-helper"
        self.bin.write_bytes(b"offline only")
        self.bin_pin = hashlib.sha256(self.bin.read_bytes()).hexdigest()
        self.phone_report = self.out.with_suffix(".phone.json")
        self.phone = SimpleNamespace(port=33491, responses=[], summary={})
        self.cleaned = True
        self.summary_override = {}
        self.disk_override = {}
        self.shutdown_error = False
        self.device_site = Mock(side_effect=self.phone_context)
        stack.enter_context(patch.dict(sys.modules, {"device_http": SimpleNamespace(device_site=self.device_site)}))
        self.error_cmd = None
        self.props = {"ro.hardware": "chip", "ro.product.cpu.abi": "arm64-v8a",
                      "ro.build.version.release": "14", "ro.product.model": "sample",
                      "ro.kernel.qemu": "", "ro.boot.qemu": "0"}
        self.devtools = stack.enter_context(patch.object(ac, "_devtools", side_effect=self.devtools_reply))
        self.cdp = stack.enter_context(patch.object(ac, "CdpSessionClient"))
        self.browser = self.cdp.return_value.__enter__.return_value
        self.browser.send_command.side_effect = self.browser_reply
        self.adb = stack.enter_context(patch.object(ac.subprocess, "run", side_effect=self.command))
        self.start = stack.enter_context(patch.object(
            ac, "start_pinned_server", return_value=(self.server, self.thread, self.responses, 2001)))
        stack.enter_context(patch.object(ac, "load_frozen_web_matrix", return_value={
            "matrixPin": "pin", "builds": {"key": build}}))

    @contextmanager
    def phone_context(self, helper, pin, store, adb, serial, adb_port, out, *, landing_path):
        self.assertEqual((helper, pin), (self.bin, self.bin_pin))
        self.assertEqual(store, {"index.html": b"content"})
        self.assertEqual((adb, serial, adb_port, out), (Path("app-adb"), "mobile", 5049, self.phone_report))
        if self.kw.get("launch") == "intent":
            self.assertRegex(landing_path, r"^/nova-landing-[0-9a-f]{32}\.html$")
        else:
            self.assertIsNone(landing_path)
        try:
            yield self.phone
        finally:
            self.phone.responses = [{"path": "index.html", "bytes": 7, "status": 200,
                                     "sha256": hashlib.sha256(b"content").hexdigest()}]
            self.phone.summary = {"schema": "nova.platform.mobile_web.device_http.v1",
                                  "deviceId": serial, "binaryPin": pin, "adbPort": adb_port,
                                  "port": self.phone.port, "appCount": len(store),
                                  "serverClosed": True, "cleaned": self.cleaned, **self.summary_override}
            out.write_text(json.dumps({**self.phone.summary, **self.disk_override}), encoding="utf-8")
            if self.shutdown_error:
                raise ac.MobileWebError("test helper shutdown failed")

    def assert_no_host_http(self):
        self.start.assert_not_called()
        self.assertFalse(any(c.args[0][5] == "reverse" for c in self.adb.call_args_list))
        if self.side.is_file():
            state = self.state()
            self.assertNotIn("reverse", state)
            self.assertNotIn("reverseRequested", state)
            self.assertNotIn("reverse", state["cleanup"])
            self.assertEqual(state["transport"], "device")

    def command(self, cmd, **kwargs):
        self.assertEqual(cmd[:5], ["app-adb", "-P", "5049", "-s", "mobile"])
        args = cmd[5:]
        if args[:2] == self.error_cmd:
            return subprocess.CompletedProcess(cmd, 1, b"", b"private error data")
        if args == ["get-state"]:
            result = "device"
        elif args[:2] == ["shell", "getprop"]:
            result = self.props[args[2]]
        elif args[:1] == ["shell"] and args[1].startswith("dumpsys package com.android.chrome"):
            result = "versionName=151.0.7922.71"
        elif args == ["shell", "pidof com.android.chrome || true"]:
            result = "233" if self.chrome_running else ""
        elif args[:3] == ["shell", "am", "start"]:
            self.assertEqual(args[-5:], ["--ez", "create_new_tab", "true", "-p", "com.android.chrome"])
            self.landing = args[args.index("-d") + 1]
            if self.launch_id == "old":
                self.pages[0]["url"] = self.landing
            else:
                self.pages.append({"type": "page", "id": self.launch_id, "url": self.landing})
            result = "Status: ok"
        elif args[0] in ("reverse", "forward"):
            reverse = args[0] == "reverse"
            table = self.reverse if reverse else self.forward
            if args[1:] == ["--list"]:
                label = "UsbFfs" if reverse else "mobile"
                result = "\n".join(f"{label} {k} {v}" for k, v in table.items())
            elif args[1] == "--remove":
                self.assertIn(args[2], ("tcp:2001", "tcp:2022"))
                table.pop(args[2])
                result = ""
            else:
                destination = "tcp:2001" if reverse else "localabstract:chrome_devtools_remote"
                self.assertEqual(args[1:], ["--no-rebind", "tcp:2001" if reverse else "tcp:0", destination])
                result = "" if reverse else "2022"
                if not (reverse and self.drop_reverse):
                    table["tcp:2001" if reverse else "tcp:2022"] = destination
        else:
            self.fail(f"unexpected real operation: {args}")
        return subprocess.CompletedProcess(cmd, 0, result.encode(), b"")

    def devtools_reply(self, port, endpoint):
        self.assertEqual(port, 2022)
        if endpoint == "version":
            return json.dumps(self.version).encode()
        if endpoint == "protocol":
            return json.dumps(self.protocol).encode()
        if endpoint == "list":
            return json.dumps(self.pages).encode()
        if endpoint in ("close/new", "close/blank"):
            self.pages[:] = [p for p in self.pages if p["id"] != endpoint.split("/")[1]]
            return b"closing"
        if endpoint == "activate/new":
            return b"ok"
        self.fail(f"unexpected DevTools operation: {endpoint}")

    def browser_reply(self, method, params=None):
        if method == "Browser.getVersion":
            return {"product": self.version["Browser"]}
        self.assertEqual(method, "Target.createTarget")
        self.assertEqual(set(params), {"url"})
        self.assertRegex(params["url"], r"^about:blank#nova-[0-9a-f]{32}$")
        self.created.append(params["url"])
        if isinstance(self.new_target, Exception):
            raise self.new_target
        self.pages.append({"type": "page", "id": self.launch_id, "url": params["url"]})
        return {"targetId": self.new_target or self.launch_id}

    def state(self):
        for path in (self.out, self.side):
            if path.is_file():
                raw = path.read_text("utf-8")
                for fragment in ("private.invalid", "private error data", "localabstract:existing"):
                    self.assertNotIn(fragment, raw)
        return json.loads(self.side.read_bytes())

    def test_controlled_site_binds_id_url_and_allocated_ports(self):
        with ac.controlled_site(**self.kw) as site:
            self.assertFalse(self.out.exists())
            self.assertEqual(site.check_target(), site.landing_url)
            self.assertRegex(site.landing_url, r"^http://127\.0\.0\.1:2001/nova-landing-[0-9a-f]{32}\.html$")
            self.assertRegex(site.url, r"^http://127\.0\.0\.1:2001/index\.html#[0-9a-f]{32}$")
            self.assertEqual(site.ws_url, "ws://127.0.0.1:2022/devtools/page/new")
            self.assertEqual(site.device["browserVersion"], "151.0.7922.71")
            self.pages[-1]["url"] = site.url
            site.activate()
            self.assertEqual(site.check_target(), site.url)
            self.responses.append({"path": "index.html"})
        self.assertEqual([p["id"] for p in self.pages], ["old"])
        self.assertEqual(self.reverse, {})
        self.assertEqual(self.forward, {"tcp:3022": "localabstract:existing"})
        self.assertEqual(self.state()["cleanup"], dict(tab="ok", server="ok", forward="ok", reverse="ok"))
        self.assertTrue(self.state()["completed"])
        http = json.loads(self.out.read_bytes())
        self.assertEqual(http["httpResponses"], self.responses)
        self.assertTrue(http["serverClosed"])
        self.server.shutdown.assert_called_once()
        self.server.server_close.assert_called_once()
        self.thread.join.assert_called_once()
        self.cdp.assert_not_called()
        self.assertEqual(self.state()["transport"], "reverse")
        self.device_site.assert_not_called()

    def test_device_offline_landing_and_background_consume_no_host_http(self):
        self.kw.pop("launch")
        with ac.controlled_site(**self.kw, device_http=self.bin, device_http_pin=self.bin_pin) as site:
            self.assertRegex(site.url, r"^http://127\.0\.0\.1:33491/index\.html#")
            self.assertEqual(site.check_target(), self.created[0])
            self.pages[-1]["url"] = site.url
            self.launch_id = "blank"
            with site.background_page() as blank:
                self.assertEqual(blank.check_target(), self.created[1])
            self.assertEqual(site.check_target(), site.url)
            self.assertFalse(self.out.exists())
            self.assertFalse(self.phone_report.exists())
        self.assert_no_host_http()
        self.device_site.assert_called_once()
        state = self.state()
        self.assertEqual(state["deviceHttpPin"], self.bin_pin)
        self.assertEqual(state["deviceHttpReportSha256"], hashlib.sha256(self.phone_report.read_bytes()).hexdigest())
        self.assertEqual(state["server"], self.phone.port)
        self.assertEqual(state["cleanup"], {"tab": "ok", "server": "ok", "forward": "ok"})
        self.assertEqual([p["id"] for p in self.pages], ["old"])
        report = json.loads(self.out.read_bytes())
        self.assertEqual(report["httpResponses"], self.phone.responses)
        self.assertTrue(report["serverClosed"])

    def test_device_intent_mode_uses_only_device_endpoint(self):
        with ac.controlled_site(**self.kw, device_http=self.bin, device_http_pin=self.bin_pin) as site:
            self.assertIn("127.0.0.1:33491/nova-landing-", site.check_target())
            self.pages[-1]["url"] = site.url
        self.assert_no_host_http()
        self.cdp.assert_not_called()

    def test_device_arg_pair_and_helper_pin_are_required_before_adb(self):
        for args in (dict(device_http=self.bin), dict(device_http_pin=self.bin_pin),
                     dict(device_http=self.bin, device_http_pin="0" * 64)):
            with self.assertRaises(ac.MobileWebError):
                with ac.controlled_site(**self.kw, **args):
                    self.fail()
        self.adb.assert_not_called()
        self.device_site.assert_not_called()
        self.assert_no_host_http()

    def test_device_preserves_a_previous_receipt(self):
        self.phone_report.write_bytes(b"previous")
        with self.assertRaisesRegex(ac.MobileWebError, "overwrite"):
            with ac.controlled_site(**self.kw, device_http=self.bin, device_http_pin=self.bin_pin):
                self.fail()
        self.assertEqual(self.phone_report.read_bytes(), b"previous")
        self.adb.assert_not_called()
        self.device_site.assert_not_called()

    def test_device_setup_error_never_falls_back_to_reverse(self):
        self.device_site.side_effect = ac.MobileWebError("device start failed")
        with self.assertRaisesRegex(ac.MobileWebError, "device start failed"):
            with ac.controlled_site(**self.kw, device_http=self.bin, device_http_pin=self.bin_pin):
                self.fail()
        self.assert_no_host_http()
        self.assertFalse(self.out.exists())
        self.assertFalse(self.state()["completed"])

    def test_device_invalid_port_unwinds_and_never_opens_page(self):
        self.phone.port = True
        with self.assertRaisesRegex(ac.MobileWebError, "invalid device loopback port"):
            with ac.controlled_site(**self.kw, device_http=self.bin, device_http_pin=self.bin_pin):
                self.fail()
        self.assert_no_host_http()
        self.assertEqual(self.state()["cleanup"], {"server": "ok"})
        self.assertEqual(len(self.pages), 1)

    def test_device_missing_confirmation_rejects_the_capture(self):
        self.cleaned = 1  # Truthy is not an explicit JSON boolean confirmation.
        with self.assertRaisesRegex(ac.MobileWebError, "unconfirmed cleanup"):
            with ac.controlled_site(**self.kw, device_http=self.bin, device_http_pin=self.bin_pin) as site:
                self.pages[-1]["url"] = site.url
        self.assert_no_host_http()
        self.assertFalse(self.out.exists())
        self.assertEqual(self.state()["cleanup"]["server"], "MobileWebError")

    def test_device_report_must_match_live_confirmation_with_types(self):
        self.disk_override["cleaned"] = 1
        with self.assertRaisesRegex(ac.MobileWebError, "unconfirmed cleanup"):
            with ac.controlled_site(**self.kw, device_http=self.bin, device_http_pin=self.bin_pin) as site:
                self.pages[-1]["url"] = site.url
        self.assert_no_host_http()
        self.assertNotIn("deviceHttpReportSha256", self.state())
        self.assertFalse(self.out.exists())

    def test_device_report_cannot_describe_a_different_phone(self):
        self.summary_override["deviceId"] = "another"
        with self.assertRaisesRegex(ac.MobileWebError, "unconfirmed cleanup"):
            with ac.controlled_site(**self.kw, device_http=self.bin, device_http_pin=self.bin_pin) as site:
                self.pages[-1]["url"] = site.url
        self.assert_no_host_http()
        self.assertNotIn("deviceHttpReportSha256", self.state())
        self.assertFalse(self.out.exists())

    def test_device_cleanup_failure_preserves_first_failure_and_late_responses(self):
        self.shutdown_error = True
        with self.assertRaisesRegex(RuntimeError, "original") as exc:
            with ac.controlled_site(**self.kw, device_http=self.bin, device_http_pin=self.bin_pin):
                raise RuntimeError("original")
        self.assert_no_host_http()
        self.assertIn("server", str(exc.exception.__notes__))
        self.assertEqual(self.state()["incompleteCapture"]["httpResponses"], self.phone.responses)
        self.assertFalse(self.out.exists())

    def test_cdp_acquires_two_fresh_offline_pages_without_intents(self):
        self.kw.pop("launch")
        with ac.controlled_site(**self.kw) as site:
            self.assertEqual(site.check_target(), self.created[0])
            self.assertEqual(site.landing_url, self.created[0])
            self.pages[-1]["url"] = site.url
            self.launch_id = "blank"
            with site.background_page() as other:
                self.assertEqual(other.check_target(), self.created[1])
                self.assertNotEqual(site.target, other.target)
                self.assertNotEqual(site.landing_url, other.landing_url)
            self.assertEqual(site.check_target(), site.url)
            self.responses.append({"path": "index.html"})
        self.assertEqual(len(self.created), 2)
        self.assertEqual(len(self.pages), 1)
        self.assertEqual(self.state()["launch"], "cdp")
        self.assertEqual(self.state()["target"], "new")
        self.assertEqual(self.state()["backgrounds"][0]["target"], "blank")
        self.assertEqual(self.state()["reverse"], self.state()["server"])
        self.assertTrue(self.state()["backgrounds"][0]["restored"])
        self.assertEqual(self.cdp.call_count, 2)
        self.browser.start.assert_not_called()
        self.assertNotIn("am", [c.args[0][6] for c in self.adb.call_args_list if len(c.args[0]) > 6])

    def test_no_running_chrome_no_cdp_or_implicit_launch(self):
        self.kw.pop("launch")
        self.chrome_running = False
        with self.assertRaisesRegex(ac.MobileWebError, "existing Chrome"):
            with ac.controlled_site(**self.kw):
                self.fail()
        self.cdp.assert_not_called()
        self.assertEqual(len(self.pages), 1)
        self.assertFalse(self.out.exists())
        self.assertFalse(self.reverse)

    def test_unadvertised_protocol_creates_nothing(self):
        self.kw.pop("launch")
        self.protocol["domains"] = []
        with self.assertRaisesRegex(ac.MobileWebError, "does not advertise"):
            with ac.controlled_site(**self.kw):
                self.fail()
        self.assertFalse(self.created)
        self.assertEqual(len(self.pages), 1)
        self.cdp.assert_not_called()

    def test_changed_forward_port_or_browser_path_not_followed(self):
        self.kw.pop("launch")
        self.version["webSocketDebuggerUrl"] = "ws://127.0.0.1:2023/devtools/browser"
        with self.assertRaisesRegex(ac.MobileWebError, "unexpected browser endpoint"):
            with ac.controlled_site(**self.kw):
                self.fail()
        self.cdp.assert_not_called()
        self.assertFalse(self.created)
        self.assertFalse(self.reverse)

    def test_ambiguous_creation_timeout_not_retried(self):
        self.kw.pop("launch")
        self.new_target = TimeoutError("response lost")
        with self.assertRaises(TimeoutError):
            with ac.controlled_site(**self.kw):
                self.fail()
        self.assertEqual(len(self.created), 1)
        self.assertEqual(len(self.pages), 1)
        self.assertTrue(self.state()["createRequested"])
        self.assertNotIn("target", self.state())
        self.assertFalse(self.reverse)
        self.assertEqual(self.forward, {"tcp:3022": "localabstract:existing"})

    def test_conflicting_cdp_id_and_marked_page_are_left_alone(self):
        self.kw.pop("launch")
        self.new_target = "wrong"
        with self.assertRaisesRegex(ac.MobileWebError, "target ID differs"):
            with ac.controlled_site(**self.kw):
                self.fail()
        self.assertEqual(len(self.created), 1)
        self.assertEqual([page["id"] for page in self.pages], ["old", "new"])
        self.assertEqual(self.state()["target"], "wrong")
        self.assertNotIn("tab", self.state()["cleanup"])

    def test_cdp_id_of_prior_page_is_not_claimed(self):
        self.kw.pop("launch")
        self.new_target = "old"
        with self.assertRaisesRegex(ac.MobileWebError, "reused"):
            with ac.controlled_site(**self.kw):
                self.fail()
        self.assertEqual([page["id"] for page in self.pages], ["old", "new"])
        self.assertNotIn("target", self.state())
        self.assertNotIn("tab", self.state()["cleanup"])

    def test_preexisting_identical_reverse_is_never_modified(self):
        self.reverse["tcp:2001"] = "tcp:2001"
        with self.assertRaisesRegex(ac.MobileWebError, "already in use"):
            with ac.controlled_site(**self.kw):
                self.fail()
        self.assertEqual(self.reverse, {"tcp:2001": "tcp:2001"})
        self.assertEqual(self.state()["cleanup"], {"server": "ok"})
        self.assertFalse(self.out.exists())

    def test_missing_reverse_after_no_rebind_prevents_launch(self):
        self.drop_reverse = True
        with self.assertRaisesRegex(ac.MobileWebError, "registration missing"):
            with ac.controlled_site(**self.kw):
                self.fail()
        self.assertEqual(len(self.pages), 1)
        self.assertFalse(self.out.exists())
        self.devtools.assert_not_called()

    def test_cold_chrome_and_controller_failure_closes_only_landing(self):
        self.chrome_running = False
        with self.assertRaisesRegex(RuntimeError, "original"):
            with ac.controlled_site(**self.kw):
                raise RuntimeError("original")
        self.assertFalse(self.out.exists())
        self.assertEqual([p["id"] for p in self.pages], ["old"])
        self.assertEqual(self.state()["failure"], "RuntimeError")
        self.assertTrue(self.state()["incompleteCapture"]["serverClosed"])

    def test_renavigated_tab_never_closed(self):
        with self.assertRaises(ac.MobileWebError):
            with ac.controlled_site(**self.kw) as site:
                self.pages[-1]["url"] = site.url + "changed"
                site.activate()
        self.assertEqual(self.state()["cleanup"]["tab"], "MobileWebError")
        self.assertEqual(len(self.pages), 2)
        self.assertFalse(self.out.exists())
        self.assertNotIn("tcp:2022", self.forward)
        self.assertFalse(self.reverse)

    def test_background_uses_separate_owned_tab_and_restores_game(self):
        with ac.controlled_site(**self.kw) as site:
            self.pages[-1]["url"] = site.url
            self.launch_id = "blank"
            with site.background_page() as other:
                self.assertNotEqual(site.target, other.target)
                self.assertEqual(other.url.split("#")[0], site.landing_url)
                self.assertNotEqual(site.url.split("#")[1], other.url.split("#")[1])
                self.assertEqual(site.check_target(), site.url)
                self.assertEqual(other.check_target(), other.url)
                with self.assertRaises(ac.MobileWebError):
                    with site.background_page():
                        self.fail()
            self.assertEqual([p["id"] for p in self.pages], ["old", "new"])
            self.devtools.assert_any_call(2022, "activate/new")
        self.assertEqual([p["id"] for p in self.pages], ["old"])
        self.assertTrue(self.state()["backgrounds"][0]["restored"])
        self.assertFalse(self.responses)

    def test_navigated_background_tab_is_not_closed(self):
        with self.assertRaises(ac.MobileWebError):
            with ac.controlled_site(**self.kw) as site:
                self.pages[-1]["url"] = site.url
                self.launch_id = "blank"
                with site.background_page():
                    self.pages[-1]["url"] = "https://private.invalid/personal"
        self.assertEqual([p["id"] for p in self.pages], ["old", "blank"])
        self.assertFalse(self.state()["backgrounds"][0]["closed"])
        self.assertFalse(self.out.exists())

    def test_background_failure_restores_the_test_tab(self):
        with self.assertRaisesRegex(RuntimeError, "failed to hide"):
            with ac.controlled_site(**self.kw) as site:
                self.pages[-1]["url"] = site.url
                self.launch_id = "blank"
                with site.background_page():
                    raise RuntimeError("failed to hide")
        self.assertTrue(self.state()["backgrounds"][0]["restored"])
        self.assertEqual([p["id"] for p in self.pages], ["old"])

    def test_missing_forward_does_not_contact_a_different_browser(self):
        with self.assertRaisesRegex(ac.MobileWebError, "lost Chrome forward"):
            with ac.controlled_site(**self.kw) as site:
                self.pages[-1]["url"] = site.url
                self.forward.pop("tcp:2022")
                self.devtools.reset_mock()
        self.devtools.assert_not_called()
        self.assertFalse(self.out.exists())
        self.assertFalse(self.reverse)

    def test_recycled_target_id_never_closed(self):
        self.launch_id = "old"
        with self.assertRaisesRegex(ac.MobileWebError, "reused"):
            with ac.controlled_site(**self.kw):
                self.fail()
        self.assertNotIn("tab", self.state()["cleanup"])
        self.assertEqual(len(self.pages), 1)

    def test_duplicate_id_or_url_rejected(self):
        page = {"id": "abc", "url": "app", "type": "page"}
        for other in (dict(page, id="other"), dict(page, url="foreign"), dict(page, id="a/b")):
            with self.assertRaises(ac.MobileWebError):
                ac._owned_page([page, other], ("app",))
        self.assertIsNone(ac._owned_page([page], ("unrelated",)))

    def test_mapping_reassignment_preserved(self):
        with self.assertRaisesRegex(ac.MobileWebError, "unconfirmed cleanup"):
            with ac.controlled_site(**self.kw) as site:
                self.pages[-1]["url"] = site.url
                self.reverse["tcp:2001"] = "tcp:9900"
        self.assertEqual(self.state()["cleanup"]["reverse"], "MobileWebError")
        self.assertEqual(self.reverse, {"tcp:2001": "tcp:9900"})
        self.assertFalse(self.out.exists())

    def test_failed_forward_unwinds_only_acquired_resources(self):
        self.error_cmd = ["forward", "--no-rebind"]
        with self.assertRaises(ac.MobileWebError):
            with ac.controlled_site(**self.kw):
                self.fail()
        self.assertEqual(self.state()["cleanup"], {"reverse": "ok", "server": "ok"})
        self.assertFalse(self.reverse)
        self.assertFalse(self.out.exists())

    def test_cleanup_failure_does_not_mask_operation_error(self):
        with self.assertRaisesRegex(KeyError, "operation") as error:
            with ac.controlled_site(**self.kw):
                self.error_cmd = ["forward", "--remove"]
                raise KeyError("operation")
        self.assertIn("forward", str(error.exception.__notes__))
        self.assertEqual(self.state()["cleanup"]["forward"], "MobileWebError")
        self.assertEqual(self.state()["cleanup"]["reverse"], "ok")

    def test_landing_only_cannot_be_accepted(self):
        with self.assertRaisesRegex(ac.MobileWebError, "application URL"):
            with ac.controlled_site(**self.kw):
                pass
        self.assertFalse(self.out.exists())
        self.assertEqual(self.state()["cleanup"]["tab"], "ok")

    def test_refuse_existing_outputs_before_any_adb_command(self):
        for p in (self.side, self.out):
            p.write_bytes(b"keep")
            with self.assertRaises(ac.MobileWebError):
                with ac.controlled_site(**self.kw):
                    self.fail()
            self.assertEqual(p.read_bytes(), b"keep")
            p.unlink()
        self.adb.assert_not_called()

    def test_corrupt_build_rejected_before_adb(self):
        (self.pkg / "app/index.html").write_bytes(b"stale")
        with self.assertRaisesRegex(ac.MobileWebError, "byte mismatch"):
            with ac.controlled_site(**self.kw):
                self.fail()
        self.adb.assert_not_called()
        self.start.assert_not_called()

    def test_incompatible_devices_do_not_open_ports(self):
        cases = [(key, value) for key in ("ro.kernel.qemu", "ro.boot.qemu")
                 for value in ("1", "True", "YES", "on", "y")]
        cases.extend([("ro.product.cpu.abi", "x86"), ("ro.product.cpu.abi", ""),
                      ("ro.hardware", "ranchu"), ("ro.hardware", "GoldFish"),
                      ("ro.product.model", "sdk_gphone64_arm64"), ("ro.product.model", "Virtual Phone")])
        for transport in ({}, dict(device_http=self.bin, device_http_pin=self.bin_pin)):
            for prop, bad in cases:
                with self.subTest(prop=prop, bad=bad, device_http=bool(transport)), patch.dict(self.props, {prop: bad}):
                    with self.assertRaisesRegex(ac.MobileWebError, "physical Android ARM64"):
                        with ac.controlled_site(**self.kw, **transport):
                            self.fail()
        self.device_site.assert_not_called()
        self.start.assert_not_called()
        self.assertFalse(self.out.exists())

    def test_invalid_serial_or_port_rejected(self):
        for serial, port in (("emulator-5554", 5037), ("", 5037), ("abc", -1), ("abc", True)):
            with self.assertRaises(ac.MobileWebError):
                ac.probe_physical_android(Path("adb"), serial, port)
        self.adb.assert_not_called()

    def test_manual_mode_uses_allocated_reverse_only(self):
        with ac.controlled_site(**self.kw, _manual=True) as details:
            self.assertEqual(details["port"], 2001)
            self.assertEqual(self.forward, {"tcp:3022": "localabstract:existing"})
            self.assertIn("tcp:2001", self.reverse)
        self.assertEqual(self.state()["cleanup"], {"reverse": "ok", "server": "ok"})
        self.devtools.assert_not_called()

    def test_landing_and_favicon_not_in_frozen_traffic(self):
        blank = b"<!doctype html><meta charset=utf-8><title>Nova</title>"
        for path, code, expected in (("/landing", 200, blank), ("/favicon.ico", 204, b""),
                                     ("/index.html", 200, b"content")):
            request = Mock(path=path, _landing="/landing", _store={"index.html": b"content"},
                           _lock=ac.threading.Lock(), _log=[], wfile=BytesIO())
            ac._PinnedHandler.do_GET(request)
            request.send_response.assert_called_once_with(code)
            self.assertEqual(request.wfile.getvalue(), expected)
            self.assertEqual(len(request._log), int(path == "/index.html"))


if __name__ == "__main__":
    unittest.main()
