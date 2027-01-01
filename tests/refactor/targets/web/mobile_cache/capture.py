"""Rehearse targeted eviction on a private headless desktop Chrome and one loopback origin."""
import argparse
import json
import os
from pathlib import Path
import re
import secrets
import socket
from socketserver import TCPServer
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from evidence import (CONTROL, FLAGS, PLAN, arguments, cache, check, digest, inputs, page,
                      replay, sha, vm)
from service import Handler, Site
from shipment import ROOT, mobile


EVENTS = ["ready", "first", "stage"] + ["trial", "read"] * len(PLAN) + ["offline"]


class RecoveryHandler(Handler):
    # Both reconnect and final receipt have their own finite response.
    # Keep-alive during process teardown can otherwise reset the handler.
    protocol_version = "HTTP/1.0"


class RecoverySite(Site):
    # The primary server needs a fast exclusive rebind, but the final
    # responses must be drained normally, without an immediate TCP reset.
    shutdown_request = TCPServer.shutdown_request


class Session(mobile.Run):
    def __init__(self, out, source, port):
        token = secrets.token_hex(16)
        super().__init__(out, source.files, token)
        self.source, self.host = source, port
        self.address = "127.0.0.1:" + str(port)
        self.origin = "http://" + self.address
        self.url = self.origin + CONTROL + "#" + token + "." + source.identity["site"]

    def get(self, path):
        with self.lock:
            index = (self.phase - 3) // 2
            if path == CONTROL:
                check(self.phase == 0 or (0 <= index < len(PLAN) and EVENTS[self.phase] == "trial"),
                      "unexpected navigation")
                index = max(-1, index)
                data = page(index)
                self.log("page", index=index, sha=sha(data))
                return 200, data, "text/html; charset=utf-8"
            if re.fullmatch(self.control + r"\?probe=[0-9a-f-]{36}", path):
                check(self.phase == len(EVENTS) - 1, "early reconnect")
                self.log("ping")
                return 204, b"", "text/plain"
            key = "/worker.js" if path == self.source.worker else path
            check(key in self.blobs, "route")
            if key.startswith("/packages/"):
                check(self.phase == 2 and key.startswith("/packages/B2/"), "premature delivery")
            mode = "online"
            if 0 <= index < len(PLAN) and key == PLAN[index]["file"]:
                mode = PLAN[index]["mode"]
            status, data = cache.response(self.blobs, key, mode)
            action = "workerCheck" if self.phase and path == self.source.worker else "get"
            self.log(action, path=path, status=status, sha=sha(data))
            return status, data, mobile.TYPES.get(Path(key).suffix, "application/octet-stream")

    def report(self, raw):
        with self.lock:
            item = vm.document(raw)
            check(self.control[9:] not in vm.canonical(item), "unexpected token")
            self.log("report", report=item)
            name = item["event"]
            check(name == EVENTS[self.phase], "unexpected receipt")
            if name == "first":
                self.source.frame(item["receipt"], 0, set(), 0)
            self.phase += 1
            return name


def exercise(session, out, chrome, profile):
    with Site(session) as first, RecoverySite(session) as reserved, (out / "browser.log").open("xb") as log:
        first.server_bind()
        first.listen()
        session.active = True
        env = {k: v for k, v in os.environ.items() if not k.startswith(("CHROME_", "NODE_"))}
        proc = None
        try:
            with session.lock:
                proc = subprocess.Popen([chrome, *FLAGS, "--user-data-dir=" + profile, session.url],
                                        cwd=out, env=env, stdout=log, stderr=log)
                session.log("launch", chrome=digest(chrome), flags=FLAGS, pid=proc.pid)
            session.wait(EVENTS[:-1])
            first.drain()
            first.server_close()
            reserved.server_bind()
            check(not reserved.socket.getsockopt(socket.SOL_SOCKET, socket.SO_ACCEPTCONN), "still listening")
            session.log("closed", address="127.0.0.1", host=session.host, reserved=True)
            time.sleep(20.1)
            session.log("reopen", address="127.0.0.1", host=session.host)
            reserved.RequestHandlerClass = RecoveryHandler
            reserved.listen()
            session.wait(["offline"])
            reserved.drain()
        finally:
            if proc and proc.poll() is None:
                proc.terminate()
                proc.wait(timeout=20)
            session.active = False


def capture(args):
    out, chrome = args.out, args.chrome
    check(1024 <= args.port <= 65535 and chrome.is_file(), "booked port and Chrome executable required")
    check(not any(out.is_relative_to(p) for p in (ROOT, args.desktop, chrome.parent)), "external output only")
    source = inputs(args)
    out.mkdir(exist_ok=False)
    session = Session(out, source, args.port)
    session.log("start", **source.header())
    profile = tempfile.TemporaryDirectory(dir=out, prefix="profile-")
    try:
        exercise(session, out, chrome, profile.name)
    finally:
        # A Chrome utility process may briefly hold the cache open on Windows.
        deadline = time.monotonic() + 15
        while True:
            try:
                profile.cleanup()
                break
            except OSError as exc:
                if getattr(exc, "winerror", None) not in (5, 32, 145) or time.monotonic() > deadline:
                    raise
                time.sleep(.25)
    check(not Path(profile.name).exists(), "profile cleanup")
    session.log("end", profileRemoved=True)
    pin = digest(session.events)
    print("events", pin, flush=True)
    result = replay(out, pin, inputs(args))[1]
    (out / "result.json").write_text(vm.canonical(result) + "\n", encoding="utf-8", newline="\n")
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    arguments(parser)
    parser.add_argument("--chrome", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--port", type=int, required=True)
    capture(parser.parse_args())
