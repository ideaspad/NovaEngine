"""Synthetic in-memory transport records only. No external artifacts or device operations."""
from __future__ import annotations

from contextlib import redirect_stderr, redirect_stdout
from copy import deepcopy
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

if __package__:
    from . import verify_repeat as check
else:
    import verify_repeat as check
import test_run_device as fixture
from test_gles3_log import _context
from test_vulkan_caps import _CLASSIC

rd = check.rd
SERIAL, PORT = "SYNTHETIC-TEST-ONLY", 5111
SOURCES = {"repeat5.py": "1"*64, "repeat_verify.py": "2"*64, "before.json": "3"*64}


class SyntheticLog(fixture.MockAdbDevice):
    """Use existing event constructors, without calling the transport mock."""

    def _emit_vulkan(self):
        version = dict(ready=True, stage=8, policy="classic", vendor=self.vulkan_vendor,
                       device=self.vulkan_device, driver=self.vulkan_driver, loaderApi="0x403000",
                       instanceApi="0x403000", deviceApi="0x4010b1", enabledApi="0x401000")
        caps = dict(schema=1, policy="classic", vendor=self.vulkan_vendor, device=self.vulkan_device,
                    driver=self.vulkan_driver, queueFamily=0, queueQuery=1, surfaceQuery=1, width=self._width,
                    height=self._height, imageCount=4, surfaceTransform=1, format="RGBA8Unorm",
                    colorSpace="SRGB_NONLINEAR", presentMode="FIFO", **_CLASSIC)
        for name, value in (("NOVA_VULKAN", version), ("NOVA_VK_CAPS", caps)):
            self.logcat_lines.append(f"12-27 22:00:00.100  {self._pid}  {self._pid} I NovaGraphics: "
                                     f"{name} {json.dumps(value)}")

    def finger(self, kind):
        self._serial_counter += 1
        self._emit_android(dict(event="input", frame=self._frame, serial=self._serial_counter,
                                kind=kind, code=1, x=self._width // 2, y=self._height // 2))

    def delivered(self, serial):
        self._emit_android(dict(event="receipt", frame=self._frame + 1, serial=serial,
                                result=rd.INPUT_RESULT_GAME, deliveredFrame=self._frame + 1))

    def lose(self):
        self._input_gen += 1
        for flags in (25, 24, 20, 0):
            self._emit_state(flags, active=False, suspended=True, focused=False)

    def recover(self):
        self._emit_state(2, active=False, suspended=True, focused=False)
        self._device_gen += 1
        self._target_gen += 1
        self._width, self._height = self.display
        if self._backend() == "vulkan":
            self._emit_vulkan()
        self._emit_state(10, active=False, suspended=True, focused=False)
        self._emit_state(11, active=True, suspended=False, focused=True)
        self._emit_present()


def sample(root: Path, backend="gles3", language="native", *, drop=False):
    package, digest, receipt = fixture._make_package(root, backend=backend, profile="development", language=language)
    pin = rd.pin_package(package, digest)
    app = SyntheticLog(receipt)
    tier = "1.1" if backend == "vulkan" else "auto"
    device = dict(serial=SERIAL, manufacturer="Test", hardware="test", model="Fixture", fingerprint="test",
                  abi="arm64-v8a", sdkInt=34, osVersion="Android 14", displaySize=list(app.display))
    ticks = iter(range(1700000000, 1700002000))

    def now():
        return f"{next(ticks)}.000000000"

    def raw():
        return "".join(line + "\n" for line in app.logcat_lines).encode()

    def count():
        return sum("NOVA_ANDROID " in s for s in app.logcat_lines)

    c = dict(pid=18193, receiptPin=digest, apkSha256=pin["apkSha256"], packageName=pin["packageName"],
             device=device, stage="single-launch verification", completedRounds=5, manualInput=False, adbPort=PORT,
             user="0", since=now(), adbCommandCount=150, cleanUninstall=True, cleanupErrors=[], rotationRestored=True,
             originalRotation=app.settings, installed=dict(user="0", uid="10177", path="/data/app/fixture/base.apk",
             apkSha256=pin["apkSha256"]), retryConfirmedDrop=drop, tapProofs=[], steps=[], transitions=[],
             windowChecks=[], dispatches=[], expectedVulkanTier=tier)

    def transition(label, home=False):
        c["transitions"].append(dict(step=label, target="android.intent.category.HOME" if home else pin["component"],
                                     first=count(), prefix=check.sha(raw()), begin=now(), end=now(), ok=True))

    def mark(label):
        c["steps"].append(dict(step=label, eventIndex=count()-1, eventCount=count(),
                               elapsedNs=len(c["steps"])+1, prefix=check.sha(raw())))

    def send(kind, *params):
        if "CANCEL" not in params:
            window = dict(enabled=True, pid=app._pid, uid="10177", touchable=[0, 0, app._width, app._height])
            for _ in range(2):
                c["windowChecks"].append(dict(focused=True, splash=False, action=kind, windows=[window], time=now()))
        args = [kind, *params]
        if kind != "keyevent":
            args.extend((str(app._width // 2), str(app._height // 2)))
        c["dispatches"].append(dict(args=args, returnCode=0, shellCode=0, stderrBytes=0, stdoutLines=2,
                                    start=now(), end=now(), focusedBefore=True, focusedAfter=kind != "keyevent"))

    def tap(label):
        first = len(c["dispatches"])
        start = len(c["windowChecks"])
        before = dict(events=count(), sha256=check.sha(raw()))
        send("tap")
        if drop:
            sent = c["dispatches"][-1]
            proof = dict(firstDispatch=first, interval=[sent["start"], sent["end"]],
                         decision="app log advanced", appSamples=[before])
            if first == 0:
                rows = fixture.DroppedTap.rows().replace("1798434001", sent["start"].split(".")[0])
                proof.update(decision="confirmed drop", retryDispatch=1, systemReturnCode=0,
                             systemStderrBytes=0, appSamples=[before]*3,
                             markers=rd._drop_markers(rows, *proof["interval"]))
                send("tap")
                for window in c["windowChecks"][-2:]:
                    window["action"] = "retryTap"
            proof["windowIndices"] = list(range(start, len(c["windowChecks"])))
            c["tapProofs"].append(proof)
        app.finger(rd.KIND_CAPTURE)
        app.finger(rd.KIND_UNCAPTURE)
        app.delivered(app._serial_counter - 1)
        app.delivered(app._serial_counter)
        app._outfit = 1 - app._outfit
        app._emit_present()
        mark(label)
        if drop:
            proof["appSamples"].append(dict(events=count(), sha256=check.sha(raw())))

    transition("first red present")
    app._start_launch()
    mark("first red present")
    tap("touch changed to green")
    send("motionevent", "DOWN")
    app.finger(rd.KIND_CAPTURE)
    send("motionevent", "CANCEL")
    app._emit_android(dict(event="receipt", frame=app._frame, serial=app._serial_counter, result=0, deliveredFrame=0))
    app._input_gen += 1
    app._emit_state(27, active=True, suspended=False, focused=True)
    mark("active touch cancellation")
    app._emit_present()
    mark("present after cancellation")
    app._input_gen += 1
    app._target_gen += 1
    app._width, app._height = app._height, app._width
    app._emit_state(11, active=True, suspended=False, focused=True)
    app._emit_present()
    mark("rotated present")
    for n in range(1, 6):
        transition(f"home {n}", home=True)
        app.lose()
        mark(f"home {n}")
        c["steps"][-1]["eventIndex"] -= 1  # LOST followed by an inactive state in the same read.
        transition(f"restore {n}")
        app.recover()
        mark(f"restore {n}")
        tap(f"touch {n}")
    send("keyevent", "KEYCODE_BACK")
    app.lose()
    app._emit_release()
    mark("clean release")
    c["until"] = now()
    summary = check.audit_log(raw().decode(), pin, tier)[0]
    report = dict(schema=check.SCHEMA, status="PASSED", supplementOnly=True, formalMatrix=False,
                  deviceExecution="physical_arm64", device=device, capture=c, adbCommandCount=150,
                  receiptPin=digest, packageName=pin["packageName"], activity=pin["activity"], sources=dict(SOURCES),
                  apkSha256=pin["apkSha256"], profile=receipt["profile"], backend=backend, language=language,
                  buildId=receipt["buildId"], logcatSha256=check.sha(raw()), observed=summary)
    return report, raw(), pin


class ReplayTests(unittest.TestCase):
    def setUp(self):
        self.enterContext(patch("subprocess.run", side_effect=AssertionError("offline test")))
        self.enterContext(patch.object(rd, "AdbClient", side_effect=AssertionError("no device access")))
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))

    def test_reconstructs_each_recovery(self):
        for backend, language in (("gles3", "native"), ("vulkan", "managed")):
            report, raw, pin = sample(self.root, backend, language)
            tier = "1.1" if backend == "vulkan" else "auto"
            observed = check.verify(report, raw, pin, sources=SOURCES, serial=SERIAL, port=PORT, tier=tier)
            self.assertEqual(observed["launches"], 1)
            self.assertEqual(observed["recoveries"], 5)
            cycles = observed["cycles"]
            self.assertEqual([c["device"] for c in cycles], [2, 3, 4, 5, 6])
            self.assertEqual([c["targetGeneration"] for c in cycles], [3, 4, 5, 6, 7])
            self.assertEqual([c["preserved"]["outfit"] for c in cycles], [1, 0, 1, 0, 1])
            self.assertEqual([c["changed"]["outfit"] for c in cycles], [0, 1, 0, 1, 0])
            self.assertEqual([c["changed"]["mount"] for c in cycles], [3, 4, 5, 6, 7])
            self.assertEqual([c["touch"]["serials"][0] for c in cycles], [4, 6, 8, 10, 12])
            if tier == "1.1":
                self.assertEqual(len(observed["vulkan"]["windows"]), 6)
                with self.assertRaises(ValueError):
                    check.audit_log(raw.decode(), pin, "1.3")


    def test_failure_metadata_disqualifies_even_a_complete_log(self):
        for backend in ("gles3", "vulkan"):
            report, raw, pin = sample(self.root, backend)
            tier = report["capture"]["expectedVulkanTier"]
            for key, value in (("hostFailures", ["FATAL EXCEPTION: main"]), ("rolledOver", {}),
                               ("lastReadError", "read failed"), ("touchObservation", {}), ("hostFailures", []),
                               ("lastReadError", None), ("error", "failure"), ("evidence", {})):
                changed = deepcopy(report)
                owner = changed if key in ("error", "evidence") else changed["capture"]
                owner[key] = value
                with self.subTest(backend=backend, key=key), self.assertRaisesRegex(ValueError, "success"):
                    check.verify(changed, raw, pin, sources=SOURCES, serial=SERIAL, port=PORT, tier=tier)
            report["adbCommandCount"] = report["capture"]["adbCommandCount"] = 1
            with self.assertRaisesRegex(ValueError, "command count"):
                check.verify(report, raw, pin, sources=SOURCES, serial=SERIAL, port=PORT, tier=tier)

    def test_home_boundary_cannot_include_a_new_surface(self):
        for backend in ("gles3", "vulkan"):
            report, raw, pin = sample(self.root, backend)
            rows = raw.splitlines(keepends=True)
            events = [i for i, row in enumerate(rows) if b"NOVA_ANDROID " in row]
            tier = report["capture"]["expectedVulkanTier"]
            for turn, cycle in enumerate(report["observed"]["cycles"], 1):
                lost, end = cycle["lostIndex"], cycle["restoredIndex"]
                # LOST, inactive 0, inactive 2, [Vulkan + caps], sized 10, active 11.
                for line in range(events[lost], events[end]):
                    prefix = b"".join(rows[:line + 1])
                    count = prefix.count(b"NOVA_ANDROID ")
                    digest = check.sha(prefix)
                    changed = deepcopy(report)
                    c = changed["capture"]
                    home = next(m for m in c["steps"] if m["step"] == f"home {turn}")
                    home.update(prefix=digest, eventCount=count)
                    c["transitions"][2 * turn].update(prefix=digest, first=count)
                    with self.subTest(backend=backend, turn=turn, line=line):
                        if line <= events[lost + 2]:
                            check.verify(changed, raw, pin, sources=SOURCES, serial=SERIAL, port=PORT, tier=tier)
                        else:
                            with self.assertRaisesRegex(ValueError, "HOME"):
                                check.verify(changed, raw, pin, sources=SOURCES, serial=SERIAL, port=PORT, tier=tier)

    def test_gpu_not_ready_during_inactive_transitions(self):
        for backend in ("gles3", "vulkan"):
            report, raw, pin = sample(self.root, backend)
            rows = raw.decode().splitlines(keepends=True)
            events = [i for i, row in enumerate(rows) if "NOVA_ANDROID " in row]
            for cycle in report["observed"]["cycles"]:
                for offset, fault in ((-1, 2), (0, 2), (1, 3), (2, 4)):
                    i = events[cycle["lostIndex"] + offset]
                    row = rows[i].replace('"gpuState":1', f'"gpuState":{fault}')
                    self.assertNotEqual(row, rows[i])
                    with self.subTest(backend=backend, row=i), self.assertRaises(ValueError):
                        check.audit_log("".join(rows[:i] + [row] + rows[i+1:]), pin,
                                        report["capture"]["expectedVulkanTier"])

    def test_gles_contexts_across_five_recoveries(self):
        _, raw, pin = sample(self.root)
        lines = []
        device = 0
        contexts = []
        for line in raw.decode().splitlines(keepends=True):
            header, data = line.split("NovaAndroid: NOVA_ANDROID ")
            event = json.loads(data)
            if event["event"] == "state" and event["device"] > device:
                device = event["device"]
                index = 0 if device == 1 else len(lines)
                contexts.append(index)
                context = _context(event["targetGeneration"], event["width"], event["height"])
                lines.insert(index, header + "NovaGraphics: NOVA_GLES3 " + json.dumps(context) + "\n")
            lines.append(line)
        self.assertEqual(len(contexts), 6)
        check.audit_log("".join(lines), pin, "auto")
        for missing in contexts:
            with self.subTest(missing=missing), self.assertRaises(ValueError):
                check.audit_log("".join(lines[:missing] + lines[missing+1:]), pin, "auto")

    def test_gles_diagnostics_match_surface(self):
        report, raw, pin = sample(self.root)
        rows = raw.decode().splitlines(keepends=True)
        rotated = next(m for m in report["capture"]["steps"] if m["step"] == "rotated present")
        i = rotated["eventIndex"] - 1
        header = rows[i].split("NovaAndroid:")[0] + "NovaGraphics: NOVA_GLES_SURFACE "
        valid = "requested=2400x1080 live=1080x2400 chain=1080x2400 rebound=2400x1080 status=0"

        def log(*data):
            return "".join(rows[:i] + [header + s + "\n" for s in data] + rows[i:])

        check.audit_log(log(valid), pin, "auto")
        pending = valid.replace("rebound=2400x1080 status=0", "rebound=1080x2400 status=1")
        check.audit_log(log(pending, valid), pin, "auto")
        for bad in ("requested=0x0 live=0x0 chain=0x0 rebound=0x0 status=1",
                    valid.replace("status=0", "status=1"), valid.replace("chain=1080", "chain=907"),
                    valid.replace("rebound=2400", "rebound=900"), valid.replace("2400x1080", "100x100"),
                    valid.replace("live=1080x2400", "live=2400x1080")):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                check.audit_log(log(bad), pin, "auto")

    def test_drop_proof_or_no_second_tap(self):
        report, raw, pin = sample(self.root, drop=True)
        trust = dict(sources=SOURCES, serial=SERIAL, port=PORT, tier="auto")
        check.verify(report, raw, pin, **trust)
        for key, value in (("systemReturnCode", 1), ("retryDispatch", 2), ("markers", [])):
            changed = deepcopy(report)
            changed["capture"]["tapProofs"][0][key] = value
            with self.subTest(key=key), self.assertRaises(ValueError):
                check.verify(changed, raw, pin, **trust)
        report["capture"]["tapProofs"][0]["markers"][1]["kind"] = "permissionDenied"
        with self.assertRaises(ValueError):
            check.verify(report, raw, pin, **trust)

    def test_separate_from_matrix_and_mocks(self):
        report, raw, pin = sample(self.root)
        with self.assertRaisesRegex(ValueError, r"\Ainvalid device_run\.v1 success fields\Z"):
            check.matrix.replay(report, raw, pin, report["logcatSha256"])
        with self.assertRaisesRegex(ValueError, "2 application launches"):
            rd.verify_device_logs(rd.parse_logcat(raw.decode()), pin)
        for key, value in (("schema", "nova.platform.android.device_run.v1"), ("supplementOnly", False),
                           ("formalMatrix", True), ("deviceExecution", "offline_mock"), ("status", "FAILED")):
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "physical supplemental"):
                check.verify({**report, key: value}, raw, pin, sources=SOURCES, serial=SERIAL, port=PORT, tier="auto")

    def test_trusted_inputs(self):
        report, raw, pin = sample(self.root)
        trusted = dict(sources=SOURCES, serial=SERIAL, port=PORT, tier="auto")
        for key in SOURCES:
            with self.subTest(source=key), self.assertRaisesRegex(ValueError, "external collector"):
                check.verify(report, raw, pin, **dict(trusted, sources={**SOURCES, key: "0"*64}))
        for key, value in (("serial", "OTHER"), ("port", PORT+1), ("tier", "1.3")):
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "wrong device"):
                check.verify(report, raw, pin, **{**trusted, key: value})
        with self.assertRaisesRegex(ValueError, "identity"):
            check.verify(report, raw + b"\n", pin, **trusted)

    def test_device_facts_even_when_capture_and_report_agree(self):
        report, raw, pin = sample(self.root)
        trusted = dict(sources=SOURCES, serial=SERIAL, port=PORT, tier="auto")
        for key, value in (("osVersion", "Android "), ("hardware", "goldfish "),
                           ("physical", False), ("ro.kernel.qemu", "1")):
            changed = deepcopy(report)
            for owner in (changed, changed["capture"]):
                owner["device"][key] = value
            with self.subTest(key=key), self.assertRaises(ValueError):
                check.verify(changed, raw, pin, **trusted)
        check.verify(report, raw, pin, **trusted)

    def test_dispatch_and_receipt_mutations(self):
        report, raw, pin = sample(self.root)
        for path, value in (
            (("capture", "rotationRestored"), False), (("capture", "cleanUninstall"), False),
            (("capture", "steps", 10, "prefix"), "0"*64), (("capture", "completedRounds"), 4),
            (("capture", "transitions", 9, "first"), 0), (("capture", "transitions", 7, "ok"), False),
            (("capture", "dispatches", -2, "args"), ["tap", "0", "0"]),
            (("capture", "dispatches", -3, "start"), "1700000000.000000000"),
            (("capture", "dispatches", -4, "shellCode"), 1),
            (("capture", "windowChecks", -3, "windows", 0, "pid"), 99),
            (("capture", "windowChecks", -4, "windows", 0, "uid"), "11177"),
            (("capture", "retryConfirmedDrop"), True), (("observed", "recoveries"), 6),
            (("observed", "cycles", 3, "changed", "mount"), 100),
        ):
            changed = deepcopy(report)
            dest = changed
            for key in path[:-1]:
                dest = dest[key]
            dest[path[-1]] = value
            with self.subTest(path=path), self.assertRaises(ValueError):
                check.verify(changed, raw, pin, sources=SOURCES, serial=SERIAL, port=PORT, tier="auto")

    def test_late_cycle_log_changes(self):
        report, raw, pin = sample(self.root, "vulkan")
        lines = raw.decode().splitlines(keepends=True)
        app_rows = [i for i, line in enumerate(lines) if "NOVA_ANDROID " in line]
        cycle = report["observed"]["cycles"][3]
        for where, offset, key, value in (
            ("lostIndex", 0, "flags", 24), ("restoredIndex", -1, "generation", 1),
            ("restoredIndex", 0, "revision", "0"*64), ("restoredIndex", 0, "device", 1),
            ("restoredIndex", 1, "serial", 1), ("restoredIndex", 2, "x", 0),
            ("restoredIndex", 3, "result", 1), ("restoredIndex", 4, "deliveredFrame", 1),
            ("settledIndex", 0, "mount", 200), ("settledIndex", 0, "g", 0),
        ):
            i = app_rows[cycle[where]+offset]
            header, body = lines[i].split("NOVA_ANDROID ")
            payload = json.loads(body)
            self.assertNotEqual(payload[key], value)
            payload[key] = value
            line = header+"NOVA_ANDROID "+json.dumps(payload)+"\n"
            with self.subTest(key=key), self.assertRaises(ValueError):
                check.audit_log("".join(lines[:i]+[line]+lines[i+1:]), pin, "1.1")
        missing = next(i for i in reversed(range(len(lines))) if "NOVA_VK_CAPS " in lines[i])
        for bad in (lines[:-1], lines+lines, lines[:missing]+lines[missing+1:],
                    [line.replace("18193", "19111") if i == missing else line for i,line in enumerate(lines)]):
            with self.assertRaises(ValueError):
                check.audit_log("".join(bad), pin, "1.1")

    def test_cli_pinned_originals_and_output(self):
        report, raw, pin = sample(self.root)
        receipt, log, result = self.root/"receipt-run.json", self.root/"raw.log", self.root/"replay.json"
        original = json.dumps(report, sort_keys=True).encode()
        receipt.write_bytes(original)
        log.write_bytes(raw)
        args = ["--package", str(pin["packageDir"]), "--pin", pin["receiptPin"], "--report", str(receipt),
                "--report-pin", check.sha(original), "--log", str(log), "--log-pin", check.sha(raw),
                "--collector-pin", SOURCES["repeat5.py"], "--collector-audit-pin", SOURCES["repeat_verify.py"],
                "--baseline-pin", SOURCES["before.json"], "--serial", SERIAL, "--adb-port", str(PORT)]
        with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
            self.assertEqual(check.main(args+["--out", str(result)]), 0)
            out = json.loads(result.read_bytes())
            self.assertEqual(out["collectorSources"], SOURCES)
            self.assertEqual(out["verifierSha256"], check.sha(Path(check.__file__).read_bytes()))
            self.assertEqual(out["reportPin"], check.sha(original))
            self.assertFalse(out["formalMatrix"])
            for arg in ("--report-pin", "--log-pin", "--collector-pin", "--collector-audit-pin", "--baseline-pin"):
                changed = list(args)
                changed[args.index(arg)+1] = "0"*64
                self.assertEqual(check.main(changed+["--out", str(self.root/(arg+".json"))]), 1)
            with self.assertRaises(SystemExit):
                check.main(args+["--out", str(receipt)])
        self.assertEqual(receipt.read_bytes(), original)
        self.assertEqual(log.read_bytes(), raw)


if __name__ == "__main__":
    unittest.main()
