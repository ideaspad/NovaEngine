"""Physical Android Chrome harness for LBSHIP-05 using frozen LBSHIP-03 Web packages.

Serves verified in-memory bytes from an unpacked LBSHIP-03 package, either
directly on the phone's loopback using a pinned test helper, or on a host
loopback port with an explicit reverse mapping. The two modes do not fall back
to one another. Refuses unpinned packages, emulators and unspecified devices.
"""
from __future__ import annotations

import argparse
from contextlib import ExitStack, contextmanager
from dataclasses import dataclass, field
from functools import partial
import hashlib
from http import HTTPStatus
from http.client import HTTPConnection, HTTPException
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
import secrets
import subprocess
import sys
import threading
import time
from typing import Callable
from urllib.parse import urlsplit

from cdp_capture import CdpSessionClient, load_pinned_json
from verify_mobile import (ANDROID_DEVICE_ABI, MobileWebError, _check_plain, _sha256_bytes,
                           android_emulator_reason, load_frozen_web_matrix)

_MIME = {
    ".html": "text/html; charset=utf-8",
    ".js": "text/javascript; charset=utf-8",
    ".mjs": "text/javascript; charset=utf-8",
    ".wasm": "application/wasm",
    ".json": "application/json; charset=utf-8",
    ".webmanifest": "application/manifest+json; charset=utf-8",
}


def load_pinned_app_tree(matrix_info: dict, package_key: str, package_dir: Path) -> tuple[dict, dict[str, bytes]]:
    """Read and verify every file of an unpacked LBSHIP-03 Web package into memory."""
    if package_key not in matrix_info["builds"]:
        raise MobileWebError(f"unsupported packageKey: {package_key}")
    build = matrix_info["builds"][package_key]
    _check_plain(package_dir)
    package_dir = package_dir.resolve()
    receipt_path = package_dir / "receipt.json"
    _check_plain(receipt_path)
    if not receipt_path.is_file():
        raise MobileWebError(f"missing receipt.json in {package_dir}")
    receipt_bytes = receipt_path.read_bytes()
    if _sha256_bytes(receipt_bytes) != build["receipt"]:
        raise MobileWebError("receipt.json digest does not match frozen LBSHIP-03 matrix")
    app_root = package_dir / "app"
    _check_plain(app_root)
    if not app_root.is_dir():
        raise MobileWebError(f"missing app/ directory in {package_dir}")

    actual = {}
    for root, dirs, files in os.walk(app_root):
        root_p = Path(root)
        _check_plain(root_p)
        for d in dirs:
            _check_plain(root_p / d)
        for name in files:
            fp = root_p / name
            _check_plain(fp)
            rel = fp.relative_to(app_root).as_posix()
            data = fp.read_bytes()
            actual[rel] = data

    expected = build["files"]
    if set(actual.keys()) != set(expected.keys()):
        raise MobileWebError("unpacked app/ inventory does not match frozen LBSHIP-03 files")
    for rel, data in actual.items():
        if _sha256_bytes(data) != expected[rel]:
            raise MobileWebError(f"byte mismatch in unpacked app/{rel}")
    return build, actual


class _PinnedHandler(BaseHTTPRequestHandler):
    def __init__(self, *args, store: dict[str, bytes], log: list[dict], lock: threading.Lock,
                 landing: str | None = None, **kwargs):
        self._landing = landing
        self._store = store
        self._log = log
        self._lock = lock
        super().__init__(*args, **kwargs)

    def log_message(self, format: str, *args) -> None:
        return

    def do_GET(self) -> None:
        raw_path = self.path.split("?", 1)[0]
        if self._landing and self.path == self._landing:
            # No application resources until CDP has attached and requested navigation.
            blank = b"<!doctype html><meta charset=utf-8><title>Nova</title>"
            self.send_response(HTTPStatus.OK)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(blank)))
            self.end_headers()
            self.wfile.write(blank)
            return
        if raw_path == "/favicon.ico" and "favicon.ico" not in self._store:
            self.send_response(HTTPStatus.NO_CONTENT)
            self.end_headers()
            return
        rel = "index.html" if raw_path in ("", "/") else raw_path.lstrip("/")
        data = self._store.get(rel)
        if data is None:
            self.send_error(HTTPStatus.NOT_FOUND)
            return
        ctype = _MIME.get(Path(rel).suffix.lower(), "application/octet-stream")
        self.send_response(HTTPStatus.OK)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(data)
        with self._lock:
            self._log.append({
                "path": rel,
                "status": 200,
                "bytes": len(data),
                "sha256": hashlib.sha256(data).hexdigest(),
            })


def start_pinned_server(store: dict[str, bytes], *, landing: str | None = None) -> tuple[ThreadingHTTPServer, threading.Thread, list[dict], int]:
    """Start an ephemeral localhost server backed exclusively by verified in-memory bytes."""
    responses: list[dict] = []
    lock = threading.Lock()
    handler = partial(_PinnedHandler, store=store, log=responses, lock=lock, landing=landing)
    server = ThreadingHTTPServer(("127.0.0.1", 0), handler)
    port = server.server_address[1]
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    try:
        thread.start()
    except BaseException:
        server.server_close()
        raise
    return server, thread, responses, port


def _adb(adb: Path, serial: str, adb_port: int | None):
    if not serial.strip() or android_emulator_reason(serial) or any(c.isspace() for c in serial):
        raise MobileWebError("explicit physical device serial required")
    if adb_port is not None and (type(adb_port) is not int or not 1 <= adb_port <= 65535):
        raise MobileWebError("invalid adb server port")
    cmd = [str(adb), "-P", str(5037 if adb_port is None else adb_port), "-s", serial]

    def run(*args: str) -> str:
        proc = subprocess.run(cmd + list(args), capture_output=True, timeout=40, check=False)
        if proc.returncode != 0:
            # Do not include other devices, mappings or browsing data in reports.
            raise MobileWebError(f"adb {args[0]} failed ({proc.returncode})")
        return proc.stdout.decode("utf-8", errors="replace").strip()

    return run


def probe_physical_android(adb: Path, serial: str, adb_port: int | None = None) -> dict:
    """Verify the explicit ADB serial is an authorized physical ARM64 Android device."""
    run = _adb(adb, serial, adb_port)
    if run("get-state") != "device":
        raise MobileWebError("Android device not authorized/ready")
    model = run("shell", "getprop", "ro.product.model")
    abi = run("shell", "getprop", "ro.product.cpu.abi")
    release = run("shell", "getprop", "ro.build.version.release")
    reason = android_emulator_reason(serial, model, hardware=run("shell", "getprop", "ro.hardware"),
                                     kernel_qemu=run("shell", "getprop", "ro.kernel.qemu"),
                                     boot_qemu=run("shell", "getprop", "ro.boot.qemu"))
    if reason:
        raise MobileWebError(f"physical Android ARM64 device required: {reason}")
    if abi != ANDROID_DEVICE_ABI or not model or not release:
        raise MobileWebError("physical Android ARM64 device required")
    chrome = run("shell", "dumpsys package com.android.chrome | grep 'versionName=' | head -n1")
    version = re.fullmatch(r"versionName=(\d+(?:\.\d+){3})", chrome)
    if not version:
        raise MobileWebError("Chrome package version unavailable")
    return {"deviceId": serial, "deviceModel": model, "osVersion": "Android " + release,
            "abi": abi, "browserVersion": version[1]}


def _devtools(port: int, endpoint: str) -> bytes:
    connection = HTTPConnection("127.0.0.1", port, timeout=8)
    try:
        connection.request("GET", "/json/" + endpoint)
        response = connection.getresponse()
        if response.status != 200:
            raise MobileWebError(f"Chrome target request failed ({response.status})")
        return response.read()
    finally:
        connection.close()


def _targets(port: int) -> list[dict]:
    pages = json.loads(_devtools(port, "list"))
    if not isinstance(pages, list) or not all(isinstance(page, dict) for page in pages):
        raise MobileWebError("invalid Chrome target list")
    return pages


def _owned_page(pages: list[dict], urls: tuple[str, ...]) -> dict | None:
    matches = [page for page in pages if page.get("type") == "page" and page.get("url") in urls]
    if not matches:
        return None
    target = matches[0].get("id")
    if (len(matches) != 1 or not isinstance(target, str) or
            not re.fullmatch(r"[A-Za-z0-9_-]+", target) or
            sum(page.get("id") == target for page in pages) != 1):
        raise MobileWebError("ambiguous Chrome target")
    return matches[0]


def _blank_url() -> str:
    return "about:blank#nova-" + secrets.token_hex(16)


def _create_target(port: int, landing: str, device: dict, audit: dict) -> str:
    """Create one new browser target without navigating or attaching to any existing page."""
    if not re.fullmatch(r"about:blank#nova-[0-9a-f]{32}", landing):
        raise MobileWebError("expected a marked offline landing page")
    version = json.loads(_devtools(port, "version"))
    if not isinstance(version, dict) or version.get("Browser") != "Chrome/" + device["browserVersion"]:
        raise MobileWebError("Chrome DevTools version does not match the installed browser")
    endpoint = version.get("webSocketDebuggerUrl")
    if not isinstance(endpoint, str):
        raise MobileWebError("browser-level CDP endpoint unavailable")
    parsed = urlsplit(endpoint)
    if (parsed.scheme != "ws" or parsed.netloc not in (f"127.0.0.1:{port}", f"localhost:{port}") or
            parsed.query or parsed.fragment or
            not re.fullmatch(r"/devtools/browser(?:/[a-zA-Z0-9_-]+)?", parsed.path)):
        raise MobileWebError("unexpected browser endpoint for this forward")
    protocol = json.loads(_devtools(port, "protocol"))
    if not isinstance(protocol, dict) or not any(
        domain.get("domain") == "Target" and any(
            cmd.get("name") == "createTarget" and
            any(p.get("name") == "url" for p in cmd.get("parameters", []))
            for cmd in domain.get("commands", []))
        for domain in protocol.get("domains", [])
    ):
        raise MobileWebError("browser CDP does not advertise Target.createTarget")
    # Use only the browser socket. No page subscriptions and no discovery of other targets.
    with CdpSessionClient(f"ws://127.0.0.1:{port}" + parsed.path) as browser:
        if browser.send_command("Browser.getVersion").get("product") != version["Browser"]:
            raise MobileWebError("browser identity changed before target creation")
        audit["createRequested"] = True
        reply = browser.send_command("Target.createTarget", {"url": landing})
    target = reply.get("targetId")
    if not isinstance(target, str) or not re.fullmatch(r"[A-Za-z0-9_-]+", target):
        raise MobileWebError("browser did not confirm a target ID")
    return target


@dataclass(frozen=True)
class ChromeSite:
    """Only this fresh Chrome page belongs to the caller. Navigate it after enabling CDP."""
    device: dict
    target: str
    forward_port: int
    landing_url: str
    url: str
    _run: Callable[..., str] = field(repr=False)
    _launch: str = field(repr=False)
    _backgrounds: list[dict] = field(default_factory=list, repr=False)

    @property
    def ws_url(self) -> str:
        return f"ws://127.0.0.1:{self.forward_port}/devtools/page/{self.target}"

    def check_target(self) -> str:
        if not _mapping(self._run, "forward", self.device["deviceId"], self.forward_port,
                        "localabstract:chrome_devtools_remote"):
            raise MobileWebError("lost Chrome forward")
        page = _owned_page(_targets(self.forward_port), (self.landing_url, self.url))
        if not page or page["id"] != self.target:
            raise MobileWebError("Chrome target identity or URL changed")
        return page["url"]

    def activate(self) -> None:
        self.check_target()
        _devtools(self.forward_port, "activate/" + self.target)

    @contextmanager
    def background_page(self):
        """Show a second, controlled blank tab. The driver observes visibility in the first."""
        if self.check_target() != self.url or self.landing_url == self.url:
            raise MobileWebError("expected the running application before backgrounding")
        if any(not item.get("restored") for item in self._backgrounds):
            raise MobileWebError("an earlier background tab has not been restored")
        # Fragments are unique in the target list but never sent to the HTTP service.
        blank = _blank_url() if self._launch == "cdp" else self.landing_url + "#" + secrets.token_hex(16)
        if blank == self.landing_url:
            raise MobileWebError("background and landing markers must be distinct")
        entry = {"urlSha256": _sha256_bytes(blank.encode()), "closed": False, "restored": False}
        self._backgrounds.append(entry)
        other = _open_tab(self._run, self.device, self.forward_port, blank, blank, self._launch, entry)
        entry["target"] = other.target
        if other.target == self.target:
            raise MobileWebError("Chrome did not allocate a distinct background tab")

        def restore():
            other._close()
            entry["closed"] = True
            if self.check_target() != self.url:
                raise MobileWebError("original application URL changed during backgrounding")
            self.activate()
            entry["restored"] = True

        try:
            if self.check_target() != self.url:
                raise MobileWebError("Chrome did not preserve a distinct game tab")
            yield other
        except BaseException as exc:
            try:
                restore()
            except Exception as cleanup:
                exc.add_note(f"background tab cleanup failed ({type(cleanup).__name__})")
            raise
        else:
            restore()

    def _close(self) -> None:
        self.check_target()
        _devtools(self.forward_port, "close/" + self.target)
        deadline = time.monotonic() + 5
        while any(page.get("id") == self.target for page in _targets(self.forward_port)):
            if time.monotonic() >= deadline:
                raise MobileWebError("Chrome did not confirm target closure")
            time.sleep(0.1)


def _open_tab(run, device: dict, forward: int, landing: str, url: str,
              launch: str, audit: dict) -> ChromeSite:
    # Consider prior IDs only during acquisition. Never retain the list or any prior URLs.
    prior = set()
    if not _mapping(run, "forward", device["deviceId"], forward, "localabstract:chrome_devtools_remote"):
        raise MobileWebError("forward unavailable before launch")
    if run("shell", "pidof com.android.chrome || true"):
        prior = {page.get("id") for page in _targets(forward)}
    elif launch == "cdp":
        raise MobileWebError("existing Chrome process required for browser CDP")
    expected = None
    if launch == "cdp":
        expected = _create_target(forward, landing, device, audit)
        if expected in prior:
            raise MobileWebError("Chrome reused an existing ID, closing it is unsafe")
        audit["target"] = expected
    elif launch == "intent":
        run("shell", "am", "start", "-W", "-a", "android.intent.action.VIEW", "-d", landing,
            "--ez", "create_new_tab", "true", "-p", "com.android.chrome")
    else:
        raise MobileWebError("unknown Chrome launch method")
    deadline = time.monotonic() + 30
    while True:
        try:
            pages = _targets(forward)
        except (OSError, HTTPException, ValueError):
            pages = []  # Chrome may still be starting.
        page = _owned_page(pages, (landing,))
        if page:
            if page["id"] in prior:
                raise MobileWebError("Chrome reused an existing ID, closing it is unsafe")
            if expected is not None and page["id"] != expected:
                raise MobileWebError("created target ID differs from the marked page")
            return ChromeSite(device, page["id"], forward, landing, url, run, launch)
        if time.monotonic() >= deadline:
            raise MobileWebError("could not identify a fresh Chrome landing tab")
        time.sleep(0.2)


def _mapping(run, kind: str, serial: str, port: int, destination: str) -> bool:
    # ADB prints the serial on forward rows, a transport name on reverse rows.
    matches = []
    for row in run(kind, "--list").splitlines():
        parts = row.split()
        if len(parts) >= 2 and parts[-2] == f"tcp:{port}":
            matches.append(parts)
    if not matches:
        return False
    if (len(matches) != 1 or matches[0][-1] != destination or
            (kind == "forward" and matches[0][:-2] != [serial])):
        raise MobileWebError(f"refusing to remove a changed {kind} mapping")
    return True


def _forward(run, destination: str) -> int:
    result = run("forward", "--no-rebind", "tcp:0", destination)
    if not re.fullmatch(r"[0-9]{1,5}", result) or not 1 <= int(result) <= 65535:
        raise MobileWebError("no allocated forward port")
    return int(result)


def _remove(run, kind: str, serial: str, port: int, destination: str) -> None:
    if _mapping(run, kind, serial, port, destination):
        run(kind, "--remove", f"tcp:{port}")
        if _mapping(run, kind, serial, port, destination):
            raise MobileWebError(f"{kind} mapping still present")


def _write_capture(path: Path, record: dict) -> None:
    with path.open("x", encoding="utf-8") as stream:
        json.dump(record, stream, indent=2, sort_keys=True)
        stream.write("\n")


def _serve_reverse(stack, clean, run, serial, store, landing_path, state, record):
    server, thread, responses, port = start_pinned_server(store, landing=landing_path)
    state["server"] = port
    record["httpResponses"] = responses

    def close_server():
        try:
            server.shutdown()
        finally:
            server.server_close()
            thread.join(timeout=5.0)
        if thread.is_alive():
            raise MobileWebError("HTTP worker still running")
        record["serverClosed"] = True

    stack.callback(clean, "server", close_server)
    # Bind the same ephemeral port explicitly. Never replace another mapping.
    if _mapping(run, "reverse", serial, port, f"tcp:{port}"):
        raise MobileWebError("device reverse port is already in use")
    state["reverseRequested"] = port
    run("reverse", "--no-rebind", f"tcp:{port}", f"tcp:{port}")
    stack.callback(clean, "reverse", _remove, run, "reverse", serial, port, f"tcp:{port}")
    if not _mapping(run, "reverse", serial, port, f"tcp:{port}"):
        raise MobileWebError("reverse registration missing after allocation")
    state["reverse"] = port
    return port


def _serve_device(stack, clean, helper, pin, store, adb, serial, adb_port,
                  report_path, landing_path, state, record):
    # Device mode must not start the host HTTP server or even query ADB reverse.
    from device_http import device_site

    state["deviceHttpPin"] = pin
    resources = ExitStack()
    phone = resources.enter_context(device_site(
        helper, pin, store, adb, serial, adb_port, report_path, landing_path=landing_path))

    def close_device():
        try:
            resources.close()
        finally:
            # The helper completes its response stream and receipt during teardown.
            record["httpResponses"] = phone.responses
            record["serverClosed"] = phone.summary.get("serverClosed") is True
        if not record["serverClosed"] or phone.summary.get("cleaned") is not True:
            raise MobileWebError("device HTTP cleanup not confirmed")
        _check_plain(report_path)
        report_pin = _sha256_bytes(report_path.read_bytes())
        saved = load_pinned_json(report_path, report_pin)
        # Comparing JSON objects directly would let booleans stand in for integers.
        if (json.dumps(saved, sort_keys=True, allow_nan=False) !=
                json.dumps(phone.summary, sort_keys=True, allow_nan=False)):
            raise MobileWebError("device HTTP receipt changed")
        expected = {"schema": "nova.platform.mobile_web.device_http.v1", "deviceId": serial,
                    "binaryPin": pin, "adbPort": state["adbPort"], "port": phone.port,
                    "appCount": len(store)}
        if any(type(saved.get(key)) is not type(value) or saved.get(key) != value
               for key, value in expected.items()):
            raise MobileWebError("device HTTP receipt does not match this run")
        state["deviceHttpReportSha256"] = report_pin

    stack.callback(clean, "server", close_device)
    if type(phone.port) is not int or not 1024 <= phone.port <= 65535:
        raise MobileWebError("invalid device loopback port")
    state["server"] = phone.port
    return phone.port


@contextmanager
def controlled_site(*, matrix: Path, matrix_pin: str, package_key: str, package_dir: Path,
                    adb: Path, serial: str, out: Path, adb_port: int | None = None,
                    launch: str = "cdp", device_http: Path | None = None,
                    device_http_pin: str | None = None, _manual: bool = False):
    """Serve one pinned package. The owner enables CDP on the landing tab before navigation."""
    if launch not in ("cdp", "intent"):
        raise MobileWebError("expected cdp or intent Chrome launch method")
    lifecycle = out.with_suffix(".lifecycle.json")
    if os.path.lexists(out) or os.path.lexists(lifecycle):
        raise MobileWebError("refusing to overwrite an existing HTTP capture or lifecycle")
    phone_report = out.with_suffix(".phone.json")
    if (device_http is None) != (device_http_pin is None):
        raise MobileWebError("device HTTP helper and SHA-256 pin must be supplied together")
    if device_http is not None:
        if os.path.lexists(phone_report):
            raise MobileWebError("refusing to overwrite a device HTTP receipt")
        _check_plain(device_http)
        if not device_http.is_file() or _sha256_bytes(device_http.read_bytes()) != device_http_pin:
            raise MobileWebError("device HTTP helper digest mismatch")
    info = load_frozen_web_matrix(matrix, matrix_pin)
    build, store = load_pinned_app_tree(info, package_key, package_dir)
    device = probe_physical_android(adb, serial, adb_port)
    run = _adb(adb, serial, adb_port)
    out.parent.mkdir(parents=True, exist_ok=True)
    record = {"schema": "nova.platform.mobile_web.http_capture.v1", "device": device,
              "matrixPin": info["matrixPin"], "packageKey": package_key,
              "receiptPin": build["receipt"], "buildId": build["buildId"],
              "serverClosed": False, "httpResponses": []}
    state = {"schema": "nova.platform.mobile_web.chrome_lifecycle.v1",
             "adbPort": adb_port if adb_port is not None else 5037, "manual": _manual,
             "launch": "manual" if _manual else launch,
             "transport": "device" if device_http is not None else "reverse",
             "cleanup": {}, "completed": False}
    errors: list[str] = []

    def clean(name, callback, *args):
        try:
            callback(*args)
        except Exception as exc:
            state["cleanup"][name] = type(exc).__name__
            errors.append(name)
        else:
            state["cleanup"][name] = "ok"

    try:
        with ExitStack() as stack:
            marker = secrets.token_hex(16)
            landing_path = "/nova-landing-" + marker + ".html" if launch == "intent" else None
            if device_http is not None:
                remote = _serve_device(stack, clean, device_http, device_http_pin, store, adb,
                                       serial, adb_port, phone_report, landing_path, state, record)
            else:
                remote = _serve_reverse(stack, clean, run, serial, store, landing_path, state, record)
            base = f"http://127.0.0.1:{remote}"
            url = f"{base}/index.html#{marker}"
            state["urlSha256"] = _sha256_bytes(url.encode())
            if _manual:
                yield {"url": url, "port": remote, "packageKey": package_key, "device": device,
                       "buildId": build["buildId"], "receiptPin": build["receipt"]}
            else:
                dest = "localabstract:chrome_devtools_remote"
                forward = _forward(run, dest)
                stack.callback(clean, "forward", _remove, run, "forward", serial, forward, dest)
                state["forward"] = forward
                landing = _blank_url() if launch == "cdp" else base + landing_path
                state["landingSha256"] = _sha256_bytes(landing.encode())
                site = _open_tab(run, device, forward, landing, url, launch, state)
                stack.callback(clean, "tab", site._close)
                state["target"] = site.target
                state["backgrounds"] = site._backgrounds
                yield site
                if any(not item.get("restored") for item in site._backgrounds):
                    raise MobileWebError("background tab cleanup was not confirmed")
                if site.check_target() != site.url:
                    raise MobileWebError("Chrome did not retain the expected application URL")
        if errors:
            raise MobileWebError("unconfirmed cleanup: " + ", ".join(errors))
        _write_capture(out, record)
        state["completed"] = True
    except BaseException as exc:
        state["failure"] = type(exc).__name__
        if errors:
            exc.add_note("unconfirmed cleanup: " + ", ".join(errors))
        state["incompleteCapture"] = record
        raise
    finally:
        _write_capture(lifecycle, state)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--matrix", type=Path, required=True)
    parser.add_argument("--matrix-pin", required=True)
    parser.add_argument("--package-key", required=True)
    parser.add_argument("--package-dir", type=Path, required=True)
    parser.add_argument("--adb", type=Path, required=True)
    parser.add_argument("--adb-port", type=int)
    parser.add_argument("--device-http", type=Path)
    parser.add_argument("--device-http-pin")
    parser.add_argument("--serial", required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args(argv)

    try:
        with controlled_site(**vars(args), _manual=True) as details:
            print(json.dumps({"status": "SERVING", **details,
                              "instruction": "Open the URL in physical Android Chrome. "
                                             "Complete the interaction sequence, then press Enter."},
                             indent=2, sort_keys=True), flush=True)
            input()
    except (MobileWebError, OSError, subprocess.TimeoutExpired, EOFError, KeyboardInterrupt) as exc:
        print(f"session aborted: {exc}", file=sys.stderr)
        return 1
    print(json.dumps({"written": str(args.out)}, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
