"""Replay the exact run07 site in the scheduled, disposable Android System WebView."""
from __future__ import annotations

import argparse
from contextlib import contextmanager
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import os
from pathlib import Path
from queue import Empty, Queue
import re
import secrets
import socket
import struct
import threading
import time

import shell_apk
from verify_mobile import (AUTHORITY, DEVICE, HOST, ORDER, ORIGIN, PHONE, ROOT, SITE_PIN, canonical,
                           desktop_record, digest, document, offered, reconstruct, require, sources, verify)


ADB = Path("E:/NovaRecheck30/HostTools/sdk/platform-tools/adb.EXE")
LOOPBACK = "127.0.0.1"
REMOTE, LOCAL = f"tcp:{PHONE}", f"tcp:{HOST}"
TYPES = {".html": "text/html; charset=utf-8", ".js": "text/javascript", ".mjs": "text/javascript",
         ".wasm": "application/wasm", ".json": "application/json"}


def connect(serial):
    # The shell transport checks the active device and port leases, then calls
    # only the fixed -P 5037 -s <serial> transport. Validate hardware before use.
    require(shell_apk.ADB == ADB and shell_apk.PORT == PHONE, "unexpected shell configuration")
    adb = shell_apk.connect(serial)
    require(adb("get-state") == "device", "phone unavailable")
    props = ("ro.product.model", "ro.product.device", "ro.product.cpu.abi", "ro.build.version.release")
    actual = dict(zip(DEVICE, (adb("shell", "getprop", name) for name in props)))
    require(actual == DEVICE and adb("shell", "getprop", "ro.kernel.qemu") != "1", "unexpected phone")
    return adb, actual


def mapping(adb):
    matches = []
    for line in adb("reverse", "--list").splitlines():
        fields = line.split()
        if REMOTE in fields:
            require(len(fields) in (2, 3) and fields[-2] == REMOTE, "ambiguous reverse mapping")
            matches.append(fields[-1])
    require(len(matches) <= 1, "duplicate reverse mapping")
    return matches[0] if matches else None


def residual(adb):
    try:
        destination = mapping(adb)
    except Exception:
        return "unknown"
    if destination is None:
        return "absent"
    return "same-destination" if destination == LOCAL else "changed"


@contextmanager
def reverse(adb, log):
    require(mapping(adb) is None, "reserved phone port already mapped")
    log("vacant", phone=PHONE, destination=None)
    try:
        adb("reverse", "--no-rebind", REMOTE, LOCAL)
    except BaseException:
        # A lost response cannot establish ownership, even if the destination
        # now matches. Only inspect our port and retain the ambiguity.
        log("reservationFailure", phone=PHONE, residual=residual(adb))
        raise
    try:
        require(mapping(adb) == LOCAL, "reverse not established")
        log("mapped", phone=PHONE, destination=HOST)
        yield
    finally:
        status = residual(adb)
        if status != "same-destination":
            log("cleanupRefused", phone=PHONE, residual=status)
            raise RuntimeError("reverse changed, refusing removal")
        try:
            log("owned", phone=PHONE, destination=HOST)
        finally:
            try:
                adb("reverse", "--remove", REMOTE)
                require(mapping(adb) is None, "reverse still present")
            except BaseException:
                log("removalFailure", phone=PHONE, residual=residual(adb))
                raise
        log("removed", phone=PHONE, destination=None)


def calibrate(adb):
    samples = []
    for _ in range(3):
        start = time.time_ns()
        stamp = adb("shell", "date", "+%s%N")
        end = time.time_ns()
        require(re.fullmatch(r"\d{19}", stamp), "need Android nanosecond date")
        samples.append([start, int(stamp), end])
    return samples


def freeze(desktop, pin):
    _, files, _ = desktop_record(desktop, pin)
    blobs = {}
    for path, expected in files.items():
        base = desktop if path.startswith("/packages/") else desktop / "install/site"
        data = (base / path[1:]).read_bytes()
        require(sha256(data).hexdigest() == expected, "source changed before serving")
        blobs[path] = (expected, data)
    return blobs


class Run:
    def __init__(self, out, blobs, token):
        self.events = out / "events.jsonl"
        self.lock = threading.RLock()
        self.received = Queue()
        self.phase = 0
        self.blobs = blobs
        self.control = "/control/" + token
        self.active = False

    def log(self, action, **data):
        with self.lock:
            row = dict(action=action, timeNs=time.time_ns(), tickNs=time.monotonic_ns(), **data)
            with self.events.open("ab") as log:
                log.write((canonical(row) + "\n").encode())

    def get(self, target):
        with self.lock:
            if re.fullmatch(self.control + r"\?probe=[0-9a-f]{8}-(?:[0-9a-f]{4}-){3}[0-9a-f]{12}", target):
                require(self.phase == 4, "probe outside recovery")
                self.log("ping")
                return 204, b"", "text/plain"
            if target == "/favicon.ico" and target not in self.blobs:
                # Browsers may request an implicit icon on the initial visit.
                self.log("absent", path=target, status=404)
                return 404, b"", "text/plain"
            path = "/worker.js" if target == "/worker.js?pin=" + SITE_PIN else target
            require(path in self.blobs, "unknown file")
            if path.startswith("/packages/"):
                require(offered(path, self.phase), "premature package")
            pin, data = self.blobs[path]
            self.log("get", path=path, sha256=pin)
            return 200, data, TYPES.get(Path(path).suffix, "application/octet-stream")

    def report(self, raw):
        with self.lock:
            report = document(raw)
            token = self.control.removeprefix("/control/")
            if report["event"] == "error":
                self.log("browserError", error=str(report["error"]).replace(token, "[redacted]")[:512])
                raise ValueError("WebView reported a failure")
            require(token not in canonical(report) and self.phase < len(ORDER) and
                    report["event"] == ORDER[self.phase], "unexpected browser report")
            self.log("report", report=report)
            self.phase += 1
            return report["event"]

    def wait(self, expected):
        for event in expected:
            try:
                received = self.received.get(timeout=180)
            except Empty:
                raise TimeoutError(f"WebView timeout before {event}") from None
            require(received == event, f"WebView failed before {event}, inspect events.jsonl")


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    timeout = 0.75  # drain idle WebView preconnects within the boot.js grace period

    def log_message(self, fmt, *args):
        pass  # The control path contains a one-use token.

    def reply(self, status, data=b"", mime="text/plain"):
        self.send_response(status)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("Cross-Origin-Resource-Policy", "same-origin")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.end_headers()
        if data:
            self.wfile.write(data)
        self.wfile.flush()

    def handle_site(self):
        run = self.server.run
        try:
            require(run.active and self.client_address[0] == LOOPBACK and
                    self.headers.get_all("Host") == [AUTHORITY] and
                    self.raw_requestline.split()[1] == self.path.encode("ascii") and
                    not any(k in self.headers for k in ("Transfer-Encoding", "Cookie", "Authorization")),
                    "request boundary")
            origins = self.headers.get_all("Origin", [])
            if self.command == "GET":
                require(origins in ([], [ORIGIN]) and self.headers.get_all("Content-Length", []) in ([], ["0"]),
                        "GET headers")
                self.connection.settimeout(15)
                try:
                    self.reply(*run.get(self.path))
                finally:
                    self.connection.settimeout(self.timeout)
                return
            require(self.path == run.control and origins == [ORIGIN], "control origin")
            length, = self.headers.get_all("Content-Length", [])
            require(length.isdecimal() and 0 < int(length) <= 65536, "receipt size")
            body = self.rfile.read(int(length))
            require(len(body) == int(length), "short receipt")
            event = run.report(body)
            self.reply(204)
            run.received.put(event)
        except Exception as error:
            run.log("rejected", reason=type(error).__name__)
            run.received.put(None)
            self.close_connection = True
            self.reply(400)

    do_GET = do_POST = handle_site


class Site(ThreadingHTTPServer):
    allow_reuse_address = False

    def __init__(self, run):
        super().__init__((LOOPBACK, HOST), Handler, bind_and_activate=False)
        self.run = run
        self.workers = []
        self.thread = None
        self.bound = False
        if os.name == "nt":
            self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)

    def server_bind(self):
        super().server_bind()
        self.bound = True

    def __exit__(self, *exc):
        if self.socket.fileno() != -1:
            try:
                self.drain()
            finally:
                self.server_close()
            if self.bound:
                self.run.log("released", address=LOOPBACK, host=HOST)

    def process_request(self, request, client_address):
        # Retain the listener until the last worker and preconnect have ended.
        worker = threading.Thread(target=self.process_request_thread, args=(request, client_address))
        worker.start()
        self.workers.append(worker)

    def listen(self):
        self.server_activate()
        require(self.socket.getsockopt(socket.SOL_SOCKET, socket.SO_ACCEPTCONN), "listener did not start")
        self.run.log("bound", address=LOOPBACK, host=HOST)
        worker = threading.Thread(target=self.serve_forever, args=(0.05,), daemon=True)
        worker.start()
        self.thread = worker

    def drain(self):
        if self.thread is not None:
            self.shutdown()
            self.thread.join()
            for worker in self.workers:
                worker.join()
            self.thread = None

    def shutdown_request(self, request):
        if os.name == "nt":
            # Keep-alive handlers finish on peer close or idle timeout. Avoid
            # leaving a server-side TIME_WAIT that would defeat exclusive rebind.
            request.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("HH", 1, 0))
            request.close()
        else:
            super().shutdown_request(request)

    def handle_error(self, request, client_address):
        self.run.log("handlerFailed")
        self.run.received.put(None)


def exercise(run, adb, shell, url):
    with Site(run) as first, Site(run) as reserved:
        first.server_bind()
        first.listen()
        with reverse(adb, run.log), shell as device:
            run.log("clockBefore", samples=calibrate(adb))
            run.log("launch", urlSha256=sha256(url.encode()).hexdigest())
            run.active = True
            device.open(url)
            run.wait(ORDER[:4])
            first.drain()
            first.server_close()
            # Immediately bind the pre-created socket, without listen(). A
            # competing bind aborts the run and enters the normal cleanup.
            try:
                reserved.server_bind()
            except BaseException:
                run.log("reservationLost", host=HOST)
                raise
            require(not reserved.socket.getsockopt(socket.SOL_SOCKET, socket.SO_ACCEPTCONN), "listener still open")
            run.log("closed", address=LOOPBACK, host=HOST, reserved=True)
            time.sleep(20)
            run.log("reopen", address=LOOPBACK, host=HOST)
            reserved.listen()
            run.wait(ORDER[4:])
            run.log("clockAfter", samples=calibrate(adb))


def mobile(out, desktop, desktop_pin, build, build_pin, serial):
    desktop, build = desktop.resolve(strict=True), build.resolve(strict=True)
    require(out.is_absolute() and not os.path.lexists(out) and
            not any(out.resolve().is_relative_to(root) for root in (ROOT, desktop, build)),
            "new absolute output outside the checkout and sealed runs required")
    out = out.resolve()
    out.mkdir(parents=True)
    blobs = freeze(desktop, desktop_pin)
    shell_apk.verify_build(build, build_pin)
    token = secrets.token_hex(16)
    run = Run(out, blobs, token)
    run.log("frozen", desktopPin=desktop_pin, site=SITE_PIN, sources=sources(), buildPin=build_pin)
    try:
        adb, identity = connect(serial)
        run.log("device", identity=identity)
        url = f"{ORIGIN}/index.html#{token}.{SITE_PIN}"
        shell = shell_apk.Shell(build, out / "shell", ADB, serial, build_pin)
        exercise(run, adb, shell, url)
        result = reconstruct(out, desktop, desktop_pin)
    except BaseException as error:
        run.log("failed", reason=type(error).__name__)
        raise
    summary = out / "summary.json"
    summary.write_bytes((canonical(result) + "\n").encode())
    pin = digest(summary)
    verify(out, pin, desktop, desktop_pin)
    print("RFPORT-04-REDMI Android System WebView", pin)
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--desktop", type=Path, required=True)
    parser.add_argument("--desktop-pin", required=True)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--build-pin", required=True)
    parser.add_argument("--serial", required=True)
    mobile(**vars(parser.parse_args()))
