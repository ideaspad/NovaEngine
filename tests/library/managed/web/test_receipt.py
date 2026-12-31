"""Validator regressions only. Actual target acceptance requires run_web.py."""
from contextlib import ExitStack
import json
from pathlib import Path
from types import SimpleNamespace
import tempfile
import unittest
from unittest.mock import call, patch

import run_web
from run_web import validate


def sample():
    prefix = "V04 OK vectors=22 staleCallbacks=0 callbacks=1 pointerBits=32 batch=40 result=12 instance="
    return dict(ok=True, frames=[101.5, 120.0], browser="Chrome/159", before=33554432,
                after=56950784, detached=True, readback=90,
                results=[prefix + "1/1->1/2\n", prefix + "1/3->1/4\n"])


class TestReceipt(unittest.TestCase):
    def test_platform_requires_chrome_and_unambiguous_mobile_identity(self):
        for browser, mobile in (
                ("Windows NT HeadlessChrome/159 Android", True),
                ("notAndroid Chrome/151", True), ("Android Chrome/151 Edg/151", True),
                ("Android Chrome/151 Chrome/152", True), ("Android Chrome/151 WOW64", True),
                ("Android Firefox/123", True), ("Android Chrome/151 EdgA/150", True),
                ("Android Chrome/151; wv)", True), ("iPhone Chrome/151", False),
                ("iPad Mobile/15E148 Safari/604.1", False)):
            with self.subTest(browser=browser), self.assertRaises(RuntimeError):
                validate(dict(sample(), browser=browser), android=mobile)
        for serial in ("", "bad serial", "EMULATOR-5554", "desktop"):
            with self.subTest(serial=serial), self.assertRaises(RuntimeError):
                validate(dict(sample(), browser="Android Chrome/151", target=serial), android=True)

    def test_offline_replay_binds_manifest_response_and_android_probe(self):
        with tempfile.TemporaryDirectory() as folder, patch.object(run_web, "run_browser", side_effect=AssertionError):
            root = Path(folder)
            site = root / "publish/wwwroot"
            (site / "_framework").mkdir(parents=True)
            for name in ("index.html", "main.js", "_framework/dotnet.js", "_framework/dotnet.native.wasm"):
                (site / name).write_bytes(name.encode())
            run_web.save(root / "manifest.json", run_web.manifest(site))
            pin = run_web.digest(root / "manifest.json")
            for serial in (None, "PHONE"):
                run = root / ("run-" + (serial or "desktop"))
                run.mkdir()
                response = dict(sample(), diagnostics=[], startupMs=32.5)
                if serial:
                    response["browser"] = "Android Chrome/151.0.0.0"
                else:
                    response["browser"] = "Windows NT HeadlessChrome/159.0.0.0 Edg/159.0.0.0"
                run_web.save(run / "response.json", response)
                report = dict(response, target=serial or "desktop", manifest=pin)
                if serial:
                    device = dict(deviceId=serial, deviceModel="phone", abi="arm64-v8a",
                                  osVersion="Android 14", browserVersion="151.0.7922.71")
                    android = run / "android.json"
                    run_web.save(android, dict(serial=serial, device=device))
                    report["androidSha256"] = run_web.digest(android)
                file = run / "receipt.json"
                run_web.save(file, report)
                receipt_pin = run_web.digest(file)

                def replay():
                    return run_web.verify_receipt(root, pin, file, receipt_pin, serial)

                checked = replay()
                self.assertEqual(checked["deviceExecution"], "not_run")
                self.assertEqual(checked["platform"], "android-chrome" if serial else "desktop")
                self.assertEqual(checked["userAgent"], response["browser"])
                mutations = [dict(diagnostics=["FAIL"]), dict(startupMs=-1), dict(startupMs=False),
                             dict(readback=90.0), dict(error="late failure"), dict(frames=[0, 2**55])]
                if not serial:
                    mutations.extend((dict(browser="Chrome/159"), dict(browser="Windows NT Chrome/159 Mobi")))
                for mutation in mutations:
                    with self.subTest(serial=serial, change=mutation), self.assertRaises(RuntimeError):
                        run_web.save(run / "response.json", dict(response, **mutation))
                        run_web.save(file, dict(report, **mutation))
                        run_web.verify_receipt(root, pin, file, run_web.digest(file), serial)
                run_web.save(run / "response.json", response)
                run_web.save(file, report)
                with self.assertRaises((RuntimeError, ValueError)):
                    run_web.verify_receipt(root, pin, file, receipt_pin, None if serial else "PHONE")
                for bad_manifest, bad_receipt in (("f" * 64, receipt_pin), (pin, "0" * 64)):
                    with self.assertRaises(ValueError):
                        run_web.verify_receipt(root, bad_manifest, file, bad_receipt, serial)
                (site / "index.html").write_bytes(b"changed")
                with self.assertRaisesRegex(RuntimeError, "files changed"):
                    replay()
                (site / "index.html").write_bytes(b"index.html")
                run_web.save(run / "response.json", dict(response, before=float(response["before"])))
                with self.assertRaisesRegex(RuntimeError, "raw browser response"):
                    replay()
                run_web.save(run / "response.json", response)
                if serial:
                    for browser in (None, [], "", "Android HeadlessChrome/151", "Android Chrome/151 Edg/151",
                                    "Android iPhone Chrome/151", "Android Chrome/151 Chrome/150"):
                        with self.subTest(browser=browser), self.assertRaises(RuntimeError):
                            run_web.check_android_record(dict(serial=serial, device=device),
                                                         dict(report, browser=browser))
                    for change in (dict(abi="x86"), dict(deviceId="other"), dict(deviceModel="cuttlefish"),
                                   dict(browserVersion="152.0.0.1")):
                        with self.assertRaises(RuntimeError):
                            run_web.check_android_record(dict(serial=serial, device=dict(device, **change)), report)
                    run_web.save(android, dict(serial=serial, device=dict(device, abi="x86")))
                    with self.assertRaises(ValueError):
                        replay()
                    run_web.save(android, dict(serial=serial, device=device))
                self.assertEqual(replay()["status"], "MATCHED_OFFLINE_ONLY")

    def test_optional_archive_pin_rechecks_the_archived_probe_sources(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            inputs = root / "sources.json"
            sources = {}
            for rel in run_web.probe_sources() + [
                    Path("engine/library/public/nova/runtime.hpp"), Path("engine/library/src/runtime.cpp")]:
                file = root / "source" / rel
                file.parent.mkdir(parents=True, exist_ok=True)
                file.write_bytes(rel.as_posix().encode())
                sources[rel.as_posix().replace("/", "\\")] = run_web.digest(file)
            run_web.save(inputs, sources)
            pin = run_web.digest(inputs)
            self.assertEqual(run_web.verify_sources(root, pin), len(sources))
            with self.assertRaises(ValueError):
                run_web.verify_sources(root, "0" * 64)
            file.write_bytes(b"drift")
            with self.assertRaisesRegex(RuntimeError, "source changed"):
                run_web.verify_sources(root, pin)
            file.write_bytes(rel.as_posix().encode())
            for bad in (dict(sources, **{"../escape": pin}), dict(sources, **{rel.as_posix(): pin}), {}):
                run_web.save(inputs, bad)
                with self.assertRaises(RuntimeError):
                    run_web.verify_sources(root, run_web.digest(inputs))
            run_web.save(inputs, sources)
            self.assertEqual(run_web.verify_sources(root, pin), len(sources))

    def test_reject_then_recover(self):
        for change in [
                dict(ok=1), dict(before=-2, after=-1), dict(after=33554432),
                dict(after=56950785), dict(after=2**33), dict(detached="false"),
                dict(detached=False), dict(readback=0), dict(frames=[0, 0]),
                dict(frames=[0, float("inf")]), dict(frames=[1]), dict(results=[]),
                dict(browser="Android Chrome/151"), dict(syntheticControlOnly=0), dict(syntheticControlOnly=True)]:
            with self.subTest(change=change):
                with self.assertRaises(RuntimeError):
                    validate({**sample(), **change}, android=False)
                validate(sample(), android=False)
        validate({**sample(), "browser": "Android Chrome/151"}, android=True)

    def test_transport(self):
        for original, replacement in [
                ("callbacks=1", "callbacks=10"), ("pointerBits=32", "pointerBits=64"),
                ("batch=40", "batch=48"), ("result=12", "result=11"), ("vectors=22", "vectors=1"),
                ("staleCallbacks=0", "staleCallbacks=1"), ("V04 OK", "failed V04 OK"),
                ("1/4", "1/0"), ("1/4", "1/1"), ("1/4", "1/4294967296")]:
            with self.subTest(replacement=replacement):
                bad = sample()
                bad["results"][1] = bad["results"][1].replace(original, replacement)
                with self.assertRaises(RuntimeError):
                    validate(bad, android=False)
                validate(sample(), android=False)


class TestAndroidTab(unittest.TestCase):
    def test_physical_gate_precedes_mapping(self):
        properties = {"ro.product.model": "Phone", "ro.hardware": "qcom", "ro.product.cpu.abi": "arm64-v8a",
                      "ro.build.version.release": "14", "ro.kernel.qemu": "", "ro.boot.qemu": "0"}
        args = SimpleNamespace(adb="mock-adb", android_serial="PHONE", adb_port=5037)
        for prop, value in (("ro.kernel.qemu", "true"), ("ro.boot.qemu", "1"), ("ro.hardware", "goldfish"),
                            ("ro.product.cpu.abi", "x86_64"), ("ro.boot.qemu", None)):
            def mock_command(command, **kwargs):
                if command[-1] == "get-state":
                    return SimpleNamespace(returncode=0, stdout=b"device")
                self.assertEqual(command[-3:-1], ["shell", "getprop"])
                result = value if command[-1] == prop else properties[command[-1]]
                return SimpleNamespace(returncode=int(result is None), stdout=(result or "").encode())

            with self.subTest(prop=prop), ExitStack() as cleanup:
                with patch.object(run_web.subprocess, "run", side_effect=mock_command), \
                        patch.object(run_web.subprocess, "check_output", side_effect=AssertionError):
                    with self.assertRaises(ValueError):
                        run_web.start_android(args, 1234, "test", cleanup, None)

    url = "http://127.0.0.1:1234/index.html#probe"
    tab = {"id": "own", "type": "page", "url": url}

    def test_navigated_or_unconfirmed(self):
        for snapshot in [
                [], [{"id": "own", "type": "page", "url": "about:blank"}],
                [{**self.tab, "url": self.url + "-other"}],
                [{**self.tab, "id": "replacement"}], [{**self.tab, "type": "worker"}],
                [self.tab, {**self.tab, "id": "duplicate"}],
                [self.tab, {**self.tab, "url": "about:blank"}], [None]]:
            with self.subTest(snapshot=snapshot), patch.object(run_web, "chrome_request") as request:
                request.return_value = json.dumps(snapshot)
                with self.assertRaisesRegex(RuntimeError, "No close attempted"):
                    run_web.close_probe_tab(123, "own", self.url)
                request.assert_called_once_with(123, "GET", "list")

    def test_recheck_lost_then_fresh_match(self):
        with patch.object(run_web, "chrome_request") as request:
            request.side_effect = [OSError(), json.dumps([self.tab]), b"Target is closing"]
            with self.assertRaisesRegex(RuntimeError, "No close attempted"):
                run_web.close_probe_tab(123, "own", self.url)
            run_web.close_probe_tab(123, "own", self.url)
            self.assertEqual(request.call_args_list, [
                call(123, "GET", "list"), call(123, "GET", "list"), call(123, "GET", "close/own")])


if __name__ == "__main__":
    unittest.main()
