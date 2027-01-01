"""Pinned loopback delivery and the calibrated RFPORT-04 offline interval."""

from __future__ import annotations

import http.server
import os
import socket
import threading
import time
from queue import Empty

from shipment import check, mobile, sha, vm


class Capture(mobile.Run):
    def __init__(self, out, delivery, token, host, phone, forward):
        super().__init__(out, delivery.blobs, token)
        self.pin = delivery.identity["site"]
        self.control_token = token
        self.warm_target = None
        self.warm_url = None
        self.warm_in_use = False
        self.warm_closed = False
        self.landing = None
        self.application = False
        self.host, self.phone, self.forward = host, phone, forward
        self.address = "127.0.0.1:" + str(phone)
        self.origin = "http://" + self.address
        self.url = self.origin + "/index.html?gesture#" + token + "." + self.pin
        self.ready = False
        self.input = False
        self.booted = False

    def get(self, path):
        with self.lock:
            if self.landing and path == self.landing[0]:
                return self.landing[1]()
            if path == "/favicon.ico" and not self.booted:
                return 404, b"", "text/plain"
            check(self.application, "no application request before origin validation")
            if path == "/index.html?gesture":
                check(self.phase == 0, "late online index")
                self.booted = True
                path = "/index.html"
            elif path == "/worker.js?pin=" + self.pin:
                path = "/worker.js"
            elif path.startswith("/worker.js?"):
                raise ValueError("incorrect worker")
            check(self.booted or path == "/favicon.ico", "unauthorized request before navigation")
            return super().get(path)

    def report(self, raw):
        with self.lock:
            data = vm.document(raw)
            check(self.control_token not in vm.canonical(data), "unexpected token in report")
            if data.get("event") == "ready":
                check(
                    not self.ready
                    and self.phase == 6
                    and data["phase"] == "late"
                    and data["receipt"]["version"] == "B3"
                    and data["receipt"]["generation"] == 8
                    and data["receipt"]["result"]["frame"] == 1,
                    "unverified user activation",
                )
                self.ready = True
                self.log("ready", report=data)
                return "ready"
            if data.get("event") == "late":
                check(self.input, "window before input")
            if data.get("event") == "error":
                self.log("browserError", stage=str(data.get("phase", ""))[:20], failureHash=sha(raw))
                raise ValueError("application failed")
            return super().report(raw)

    def wait(self, expected):
        for name in expected:
            try:
                received = self.received.get(timeout=90)
            except Empty:
                raise TimeoutError(f"Android Chrome timeout before {name}") from None
            check(received == name, f"Chrome failed before {name}, retain events.jsonl")


class Handler(mobile.Handler):
    # The original handler assumes fixed ports and an Android WebView shell.
    # Keep its no-store headers, but compare this session's exact authority.
    def handle_site(self):
        run = self.server.run
        try:
            check(
                run.active
                and self.client_address[0] == "127.0.0.1"
                and self.headers.get_all("Host") == [run.address]
                and self.raw_requestline.split()[1] == self.path.encode("ascii")
                and not any(k in self.headers for k in ("Transfer-Encoding", "Cookie", "Authorization")),
                "request boundary",
            )
            origins = self.headers.get_all("Origin", [])
            if self.command == "GET":
                check(
                    origins in ([], [run.origin])
                    and self.headers.get_all("Content-Length", []) in ([], ["0"]),
                    "GET",
                )
                self.connection.settimeout(15)
                try:
                    self.reply(*run.get(self.path))
                finally:
                    self.connection.settimeout(self.timeout)
                return
            check(self.command == "POST" and self.path == run.control and origins == [run.origin], "origin")
            (size,) = self.headers.get_all("Content-Length", [])
            check(size.isdecimal() and 0 < int(size) <= 65536, "receipt size")
            raw = self.rfile.read(int(size))
            check(len(raw) == int(size), "truncated")
            event = run.report(raw)
            self.reply(204)
            run.received.put(event)
        except (OSError, ValueError, TypeError, LookupError, RuntimeError, AttributeError) as error:
            run.log("rejected", kind=type(error).__name__)
            run.received.put(None)
            self.close_connection = True
            self.reply(400)

    do_GET = do_POST = handle_site


class Site(mobile.Site):
    def __init__(self, run):
        http.server.ThreadingHTTPServer.__init__(
            self, ("127.0.0.1", run.host), Handler, bind_and_activate=False
        )
        self.run = run
        self.workers = []
        self.thread = None
        self.bound = False
        if os.name == "nt":
            self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)

    def __exit__(self, *exc):
        if self.socket.fileno() != -1:
            try:
                self.drain()
            finally:
                self.server_close()
            if self.bound:
                self.run.log("released", address="127.0.0.1", host=self.run.host)

    def listen(self):
        self.server_activate()
        check(self.socket.getsockopt(socket.SOL_SOCKET, socket.SO_ACCEPTCONN), "listener did not start")
        self.run.log("bound", address="127.0.0.1", host=self.run.host)
        worker = threading.Thread(target=self.serve_forever, args=(0.05,), daemon=True)
        worker.start()
        self.thread = worker


def exercise(run, adb, first, reserved, tab):
    run.log("clockBefore", samples=mobile.calibrate(adb))
    run.log("launch", urlSha256=sha(run.url.encode()), rivalSha256=sha((run.url + ".rival").encode()))
    run.application = True
    tab.navigate()
    run.wait(vm.ORDER[:4])
    # Drain preconnects before stopping the listener. The replacement
    # socket reserves the same port for the entire offline navigation.
    first.drain()
    first.server_close()
    reserved.server_bind()
    check(not reserved.socket.getsockopt(socket.SOL_SOCKET, socket.SO_ACCEPTCONN), "listener not stopped")
    run.log("closed", address="127.0.0.1", host=run.host, reserved=True)
    time.sleep(20.1)
    run.log("reopen", address="127.0.0.1", host=run.host)
    reserved.listen()
    run.wait(("offline", "lost", "ready"))
    tab.press()
    run.wait(("late", "recovered", "complete"))
    tab.confirm()
    run.log("clockAfter", samples=mobile.calibrate(adb))
    run.active = False
