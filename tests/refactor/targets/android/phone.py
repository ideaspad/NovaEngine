"""RFPORT-02. Only collect contacts the explicitly reserved Redmi. Verify is offline."""
from __future__ import annotations

import argparse
import base64
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import shlex
import socket
import subprocess
import sys
import time

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from device import (EXPECTED, FIXED, GENERATIONS, PLATFORM_FIELDS, POINTS, SEQUENCE, check_build,
                    check_platform, check_timeline, digest, document, require, unique)
from build import COMPONENT, ROOT

ADB = "E:/NovaRecheck30/HostTools/sdk/platform-tools/adb.EXE"
BUILD_PIN = "09ebeae694c68fa816745750a50d301bcf0d932bd211931f795bbe926930ab9c"
MODEL, DEVICE, ABI = "22041216C", "xaga", "arm64-v8a"
USER = "0"
MARKER = "files/.rfport02-owner"
OFFERS = (("B", True), ("Missing", False), None, ("B", False), None, ("B", False),
          ("B2", False), None, None)
HOME = ("-a", "android.intent.action.MAIN", "-c", "android.intent.category.HOME")
LAUNCHER = "com.miui.home/.launcher.Launcher"
AWAKE = "dumpsys power | grep '^  mWakefulness='"
UNLOCKED = "dumpsys window policy | grep 'showing='"
NO_REPLACE = "pm help | grep -E '^[[:space:]]*-R:'"
SEMANTIC_FIELDS = {"nonce", "step", "pid", "target", "runtime", "version", "module", "entry",
                   "points", "allowed", "reason", "generation", "attempt", "staged", "error", *PLATFORM_FIELDS}


def sha(data):
    return hashlib.sha256(data).hexdigest()


def encode(value):
    return json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"),
                      allow_nan=False).encode() + b"\n"


def save(path, value):
    data = encode(value)
    with path.open("xb") as stream:
        stream.write(data)
    return sha(data)


def serial_key(serial):
    require(re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_-]{3,63}", serial)
            and not serial.lower().startswith("emulator-"), "one USB serial required")
    return sha(serial.encode())


def check_lease(serial, owner):
    serial_key(serial)
    raw = subprocess.check_output([sys.executable, "-B", "-X", "utf8", ROOT / "scripts/agent_claims.py", "list"],
                                  cwd=ROOT, timeout=30)
    slots = [row for row in json.loads(raw) if row["task"] == "RFPORT-REDMI-SLOT"]
    require(len(slots) == 1 and slots[0]["state"] == "Active" and slots[0]["owner"] == owner,
            "missing active Redmi reservation")
    resources = slots[0]["resources"]
    devices = [name for name in resources if name.startswith("device:")]
    require(len(devices) == 2 and set(devices) == {"device:redmi-22041216c", "device:" + serial.lower()}
            and "android-devices" in resources, "serial outside the reserved slot")


def artifact(run, pin):
    require(pin == BUILD_PIN, "only the reviewed build is authorized")
    return check_build(run, pin)


def adb_command(serial, args):
    serial_key(serial)
    return [ADB, "-P", "5037", "-s", serial, *args]


def run_adb(serial, run, args, data):
    # Refuse to bootstrap a missing local server or select a remote endpoint.
    env = {k: v for k, v in os.environ.items()
           if not k.upper().startswith(("ADB_SERVER_", "ANDROID_ADB_SERVER_"))
           and k.upper() not in {"ANDROID_SERIAL", "ADB_TRACE"}}
    with socket.create_connection(("127.0.0.1", 5037), timeout=2):
        pass
    return subprocess.run(adb_command(serial, args), cwd=run, env=env, input=data,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          timeout=120 if args[0] == "install" else 15, check=False)


class Calls:
    """Record each call or consume its exact expected result without dispatch."""

    def __init__(self, key, *, run=None, serial=None, owner=None, log=None, records=None):
        require(re.fullmatch("[a-f0-9]{64}", key), "serial digest")
        self.key = key
        self.run, self.serial, self.log, self.records = run, serial, log, records
        self.live = records is None
        self.owner = owner
        if self.live:
            require(key == serial_key(serial) and owner and log is not None, "missing target or recorder")
        self.count = self.started = self.ended = 0

    def lease(self):
        if self.live:
            check_lease(self.serial, self.owner)

    def call(self, *args, data=b"", input_pin=None, payload_pin=None):
        stamp = input_pin if input_pin is not None else sha(data)
        spec = dict(index=self.count, argv=[ADB, "-P", "5037", "-s", "sha256-" + self.key, *args], stdin=stamp)
        if payload_pin is not None:
            spec["payload"] = payload_pin
        if self.live:
            require(sha(data) == stamp, "stdin changed")
            started = time.monotonic_ns()
            try:
                result = run_adb(self.serial, self.run, args, data)
                ended = time.monotonic_ns()

                def redact(value):
                    if data:
                        value = value.replace(data, b"[input omitted]")
                    return value.decode("utf-8", errors="replace").replace(self.serial, "sha256-" + self.key)

                output = ("sha256-" + sha(result.stdout.strip()) if args == ("get-serialno",)
                          else redact(result.stdout))
                row = dict(spec, code=result.returncode, startNs=started, endNs=ended,
                           stdout=output, stderr=redact(result.stderr))
            except (OSError, subprocess.SubprocessError, KeyboardInterrupt) as error:
                row = dict(spec, code=-1, startNs=started, endNs=time.monotonic_ns(),
                           stdout="", stderr=type(error).__name__)
                self.log.write(encode(row))
                self.log.flush()
                self.count += 1
                raise RuntimeError(f"transport failed at {self.count - 1}") from None
            self.log.write(encode(row))
            self.log.flush()
        else:
            require(self.count < len(self.records), "missing command")
            row = self.records[self.count]
        require(set(row) == set(spec) | {"code", "startNs", "endNs", "stdout", "stderr"}
                and all(row[k] == v for k, v in spec.items()), f"unexpected command {self.count}")
        require(all(type(row[k]) is int for k in ("index", "code", "startNs", "endNs"))
                and self.ended <= row["startNs"] <= row["endNs"]
                and isinstance(row["stdout"], str) and isinstance(row["stderr"], str), "command record")
        self.started, self.ended = row["startNs"], row["endNs"]
        self.count += 1
        return row

    def wait(self):
        if self.live:
            time.sleep(0.15)


def checked(row, *, activity=False):
    error = row["stderr"].strip()
    warning = activity and re.fullmatch(
        r"Warning: Activity not started, (its current task has been brought to the front|"
        r"intent has been delivered to currently running top-most instance)\.?", error)
    require(row["code"] == 0 and (not error or warning), f"command {row['index']} failed")
    return row["stdout"].strip()


def success(row):
    info = "Performing Streamed Install"
    require(row["code"] == 0 and row["stderr"].strip() in ("", info)
            and row["stdout"].strip().splitlines() in (["Success"], [info, "Success"]),
            "package operation not confirmed")


class Phone:
    def __init__(self, calls, run, build, marker, marker_wire, token=b""):
        self.calls, self.run, self.build = calls, run, build
        self.pkg = build["package"]
        self.component = self.pkg + "/" + COMPONENT
        require(re.fullmatch(r"org\.novaengine\.rfport02\.run[0-9a-f]{16}", self.pkg), "package name")
        require(all(re.fullmatch("[a-f0-9]{64}", pin) and pin != sha(b"") for pin in (marker, marker_wire))
                and marker != marker_wire, "marker digests")
        if calls.live:
            require(len(token) == 32 and sha(token) == marker and sha(base64.b64encode(token)) == marker_wire,
                    "missing per-install proof")
        self.marker, self.marker_wire, self.token = marker, marker_wire, token
        self.attempted = self.bound = False
        self.initial_only = self.limited_recovery = False
        self.owned = None
        self.stage = "preflight"
        self.events = []
        self.cut = None
        self.cleanup_state = "not_installed"

    def shell(self, *args):
        return checked(self.calls.call("shell", "-T", *args))

    def private(self, *args):
        return self.shell("run-as", self.pkg, *args)

    def write(self, path, content, pin):
        # Windows text-mode stdin can collapse CRLF and stop at Ctrl-Z. Send
        # one ASCII line without a terminator and bind both byte sequences.
        require(path in (MARKER, "files/inbox/manifest.json", "files/inbox/manifest.sig",
                         "files/inbox/Rule.dll", "files/inbox/Eligibility.dll"), "unexpected write path")
        if path == MARKER and not self.calls.live:
            # Only the two hashes of the one-off proof were retained.
            wire, wire_pin = b"", self.marker_wire
        else:
            require(content and sha(content) == pin, "payload changed before transfer")
            wire = base64.b64encode(content)
            wire_pin = sha(wire)
        cmd = shlex.join(["run-as", self.pkg, "sh", "-c", f"umask 077 && set -C && base64 -d > {path}"])
        result = self.calls.call("shell", "-T", cmd, data=wire, input_pin=wire_pin, payload_pin=pin)
        require(not checked(result), "unexpected file write response")

    def empty(self):
        # Include retained data and installations belonging to any Android user.
        require(self.shell("pm", "list", "packages", "-u", self.pkg) == "", "package occupied or retained")

    def awake(self):
        require(self.shell("am", "get-current-user") == USER, "unexpected Android user")
        require(self.shell(AWAKE) == "mWakefulness=Awake", "screen not awake")
        require(self.shell(UNLOCKED) == "showing=false", "device not unlocked")

    def focus(self, home):
        # Test on-device. Never return another application's window title.
        component = "com.miui.home/com.miui.home.launcher.Launcher" if home else self.component
        expected = shlex.quote(" u0 " + component + "}")
        query = "dumpsys window displays | grep 'mCurrentFocus=' | grep -qF " + expected
        for _ in range(12):
            focused = self.shell("if " + query + "; then echo yes; else echo no; fi")
            require(focused in ("yes", "no"), "invalid focus response")
            if focused == "yes":
                return
            self.calls.wait()
        raise AssertionError("expected unlocked MIUI HOME in foreground" if home else "test Activity not foreground")

    def preflight(self):
        self.calls.lease()
        require(checked(self.calls.call("get-serialno")) == "sha256-" + self.calls.key, "serial mismatch")
        require(checked(self.calls.call("get-state")) == "device", "device unavailable")
        for prop, expected in (("ro.product.device", DEVICE), ("ro.product.model", MODEL),
                               ("ro.product.cpu.abi", ABI)):
            require(self.shell("getprop", prop) == expected, f"unexpected {prop}")
        for prop in ("ro.kernel.qemu", "ro.boot.qemu"):
            require(self.shell("getprop", prop) in ("", "0"), "emulator")
        sdk = self.shell("getprop", "ro.build.version.sdk")
        require(sdk == "34", "expected Android 14")
        self.awake()
        require(checked(self.calls.call("shell", "-T", "base64", "-d",
                                        data=base64.b64encode(b"RFPORT02"))) == "RFPORT02",
                "device base64 decoder unavailable")
        require(self.shell(NO_REPLACE) == "-R: disallow replacement of existing application",
                "non-replacing install not supported")
        launcher = self.shell("cmd", "package", "resolve-activity", "--brief", "--user", USER, *HOME)
        require(launcher.splitlines()[-1:] == [LAUNCHER], "expected MIUI HOME resolver")
        self.focus(True)
        self.empty()
        return int(sdk)

    def identity(self):
        listing = self.shell("pm", "list", "packages", "-U", self.pkg)
        match = re.fullmatch("package:" + re.escape(self.pkg) + r"\s+uid:([1-9][0-9]{4})", listing)
        require(match and self.shell("pm", "list", "packages", "-U", "--user", USER, self.pkg) == listing,
                "missing or ambiguous app UID")
        uid = match[1]
        paths = self.shell("pm", "path", "--user", USER, self.pkg)
        path = re.fullmatch(r"package:(/data/app/(?:~~[-_+=a-zA-Z0-9]+/)?" + re.escape(self.pkg)
                            + r"-[-_+=a-zA-Z0-9]+/base\.apk)", paths)
        require(path, "ambiguous app path")
        require(self.shell("sha256sum", path[1]).split() == [self.build["apk"], path[1]], "installed digest")
        return dict(user=USER, uid=uid, path=path[1], apk=self.build["apk"],
                    certificate=self.build["audit"]["certificate"])

    def confirm(self):
        # Never re-acquire a failed identity in a later finally block.
        require(self.bound and self.owned, "unbound installation")
        self.bound = False
        self.cleanup_state = "identity_unverified"
        require(self.identity() == self.owned, "changed installation")
        require(self.private("id", "-u") == self.owned["uid"], "run-as UID")
        require(self.private("sha256sum", MARKER).split() == [self.marker, MARKER], "ownership token mismatch")
        self.bound = True
        self.cleanup_state = "pending"

    def install(self):
        self.stage = "install"
        require(digest(self.run / "client.apk") == self.build["apk"], "APK changed before installation")
        self.calls.lease()
        self.attempted = True
        self.cleanup_state = "ownership_unverified"
        success(self.calls.call("install", "-R", "-t", "--user", USER, "client.apk"))
        self.stage = "identify"
        self.owned = self.identity()
        probe = self.calls.call("shell", "-T", "run-as", self.pkg, "id", "-u")
        refusal = "run-as: package not debuggable"
        self.initial_only = (probe["code"] == 1 and not probe["stdout"].strip()
                             and probe["stderr"].removesuffix("\n").removesuffix("\r")
                             in (refusal, refusal + ": " + self.pkg))
        require(checked(probe) == self.owned["uid"], "run-as UID")
        require(not self.private("mkdir", "-p", "files"), "private files directory")
        self.absent(MARKER)
        self.write(MARKER, self.token, self.marker)
        require(self.private("sha256sum", MARKER).split() == [self.marker, MARKER], "unconfirmed marker")
        self.bound = True
        self.cleanup_state = "pending"

    def pid(self):
        row = self.calls.call("shell", "-T", "pidof", self.pkg)
        if row["code"] == 1 and not row["stdout"].strip() and not row["stderr"].strip():
            return None
        value = checked(row)
        require(re.fullmatch("[1-9][0-9]*", value), "ambiguous PID")
        return int(value)

    def stop(self, pid):
        self.confirm()
        require(pid and self.pid() == pid, "wrong process before force-stop")
        require(not self.shell("am", "force-stop", "--user", USER, self.pkg), "force-stop failed")
        for _ in range(15):
            current = self.pid()
            if current is None:
                return self.calls.ended
            require(current == pid, "unexpected process after force-stop")
            self.calls.wait()
        raise AssertionError("process did not exit")

    def cleanup(self):
        if not self.bound and not self.initial_only:
            return
        self.cleanup_state = "verification_pending"
        self.calls.lease()
        if self.initial_only:
            # Only the gap after non-replacing install and before first launch.
            # Never downgrade a conflicting identity or an established token.
            self.initial_only = False
            self.cleanup_state = "identity_unverified"
            require(self.stage == "identify" and self.owned and not self.bound
                    and not self.events and self.pid() is None, "not eligible for initial recovery")
            require(self.identity() == self.owned, "changed installation during initial recovery")
            require(self.pid() is None, "unexpected process during initial recovery")
            self.limited_recovery = True
        else:
            self.confirm()
            running = self.pid()
            if running:
                self.stop(running)
                self.confirm()
        self.cleanup_state = "uninstall_pending"
        success(self.calls.call("uninstall", "--user", USER, self.pkg))
        self.bound = False
        self.cleanup_state = "uninstalled_unverified"
        self.empty()
        self.cleanup_state = "uninstalled"
        self.awake()
        self.focus(True)
        self.cleanup_state = "verified"

    def start(self, nonce, *, home=False, hold=False):
        self.awake()
        self.focus(not home)
        intent = (*HOME, "-n", LAUNCHER) if home else ("-n", self.component, "--es", "run", nonce)
        flags = ("--ez", "hold", "true") if hold else ()
        row = self.calls.call("shell", "-T", "am", "start", "-W", "--user", USER, *intent, *flags)
        started = self.calls.started
        result = checked(row, activity=True)
        require("Status: ok" in result.splitlines() and "Error:" not in result, "activity launch failed")
        self.focus(home)
        return started

    def absent(self, path):
        cmd = shlex.join(["run-as", self.pkg, "sh", "-c", f"test ! -e {path} && test ! -L {path}"])
        require(not self.shell(cmd), f"unexpected private file {path}")

    def hashes(self, expected):
        lines = self.private("sha256sum", *expected).splitlines()
        require([line.split() for line in lines] == [[v, k] for k, v in expected.items()], "private digest")

    def offer(self, version, missing):
        self.confirm()
        self.absent("files/inbox")
        require(not self.private("mkdir", "files/inbox"), "inbox already exists")
        files = {}
        for name in ("manifest.json", "manifest.sig", "Rule.dll", "Eligibility.dll"):
            if missing and name == "Eligibility.dll":
                continue
            key = version + "/" + name
            path = "files/inbox/" + name
            files[path] = self.build["offers"][key]
            self.write(path, (self.run / "offers" / key).read_bytes(), files[path])
        self.hashes(files)
        if missing:
            self.absent("files/inbox/Eligibility.dll")

    def receipt(self, nonce):
        version, step, reason, staged, error = SEQUENCE[len(self.events)]
        name = f"files/{nonce}.{step}.json"
        read = ("if [ -f files/failure.txt ]; then echo FAILED; head -c 2048 files/failure.txt; "
                f"elif [ -f {name} ]; then cat {name}; else echo WAIT; fi")
        for _ in range(100):
            result = self.shell(shlex.join(["run-as", self.pkg, "sh", "-c", read]))
            if result != "WAIT":
                break
            self.calls.wait()
        require(result != "WAIT" and not result.startswith("FAILED"), f"missing {step} receipt")
        record = json.loads(result, object_pairs_hook=unique)
        require(set(record) == SEMANTIC_FIELDS and record["nonce"] == nonce
                and (record["version"], record["step"], record["reason"], record["error"]) ==
                (version, step, reason, error), "wrong receipt")
        require(record["staged"] == (self.build["offers"][staged + "/manifest.json"] if staged else None),
                "unexpected staged module")
        module = (self.build["fixed"]["baseline/Rule.dll"] if version == "A"
                  else self.build["offers"][version + "/Rule.dll"])
        expected = [] if step == "entry_failed" else EXPECTED["A" if version == "A" else "B"]
        check_platform(record, self.build["target"], self.build["runtime"])
        require(record["entry"] == "Business.Reward" and record["module"] == module
                and type(record["generation"]) is int and record["generation"] == GENERATIONS[len(self.events)]
                and encode(record["points"]) == encode(POINTS) and encode(record["allowed"]) == encode(expected),
                "receipt does not match frozen host, module, rule or journal")
        pid = self.pid()
        require(pid and type(record["pid"]) is int and pid == record["pid"], "observed PID mismatch")
        if step in ("pause", "resume"):
            require(pid == self.events[-1]["pid"], "process changed during lifecycle")
        self.events.append(record)
        return pid

    def journal(self, name="selection.json"):
        state = json.loads(self.private("cat", "files/slots/" + name), object_pairs_hook=unique)
        require(set(state) == {"Generation", "Current", "Previous", "Pending", "Attempt", "Quarantined"}
                and type(state["Generation"]) is int and state["Previous"] is None, "unexpected journal")
        for slot in (state["Current"], state["Pending"]):
            if slot is not None:
                require(set(slot) == {"DirectoryId", "Manifest"} and re.fullmatch(
                    "[a-f0-9]{8}-[a-f0-9]{4}-4[a-f0-9]{3}-[89ab][a-f0-9]{3}-[a-f0-9]{12}",
                    slot["DirectoryId"]), "unexpected journal slot")
        return state

    def interrupt(self, pid, started, observed):
        before = self.journal()
        after = self.journal("confirmed.next")
        pending = before["Pending"]
        require(before["Generation"] == 5 and before["Current"] is None
                and before["Quarantined"] == [self.build["offers"]["Missing/manifest.json"]]
                and before["Attempt"] is not None
                and before["Attempt"] == self.events[-1]["attempt"]
                and pending["Manifest"] == self.build["offers"]["B/manifest.json"], "wrong pending B")
        require(after == before | dict(Generation=6, Current=pending, Previous=None, Pending=None, Attempt=None),
                "wrong uncommitted confirmation")
        gone = self.stop(pid)
        require(started < observed < gone and gone - started < 45_000_000_000, "missed cut deadline")
        require(self.journal() == before and self.journal("confirmed.next") == after, "interruption not preserved")
        self.cut = dict(pid=pid, startNs=started, observedNs=observed, goneNs=gone, elapsedNs=gone - started)

    def confirmed(self):
        state = self.journal()
        expected = self.build["offers"]
        require(state["Generation"] == 9 and state["Current"]["Manifest"] == expected["B2/manifest.json"]
                and state["Pending"] is None and state["Attempt"] is None and state["Quarantined"] == [
                    expected["Missing/manifest.json"], expected["B/manifest.json"]], "wrong B2 journal")
        return state

    def exercise(self, nonces):
        require(len(nonces) == len(set(nonces)) == len(OFFERS)
                and all(re.fullmatch("[0-9a-f]{24}", n) for n in nonces), "invalid cold-start nonces")
        fixed = {"files/fixed/" + name: self.build["fixed"][name] for name in FIXED}
        confirmed = None
        for index, (nonce, offer) in enumerate(zip(nonces, OFFERS, strict=True)):
            self.stage = f"launch-{index + 1}"
            self.confirm()
            require(self.pid() is None, "process still running")
            self.absent("files/inbox")
            hold = index == 4
            started = self.start(nonce, hold=hold)
            pid = self.receipt(nonce)
            observed = self.calls.ended
            if hold:
                self.interrupt(pid, started, observed)
                self.hashes(fixed)
                continue
            self.hashes(fixed)
            if offer:
                self.offer(*offer)
                self.start(nonce, home=True)
                self.receipt(nonce)
                self.confirm()
                self.start(nonce)
                self.receipt(nonce)
                self.absent("files/inbox")
            if index == 7:
                confirmed = self.confirmed()
            if index == 8:
                require(self.confirmed() == confirmed, "B2 selection changed")
            self.stop(pid)

        modules = {"A": self.build["fixed"]["baseline/Rule.dll"]}
        manifests = {}
        for version in ("Missing", "B", "B2"):
            modules[version] = self.build["offers"][version + "/Rule.dll"]
            manifests[version] = self.build["offers"][version + "/manifest.json"]
        require(check_timeline(self.events, modules, manifests, self.build["target"], self.build["runtime"]) == 9,
                "incomplete timeline")
        self.stage = "collected"

    def trace(self):
        return dict(buildPin=BUILD_PIN, apk=self.build["apk"], device=DEVICE, model=MODEL, abi=ABI,
                    events=self.events, cut=self.cut)

    def execute(self, nonces):
        try:
            sdk = self.preflight()
            self.install()
            self.exercise(nonces)
            return sdk
        finally:
            self.cleanup()


def sources():
    paths = (HERE / "phone.py", HERE / "device.py", HERE / "build.py", HERE.parents[1] / "startup/run.py")
    return {path.name: digest(path) for path in paths}


def installation(phone):
    return dict(package=phone.pkg, installed=phone.owned, attempted=phone.attempted, bound=phone.bound,
                marker=phone.marker, state=phone.cleanup_state, limited_recovery=phone.limited_recovery)


def reasons(error):
    messages = []
    while error is not None:
        messages.append(str(error) if isinstance(error, (AssertionError, RuntimeError)) else type(error).__name__)
        error = error.__context__
    return list(reversed(messages))


def collect(run, pin, out, serial, owner):
    run, out = run.resolve(), out.resolve()
    require(not out.is_relative_to(ROOT.resolve()) and not out.is_relative_to(run)
            and not os.path.lexists(out), "new external output required")
    build = artifact(run, pin)
    key = serial_key(serial)
    out.mkdir(parents=True, exist_ok=False)
    token = secrets.token_bytes(32)
    nonces = [secrets.token_hex(12) for _ in OFFERS]
    header = dict(buildPin=pin, apk=build["apk"], package=build["package"], sources=sources(),
                  serialSha256=key, nonces=nonces, marker=sha(token),
                  markerWire=sha(base64.b64encode(token)), startUtcNs=time.time_ns())
    initial = save(out / "start.json", header)
    errors, sdk = [], None
    with (out / "calls.jsonl").open("xb") as log:
        calls = Calls(key, run=run, serial=serial, owner=owner, log=log)
        phone = Phone(calls, run, build, header["marker"], header["markerWire"], token)
        try:
            sdk = phone.execute(nonces)
        except (Exception, KeyboardInterrupt) as error:
            errors = reasons(error)
    trace = save(out / "trace.json", phone.trace())
    cleanup = save(out / "cleanup.json", installation(phone))
    passed = not errors and phone.stage == "collected" and phone.cleanup_state == "verified"
    summary = dict(schema="nova.rfport02.phone.v1", status="PASSED" if passed else "FAILED",
                   buildPin=pin, start=initial, calls=digest(out / "calls.jsonl"), trace=trace, cleanup=cleanup,
                   commandCount=calls.count, receipts=len(phone.events), stage=phone.stage, errors=errors,
                   sdk=sdk, endUtcNs=time.time_ns(), physicalDisconnect="not_tested")
    summary_pin = save(out / "summary.json", summary)
    print(json.dumps(dict(status=summary["status"], summaryPin=summary_pin, stage=phone.stage,
                          cleanup=phone.cleanup_state, errors=errors)))
    return 0 if passed else 1


def verify(run, pin, out, summary_pin):
    require(isinstance(summary_pin, str) and re.fullmatch("[a-f0-9]{64}", summary_pin), "summary pin")
    build = artifact(run, pin)
    summary = document(out / "summary.json", summary_pin)
    require(summary["schema"] == "nova.rfport02.phone.v1" and summary["status"] == "PASSED"
            and summary["buildPin"] == pin and summary["stage"] == "collected"
            and summary["errors"] == [] and summary["physicalDisconnect"] == "not_tested", "failed collection")
    header = document(out / "start.json", summary["start"])
    require(header["buildPin"] == pin and header["apk"] == build["apk"] and header["package"] == build["package"]
            and header["sources"] == sources() and type(header["startUtcNs"]) is int
            and type(summary["endUtcNs"]) is int and 0 < header["startUtcNs"] < summary["endUtcNs"], "wrong session")
    raw = (out / "calls.jsonl").read_bytes()
    require(sha(raw) == summary["calls"], "call history changed")
    records = [json.loads(line, object_pairs_hook=unique) for line in raw.splitlines()]
    calls = Calls(header["serialSha256"], records=records)
    phone = Phone(calls, run, build, header["marker"], header["markerWire"])
    sdk = phone.execute(header["nonces"])
    require(sdk == summary["sdk"] and calls.count == len(records) == summary["commandCount"]
            and len(phone.events) == summary["receipts"] == 19, "incomplete replay")
    trace = document(out / "trace.json", summary["trace"])
    cleanup = document(out / "cleanup.json", summary["cleanup"])
    require(encode(trace) == encode(phone.trace()) and encode(cleanup) == encode(installation(phone))
            and phone.cleanup_state == "verified", "replay differs")
    return dict(status="MATCHED_OFFLINE_ONLY", deviceExecution="not_run", starts=len(OFFERS), receipts=19,
                cleanup=phone.cleanup_state, cutElapsedNs=phone.cut["elapsedNs"], summaryPin=summary_pin)


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    modes = parser.add_subparsers(dest="mode", required=True)
    for mode in ("collect", "verify"):
        cmd = modes.add_parser(mode, allow_abbrev=False)
        cmd.add_argument("--run", type=Path, required=True)
        cmd.add_argument("--pin", required=True)
        cmd.add_argument("--out", type=Path, required=True)
        cmd.add_argument("--serial" if mode == "collect" else "--summary-pin", required=True)
        if mode == "collect":
            cmd.add_argument("--slot-owner", required=True)
    args = parser.parse_args()
    if args.mode == "collect":
        return collect(args.run, args.pin, args.out, args.serial, args.slot_owner)
    print(json.dumps(verify(args.run, args.pin, args.out, args.summary_pin)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
