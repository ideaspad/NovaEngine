"""CPU-only RFPORT-02 transcript tests. No ADB executable, server or phone is used."""
from __future__ import annotations

from contextlib import redirect_stdout
from copy import deepcopy
import base64
from io import StringIO
from itertools import count
import json
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import phone as p
from device import GENERATIONS
from run import EXPECTED, POINTS


SERIAL = "FAKE_USB_SERIAL"
SLOT_OWNER = "test-owner"
PACKAGE = "org.novaengine.rfport02.runabcdef1234567890"
APK_PATH = f"/data/app/~~x_1=/{PACKAGE}-fixture==/base.apk"


def dummy_build(run):
    (run / "client.apk").write_bytes(b"test input only")
    fixed = {name: p.sha(name.encode()) for name in p.FIXED}
    offers = {}
    for version in ("B", "Missing", "B2"):
        folder = run / "offers" / version
        folder.mkdir(parents=True)
        for name in ("manifest.json", "manifest.sig", "Rule.dll", "Eligibility.dll"):
            key = version + "/" + name
            payload = (key if key != "B2/Rule.dll" else "B/Rule.dll").encode() + b"\x00\r\n\x1a" + bytes(range(256))
            (folder / name).write_bytes(payload)
            offers[key] = p.sha(payload)
    return dict(package=PACKAGE, apk=p.digest(run / "client.apk"), audit=dict(certificate="1" * 64),
                fixed=fixed, offers=offers, target="android-arm64", runtime="10.0.16")


class StandIn:
    def __init__(self, build, fault=None):
        self.build = build
        self.fault = fault
        self.calls = []
        self.writes = []
        self.files = {"files/fixed/" + k: v for k, v in build["fixed"].items()}
        self.installed = False
        self.pid = None
        self.boot = self.event = 0
        self.nonce = None
        self.probed = False
        self.home = True
        self.inbox = False

    def __call__(self, serial, run, args, data):
        if serial != SERIAL:
            raise AssertionError("wrong test serial")
        self.calls.append(args)
        if (self.fault in ("no-run-as", "late-uid", "late-path", "late-sha", "late-process",
                           "foreign-refusal", "mixed-refusal")
                and args == ("shell", "-T", "run-as", PACKAGE, "id", "-u")):
            self.probed = True
            if self.fault == "late-process":
                self.pid = 2100
            tail = {"foreign-refusal": ": another.package", "mixed-refusal": "\nUnknown package"}
            message = "run-as: package not debuggable" + tail.get(self.fault, ": " + PACKAGE) + "\n"
            return subprocess.CompletedProcess(args, 1, b"", message.encode())
        text, code = self.answer(args, data)
        return subprocess.CompletedProcess(args, code, text.encode(), b"")

    def receipt(self):
        i = self.event
        self.event += 1
        version, step, reason, staged, error = p.SEQUENCE[i]
        module = self.build["fixed"]["baseline/Rule.dll"] if version == "A" else self.build["offers"][version + "/Rule.dll"]
        attempt = f"00000000-0000-4000-8000-{i:012x}" if i in (6, 10, 17) else None
        record = dict(nonce=self.nonce, pid=self.pid, step=step, reason=reason, version=version, module=module,
                      rawRid="unknown", os="Android (API level 34)", android=True, androidPlatform=True, linux=False,
                      osArchitecture="Arm64", processArchitecture="Arm64", framework=".NET 10.0.16",
                      target="android-arm64", runtime="10.0.16", entry="Business.Reward", error=error, points=POINTS,
                      generation=GENERATIONS[i], attempt=attempt,
                      staged=self.build["offers"][staged + "/manifest.json"] if staged else None,
                      allowed=[] if version == "Missing" else EXPECTED["A" if version == "A" else "B"])
        if self.fault == "wrong-pid" and i == 2:
            record["pid"] += 1
        if self.fault == "wrong-platform":
            record["androidPlatform"] = False
        if step == "resume":
            self.inbox = False
        return json.dumps(record)

    def journal(self, next_file):
        offers = self.build["offers"]
        current = self.boot >= 8
        slot = dict(DirectoryId="22222222-1111-4000-8000-000000000000",
                    Manifest=offers["B2/manifest.json" if current else "B/manifest.json"])
        pending = not current and not next_file
        record = dict(Generation=9 if current else (5 if pending else 6),
                      Current=None if pending else slot, Previous=None, Pending=slot if pending else None,
                      Attempt="00000000-0000-4000-8000-00000000000a" if pending else None,
                      Quarantined=[offers["Missing/manifest.json"]] + ([offers["B/manifest.json"]] if current else []))
        if self.fault == "bad-journal" and next_file:
            record["Generation"] = 7
        return json.dumps(record)

    def answer(self, args, data):
        fault = self.fault
        if args == ("get-serialno",):
            return ("OTHER_USB" if fault == "serial" else SERIAL), 0
        if args == ("get-state",):
            return "device", 0
        if args == ("install", "-R", "-t", "--user", "0", "client.apk"):
            if fault == "race":
                return "Failure [INSTALL_FAILED_ALREADY_EXISTS]", 1
            self.installed = True
            return "Performing Streamed Install\nSuccess\n", 0
        if args == ("uninstall", "--user", "0", PACKAGE):
            self.installed = fault == "retained"
            return "Success", 0
        if args[:2] != ("shell", "-T"):
            raise AssertionError("unexpected transport")
        cmd = args[2:]
        if cmd == ("base64", "-d"):
            if fault == "no-decoder":
                return "", 1
            return base64.b64decode(data, validate=True).decode("ascii"), 0
        if cmd[0] == "getprop":
            props = {"ro.product.device": "wrong" if fault == "device" else "xaga",
                     "ro.product.model": "other" if fault == "model" else "22041216C",
                     "ro.product.cpu.abi": "x86_64" if fault == "abi" else "arm64-v8a",
                     "ro.kernel.qemu": "1" if fault == "emulator" else "",
                     "ro.boot.qemu": "0", "ro.build.version.sdk": "33" if fault == "sdk" else "34"}
            return props[cmd[1]], 0
        if cmd == ("am", "get-current-user"):
            return ("10" if fault == "user" else "0"), 0
        if cmd == (p.AWAKE,):
            return ("mWakefulness=Asleep" if fault == "asleep" else "  mWakefulness=Awake"), 0
        if cmd == (p.UNLOCKED,):
            return ("showing=true" if fault == "locked" else "      showing=false"), 0
        if cmd == (p.NO_REPLACE,):
            return ("" if fault == "replace" else "      -R: disallow replacement of existing application"), 0
        if cmd[:3] == ("cmd", "package", "resolve-activity"):
            return ("unknown" if fault == "launcher" else p.LAUNCHER), 0
        if cmd[0].startswith("if dumpsys window displays"):
            ok = ("com.miui.home/" in cmd[0]) == self.home and fault != "no-focus"
            return ("yes" if ok else "no"), 0
        if cmd == ("pm", "list", "packages", "-u", PACKAGE):
            return ("package:" + PACKAGE if self.installed or fault == "occupied" else ""), 0
        if cmd[:4] == ("pm", "list", "packages", "-U"):
            listing = f"package:{PACKAGE} uid:10577"
            if fault == "multiple-users":
                listing += f"\npackage:{PACKAGE} uid:1010577"
            if (fault == "uid" and self.boot) or (fault == "late-uid" and self.probed):
                listing = f"package:{PACKAGE} uid:10766"
            return listing, 0
        if cmd == ("pm", "path", "--user", "0", PACKAGE):
            path = APK_PATH.replace("fixture", "different") if fault == "late-path" and self.probed else APK_PATH
            return "package:" + path, 0
        if cmd == ("sha256sum", APK_PATH.replace("fixture", "different")):
            return self.build["apk"] + "  " + cmd[1], 0
        if cmd == ("sha256sum", APK_PATH):
            changed = (fault == "late-sha" and self.probed) or fault == "wrong-apk" or (fault == "replaced" and self.boot)
            return ("0" * 64 if changed else self.build["apk"]) + "  " + APK_PATH, 0
        if cmd == ("pidof", PACKAGE):
            return (str(self.pid), 0) if self.pid else ("", 1)
        if cmd == ("am", "force-stop", "--user", "0", PACKAGE):
            self.pid = None
            self.home = True
            return "", 0
        if cmd[:5] == ("am", "start", "-W", "--user", "0"):
            target = cmd[cmd.index("-n") + 1]
            if target == p.LAUNCHER:
                self.home = True
            elif target == PACKAGE + "/" + p.COMPONENT:
                self.home = False
                nonce = cmd[cmd.index("run") + 1]
                if not self.pid:
                    self.boot += 1
                    self.pid = 2001 + self.boot
                    self.nonce = nonce
                if nonce != self.nonce or ("hold" in cmd) != (self.boot == 5):
                    raise AssertionError("unexpected launch")
            else:
                raise AssertionError("unexpected activity target")
            return "Status: ok\nComplete\n", 0
        if len(cmd) == 1:
            cmd = tuple(shlex.split(cmd[0]))
        if cmd[:2] != ("run-as", PACKAGE):
            raise AssertionError("non-private file operation")
        op = cmd[2:]
        if op == ("id", "-u"):
            return ("12345" if fault == "wrong-run-as" else "10577"), 0
        if op == ("mkdir", "-p", "files"):
            return "", 0
        if op == ("mkdir", "files/inbox"):
            self.inbox = True
            self.files = {k: v for k, v in self.files.items() if not k.startswith("files/inbox/")}
            return "", 0
        if op[:2] == ("sh", "-c"):
            command = op[2]
            if command.startswith("umask 077"):
                path = command.split(" > ")[-1]
                if fault == "no-marker" and path == p.MARKER:
                    return "", 1
                if command != f"umask 077 && set -C && base64 -d > {path}" or path in self.files:
                    raise AssertionError("unsafe write")
                # Reproduce the text-mode behavior observed on Windows.
                transmitted = data.replace(b"\r\n", b"\n").split(b"\x1a")[0]
                payload = base64.b64decode(transmitted, validate=True)
                if data != base64.b64encode(payload):
                    raise AssertionError("noncanonical stdin")
                self.writes.append((path, data, payload))
                if fault == "wrong-private-digest" and path == "files/inbox/Rule.dll":
                    payload = payload.replace(b"\r\n", b"\n").split(b"\x1a")[0]
                self.files[path] = p.sha(payload)
                return "", 0
            if command.startswith("test ! -e"):
                path = command.split()[3]
                if path == p.MARKER and fault == "stale-marker":
                    return "", 1
                stale = fault == "stale-inbox" and self.boot == 8
                exists = self.inbox or stale if path == "files/inbox" else path in self.files
                return "", int(exists)
            if command.startswith("if [ -f files/failure.txt"):
                if fault == "entry-crash":
                    return "FAILED\nprivate error", 0
                if self.nonce not in command:
                    raise AssertionError("stale receipt requested")
                return self.receipt(), 0
        if op[0] == "sha256sum":
            if fault == "changed-marker" and op[1] == p.MARKER and self.boot:
                return "0" * 64 + "  " + p.MARKER, 0
            return "\n".join(self.files[path] + "  " + path for path in op[1:]), 0
        if op[0] == "cat":
            return self.journal(op[1].endswith("confirmed.next")), 0
        raise AssertionError("unexpected test command")


class PhoneTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name) / "build"
        self.root.mkdir()
        self.build = dummy_build(self.root)
        self.number = 0
        self.guards = []
        for target in (p.subprocess, p.socket):
            name = "run" if target is p.subprocess else "create_connection"
            guard = patch.object(target, name, side_effect=AssertionError("external operation"))
            self.guards.append(guard.start())
            self.addCleanup(guard.stop)
        fixture = patch.object(p, "artifact", return_value=self.build)
        fixture.start()
        self.addCleanup(fixture.stop)

    def collect(self, fault=None):
        self.number += 1
        self.out = self.root.parent / f"run-{self.number}"
        model = StandIn(self.build, fault)
        # Windows 3.11 may return a single tick for the entire simulated cut.
        # Advance 20 ms per command boundary, scoped to this stand-in only.
        ticks = count(1_000_000_000, 0 if fault == "same-tick" else 20_000_000)
        clock = SimpleNamespace(monotonic_ns=ticks.__next__, time_ns=p.time.time_ns)
        with (patch.object(p, "run_adb", model), patch.object(p, "check_lease"),
              patch.object(p, "time", clock), patch.object(p.Calls, "wait"), redirect_stdout(StringIO())):
            rc = p.collect(self.root, p.BUILD_PIN, self.out, SERIAL, SLOT_OWNER)
        self.assertTrue(all(not mock.called for mock in self.guards))
        self.summary = p.document(self.out / "summary.json")
        self.cleanup = p.document(self.out / "cleanup.json")
        self.assertEqual(rc, int(fault is not None), self.summary)
        self.assertEqual(self.summary["status"], "FAILED" if fault else "PASSED")
        return model

    def verify(self):
        pin = p.digest(self.out / "summary.json")
        with patch.object(p, "run_adb", side_effect=AssertionError("replay dispatched a command")) as spy:
            result = p.verify(self.root, p.BUILD_PIN, self.out, pin)
            spy.assert_not_called()
        return result

    def test_only_reserved_usb(self):
        self.assertEqual(p.adb_command(SERIAL, ["get-state"]), [p.ADB, "-P", "5037", "-s", SERIAL, "get-state"])
        for name in ("", "-x", "emulator-5554", "127.0.0.1:5555", "other;device", "serial -s other"):
            with self.subTest(serial=name), self.assertRaises(AssertionError):
                p.serial_key(name)
        resources = ["android-devices", "device:" + SERIAL.lower(), "device:redmi-22041216c"]
        reservation = dict(task="RFPORT-REDMI-SLOT", state="Active", owner=SLOT_OWNER, resources=resources)
        with patch.object(p.subprocess, "check_output", return_value=p.encode([reservation])):
            p.check_lease(SERIAL, SLOT_OWNER)
            with self.assertRaises(AssertionError):
                p.check_lease("OTHER_USB", SLOT_OWNER)
            with self.assertRaises(AssertionError):
                p.check_lease(SERIAL, "another-owner")
        for rows in ([], [reservation, reservation], [reservation | dict(state="Review")],
                     [reservation | dict(resources=resources[1:])], [reservation | dict(resources=resources[:-1])],
                     [reservation | dict(resources=resources[:1] + resources[-1:])],
                     [reservation | dict(resources=resources + ["device:another"])],
                     [reservation | dict(resources=resources + [resources[1]])]):
            with patch.object(p.subprocess, "check_output", return_value=p.encode(rows)), self.assertRaises(AssertionError):
                p.check_lease(SERIAL, SLOT_OWNER)

    def test_preflight(self):
        for fault in ("serial", "device", "model", "sdk", "abi", "emulator", "user", "locked", "asleep", "launcher",
                      "no-focus", "occupied", "replace", "no-decoder"):
            with self.subTest(fault=fault):
                model = self.collect(fault)
                self.assertFalse(self.cleanup["attempted"])
                self.assertFalse(any(c[0] in ("install", "uninstall") or "run-as" in c or "am" in c
                                     and "get-current-user" not in c for c in model.calls))

    def test_no_ownership_no_removal(self):
        for fault in ("race", "multiple-users", "wrong-apk", "wrong-run-as", "no-marker", "stale-marker",
                      "replaced", "uid", "changed-marker", "late-uid", "late-path", "late-sha", "late-process",
                      "foreign-refusal", "mixed-refusal"):
            with self.subTest(fault=fault):
                model = self.collect(fault)
                self.assertFalse(self.cleanup["bound"])
                self.assertFalse(any(c[0] == "uninstall" or "force-stop" in c for c in model.calls))

    def test_owned_failure_recovery(self):
        for fault in ("wrong-pid", "wrong-platform", "entry-crash", "bad-journal", "stale-inbox", "retained",
                      "wrong-private-digest"):
            with self.subTest(fault=fault):
                model = self.collect(fault)
                self.assertEqual(sum(c[0] == "uninstall" for c in model.calls), 1)
                self.assertEqual(self.cleanup["state"] == "verified", fault != "retained")
                with self.assertRaises(AssertionError):
                    self.verify()

    def test_initial_only_recovery(self):
        model = self.collect("no-run-as")
        self.assertFalse(self.cleanup["bound"])
        self.assertTrue(self.cleanup["limited_recovery"])
        self.assertEqual(self.cleanup["state"], "verified")
        self.assertEqual(sum(c[0] == "uninstall" for c in model.calls), 1)
        self.assertEqual(sum("pidof" in c for c in model.calls), 2)
        self.assertEqual(sum("path" in c for c in model.calls), 2)
        self.assertEqual(sum("sha256sum" in c for c in model.calls), 2)
        self.assertFalse(any("start" in c or "force-stop" in c or p.MARKER in str(c) for c in model.calls))

    def test_live_transport_arguments_offline(self):
        env = dict(ANDROID_SERIAL="other", ADB_TRACE="1", ADB_SERVER_SOCKET="invalid",
                   ANDROID_ADB_SERVER_PORT="1000", ADB_SERVER_HOST="forbidden")
        with (patch.dict(p.os.environ, env), patch.object(p.socket, "create_connection") as connect,
              patch.object(p.subprocess, "run") as invoke):
            p.run_adb(SERIAL, self.root, ("shell", "-T", "getprop", "ro.product.model"), b"")
            connect.assert_called_once_with(("127.0.0.1", 5037), timeout=2)
            args, kwargs = invoke.call_args
            self.assertEqual(args[0], [p.ADB, "-P", "5037", "-s", SERIAL,
                                       "shell", "-T", "getprop", "ro.product.model"])
            self.assertTrue(set(env).isdisjoint(kwargs["env"]))
            self.assertEqual(kwargs["cwd"], self.root)
        with (patch.object(p.socket, "create_connection", side_effect=ConnectionRefusedError()),
              patch.object(p.subprocess, "run") as invoke, self.assertRaises(ConnectionRefusedError)):
            p.run_adb(SERIAL, self.root, ("get-state",), b"")
        invoke.assert_not_called()

    def history(self):
        return [json.loads(line) for line in (self.out / "calls.jsonl").read_bytes().splitlines()]

    def replace(self, key, name, data):
        (self.out / name).write_bytes(data)
        self.summary[key] = p.sha(data)
        (self.out / "summary.json").write_bytes(p.encode(self.summary))

    def test_nine_starts(self):
        model = self.collect()
        result = self.verify()
        self.assertEqual(result["status"], "MATCHED_OFFLINE_ONLY")
        self.assertEqual((result["starts"], result["receipts"]), (9, 19))
        self.assertGreater(result["cutElapsedNs"], 0)
        self.assertLess(result["cutElapsedNs"], 45_000_000_000)
        self.assertEqual(self.cleanup["state"], "verified")
        self.assertFalse(self.cleanup["bound"] or self.cleanup["limited_recovery"])
        self.assertEqual(self.summary["sdk"], 34)
        self.assertEqual(self.cleanup["installed"]["uid"], "10577")
        self.assertEqual(self.cleanup["installed"]["apk"], self.build["apk"])
        self.assertEqual(sum(c[0] == "install" for c in model.calls), 1)
        self.assertEqual(sum("force-stop" in c for c in model.calls), 9)
        self.assertEqual(sum(p.LAUNCHER in c for c in model.calls), 5)
        self.assertEqual(sum(c[0] == "uninstall" for c in model.calls), 1)
        self.assertFalse(model.installed)
        self.assertTrue(model.home)
        self.assertEqual(model.boot, 9)
        for name in self.out.iterdir():
            self.assertNotIn(SERIAL.encode(), name.read_bytes())
        for row in self.history():
            self.assertEqual(row["argv"][:5], [p.ADB, "-P", "5037", "-s", "sha256-" + p.serial_key(SERIAL)])
        with self.assertRaises(AssertionError):
            p.collect(self.root, p.BUILD_PIN, self.out, SERIAL, SLOT_OWNER)
        with self.assertRaises(AssertionError):
            p.verify(self.root, p.BUILD_PIN, self.out, "0" * 64)

    def test_same_tick_cut_rejected(self):
        self.collect("same-tick")
        self.assertEqual(self.summary["stage"], "launch-5")
        self.assertEqual(self.summary["errors"], ["missed cut deadline"])
        self.assertEqual(self.cleanup["state"], "verified")
        with self.assertRaises(AssertionError):
            self.verify()

    def test_binary_delivery_and_secret_redaction(self):
        token = b"\x00\r\n\x1a" + bytes(range(28))
        # token_hex must still produce nine different cold-start nonces.
        with (patch.object(p.secrets, "token_hex", side_effect=[f"{i:024x}" for i in range(9)]),
              patch.object(p.secrets, "token_bytes", return_value=token)):
            model = self.collect()
        rows = [row for row in self.history() if "payload" in row]
        self.assertEqual(len(rows), 20)
        for row, (name, data, payload) in zip(rows, model.writes, strict=True):
            self.assertEqual(row["stdin"], p.sha(data))
            self.assertEqual(row["payload"], p.sha(payload))
            self.assertNotEqual(row["stdin"], row["payload"])
            self.assertEqual(data, base64.b64encode(payload))
            self.assertIn("set -C && base64 -d > " + name, row["argv"][-1])
            self.assertNotIn(b"\n", data)
            self.assertTrue(data.isascii())
            if name == p.MARKER:
                self.assertEqual(payload, token)
            else:
                self.assertIn(b"\x00\r\n\x1a" + bytes(range(256)), payload)
        for path in self.out.iterdir():
            self.assertNotIn(token, path.read_bytes())
            self.assertNotIn(base64.b64encode(token), path.read_bytes())
        self.verify()

    def test_reject_inconsistent_re_pinned_reports(self):
        self.collect()
        for key in ("trace", "cleanup", "start"):
            name = key + ".json"
            data = (self.out / name).read_bytes()
            self.replace(key, name, p.encode(json.loads(data) | {"unexpected": 1}
                                             if key != "start" else json.loads(data) | {"serialSha256": "f" * 64}))
            with self.subTest(key=key), self.assertRaises(AssertionError):
                self.verify()
            self.replace(key, name, data)
        self.verify()

    def test_reject_tampered_re_pinned_commands(self):
        self.collect()
        original = self.history()
        cut = next(i for i, row in enumerate(original) if '"step": "cut"' in row["stdout"])
        post_stop = next(i + 1 for i, row in enumerate(original) if "force-stop" in row["argv"])
        for fault in ("port", "serial", "replace", "wrong-uid", "wrong-file", "unlock", "marker", "pid",
                      "late-cut", "no-stop", "not-gone", "inbox", "no-cleanup", "extra",
                      "payload", "stdin", "marker-wire", "decoder", "remote-digest"):
            records = deepcopy(original)

            def find(word):
                return next(r for r in records if word in r["argv"])

            if fault == "port":
                records[0]["argv"][2] = "5038"
            elif fault == "serial":
                records[-1]["argv"][4] = "other"
            elif fault == "replace":
                find("install")["argv"].remove("-R")
            elif fault == "wrong-uid":
                find("-U")["stdout"] = f"package:{PACKAGE} uid:10578"
            elif fault == "wrong-file":
                find(APK_PATH)["stdout"] = "0" * 64 + "  " + APK_PATH
            elif fault == "unlock":
                find(p.UNLOCKED)["stdout"] = "showing=true"
            elif fault == "marker":
                find(p.MARKER)["stdout"] = "1" * 64 + "  " + p.MARKER
            elif fault == "pid":
                records[cut]["stdout"] = json.dumps(json.loads(records[cut]["stdout"]) | {"pid": 9999})
            elif fault == "late-cut":
                records[cut]["endNs"] += 45_000_000_000
                for row in records[cut + 1:]:
                    row["startNs"] += 45_000_000_000
                    row["endNs"] += 45_000_000_000
            elif fault == "no-stop":
                find("force-stop")["argv"][-1] = "other"
            elif fault == "not-gone":
                records[post_stop].update(code=0, stdout="2001")
            elif fault == "inbox":
                next(row for row in reversed(records) if "test ! -e files/inbox" in str(row["argv"]))["code"] = 1
            elif fault == "no-cleanup":
                records.remove(find("uninstall"))
            elif fault == "extra":
                records.append(records[-1])
            elif fault in ("payload", "stdin"):
                next(r for r in records if "payload" in r and "inbox" in r["argv"][-1])[fault] = "0" * 64
            elif fault == "marker-wire":
                next(r for r in records if "payload" in r)["stdin"] = "0" * 64
            elif fault == "decoder":
                argv = next(r for r in records if "payload" in r)["argv"]
                argv[-1] = argv[-1].replace("base64 -d", "cat")
            elif fault == "remote-digest":
                row = find("files/inbox/Rule.dll")
                row["stdout"] = row["stdout"].replace(self.build["offers"]["B/Rule.dll"], "0" * 64)
            self.replace("calls", "calls.jsonl", b"".join(p.encode(row) for row in records))
            with self.subTest(fault=fault), self.assertRaises(AssertionError):
                self.verify()


if __name__ == "__main__":
    unittest.main()
