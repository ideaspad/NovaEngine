"""Mac-only field entry. No listener or device access when imported or tested."""

from __future__ import annotations

import argparse
import json
import secrets
import socket
import subprocess
import sys
import threading
import time
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from queue import Empty, Queue
from uuid import UUID

sys.path.insert(0, str(Path(__file__).resolve().parent))
from handoff import HERE, ORDER, canonical, check, digest, offered, parse, sha, validate
from replay import activation, browser, hardware, journal, measured, origin, stable

PAGE = b'<!doctype html><meta charset="utf-8"><meta name="viewport" content="width=device-width"><link rel="icon" href="data:,"><title>RFPORT-04</title><p id="status">Checking the authorized test origin...</p><script src="./clock.js"></script>'
MIME = {
    ".html": "text/html; charset=utf-8",
    ".js": "text/javascript",
    ".mjs": "text/javascript",
    ".wasm": "application/wasm",
    ".json": "application/json",
}


def paired(tool):
    # The operator must first isolate exactly one paired USB test device. Query
    # only these three individual public properties. Never list or log UDIDs.
    check(
        tool.is_absolute() and tool.is_file() and tool.name == "ideviceinfo", "approved ideviceinfo required"
    )
    fields = {}
    for name, key in [("family", "DeviceClass"), ("model", "ProductType"), ("version", "ProductVersion")]:
        result = subprocess.run(
            [tool, "-k", key], stdin=subprocess.DEVNULL, capture_output=True, timeout=12, check=False
        )
        check(result.returncode == 0 and not result.stderr.strip(), "paired USB property unavailable")
        fields[name] = result.stdout.decode().strip()
    hardware(fields)
    return fields


class Session:
    def __init__(self, kit, root, port, device, log):
        self.kit = kit
        self.origin = root
        self.host = origin(root)
        self.port = port
        self.device = device
        self.log = log
        self.lock = threading.RLock()
        self.notices = Queue()
        self.phase = 0
        self.token = secrets.token_hex(16)
        self.control = "/control/" + self.token
        self.ready = None
        self.side = None
        self.challenge = None
        self.samples = []
        self.loaded = False
        self.complete = False
        self.first_meta = None

    def wait(self, event):
        try:
            actual = self.notices.get(timeout=180)
        except Empty:
            raise TimeoutError("no browser event before " + event) from None
        check(actual == event, "missing or invalid browser step " + event)

    def sample(self, data):
        if self.challenge is None:
            step = data["step"]
            pre = self.phase == 0 and not self.loaded
            check(
                (pre or self.phase == len(ORDER))
                and not self.complete
                and step == ("before" if pre else "after")
                and set(data) == {"step", "description"},
                "unexpected clock stage",
            )
            meta = data["description"]
            browser(meta, self.device, pre, self.kit.identity["site"])
            if pre:
                self.first_meta = meta
            else:
                check(
                    self.first_meta is not None
                    and meta["agent"] == self.first_meta["agent"]
                    and meta["platform"] == self.first_meta["platform"],
                    "different browser",
                )
            self.side = step
            self.samples = []
            self.log(step, description=meta)
        else:
            end = time.time_ns()
            check(
                set(data) == {"challenge", "wallMs"}
                and data["challenge"] == self.challenge
                and type(data["wallMs"]) is int
                and 0 < end - self.start < 750_000_000,
                "stale clock response",
            )
            self.samples.append([self.start, data["wallMs"] * 1_000_000, end])
            if len(self.samples) == 3:
                self.challenge = None
                before = self.side == "before"
                self.log("clockBefore" if before else "clockAfter", samples=self.samples)
                if before:
                    self.loaded = True
                    launch = "/index.html?gesture#" + self.token + "." + self.kit.identity["site"]
                    self.log("launch", urlSha256=sha((self.origin + launch).encode()))
                    return {"launch": launch}, None
                self.complete = True
                return {"done": True}, "finished"
        self.challenge = secrets.token_hex(16)
        self.start = time.time_ns()
        return {"challenge": self.challenge}, None

    def get(self, path):
        if path == self.control + "/start":
            check(not self.loaded and self.side is None, "used start page")
            return 200, PAGE, MIME[".html"]
        if path == self.control + "/finish":
            check(self.phase == len(ORDER) and not self.complete and self.side == "before", "early finish")
            return 200, PAGE, MIME[".html"]
        if path == self.control + "/clock.js":
            check(not self.loaded or self.phase == len(ORDER), "unexpected control page")
            return 200, self.kit.script, MIME[".js"]
        if path == "/favicon.ico":
            return 404, b"", "text/plain"
        check(self.loaded and not self.complete, "no content before origin validation")
        if path.startswith(self.control + "?probe="):
            value = path.split("?probe=", 1)[1]
            check(
                self.phase == 4 and str(UUID(value)) == value and UUID(value).version == 4,
                "unexpected connectivity probe",
            )
            self.log("probe")
            return 204, b"", "text/plain"
        if path == "/index.html?gesture":
            path = "/index.html"
        if path == "/worker.js?pin=" + self.kit.identity["site"]:
            path = "/worker.js"
        check(path in self.kit.blobs, "unknown resource")
        if path.startswith("/packages/"):
            check(offered(path, self.phase), "business package unavailable")
        self.log("get", path=path, sha256=self.kit.files[path])
        return 200, self.kit.blobs[path], MIME.get(Path(path).suffix, "application/octet-stream")

    def report(self, raw):
        data = parse(raw)
        if data.get("event") == "error":
            self.log("applicationFailure", phase=self.phase, diagnosticSha256=sha(raw))
            raise ValueError("application refused the run")
        check(self.loaded and self.phase < len(ORDER) and self.token not in canonical(data), "wrong session")
        event = data["event"]
        if event == "ready":
            check(
                self.phase == 6
                and self.ready is None
                and set(data) == {"event", "phase", "receipt", "readyMs"}
                and type(data["readyMs"]) is int
                and data["phase"] == "late"
                and data["receipt"]["version"] == "B3"
                and data["receipt"]["generation"] == 8
                and data["receipt"]["result"]["frame"] == 1
                and stable({"event": "ready", "receipt": data["receipt"]})
                == stable({"event": "ready", "receipt": self.kit.reports[6]["receipt"]}),
                "premature B3 activation",
            )
            measured(data["receipt"], self.kit, set(), 0)
            self.ready = data
            self.log("ready", data=data)
            return event
        check(
            event == ORDER[self.phase] and stable(data) == stable(self.kit.reports[self.phase]),
            "wrong application state",
        )
        if event == "first":
            check(
                data["browser"] == self.first_meta["agent"]
                and data["platform"] == self.first_meta["platform"],
                "first frame is from another browser",
            )
            measured(data["receipt"], self.kit, set(), 0)
        if event == "late":
            check(self.ready is not None, "missing activation")
            activation(self.ready, data, self.origin)
        # No package is available before the verified A frame has been journaled.
        self.log("report", data=data)
        self.phase += 1
        return event


class Handler(BaseHTTPRequestHandler):
    timeout = 0.6

    def log_message(self, *args):
        pass

    def respond(self, status, body=b"", kind="text/plain"):
        self.send_response(status)
        self.send_header("Cache-Control", "no-store, no-transform")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Connection", "close")
        self.end_headers()
        if body:
            self.wfile.write(body)
        self.wfile.flush()

    def request_data(self, session):
        check(
            self.client_address[0] == "127.0.0.1"
            and self.headers.get_all("Host") == [session.host]
            and self.raw_requestline.split()[1] == self.path.encode("ascii")
            and not any(
                k in self.headers
                for k in ("Cookie", "Authorization", "Proxy-Authorization", "Transfer-Encoding")
            ),
            "not the reserved route",
        )
        origins = self.headers.get_all("Origin", [])
        if self.command == "GET":
            check(
                origins in ([], [session.origin])
                and self.headers.get_all("Content-Length", []) in ([], ["0"]),
                "GET origin",
            )
            with session.lock:
                response = session.get(self.path)
            self.respond(*response)
            return
        check(
            self.command == "POST"
            and origins == [session.origin]
            and self.path in (session.control, session.control + "/sample"),
            "POST origin",
        )
        (size,) = self.headers.get_all("Content-Length", [])
        check(size.isdecimal() and 0 < int(size) <= 65536, "control size")
        data = self.rfile.read(int(size))
        check(len(data) == int(size), "incomplete report")
        with session.lock:
            if self.path == session.control:
                notice = session.report(data)
                answer = (204, b"", "text/plain")
            else:
                result, notice = session.sample(parse(data))
                answer = (200, canonical(result).encode(), MIME[".json"])
            self.respond(*answer)
            if notice:
                session.notices.put(notice)

    def serve(self):
        session = self.server.session
        try:
            self.request_data(session)
        except (ValueError, TypeError, LookupError, AttributeError, OSError) as exc:
            with session.lock:
                session.log("refused", category=type(exc).__name__)
                session.notices.put("error")
            self.close_connection = True
            self.respond(400)

    do_GET = do_POST = serve


class Loopback(ThreadingHTTPServer):
    daemon_threads = False
    allow_reuse_address = True
    allow_reuse_port = False

    def handle_error(self, request, client_address):
        self.session.notices.put("error")


@contextmanager
def reserved(session):
    with Loopback(("127.0.0.1", session.port), Handler, bind_and_activate=False) as server:
        server.session = session
        server.server_bind()
        check(not server.socket.getsockopt(socket.SOL_SOCKET, socket.SO_ACCEPTCONN), "unexpected listener")
        yield server


@contextmanager
def active(server):
    session = server.session
    server.server_activate()
    check(server.socket.getsockopt(socket.SOL_SOCKET, socket.SO_ACCEPTCONN), "listener did not start")
    session.log("bound", address="127.0.0.1", port=session.port)
    worker = threading.Thread(target=server.serve_forever, args=(0.04,))
    worker.start()
    try:
        yield
    finally:
        server.shutdown()
        worker.join()


def exercise(session):
    site = session.origin + session.control
    endpoint = {"address": "127.0.0.1", "port": session.port}
    with reserved(session) as first, active(first):
        print("Open in a fresh dedicated Safari tab:", site + "/start", flush=True)
        for event in ORDER[:4]:
            session.wait(event)
    # First listener and every handler are now closed. A new bound socket
    # reserves the same port without listening during the offline navigation.
    with reserved(session) as again:
        session.log("closed", **endpoint, reserved=True)
        time.sleep(20.1)
        session.log("reopen", **endpoint)
        with active(again):
            for event in ("offline", "lost", "ready"):
                session.wait(event)
            print("Tap the visible B3 button once in the test tab. Do not retry.", flush=True)
            for event in ("late", "recovered", "complete"):
                session.wait(event)
            print("Use this same test tab for the final clock check:", site + "/finish", flush=True)
            session.wait("finished")
    session.log("released", **endpoint)


def capture(args):
    check(
        sys.platform == "darwin" and args.paired_single_device and args.approved_private_route,
        "dedicated paired Mac and approved isolated route required",
    )
    origin(args.origin)
    check(
        1024 <= args.port <= 65535
        and args.out.is_absolute()
        and not args.out.exists()
        and not args.out.resolve().is_relative_to(HERE),
        "new absolute output outside the kit and a reserved port required",
    )
    kit = validate(HERE, args.inventory_pin)
    args.out.mkdir(parents=True)
    file = args.out / "events.jsonl"

    def log(action, **values):
        entry = {"action": action, "timeNs": time.time_ns(), "tickNs": time.monotonic_ns(), **values}
        with file.open("ab") as stream:
            stream.write((canonical(entry) + "\n").encode())

    try:
        device = paired(args.ideviceinfo)
        log(
            "prepared",
            identity=kit.identity,
            inventory=kit.inventory,
            mac=sys.platform,
            pairedSingleDevice=True,
            origin=args.origin,
            port=args.port,
            device=device,
        )
        session = Session(kit, args.origin, args.port, device, log)
        exercise(session)
        same = paired(args.ideviceinfo)
        check(same == device, "device changed during capture")
        log("returned", listenerClosed=True, device=same)
        pin = digest(file)
        print("Events SHA-256", pin)
        result = journal(args.out, pin, kit)
        with (args.out / "result.json").open("x", encoding="utf8") as f:
            json.dump(result, f, indent=2)
        print("Receiver checks complete. Close only the test tabs and have the route owner confirm cleanup.")
    except BaseException as exc:
        # Keep the original journal immutable even when post-capture replay fails.
        with (args.out / "failure.json").open("x", encoding="utf8") as f:
            json.dump({"failure": type(exc).__name__, "events": digest(file) if file.exists() else None}, f)
        raise


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    for key in ("origin", "inventory-pin"):
        p.add_argument("--" + key, required=True)
    for key in ("out", "ideviceinfo"):
        p.add_argument("--" + key, type=Path, required=True)
    p.add_argument("--port", type=int, required=True)
    for key in ("paired-single-device", "approved-private-route"):
        p.add_argument("--" + key, action="store_true", required=True)
    capture(p.parse_args())
