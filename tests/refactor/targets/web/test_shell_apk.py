"""Offline regressions. Consume a sealed APK and use only an in-memory phone."""
import argparse
from hashlib import sha256
from pathlib import Path
import tempfile
import unittest
from unittest import mock

import shell_apk as web


CONNECT = web.connect
SERIAL = "OfflineUnitFixture"
TOKEN = "a" * 32
URL = web.PAGE + TOKEN + "." + web.SITE


class Phone:
    """Deliberately narrow test double. Any unexpected command is a failure."""

    def __init__(self, build):
        self.package = build["package"]
        self.apk = build["files"][web.APK]
        self.path = f"/data/app/~~example_1==/{self.package}-example_2==/base.apk"
        self.uid = 10341
        self.component = self.package + "/" + web.ACTIVITY
        self.on_home = True
        self.foreign = self.installed = False
        self.calls = []
        self.activity_count = 0
        self.final = {}
        self.install_result = "Performing Streamed Install\nSuccess"
        self.ready = {
            "getprop ro.product.model": "22041216C",
            "getprop ro.product.device": "xaga",
            "getprop ro.kernel.qemu": "",
            "getprop ro.boot.qemu": "0",
            "am get-current-user": "0",
            "dumpsys power | grep '^  mWakefulness='": "mWakefulness=Awake",
            "dumpsys window policy | grep 'showing='": "showing=false",
            "pm help | grep -E '^[[:space:]]*-R:'": "-R: disallow replacement of existing application",
            "cmd package resolve-activity --brief --user 0 " + web.HOME_ARGS: web.HOME,
        }

    def count(self, verb):
        return sum(c[0] == verb for c in self.calls)

    def dump(self):
        finished = self.activity_count == 1
        self.activity_count += 1
        row = dict(package=self.package, uid=self.uid, pid=7000, elapsed=self.activity_count * 1000,
                   provider=dict(package="fake.webview", version="1.1", code=1), visible=True,
                   urlSha256=sha256(URL.encode()).hexdigest(), main=True, interruptions=0, blocked=0,
                   opened=int(finished), closed=int(finished), sawBoth=finished)
        if finished:
            row.update(self.final)
        return "NOVA_WEBVIEW_04 " + web.canonical(row).decode()

    def __call__(self, *args):
        self.calls.append(args)
        if args == ("get-serialno",):
            return SERIAL
        if args == ("get-state",):
            return "device"
        if args[:-1] == ("install", "-R", "-t", "--user", "0") and Path(args[-1]).name == web.APK:
            self.installed = True
            return self.install_result
        if args == ("uninstall", "--user", "0", self.package):
            self.installed = False
            return "Success"
        if args[0] != "shell" or len(args) != 2:
            raise AssertionError("unexpected adb command")
        cmd = args[1]
        if cmd in self.ready:
            return self.ready[cmd]
        if cmd.startswith("dumpsys window displays | grep 'mCurrentFocus=' | grep -qF ' u0 "):
            current = "com.miui.home/com.miui.home.launcher.Launcher" if self.on_home else self.component
            return "yes" if not self.foreign and (current + "}'") in cmd else "no"
        if cmd == "pm list packages -u " + self.package:
            return "package:" + self.package if self.installed else ""
        if cmd in ("pm list packages -U " + self.package, "pm list packages -U --user 0 " + self.package):
            return "package:" + self.package + f" uid:{self.uid}"
        if cmd == "pm path --user 0 " + self.package:
            return "package:" + self.path
        if cmd == "sha256sum " + self.path:
            return self.apk + "  " + self.path
        if cmd == f"am start -W --user 0 -n {self.component} --es token {TOKEN}":
            self.on_home = False
            return "Status: ok"
        if cmd == web.HOME_START:
            self.on_home = True
            return "Status: ok"
        if cmd == f"dumpsys activity {self.component} | grep -F 'NOVA_WEBVIEW_04 ' || :":
            return self.dump()
        raise AssertionError("unexpected shell command")


class Offline(unittest.TestCase):
    def setUp(self):
        # Even a regression that bypasses connect() cannot dial ADB in these tests.
        self.enterContext(mock.patch.object(web.socket, "create_connection", side_effect=AssertionError))
        self.enterContext(mock.patch.object(web.subprocess, "Popen", side_effect=AssertionError))
        self.enterContext(mock.patch.object(web.time, "sleep"))
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory(dir=self.work)))
        self.record = web.verify_build(self.build, self.pin)
        self.phone = Phone(self.record)
        self.connect = self.enterContext(mock.patch.object(web, "connect", return_value=self.phone))

    def session(self, name="shell"):
        return web.Shell(self.build, self.root / name, web.ADB, SERIAL, self.pin)

    def test_launch_boundary(self):
        self.assertEqual(web.token_for(URL), TOKEN)
        for url in [URL + ".rival", URL + "\n", URL.replace("http:", "https:"), URL.replace("48628", "48627"),
                    URL.replace("127.0.0.1", "localhost"), URL.replace("/index", "/x/index"),
                    URL.replace("127.0.0.1", "user@127.0.0.1"), URL.replace(TOKEN, TOKEN.upper()),
                    URL.replace(web.SITE, "0" * 64)]:
            with self.subTest(url=url), self.assertRaises(ValueError):
                web.token_for(url)
        with self.assertRaises(ValueError):
            web.Shell(self.build, self.root, "adb", SERIAL, self.pin)
        with self.assertRaises(ValueError), self.session() as device:
            device.open("file:///tmp/client")
        self.connect.assert_not_called()

    def test_mandatory_owner_and_device(self):
        slot = dict(task="RFPORT-REDMI-SLOT", owner="unit", state="Active",
                    resources=["device:" + SERIAL.casefold(), "device:redmi-22041216c", "web-devices"])
        ports = dict(task="RFPORT-REDMI-PORTS", owner="unit", state="Active",
                     resources=["adb:reverse:48628", "tcp:127.0.0.1:48627"])
        web.authorize(SERIAL, [slot, ports])
        for claims in [[], [slot], [ports], [slot, slot, ports], [dict(slot, state="Review"), ports],
                       [slot, dict(ports, owner="other")], [dict(slot, resources=slot["resources"][1:]), ports]]:
            with self.assertRaises(ValueError):
                web.authorize(SERIAL, claims)
        blocked = {"ADB_SERVER_SOCKET": "bad", "ANDROID_SERIAL": "bad", "ANDROID_ADB_SERVER_PORT": "1"}
        with (mock.patch.object(web.subprocess, "check_output", return_value=web.canonical([slot, ports])),
              mock.patch.object(Path, "is_file", return_value=True), mock.patch.dict(web.os.environ, blocked),
              mock.patch.object(web.socket, "create_connection") as connection,
              mock.patch.object(web.subprocess, "run") as run):
            run.return_value = web.subprocess.CompletedProcess([], 0, b"device\n", b"")
            adb = CONNECT(SERIAL)
            self.assertEqual(adb("get-state"), "device")
            self.assertEqual(run.call_args.args[0], [str(web.ADB), "-P", "5037", "-s", SERIAL, "get-state"])
            self.assertFalse(blocked.keys() & run.call_args.kwargs["env"].keys())
            connection.assert_called_once_with(("127.0.0.1", 5037), timeout=2)
            connection.side_effect = ConnectionError()
            with self.assertRaises(RuntimeError):
                adb("get-state")
            run.assert_called_once()

    def test_reject_drift(self):
        with self.assertRaises(ValueError):
            web.verify_build(self.build, "0" * 64)
        with self.assertRaises(ValueError), self.session() as device:
            (device.local / web.APK).write_bytes(b"changed")
            device.open(URL)
        self.assertFalse(self.phone.count("install"))

    def test_before_install(self):
        for name, prop in enumerate(self.phone.ready):
            with self.subTest(prop=prop), mock.patch.dict(self.phone.ready, {prop: "unexpected"}):
                with self.assertRaises(ValueError), self.session(str(name)) as device:
                    device.open(URL)
        self.phone.installed = True
        with self.assertRaises(ValueError), self.session() as device:
            device.open(URL)
        self.assertFalse(self.phone.count("install"))
        self.assertFalse(self.phone.count("uninstall"))

    def test_ambiguous_install_never_removes(self):
        self.phone.install_result = "Failure\nSuccess"
        with self.assertRaises(ValueError), self.session() as device:
            device.open(URL)
        self.assertFalse(self.phone.count("uninstall"))
        self.assertIn(b'"absent":false', (device.out / "session.jsonl").read_bytes())

    def test_foreign_uid_and_apk(self):
        for i, (name, bad) in enumerate([("path", "/data/app/other/base.apk"), ("uid", 1000), ("apk", "0" * 64)]):
            with self.subTest(field=name), mock.patch.object(self.phone, name, bad):
                self.phone.installed = False
                with self.assertRaises(ValueError), self.session(str(i)) as device:
                    device.open(URL)
                self.assertFalse(self.phone.count("uninstall"))
                self.assertTrue(self.phone.on_home)
                self.assertIn(b'"step":"retained"', (device.out / "session.jsonl").read_bytes())

    def test_install_receipt_write_fails(self):
        device = self.session()
        record = device.record

        def fault(step, **fields):
            if step == "installed":
                raise OSError("no space")
            record(step, **fields)

        with self.assertRaises(OSError), mock.patch.object(device, "record", fault), device:
            device.open(URL)
        self.assertEqual(self.phone.count("uninstall"), 1)
        self.assertFalse(self.phone.installed)

    def test_identity_drift_refuses_cleanup(self):
        for i, (name, change) in enumerate([("uid", 10017), ("apk", "0" * 64),
                                            ("path", self.phone.path.replace("example", "different"))]):
            self.phone = self.connect.return_value = Phone(self.record)
            with self.subTest(field=name), self.assertRaises(ValueError), self.session(str(i)) as device:
                device.open(URL)
                setattr(self.phone, name, change)
            self.assertFalse(self.phone.count("uninstall"))
            self.assertFalse(self.phone.on_home)

    def test_failed_workload_cleanup(self):
        with self.assertRaises(TimeoutError), self.session() as device:
            device.open(URL)
            raise TimeoutError("fixture")
        self.assertEqual(self.phone.count("uninstall"), 1)
        self.assertTrue(self.phone.on_home)
        with self.assertRaises(ValueError):
            web.verify_session(device.out)

    def test_other_foreground(self):
        with self.assertRaises(ValueError), self.session() as device:
            device.open(URL)
            self.phone.foreign = True
            raise ValueError("fixture")
        self.assertFalse(self.phone.on_home)
        self.assertEqual(self.phone.count("uninstall"), 1)

    def test_lost_focus_or_rival_fails(self):
        for i, final in enumerate([dict(interruptions=1), dict(visible=False), dict(main=False), dict(blocked=1),
                                   dict(opened=2), dict(sawBoth=False), dict(closed=0), dict(pid=7001),
                                   dict(urlSha256="a" * 64), dict(provider=dict(package="x.y", version="1", code=19))]):
            self.phone = self.connect.return_value = Phone(self.record)
            self.phone.final = final
            with self.subTest(change=final), self.assertRaises(ValueError), self.session(str(i)) as device:
                device.open(URL)
            self.assertEqual(self.phone.count("uninstall"), 1)

    def test_roundtrip(self):
        with self.session() as device:
            device.open(URL)
        item = web.verify_session(device.out)
        self.assertEqual(item["buildPin"], self.pin)
        self.assertEqual(item["windows"], 2)
        self.assertTrue(item["cleanup"])
        self.assertFalse(self.phone.installed)
        evidence = device.out / "session.jsonl"
        data = evidence.read_bytes()
        for secret in (SERIAL, TOKEN, URL):
            self.assertNotIn(secret.encode(), data)
        for line in data.splitlines(keepends=True):
            evidence.write_bytes(data.replace(line, b""))
            with self.assertRaises(ValueError):
                web.verify_session(device.out)
        evidence.write_bytes(data.replace(b'"sawBoth":true', b'"sawBoth":false'))
        with self.assertRaises(ValueError):
            web.reconstruct(device.out)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--work", type=Path, required=True)
    args = parser.parse_args()
    Offline.build, Offline.pin, Offline.work = args.build, args.pin, web.fresh(args.work)
    unittest.main(argv=[__file__], verbosity=2)
