"""Comprehensive mock-CDP unit, live WebSocket, and negative tests for cdp_capture.py."""
from __future__ import annotations

import base64
import copy
import hashlib
import json
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import unittest

_HERE = Path(__file__).resolve().parent
for _path in (_HERE, _HERE.parents[1] / "audit"):
    if str(_path) not in sys.path:
        sys.path.insert(0, str(_path))

import cdp_capture as cc
import verify_mobile as vm
from historical_inputs import web_inputs

_REAL_MATRIX, _REAL_MATRIX_PIN = web_inputs()


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _write_json(path: Path, obj: object) -> str:
    raw = (json.dumps(obj, sort_keys=True, separators=(",", ":")) + "\n").encode("utf-8")
    path.write_bytes(raw)
    return _sha(raw)


def _write_ndjson(path: Path, rows: list[dict]) -> str:
    raw = "".join(json.dumps(r, sort_keys=True, separators=(",", ":")) + "\n" for r in rows).encode("utf-8")
    path.write_bytes(raw)
    return _sha(raw)


def _make_synthetic_matrix(root: Path) -> tuple[Path, str, dict]:
    builds = {}
    kit = _sha(b"frozen-b3-kit-cdp")
    for pkg_key in vm.REQUIRED_PACKAGES:
        _, profile, lang = pkg_key.split("/")
        files = {
            "index.html": _sha(b"<html></html>"),
            "main.js": _sha(b"export {};"),
            "bootstrap.js": _sha(f"boot-{profile}-{lang}".encode()),
            "p/delivery.json": _sha(f"p-del-{profile}".encode()),
            "p/catalog.json": _sha(f"p-cat-{profile}".encode()),
            "p/startup.pack": _sha(b"p-start"),
            "p/onDemand.pack": _sha(b"p-ondemand"),
            "q/delivery.json": _sha(f"q-del-{profile}".encode()),
            "q/catalog.json": _sha(f"q-cat-{profile}".encode()),
            "q/startup.pack": _sha(b"q-start"),
            "q/onDemand.pack": _sha(b"q-ondemand"),
        }
        if profile == "development":
            files["p/sources.json"] = _sha(b"p-src")
            files["q/sources.json"] = _sha(b"q-src")
        if lang == "native":
            files["nova.js"] = _sha(b"nova-js")
            files["nova.wasm"] = _sha(b"nova-wasm")
        else:
            files["_framework/dotnet.js"] = _sha(b"dotnet-js")
            files["_framework/dotnet.native.wasm"] = _sha(b"dotnet-wasm")
        c_build = _sha(f"content-build-{profile}".encode())
        compat = _sha(f"compat-{profile}".encode())
        builds[pkg_key] = {
            "target": "web",
            "profile": profile,
            "language": lang,
            "kit": kit,
            "buildId": _sha(f"app-{pkg_key}".encode()),
            "receipt": _sha(f"receipt-{pkg_key}".encode()),
            "files": files,
            "content": {
                "p": {
                    "buildId": c_build,
                    "compatibility": compat,
                    "contentRevision": files["p/catalog.json"],
                    "delivery": files["p/delivery.json"],
                },
                "q": {
                    "buildId": c_build,
                    "compatibility": compat,
                    "contentRevision": files["q/catalog.json"],
                    "delivery": files["q/delivery.json"],
                },
            },
        }
    matrix_path = root / "matrix.json"
    matrix_pin = _write_json(matrix_path, {"builds": builds})
    return matrix_path, matrix_pin, builds


def _make_http_capture(matrix_pin: str, pkg_key: str, build: dict) -> dict:
    return {
        "schema": cc.HTTP_CAPTURE_SCHEMA,
        "matrixPin": matrix_pin,
        "packageKey": pkg_key,
        "receiptPin": build["receipt"],
        "buildId": build["buildId"],
        "device": {
            "deviceId": "be9physical01",
            "deviceModel": "22041216C",
            "osVersion": "Android 14",
            "abi": "arm64-v8a",
        },
        "serverClosed": True,
        "httpResponses": [
            {"path": rel, "status": 200, "bytes": 256, "sha256": digest}
            for rel, digest in sorted(build["files"].items())
        ],
    }


def _make_android_telemetry(profile: str) -> dict:
    return {
        "__novaTelemetry": True,
        "userAgent": (
            "Mozilla/5.0 (Linux; Android 14; 22041216C) AppleWebKit/537.36 "
            "(KHTML, like Gecko) Chrome/151.0.7922.71 Mobile Safari/537.36"
        ),
        "platform": "Linux armv8l",
        "maxTouchPoints": 5,
        "webdriver": False,
        "emulated": False,
        "webglVendor": "ARM",
        "webglRenderer": "Mali-G610 MC6",
        "webglVersion": "WebGL 2.0 (OpenGL ES 3.0 Chromium)",
        "novaInspectPresent": profile == "development",
    }


def _make_valid_events(pkg_key: str, build: dict) -> list[dict]:
    _, profile, lang = pkg_key.split("/")
    p_rev = build["content"]["p"]["contentRevision"]
    q_rev = build["content"]["q"]["contentRevision"]
    c_build = build["content"]["p"]["buildId"]
    abi = 1 if profile == "development" else 3
    managed = lang == "managed"
    return [
        {"event": "application", "nowMs": 10.0, "frame": 0, "appBuildId": build["buildId"], "abi": abi, "status": 0},
        {"event": "startup", "nowMs": 20.0, "frame": 0, "language": lang, "profile": profile, "width": 360, "height": 640, "dpr": 3.0},
        {"event": "state", "nowMs": 25.0, "frame": 0, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 1, "width": 360, "height": 640},
        {"event": "present", "nowMs": 40.0, "frame": 1, "build": c_build, "revision": p_rev, "r": 255, "g": 0, "b": 0, "a": 255, "managed": managed, "device": 1, "targetGeneration": 1, "width": 360, "height": 640},
        {"event": "pointerdown", "nowMs": 60.0, "frame": 2, "pointerType": "touch", "pointerId": 1},
        {"event": "pointerup", "nowMs": 80.0, "frame": 3, "pointerType": "touch", "pointerId": 1},
        {"event": "present", "nowMs": 95.0, "frame": 4, "build": c_build, "revision": q_rev, "r": 0, "g": 255, "b": 0, "a": 255, "managed": managed, "device": 1, "targetGeneration": 1, "width": 360, "height": 640},
        {"event": "pointerdown", "nowMs": 110.0, "frame": 5, "pointerType": "touch", "pointerId": 2},
        {"event": "pointercancel", "nowMs": 115.0, "frame": 5, "pointerId": 2},
        {"event": "state", "nowMs": 118.0, "frame": 5, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 1, "width": 360, "height": 640},
        {"event": "resize", "nowMs": 140.0, "frame": 6, "width": 640, "height": 360, "dpr": 3.0},
        {"event": "state", "nowMs": 145.0, "frame": 6, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 2, "width": 640, "height": 360},
        {"event": "present", "nowMs": 160.0, "frame": 7, "build": c_build, "revision": q_rev, "r": 0, "g": 255, "b": 0, "a": 255, "managed": managed, "device": 1, "targetGeneration": 2, "width": 640, "height": 360},
        {"event": "visibilitychange", "nowMs": 180.0, "frame": 8, "hidden": True},
        {"event": "state", "nowMs": 182.0, "frame": 8, "active": False, "suspended": True, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 2, "width": 640, "height": 360},
        {"event": "visibilitychange", "nowMs": 220.0, "frame": 8, "hidden": False},
        {"event": "state", "nowMs": 222.0, "frame": 8, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 2, "width": 640, "height": 360},
        {"event": "present", "nowMs": 240.0, "frame": 9, "build": c_build, "revision": q_rev, "r": 0, "g": 255, "b": 0, "a": 255, "managed": managed, "device": 1, "targetGeneration": 2, "width": 640, "height": 360},
        {"event": "webglcontextlost", "nowMs": 260.0, "frame": 10},
        {"event": "state", "nowMs": 262.0, "frame": 10, "active": False, "suspended": True, "captured": 0, "pressed": 0, "device": 1, "targetGeneration": 2, "width": 640, "height": 360},
        {"event": "webglcontextrestored", "nowMs": 300.0, "frame": 10},
        {"event": "state", "nowMs": 305.0, "frame": 10, "active": True, "suspended": False, "captured": 0, "pressed": 0, "device": 2, "targetGeneration": 2, "width": 640, "height": 360},
        {"event": "present", "nowMs": 320.0, "frame": 11, "build": c_build, "revision": q_rev, "r": 0, "g": 255, "b": 0, "a": 255, "managed": managed, "device": 2, "targetGeneration": 2, "width": 640, "height": 360},
        {"event": "pointerdown", "nowMs": 340.0, "frame": 12, "pointerType": "touch", "pointerId": 3},
        {"event": "pointerup", "nowMs": 355.0, "frame": 13, "pointerType": "touch", "pointerId": 3},
        {"event": "present", "nowMs": 370.0, "frame": 14, "build": c_build, "revision": p_rev, "r": 255, "g": 0, "b": 0, "a": 255, "managed": managed, "device": 2, "targetGeneration": 2, "width": 640, "height": 360},
        {"event": "quit", "nowMs": 400.0, "frame": 14, "reason": "button"},
        {"event": "release", "nowMs": 410.0, "frame": 14, "status": 0, "runtime": 0, "display": False, "state": False, "sourceReferences": 0},
        {"event": "stopped", "nowMs": 415.0, "frame": 14, "ok": True, "status": 0},
    ]


def _make_cdp_trace(
    pkg_key: str,
    build: dict,
    *,
    include_telemetry: bool = True,
    include_version: bool = True,
    use_console_domain: bool = False,
    wasm_prefix: bool = False,
) -> list[dict]:
    _, profile, _ = pkg_key.split("/")
    msgs: list[dict] = []
    if include_version:
        msgs.append({
            "id": 1,
            "result": {
                "protocolVersion": "1.3",
                "product": "Chrome/151.0.7922.71",
                "userAgent": _make_android_telemetry(profile)["userAgent"],
            },
        })
    if include_telemetry:
        msgs.append({
            "id": 2,
            "result": {
                "result": {
                    "type": "object",
                    "value": _make_android_telemetry(profile),
                }
            },
        })
    # Add an unrelated info log to prove non-NOVA_WEB logs are tolerated.
    msgs.append({
        "method": "Runtime.consoleAPICalled",
        "params": {"type": "info", "args": [{"type": "string", "value": "NovaEngine page loaded"}]},
    })
    prefix = "WASM: NOVA_WEB " if wasm_prefix else "NOVA_WEB "
    for evt in _make_valid_events(pkg_key, build):
        line = prefix + json.dumps(evt, separators=(",", ":"))
        if use_console_domain:
            msgs.append({
                "method": "Console.messageAdded",
                "params": {"message": {"source": "console-api", "level": "log", "text": line}},
            })
        else:
            msgs.append({
                "method": "Runtime.consoleAPICalled",
                "params": {"type": "log", "args": [{"type": "string", "value": line}]},
            })
    if include_telemetry:
        msgs.append({
            "id": 3,
            "result": {
                "result": {
                    "type": "object",
                    "value": {
                        "__novaPostStop": True,
                        "novaInspectPresentAfterStop": profile == "development",
                        "novaInspectAfterStop": None,
                    },
                }
            },
        })
    return msgs


# ---------------------------------------------------------------------------
# Pure-Python Mock CDP HTTP + RFC 6455 WebSocket server for live capture tests
# ---------------------------------------------------------------------------


def _ws_pack_server_frame(opcode: int, payload: bytes, *, fin: bool = True, mask: bytes | None = None) -> bytes:
    header = bytearray()
    header.append((0x80 if fin else 0x00) | (opcode & 0x0F))
    length = len(payload)
    mask_bit = 0x80 if mask is not None else 0x00
    if length < 126:
        header.append(mask_bit | length)
    elif length <= 0xFFFF:
        header.append(mask_bit | 126)
        header.extend(struct.pack("!H", length))
    else:
        header.append(mask_bit | 127)
        header.extend(struct.pack("!Q", length))
    if mask is not None:
        header.extend(mask)
        payload = bytes(b ^ mask[i & 3] for i, b in enumerate(payload))
    return bytes(header) + payload


def _ws_read_client_frame(conn: socket.socket, buf: bytearray) -> tuple[int, bytes]:
    def read_exact(n: int) -> bytes:
        while len(buf) < n:
            chunk = conn.recv(4096)
            if not chunk:
                raise EOFError("client closed")
            buf.extend(chunk)
        out = bytes(buf[:n])
        del buf[:n]
        return out

    b0, b1 = read_exact(2)
    opcode = b0 & 0x0F
    masked = bool(b1 & 0x80)
    length = b1 & 0x7F
    if length == 126:
        length = struct.unpack("!H", read_exact(2))[0]
    elif length == 127:
        length = struct.unpack("!Q", read_exact(8))[0]
    mask = read_exact(4) if masked else None
    data = read_exact(length) if length else b""
    if mask is not None:
        data = bytes(b ^ mask[i & 3] for i, b in enumerate(data))
    return opcode, data


class _MockCdpServer:
    """In-process pure-Python mock Chrome DevTools HTTP + RFC 6455 WebSocket server."""

    def __init__(
        self,
        *,
        pkg_key: str,
        build: dict,
        telemetry: dict | None = None,
        post_stop: dict | None = None,
        product: str = "Chrome/151.0.7922.71",
        bad_accept: bool = False,
        send_masked_server_frame: bool = False,
        inject_exception: bool = False,
        test_fragmentation_and_ping: bool = True,
    ) -> None:
        _, profile, _ = pkg_key.split("/")
        self.pkg_key = pkg_key
        self.build = build
        self.telemetry = telemetry or _make_android_telemetry(profile)
        self.post_stop = post_stop or {
            "__novaPostStop": True,
            "novaInspectPresentAfterStop": profile == "development",
            "novaInspectAfterStop": None,
        }
        self.product = product
        self.bad_accept = bad_accept
        self.send_masked_server_frame = send_masked_server_frame
        self.inject_exception = inject_exception
        self.test_fragmentation_and_ping = test_fragmentation_and_ping
        self.pong_received = False

        self._sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self._sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self._sock.bind(("127.0.0.1", 0))
        self.port = self._sock.getsockname()[1]
        self._sock.listen(8)
        self._sock.settimeout(0.2)
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._serve, daemon=True)

    def start(self) -> None:
        self._thread.start()

    def stop(self) -> None:
        self._stop.set()
        try:
            self._sock.close()
        except OSError:
            pass
        self._thread.join(timeout=5.0)

    def __enter__(self) -> _MockCdpServer:
        self.start()
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.stop()

    def _serve(self) -> None:
        while not self._stop.is_set():
            try:
                conn, _ = self._sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            threading.Thread(target=self._handle_conn, args=(conn,), daemon=True).start()

    def _send_http_json(self, conn: socket.socket, obj: object) -> None:
        body = json.dumps(obj).encode("utf-8")
        resp = (
            b"HTTP/1.1 200 OK\r\n"
            b"Content-Type: application/json\r\n"
            + f"Content-Length: {len(body)}\r\nConnection: close\r\n\r\n".encode("ascii")
            + body
        )
        conn.sendall(resp)

    def _handle_conn(self, conn: socket.socket) -> None:
        conn.settimeout(5.0)
        buf = bytearray()
        try:
            while b"\r\n\r\n" not in buf:
                chunk = conn.recv(4096)
                if not chunk:
                    return
                buf.extend(chunk)
            end = buf.index(b"\r\n\r\n")
            header_text = bytes(buf[:end]).decode("iso-8859-1")
            del buf[: end + 4]
            lines = header_text.split("\r\n")
            parts = lines[0].split(" ")
            path = parts[1] if len(parts) > 1 else "/"
            headers = {}
            for line in lines[1:]:
                if ":" in line:
                    k, v = line.split(":", 1)
                    headers[k.strip().lower()] = v.strip()

            if path == "/json/version":
                self._send_http_json(conn, {
                    "Browser": self.product,
                    "Protocol-Version": "1.3",
                    "User-Agent": self.telemetry["userAgent"],
                })
                return
            if path == "/json/list":
                self._send_http_json(conn, [
                    {
                        "id": "mock-page-1",
                        "type": "page",
                        "title": "NovaEngine Web",
                        "url": "http://127.0.0.1:45678/index.html",
                        "webSocketDebuggerUrl": f"ws://127.0.0.1:{self.port}/devtools/page/mock-page-1",
                    }
                ])
                return

            if headers.get("upgrade", "").lower() != "websocket":
                conn.sendall(b"HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n")
                return

            key = headers.get("sec-websocket-key", "")
            accept = base64.b64encode(
                hashlib.sha1((key + cc._WS_GUID).encode("ascii")).digest()
            ).decode("ascii")
            if self.bad_accept:
                accept = "invalid-accept-token=="
            handshake = (
                "HTTP/1.1 101 Switching Protocols\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                f"Sec-WebSocket-Accept: {accept}\r\n\r\n"
            ).encode("ascii")
            conn.sendall(handshake)
            if self.bad_accept:
                return

            emitted = 0
            while not self._stop.is_set():
                try:
                    opcode, payload = _ws_read_client_frame(conn, buf)
                except (EOFError, socket.timeout, OSError):
                    break
                if opcode == 0x8:
                    break
                if opcode == 0xA:
                    self.pong_received = True
                    continue
                if opcode != 0x1:
                    continue

                req = json.loads(payload.decode("utf-8"))
                req_id = req.get("id")
                method = req.get("method")
                params = req.get("params", {})

                if self.send_masked_server_frame:
                    frame = _ws_pack_server_frame(
                        0x1,
                        json.dumps({"id": req_id, "result": {}}).encode("utf-8"),
                        mask=b"\x12\x34\x56\x78",
                    )
                    conn.sendall(frame)
                    return

                if method in ("Runtime.enable", "Log.enable", "Console.enable"):
                    res = {}
                elif method == "Browser.getVersion":
                    res = {
                        "protocolVersion": "1.3",
                        "product": self.product,
                        "userAgent": self.telemetry["userAgent"],
                    }
                elif method == "Runtime.evaluate":
                    expr = params.get("expression", "")
                    if "__novaPostStop" in expr:
                        val = self.post_stop
                    else:
                        val = self.telemetry
                    res = {"result": {"type": "object", "value": val}}
                else:
                    res = {}

                conn.sendall(_ws_pack_server_frame(0x1, json.dumps({"id": req_id, "result": res}).encode("utf-8")))

                # The app creates its WebGL context before an observer can read it.
                # Stream through the first present, then continue through shutdown.
                if (method == "Browser.getVersion" and emitted == 0) or (
                        method == "Runtime.evaluate" and emitted == 4 and not self.inject_exception):
                    if self.test_fragmentation_and_ping and emitted == 0:
                        conn.sendall(_ws_pack_server_frame(0x9, b"ping-check"))
                    events = _make_valid_events(self.pkg_key, self.build)
                    end = 4 if not emitted else len(events)
                    for idx in range(emitted, end):
                        evt = events[idx]
                        emitted += 1
                        msg_dict = {
                            "method": "Runtime.consoleAPICalled",
                            "params": {
                                "type": "log",
                                "args": [{"type": "string", "value": "NOVA_WEB " + json.dumps(evt, separators=(",", ":"))}],
                            },
                        }
                        encoded = json.dumps(msg_dict).encode("utf-8")
                        if idx == 0 and self.test_fragmentation_and_ping:
                            mid = len(encoded) // 2
                            conn.sendall(_ws_pack_server_frame(0x1, encoded[:mid], fin=False))
                            conn.sendall(_ws_pack_server_frame(0x0, encoded[mid:], fin=True))
                        else:
                            conn.sendall(_ws_pack_server_frame(0x1, encoded))
                        if idx == 3 and self.inject_exception:
                            exc_msg = {
                                "method": "Runtime.exceptionThrown",
                                "params": {
                                    "exceptionDetails": {
                                        "text": "Uncaught ReferenceError: boom",
                                        "exception": {"description": "ReferenceError: boom"},
                                    }
                                },
                            }
                            conn.sendall(_ws_pack_server_frame(0x1, json.dumps(exc_msg).encode("utf-8")))
                            break
        finally:
            try:
                conn.close()
            except OSError:
                pass


class TestNovaWebParser(unittest.TestCase):
    def test_valid_prefixes_and_non_nova_lines(self):
        self.assertIsNone(cc.parse_nova_web_line("regular console info log"))
        self.assertIsNone(cc.parse_nova_web_line("Loading WebGL2 canvas..."))

        e1 = cc.parse_nova_web_line('NOVA_WEB {"event":"startup","nowMs":12.5,"frame":0}\r\n')
        self.assertEqual(e1["event"], "startup")
        self.assertEqual(e1["nowMs"], 12.5)
        self.assertEqual(e1["frame"], 0)

        e2 = cc.parse_nova_web_line('WASM: NOVA_WEB {"event":"present","nowMs":40,"frame":1}')
        self.assertEqual(e2["event"], "present")
        self.assertEqual(e2["frame"], 1)

    def test_malformed_nova_web_lines_rejected(self):
        bad_lines = [
            "NOVA_WEB {not-json}",
            'NOVA_WEB {"event":"startup","event":"dup","nowMs":1,"frame":0}',
            'NOVA_WEB {"event":"startup","nowMs":NaN,"frame":0}',
            'NOVA_WEB {"event":"startup","nowMs":Infinity,"frame":0}',
            'NOVA_WEB ["not","an","object"]',
            'NOVA_WEB {"nowMs":1.0,"frame":0}',
            'NOVA_WEB {"event":"","nowMs":1.0,"frame":0}',
            'NOVA_WEB {"event":"startup","nowMs":-1.0,"frame":0}',
            'NOVA_WEB {"event":"startup","nowMs":true,"frame":0}',
            'NOVA_WEB {"event":"startup","nowMs":1.0,"frame":false}',
            'NOVA_WEB {"event":"startup","nowMs":1.0,"frame":-2}',
            'WASM: NOVA_WEB {"event":"startup","nowMs":1.0,"frame":1.5}',
        ]
        for line in bad_lines:
            with self.subTest(line=line):
                with self.assertRaises(cc.CdpCaptureError):
                    cc.parse_nova_web_line(line)


class TestCdpEventCollector(unittest.TestCase):
    def test_multi_arg_and_dual_domain_deduplication(self):
        col = cc.CdpEventCollector()
        # Multi-arg Runtime.consoleAPICalled
        evt_json = '{"event":"application","nowMs":10,"frame":0,"status":0}'
        col.feed({
            "method": "Runtime.consoleAPICalled",
            "params": {
                "type": "log",
                "args": [
                    {"type": "string", "value": "WASM:"},
                    {"type": "string", "value": "NOVA_WEB"},
                    {"type": "string", "value": evt_json},
                ],
            },
        })
        # Cross-domain Console.messageAdded echo of the exact same text -> deduplicated
        col.feed({
            "method": "Console.messageAdded",
            "params": {
                "message": {
                    "source": "console-api",
                    "level": "log",
                    "text": f"WASM: NOVA_WEB {evt_json}",
                }
            },
        })
        self.assertEqual(len(col.events), 1)

        # Genuine duplicate within the SAME domain is NOT suppressed
        col.feed({
            "method": "Runtime.consoleAPICalled",
            "params": {
                "type": "log",
                "args": [{"type": "string", "value": f"WASM: NOVA_WEB {evt_json}"}],
            },
        })
        self.assertEqual(len(col.events), 2)

    def test_monotonic_now_ms_and_frame_enforced(self):
        col = cc.CdpEventCollector()
        col.feed({
            "method": "Runtime.consoleAPICalled",
            "params": {"type": "log", "args": [{"type": "string", "value": 'NOVA_WEB {"event":"startup","nowMs":50.0,"frame":2}'}]},
        })
        with self.assertRaises(cc.CdpCaptureError):
            col.feed({
                "method": "Runtime.consoleAPICalled",
                "params": {"type": "log", "args": [{"type": "string", "value": 'NOVA_WEB {"event":"state","nowMs":40.0,"frame":2}'}]},
            })
        with self.assertRaises(cc.CdpCaptureError):
            col.feed({
                "method": "Runtime.consoleAPICalled",
                "params": {"type": "log", "args": [{"type": "string", "value": 'NOVA_WEB {"event":"state","nowMs":60.0,"frame":1}'}]},
            })

    def test_error_channels_captured(self):
        cases = [
            ("console_error", {"method": "Runtime.consoleAPICalled", "params": {"type": "error", "args": [{"type": "string", "value": "fatal"}]}}),
            ("console_assert", {"method": "Runtime.consoleAPICalled", "params": {"type": "assert", "args": [{"type": "string", "value": "assert failed"}]}}),
            ("console_domain_error", {"method": "Console.messageAdded", "params": {"message": {"level": "error", "text": "js error"}}}),
            ("gl_invalid", {"method": "Runtime.consoleAPICalled", "params": {"type": "warning", "args": [{"type": "string", "value": "WebGL: GL_INVALID_OPERATION"}]}}),
            ("gl_oom", {"method": "Log.entryAdded", "params": {"entry": {"level": "warning", "text": "GL_OUT_OF_MEMORY"}}}),
            ("log_error", {"method": "Log.entryAdded", "params": {"entry": {"level": "error", "text": "network failed"}}}),
            ("exception_thrown", {"method": "Runtime.exceptionThrown", "params": {"exceptionDetails": {"text": "Uncaught Error"}}}),
            ("target_crashed", {"method": "Inspector.targetCrashed", "params": {}}),
            ("nova_error_event", {"method": "Runtime.consoleAPICalled", "params": {"type": "log", "args": [{"type": "string", "value": 'NOVA_WEB {"event":"error","nowMs":5,"frame":0,"message":"bad"}'}]}}),
            ("protocol_error", {"id": 9, "error": {"code": -32000, "message": "session closed"}}),
        ]
        for label, msg in cases:
            with self.subTest(label=label):
                col = cc.CdpEventCollector()
                col.feed(msg)
                self.assertTrue(len(col.errors) >= 1, f"expected error recorded for {label}")


class TestSessionAssemblyAndPinning(unittest.TestCase):
    def test_synthetic_http_cannot_become_an_unmarked_session(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source, pin, builds = _make_synthetic_matrix(root)
            info = vm.load_frozen_web_matrix(source, pin)
            for key, build in builds.items():
                capture = _make_http_capture(pin, key, build)
                trace = cc.CdpEventCollector()
                trace.feed_all(_make_cdp_trace(key, build))
                for marker in (True, 1, 0, "false", None):
                    with self.subTest(package=key, marker=marker):
                        bad = dict(capture, syntheticControlOnly=marker)
                        file = root / "http.json"
                        with self.assertRaisesRegex(cc.CdpCaptureError, "synthetic"):
                            cc.load_pinned_http_capture(file, _write_json(file, bad))
                        with self.assertRaisesRegex(cc.CdpCaptureError, "synthetic"):
                            cc.assemble_session(info, bad, trace)
                cc.assemble_session(info, capture, trace)

    def test_all_four_frozen_packages_assemble_pin_and_pass_verify_mobile(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)
            matrix_info = vm.load_frozen_web_matrix(mpath, mpin)

            for idx, pkg_key in enumerate(vm.REQUIRED_PACKAGES):
                with self.subTest(package=pkg_key):
                    build = builds[pkg_key]
                    http_cap = _make_http_capture(mpin, pkg_key, build)
                    http_path = root / f"http_{idx}.json"
                    http_pin = _write_json(http_path, http_cap)

                    # Exercise JSON array, NDJSON, envelope dict, and Console.messageAdded + WASM prefix
                    msgs = _make_cdp_trace(
                        pkg_key,
                        build,
                        use_console_domain=(idx % 2 == 1),
                        wasm_prefix=(idx >= 2),
                    )
                    cdp_path = root / f"cdp_{idx}.log"
                    if idx == 0:
                        cdp_pin = _write_json(cdp_path, msgs)
                    elif idx == 1:
                        cdp_pin = _write_ndjson(cdp_path, msgs)
                    elif idx == 2:
                        cdp_pin = _write_json(cdp_path, {"schema": cc.CDP_CAPTURE_SCHEMA, "messages": msgs})
                    else:
                        cdp_pin = _write_ndjson(cdp_path, msgs)

                    loaded_http = cc.load_pinned_http_capture(http_path, http_pin)
                    loaded_msgs = cc.load_pinned_cdp_messages(cdp_path, cdp_pin)
                    col = cc.CdpEventCollector()
                    col.feed_all(loaded_msgs)
                    session = cc.assemble_session(matrix_info, loaded_http, col, expected_package_key=pkg_key)

                    out_path = root / f"session_{idx}.json"
                    pin_out = root / f"session_{idx}.pin.json"
                    summary = cc.write_pinned_session(session, out_path, matrix_info, pin_out=pin_out)
                    self.assertEqual(summary["status"], "OK")
                    self.assertEqual(summary["verdict"]["status"], "PASSED")
                    self.assertEqual(summary["sessionPin"], cc.pin_file(out_path))
                    self.assertTrue(pin_out.is_file())

                    # Double check directly with verify_mobile.py CLI
                    proc = subprocess.run(
                        [
                            sys.executable, "-B", str(_HERE / "verify_mobile.py"),
                            "verify-session",
                            "--matrix", str(mpath),
                            "--matrix-pin", mpin,
                            "--session", str(out_path),
                            "--session-pin", summary["sessionPin"],
                        ],
                        capture_output=True,
                        text=True,
                        check=False,
                    )
                    self.assertEqual(proc.returncode, 0, proc.stderr)

                    # Refusing to overwrite existing output
                    with self.assertRaises(cc.CdpCaptureError):
                        cc.write_pinned_session(session, out_path, matrix_info)

    def test_separate_pinned_telemetry_override_and_json_string_evaluate(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)
            matrix_info = vm.load_frozen_web_matrix(mpath, mpin)
            pkg = "web/shipping/native"
            build = builds[pkg]

            # Trace without embedded telemetry, plus string-encoded Runtime.evaluate
            msgs = _make_cdp_trace(pkg, build, include_telemetry=False, include_version=False)
            col = cc.CdpEventCollector()
            col.feed_all(msgs)

            tel = _make_android_telemetry("shipping")
            session = cc.assemble_session(matrix_info, _make_http_capture(mpin, pkg, build), col, telemetry_override=tel)
            out_path = root / "session.json"
            summary = cc.write_pinned_session(session, out_path, matrix_info)
            self.assertEqual(summary["verdict"]["status"], "PASSED")
            self.assertEqual(session["environment"]["browserVersion"], "Chrome 151.0.7922.71")

            # Also verify stringified JSON Runtime.evaluate payload ingestion
            col2 = cc.CdpEventCollector()
            col2.feed({
                "id": 42,
                "result": {"result": {"type": "string", "value": json.dumps(tel)}},
            })
            col2.feed_all(msgs)
            session2 = cc.assemble_session(matrix_info, _make_http_capture(mpin, pkg, build), col2)
            self.assertEqual(session2["environment"]["webglRenderer"], "Mali-G610 MC6")

    def test_real_frozen_b3_matrix_binds_when_present(self):
        if not _REAL_MATRIX.is_file():
            self.skipTest("frozen desktop-w2-b3 matrix not present on this host")
        info = vm.load_frozen_web_matrix(_REAL_MATRIX, _REAL_MATRIX_PIN)
        pkg = "web/shipping/managed"
        build = info["builds"][pkg]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            http_cap = _make_http_capture(_REAL_MATRIX_PIN, pkg, build)
            msgs = _make_cdp_trace(pkg, build)
            col = cc.CdpEventCollector()
            col.feed_all(msgs)
            session = cc.assemble_session(info, http_cap, col, expected_package_key=pkg)
            out_path = root / "b3_mock_session.json"
            res = cc.write_pinned_session(session, out_path, info)
            self.assertEqual(res["verdict"]["status"], "PASSED")
            self.assertEqual(res["verdict"]["matrixPin"], _REAL_MATRIX_PIN)


class TestNegativeAndRestore(unittest.TestCase):
    def test_conflicting_cdp_identities_cannot_be_overwritten_by_a_clean_sample(self):
        tel = _make_android_telemetry("development")
        version = dict(product="Chrome/151.0.7922.71", userAgent=tel["userAgent"])
        for key, bad in (("userAgent", "Android Headless Chrome/151.0.0.0"), ("webdriver", 0),
                         ("deviceId", "other"), ("abi", "x86"), ("emulated", True),
                         ("webglRenderer", "SwiftShader")):
            good = dict(tel, deviceId="phone", abi="arm64-v8a")
            for first, second in ((good, dict(good, **{key: bad})), (dict(good, **{key: bad}), good)):
                with self.subTest(key=key, first=first[key]):
                    collector = cc.CdpEventCollector()
                    collector._ingest_telemetry_payload(first)
                    with self.assertRaisesRegex(cc.CdpCaptureError, "conflicting CDP"):
                        collector._ingest_telemetry_payload(second)
        for key, bad in (("product", "Chrome/152.0"), ("userAgent", "Android Chrome/152.0")):
            collector = cc.CdpEventCollector()
            collector._ingest_cdp_result(dict(version, **{key: bad}))
            with self.assertRaisesRegex(cc.CdpCaptureError, "conflicting CDP"):
                collector._ingest_cdp_result(version)

    def test_negative_mutations_and_restore(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)
            matrix_info = vm.load_frozen_web_matrix(mpath, mpin)
            pkg = "web/development/managed"
            build = builds[pkg]
            base_http = _make_http_capture(mpin, pkg, build)
            base_msgs = _make_cdp_trace(pkg, build)

            def run_case(http_cap: dict, msgs: list[dict], *, pkg_override: str = pkg) -> dict:
                col = cc.CdpEventCollector()
                col.feed_all(msgs)
                return cc.assemble_session(matrix_info, http_cap, col, expected_package_key=pkg_override)

            def expect_fail(label: str, mutate_http=None, mutate_msgs=None):
                h = copy.deepcopy(base_http)
                m = copy.deepcopy(base_msgs)
                if mutate_http:
                    mutate_http(h)
                if mutate_msgs:
                    mutate_msgs(m)
                with self.subTest(label=label):
                    with self.assertRaises(vm.MobileWebError, msg=f"expected failure for {label}"):
                        run_case(h, m)

            # Telemetry / device / anti-emulation negatives
            expect_fail("swiftshader_renderer", mutate_msgs=lambda m: m[1]["result"]["result"]["value"].update(webglRenderer="Google SwiftShader"))
            expect_fail("llvmpipe_renderer", mutate_msgs=lambda m: m[1]["result"]["result"]["value"].update(webglRenderer="llvmpipe (LLVM 15)"))
            expect_fail("webgl1_context", mutate_msgs=lambda m: m[1]["result"]["result"]["value"].update(webglVersion="WebGL 1.0"))
            expect_fail("emulated_true", mutate_msgs=lambda m: m[1]["result"]["result"]["value"].update(emulated=True))
            expect_fail("webdriver_true", mutate_msgs=lambda m: m[1]["result"]["result"]["value"].update(webdriver=True))
            expect_fail("desktop_ua", mutate_msgs=lambda m: (m[0]["result"].update(userAgent="Mozilla/5.0 (Windows NT 10.0; Win64; x64) Chrome/151.0.7922.71"), m[1]["result"]["result"]["value"].update(userAgent="Mozilla/5.0 (Windows NT 10.0; Win64; x64) Chrome/151.0.7922.71")))
            expect_fail("desktop_platform", mutate_msgs=lambda m: m[1]["result"]["result"]["value"].update(platform="Linux x86_64"))
            expect_fail("zero_touch", mutate_msgs=lambda m: m[1]["result"]["result"]["value"].update(maxTouchPoints=0))
            expect_fail("bool_as_int_touch", mutate_msgs=lambda m: m[1]["result"]["result"]["value"].update(maxTouchPoints=True))
            expect_fail("headless_product", mutate_msgs=lambda m: m[0]["result"].update(product="HeadlessChrome/151.0.7922.71"))
            expect_fail("headless_cdp_ua_with_chrome_product", mutate_msgs=lambda m: m[0]["result"].update(userAgent="Mozilla/5.0 (Linux; Android 14; 22041216C) AppleWebKit/537.36 (KHTML, like Gecko) HeadlessChrome/151.0.7922.71 Mobile Safari/537.36"))
            expect_fail("desktop_cdp_ua_with_spoofed_telemetry_ua", mutate_msgs=lambda m: m[0]["result"].update(userAgent="Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/151.0.7922.71 Safari/537.36"))
            expect_fail("ua_spoof_major_mismatch", mutate_msgs=lambda m: m[0]["result"].update(product="Chrome/140.0.1000.0"))
            expect_fail("non_chrome_android", mutate_msgs=lambda m: m[1]["result"]["result"]["value"].update(userAgent="Mozilla/5.0 (Linux; Android 14; Pixel 8) Chrome/151.0.7922.71 EdgA/151.0"))
            expect_fail("emulator_serial", mutate_http=lambda h: h["device"].update(deviceId="emulator-5554"))
            for key, value in (("deviceId", "ABC 001"), ("deviceId", " EMULATOR-5554"),
                               ("deviceModel", "Cuttlefish"), ("osVersion", "iOS 18.2")):
                expect_fail(key + value, mutate_http=lambda h, k=key, v=value: h["device"].update({k: v}))
            for invalid in ("Android Chrome/151.0 Edg/152", "Android Headless Chrome/151.0",
                            "Android Chrome/151.0 iPhone", "Android Chrome/151.0 Chrome/152.0",
                            "Android Chrome/151.0; wv)", "Android Chrome/152.0", "iPhone Chrome/151.0"):
                expect_fail("cdp_" + invalid, mutate_msgs=lambda m, ua=invalid: m[0]["result"].update(userAgent=ua))
                expect_fail("page_" + invalid,
                            mutate_msgs=lambda m, ua=invalid: m[1]["result"]["result"]["value"].update(userAgent=ua))
            expect_fail("emulator_model", mutate_http=lambda h: h["device"].update(deviceModel="Android SDK built for arm64 Emulator"))
            for abi in ("x86_64", "armeabi-v7a", "", None, True, ["arm64-v8a"]):
                expect_fail(f"http_abi_{abi}", mutate_http=lambda h, value=abi: h["device"].update(abi=value))
            expect_fail("contradictory_abi",
                        mutate_msgs=lambda m: m[1]["result"]["result"]["value"].update(abi="x86_64"))
            for key in ("deviceId", "deviceModel", "osVersion"):
                expect_fail(f"contradictory_{key}",
                            mutate_msgs=lambda m, k=key: m[1]["result"]["result"]["value"].update({k: "other"}))
            legacy = copy.deepcopy(base_http)
            del legacy["device"]["abi"]
            self.assertEqual(run_case(legacy, base_msgs), run_case(base_http, base_msgs))

            # Observation negatives
            expect_fail("dev_missing_inspect", mutate_msgs=lambda m: m[1]["result"]["result"]["value"].update(novaInspectPresent=False))
            expect_fail("dev_missing_post_stop_check", mutate_msgs=lambda m: m.pop())
            expect_fail("dev_leaked_inspect_after_stop", mutate_msgs=lambda m: m[-1]["result"]["result"]["value"].update(novaInspectAfterStop={"active": False}))

            # CDP error negatives
            expect_fail("console_error_injected", mutate_msgs=lambda m: m.append({"method": "Runtime.consoleAPICalled", "params": {"type": "error", "args": [{"type": "string", "value": "oops"}]}}))
            expect_fail("uncaught_exception_injected", mutate_msgs=lambda m: m.append({"method": "Runtime.exceptionThrown", "params": {"exceptionDetails": {"text": "Uncaught Error: bad"}}}))
            expect_fail("gl_invalid_injected", mutate_msgs=lambda m: m.append({"method": "Runtime.consoleAPICalled", "params": {"type": "warning", "args": [{"type": "string", "value": "WebGL: GL_INVALID_VALUE"}]}}))
            expect_fail("target_crashed", mutate_msgs=lambda m: m.append({"method": "Inspector.targetCrashed", "params": {}}))

            # HTTP capture binding negatives
            expect_fail("server_not_closed", mutate_http=lambda h: h.update(serverClosed=False))
            expect_fail("matrix_pin_mismatch", mutate_http=lambda h: h.update(matrixPin="0" * 64))
            expect_fail("receipt_pin_mismatch", mutate_http=lambda h: h.update(receiptPin="0" * 64))
            expect_fail("build_id_mismatch", mutate_http=lambda h: h.update(buildId="0" * 64))
            expect_fail("swapped_http_file_digest", mutate_http=lambda h: h["httpResponses"][0].update(sha256="f" * 64))

            # Shipping isolation negatives
            ship_pkg = "web/shipping/managed"
            ship_build = builds[ship_pkg]
            ship_http = _make_http_capture(mpin, ship_pkg, ship_build)
            ship_msgs = _make_cdp_trace(ship_pkg, ship_build)
            bad_ship_msgs = copy.deepcopy(ship_msgs)
            bad_ship_msgs[1]["result"]["result"]["value"]["novaInspectPresent"] = True
            with self.assertRaises(vm.MobileWebError):
                run_case(ship_http, bad_ship_msgs, pkg_override=ship_pkg)
            bad_ship_http = copy.deepcopy(ship_http)
            bad_ship_http["httpResponses"].append({"path": "p/sources.json", "status": 200, "bytes": 10, "sha256": "1" * 64})
            with self.assertRaises(vm.MobileWebError):
                run_case(bad_ship_http, ship_msgs, pkg_override=ship_pkg)

            # Pinning & duplicate key negatives
            dup_cdp = root / "dup.ndjson"
            dup_bytes = b'{"method":"Runtime.consoleAPICalled","method":"dup"}\n{"method":"Log.entryAdded"}\n'
            dup_cdp.write_bytes(dup_bytes)
            with self.assertRaises(cc.CdpCaptureError):
                cc.load_pinned_cdp_messages(dup_cdp, _sha(dup_bytes))
            with self.assertRaises(cc.CdpCaptureError):
                cc.load_pinned_cdp_messages(dup_cdp, "0" * 64)

            # Restore check: original unmodified inputs pass cleanly
            ok_session = run_case(base_http, base_msgs)
            out_path = root / "restored_session.json"
            res = cc.write_pinned_session(ok_session, out_path, matrix_info)
            self.assertEqual(res["verdict"]["status"], "PASSED")

    def test_symlink_input_and_dangling_symlink_output_rejected_before_resolve(self):
        import os
        import stat
        from unittest import mock

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)
            matrix_info = vm.load_frozen_web_matrix(mpath, mpin)
            pkg = "web/shipping/managed"
            build = builds[pkg]
            http_path = root / "http.json"
            http_pin = _write_json(http_path, _make_http_capture(mpin, pkg, build))
            cdp_path = root / "cdp.ndjson"
            cdp_pin = _write_ndjson(cdp_path, _make_cdp_trace(pkg, build))

            col = cc.CdpEventCollector()
            col.feed_all(cc.load_pinned_cdp_messages(cdp_path, cdp_pin))
            session = cc.assemble_session(matrix_info, _make_http_capture(mpin, pkg, build), col)

            # Deterministic mock check: lexists() checked BEFORE Path.resolve() on outputs
            dangling_out = root / "dangling_out.json"
            dangling_raw = root / "dangling_raw.ndjson"
            call_order: list[str] = []

            orig_lexists = os.path.lexists
            orig_resolve = Path.resolve

            def fake_lexists(p):
                if Path(p) in (dangling_out, dangling_raw):
                    call_order.append("lexists")
                    return True
                return orig_lexists(p)

            def fake_resolve(self, *a, **kw):
                if self in (dangling_out, dangling_raw):
                    call_order.append("resolve")
                return orig_resolve(self, *a, **kw)

            with mock.patch("os.path.lexists", side_effect=fake_lexists), \
                 mock.patch.object(Path, "resolve", fake_resolve):
                with self.assertRaises(cc.CdpCaptureError):
                    cc.write_pinned_session(session, dangling_out, matrix_info)
                self.assertEqual(call_order, ["lexists"])

                call_order.clear()
                with self.assertRaises(cc.CdpCaptureError):
                    cc._write_ndjson_exclusive(dangling_raw, [{"method": "Log.enable"}])
                self.assertEqual(call_order, ["lexists"])

            # Deterministic mock check: _cmd_parse_log / _cmd_assemble invoke lstat on un-resolved input path
            fake_link = root / "link_cdp.ndjson"
            seen_lstat_paths: list[Path] = []
            orig_lstat = Path.lstat

            def fake_lstat(self):
                seen_lstat_paths.append(self)
                if self == fake_link:
                    return os.stat_result((stat.S_IFLNK | 0o777, 0, 0, 1, 0, 0, 0, 0, 0, 0))
                return orig_lstat(self)

            with mock.patch.object(Path, "lstat", fake_lstat):
                rc = cc.main(["parse-log", "--cdp-log", str(fake_link), "--cdp-pin", cdp_pin])
                self.assertEqual(rc, 1)
                self.assertIn(fake_link, seen_lstat_paths)

                seen_lstat_paths.clear()
                rc2 = cc.main([
                    "assemble",
                    "--matrix", str(mpath), "--matrix-pin", mpin,
                    "--http-capture", str(http_path), "--http-pin", http_pin,
                    "--cdp-log", str(fake_link), "--cdp-pin", cdp_pin,
                    "--out", str(root / "out_from_link.json"),
                ])
                self.assertEqual(rc2, 1)
                self.assertIn(fake_link, seen_lstat_paths)

            # Real OS symlink check when host permits unprivileged symlinks
            real_link = root / "real_cdp_link.ndjson"
            real_dangling = root / "real_dangling_out.json"
            try:
                os.symlink(cdp_path, real_link)
                os.symlink(root / "nonexistent_target.json", real_dangling)
            except OSError:
                pass
            else:
                self.assertEqual(cc.main(["parse-log", "--cdp-log", str(real_link), "--cdp-pin", cdp_pin]), 1)
                with self.assertRaises(cc.CdpCaptureError):
                    cc.write_pinned_session(session, real_dangling, matrix_info)
                with self.assertRaises(cc.CdpCaptureError):
                    cc._write_ndjson_exclusive(real_dangling, [{"method": "Log.enable"}])


class TestControlledCapture(unittest.TestCase):
    @staticmethod
    def result(value: dict, command: int = 1) -> dict:
        return {"id": command, "result": {"result": {"type": "object", "value": value}}}

    def test_rotation_results_survive_replay_without_polling_samples(self):
        before = {"__novaRotation": True, "nowMs": 125.0, "innerWidth": 360,
                  "innerHeight": 720, "screenWidth": 360, "screenHeight": 800,
                  "angle": 0, "type": "portrait-primary", "dpr": 3,
                  "cssWidth": 320, "cssHeight": 180, "width": 960, "height": 540}
        after = {**before, "nowMs": 165.0, "innerWidth": 800, "innerHeight": 340,
                 "screenWidth": 800, "screenHeight": 360, "angle": 90, "type": "landscape-primary",
                 "cssWidth": 480, "cssHeight": 270, "width": 1440, "height": 810}
        poll = dict(after)
        del poll["__novaRotation"]
        self.assertNotIn("__novaRotation", cc.ROTATION_POLL_EXPRESSION)
        self.assertIn("__novaRotation", cc.ROTATION_EXPRESSION)
        trace = [self.result(v, i) for i, v in enumerate((before, poll, poll, after), start=1)]
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "rotation.ndjson"
            collector = cc.CdpEventCollector()
            collector.feed_all(cc.load_pinned_cdp_messages(path, _write_ndjson(path, trace)))
            obs = cc._build_observation("shipping", collector.observation, {"novaInspectPresent": False})
            self.assertEqual(obs["rotation"], [before, after])
            with self.assertRaises(cc.CdpCaptureError):
                collector.feed(self.result(after, 5))
        for wrong in (1, "yes", False, None):
            with self.subTest(wrong=wrong), self.assertRaises(cc.CdpCaptureError):
                cc.CdpEventCollector().feed(self.result({**before, "__novaRotation": wrong}))

    def test_fixed_canvas_rotation_assembly_and_rejections(self):
        from test_mobile_web import _fixed_canvas_events

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            matrix_path, pin, builds = _make_synthetic_matrix(root)
            info = vm.load_frozen_web_matrix(matrix_path, pin)
            for pkg, build in builds.items():
                with self.subTest(pkg=pkg):
                    http = _make_http_capture(pin, pkg, build)
                    http["device"]["browserVersion"] = "151.0.7922.71"
                    events, rotation = _fixed_canvas_events(_make_valid_events(pkg, build))
                    trace = _make_cdp_trace(pkg, build)
                    rows = trace[:3]
                    for evt in events:
                        if evt["event"] == "resize":
                            rows.append(self.result(rotation[0], 3))
                        if evt["event"] == "visibilitychange" and evt["hidden"]:
                            rows.append(self.result(rotation[1], 4))
                        rows.append({"method": "Runtime.consoleAPICalled", "params": {
                            "type": "info", "args": [{"value": "NOVA_WEB " + json.dumps(evt)}]}})
                    rows.append({**trace[-1], "id": 5})
                    path = root / (pkg.replace("/", "-") + ".ndjson")
                    observed = cc.CdpEventCollector()
                    observed.feed_all(cc.load_pinned_cdp_messages(path, _write_ndjson(path, rows)))
                    session = cc.assemble_session(info, http, observed, require_android_rotation=True)
                    wrong = copy.deepcopy(http)
                    wrong["device"]["abi"] = "x86_64"
                    with self.assertRaisesRegex(vm.MobileWebError, "ARM64"):
                        cc.assemble_session(info, wrong, observed, require_android_rotation=True)
                    del wrong["device"]["abi"]
                    self.assertEqual(session, cc.assemble_session(info, wrong, observed, require_android_rotation=True))
                    self.assertEqual(session["observation"]["rotation"], rotation)
                    self.assertEqual(session["events"], events)
                    rec = cc.write_pinned_session(session, path.with_suffix(".json"), info)
                    self.assertEqual(rec["verdict"]["events"]["rotationSource"], "viewport")
                    self.assertEqual(rec["verdict"]["events"]["rotatedDimensions"], [1344, 756])
                    with self.assertRaises(cc.CdpCaptureError):
                        cc.assemble_session(info, http, observed, observation_override={"rotation": rotation})
                    with self.assertRaises(cc.CdpCaptureError):
                        cc.assemble_session(info, http, observed, telemetry_override={}, require_android_rotation=True)
                    for samples in (rotation[:1], rotation[::-1], rotation[:1] * 2):
                        observed.observation["rotation"] = samples
                        with self.assertRaises(vm.MobileWebError):
                            cc.assemble_session(info, http, observed, require_android_rotation=True)
                    legacy = cc.CdpEventCollector()
                    legacy.feed_all(trace)
                    with self.assertRaisesRegex(cc.CdpCaptureError, "missing recorded Android rotation"):
                        cc.assemble_session(info, http, legacy, require_android_rotation=True)

    def test_selected_page_and_forward_are_unique_and_retained_on_change(self):
        from unittest.mock import patch

        tab = {"type": "page", "url": "http://127.0.0.1:1000/index.html#probe",
               "webSocketDebuggerUrl": "ws://127.0.0.1:9001/devtools/page/ONE"}
        with patch.object(cc, "fetch_cdp_json") as fetch:
            fetch.return_value = [tab, dict(tab)]
            with self.assertRaises(cc.CdpCaptureError):
                cc.discover_cdp_page_target("127.0.0.1", 9001, url_substring="#probe")
            fetch.return_value = [dict(tab, webSocketDebuggerUrl="ws://127.0.0.1:9002/devtools/page/ONE")]
            with self.assertRaises(cc.CdpCaptureError):
                cc.discover_cdp_page_target("127.0.0.1", 9001, url_substring="#probe")
            fetch.return_value = [tab]
            self.assertEqual(cc.discover_cdp_page_target("127.0.0.1", 9001, url_substring="#probe"), tab)
        with patch.object(cc.subprocess, "run") as run:
            run.return_value = subprocess.CompletedProcess([], 0, stdout="", stderr="")
            prefix = cc._adb_forward_cdp(Path("mock"), "test-only", 9001, 5099)
            self.assertIn("--no-rebind", run.call_args.args[0])
            run.return_value.stdout = "other tcp:9001 localabstract:chrome_devtools_remote\n"
            with self.assertRaises(cc.CdpCaptureError):
                cc._release_cdp_forward(prefix, 9001)
            self.assertNotIn("--remove", run.call_args.args[0])
            run.return_value.stdout = "test-only tcp:9001 localabstract:chrome_devtools_remote\n"
            cc._release_cdp_forward(prefix, 9001)
            self.assertEqual(run.call_args.args[0], prefix + ["forward", "--remove", "tcp:9001"])

    def test_capture_screenshot_bytes_and_observations_bound_to_paired_commands(self):
        png = base64.b64decode("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk"
                              "+A8AAQUBAScY42YAAAAASUVORK5CYII=")
        geometry = {"nowMs": 151, "width": 1, "height": 1, "x": 0, "y": 0}
        params = {"returnByValue": True, "awaitPromise": False, "expression": (
            '(window.top === window && location.href === "http://127.0.0.1:9/" && performance.timeOrigin === 8)'
            ' ? (' + cc.ROTATION_POLL_EXPRESSION + ') : ({wrongPage:true})')}
        requests = [{"id": 1, "method": "Runtime.evaluate", "params": params},
                    {"id": 2, "method": "Page.captureScreenshot",
                     "params": {"format": "png", "fromSurface": True, "captureBeyondViewport": False}},
                    {"id": 3, "method": "Runtime.evaluate", "params": dict(params)}]
        responses = [self.result(geometry), {"method": "Runtime.executionContextCreated", "params": {}},
                     {"id": 2, "result": {"data": base64.b64encode(png).decode("ascii")}},
                     self.result({**geometry, "nowMs": 155}, 3)]
        manifest = {"shots": [{"name": "test", "geometry": geometry, "afterMs": 155,
                               "sha256": _sha(png), "viewport": {"width": 1, "height": 1}}]}
        with tempfile.TemporaryDirectory() as tmp:
            cmds, cdp = Path(tmp) / "commands.ndjson", Path(tmp) / "cdp.ndjson"

            def check(q, r, m):
                return cc.verify_screenshot_capture(cmds, _write_ndjson(cmds, q),
                                                    cdp, _write_ndjson(cdp, r), m)

            baseline = check(requests, responses, manifest)
            self.assertEqual(baseline["responses"], 3)
            self.assertEqual(baseline["screenshots"], 1)
            self.assertEqual(baseline["shots"][0]["commandId"], 2)
            for mutate in (
                lambda q, r, m: q[0].update(id=True),
                lambda q, r, m: r[2].update(id=1),
                lambda q, r, m: r.pop(),
                lambda q, r, m: q[0]["params"].update(expression="({nowMs:151})"),
                lambda q, r, m: q[1]["params"].update(captureBeyondViewport=0),
                lambda q, r, m: q[1]["params"].update(fromSurface=False),
                lambda q, r, m: q[1]["params"].update(clip={"x": 2}),
                lambda q, r, m: r[2]["result"].update(data="??"),
                lambda q, r, m: r[2]["result"].update(data=base64.b64encode(png + b"x").decode()),
                lambda q, r, m: r[3]["result"]["result"]["value"].update(y=10),
                lambda q, r, m: m["shots"][0].update(afterMs=156),
                lambda q, r, m: m["shots"][0]["geometry"].update(x=False),
                lambda q, r, m: m["shots"][0]["viewport"].update(width=True),
                lambda q, r, m: m["shots"].append(m["shots"][0]),
            ):
                q, r, m = copy.deepcopy(requests), copy.deepcopy(responses), copy.deepcopy(manifest)
                mutate(q, r, m)
                with self.assertRaises(cc.CdpCaptureError):
                    check(q, r, m)
            self.assertEqual(check(requests, responses, manifest), baseline)
            old_requests = copy.deepcopy(requests)
            for i in (0, 2):
                expr = old_requests[i]["params"]["expression"]
                old_requests[i]["params"]["expression"] = expr.replace(
                    cc.ROTATION_POLL_EXPRESSION, cc._LEGACY_POLL_EXPRESSION)
            self.assertNotIn("visualViewport", cc._LEGACY_POLL_EXPRESSION)
            self.assertIn("visualViewport.pageTop", cc.ROTATION_POLL_EXPRESSION)
            self.assertEqual(check(old_requests, responses, manifest)["shots"], baseline["shots"])

            # New phone captures bracket both geometry observations with exact
            # Page.getLayoutMetrics results, preserving compositor dimensions.
            layout = {"cssLayoutViewport": {"clientWidth": 1, "clientHeight": 1},
                      "cssVisualViewport": {"scale": 1, "clientWidth": 1, "clientHeight": 1}}
            metrics = {"method": "Page.getLayoutMetrics", "params": {}}
            q = [dict(metrics, id=1)] + [dict(item, id=item["id"] + 1) for item in requests] + [dict(metrics, id=5)]
            r = [{"id": 1, "result": layout}]
            r += [dict(row, id=row["id"] + 1) if "id" in row else row for row in responses]
            r.append({"id": 5, "result": dict(layout)})
            recorded = copy.deepcopy(manifest)
            recorded["shots"][0].update(layoutBefore=copy.deepcopy(layout), layoutAfter=copy.deepcopy(layout),
                                        afterGeometry={**geometry, "nowMs": 155})
            self.assertEqual(check(q, r, recorded)["shots"][0]["commandId"], 3)
            with self.assertRaises(cc.CdpCaptureError):
                check(q, r, manifest)
            for name in ("layoutBefore", "layoutAfter", "afterGeometry"):
                changed = copy.deepcopy(recorded)
                changed["shots"][0][name]["extra"] = 0
                with self.assertRaises(cc.CdpCaptureError):
                    check(q, r, changed)
            bad = copy.deepcopy(q)
            bad[0]["method"] = "Page.enable"
            with self.assertRaises(cc.CdpCaptureError):
                check(bad, r, recorded)
            self.assertEqual(check(q, r, recorded)["shots"][0]["commandId"], 3)

    def test_failures_preserve_all_raw_messages_and_sent_commands(self):
        from unittest.mock import patch

        with tempfile.TemporaryDirectory() as tmp, patch.object(cc, "_SimpleWebSocketClient") as factory:
            root = Path(tmp)
            raw, commands = root / "cdp.ndjson", root / "commands.ndjson"
            wire = factory.return_value
            rows = [
                '{"method":"Runtime.consoleAPICalled","params":{"type":"info","args":[{"value":"NOVA_WEB {\\"event\\":\\"present\\",\\"nowMs\\":1,\\"frame\\":1}"}]}}',
                '{"id":1, "result":{}}',
                '{"id":2,"result":{"data":"AAAA"}}',
                '{"id":3,"error":{"message":"test error"}}',
            ]
            wire.recv_text.side_effect = rows
            with self.assertRaisesRegex(cc.CdpCaptureError, "test error"):
                with cc.CdpSessionClient("ws://localhost:1", raw_path=raw, commands_path=commands) as client:
                    client.send_command("Runtime.enable")
                    self.assertEqual(len(client.collector.events), 1)
                    self.assertEqual(client.recv_event()["method"], "Runtime.consoleAPICalled")
                    self.assertEqual(len(client.collector.events), 1)
                    client.send_command("Page.captureScreenshot", {"format": "png"})
                    client.send_command("Page.navigate", {"url": "http://127.0.0.1:1/"})
            self.assertEqual(raw.read_bytes(), ("\n".join(rows) + "\n").encode())
            self.assertEqual(commands.read_text("utf8").splitlines(),
                             [call.args[0] for call in wire.send_text.call_args_list])
            playback = cc.CdpEventCollector()
            playback.feed_all(cc.load_pinned_cdp_messages(raw, cc.pin_file(raw)))
            self.assertEqual(playback.events, client.collector.events)
            self.assertEqual(playback.errors, client.collector.errors)
            self.assertTrue(playback.errors)
            with self.assertRaises(cc.CdpCaptureError):
                cc.CdpSessionClient("ws://localhost:1", raw_path=raw)
            factory.assert_called_once()
            wire.close.assert_called_once()

    def test_environment_waits_for_present_and_preserves_reduced_ua(self):
        from unittest.mock import patch

        with patch.object(cc, "_SimpleWebSocketClient") as factory:
            tel = _make_android_telemetry("development")
            tel["userAgent"] = tel["userAgent"].replace("14; 22041216C", "10; K").replace("151.0.7922.71", "151.0.0.0")
            wire = factory.return_value
            first = {"event": "present", "frame": 1, "nowMs": 4}
            line = {"method": "Runtime.consoleAPICalled", "params": {
                "type": "info", "args": [{"value": "NOVA_WEB " + json.dumps(first)}]}}
            rows = [{"id": 1, "result": {}}, {"id": 2, "result": {}},
                    {"id": 3, "result": {"product": "Chrome/151.0.7922.71",
                                         "protocolVersion": "1.3", "userAgent": tel["userAgent"]}},
                    line, self.result(tel, 4)]
            wire.recv_text.side_effect = [json.dumps(row) for row in rows]
            with cc.CdpSessionClient("ws://localhost:1") as client:
                client.start()
                with self.assertRaises(cc.CdpCaptureError):
                    client.observe_environment()
                self.assertEqual(wire.send_text.call_count, 3)
                client.pump(timeout=1.0)
                self.assertEqual(client.observe_environment(), tel)
                with self.assertRaises(cc.CdpCaptureError):
                    client.observe_stopped()
                self.assertEqual(wire.send_text.call_count, 4)
                self.assertEqual(client.collector.events, [first])
                device = {"deviceId": "physical", "deviceModel": "22041216C",
                          "osVersion": "Android 14", "browserVersion": "151.0.7922.71"}
                env = cc._build_environment("android-chrome", device, client.collector.telemetry,
                                            client.collector.browser_version_info)
                self.assertEqual(env["osVersion"], "Android 14")
                self.assertEqual(env["browserVersion"], "Chrome 151.0.7922.71")
                self.assertEqual(env["userAgent"], tel["userAgent"])
                with self.assertRaises(cc.CdpCaptureError):
                    cc._build_environment("android-chrome", {**device, "browserVersion": "1151.0.7922.71"},
                                          client.collector.telemetry, client.collector.browser_version_info)


class TestLiveMockCdpWebSocket(unittest.TestCase):
    def test_live_capture_over_mock_cdp_websocket_end_to_end(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)
            matrix_info = vm.load_frozen_web_matrix(mpath, mpin)
            pkg = "web/development/managed"
            build = builds[pkg]
            http_path = root / "http.json"
            http_pin = _write_json(http_path, _make_http_capture(mpin, pkg, build))
            raw_cdp_path = root / "raw.ndjson"
            out_session = root / "live_session.json"
            pin_out = root / "live_session.pin.json"

            with _MockCdpServer(pkg_key=pkg, build=build, test_fragmentation_and_ping=True) as srv:
                rc = cc.main([
                    "capture",
                    "--cdp-port", str(srv.port),
                    "--url-match", "index.html",
                    "--timeout", "10",
                    "--raw-cdp-out", str(raw_cdp_path),
                    "--matrix", str(mpath),
                    "--matrix-pin", mpin,
                    "--http-capture", str(http_path),
                    "--http-pin", http_pin,
                    "--package-key", pkg,
                    "--out", str(out_session),
                    "--pin-out", str(pin_out),
                ])
                self.assertEqual(rc, 0)
                self.assertTrue(srv.pong_received, "WebSocket client did not reply Pong to server Ping")

            self.assertTrue(out_session.is_file())
            self.assertTrue(raw_cdp_path.is_file())
            pin_data = json.loads(pin_out.read_text(encoding="utf-8"))
            verdict = vm.verify_session(matrix_info, out_session, pin_data["sessionPin"])
            self.assertEqual(verdict["status"], "PASSED")

            # Re-assemble offline from the captured raw NDJSON log and confirm identical pass
            raw_pin = cc.pin_file(raw_cdp_path)
            reassembled = root / "reassembled.json"
            rc2 = cc.main([
                "assemble",
                "--matrix", str(mpath),
                "--matrix-pin", mpin,
                "--http-capture", str(http_path),
                "--http-pin", http_pin,
                "--cdp-log", str(raw_cdp_path),
                "--cdp-pin", raw_pin,
                "--out", str(reassembled),
            ])
            self.assertEqual(rc2, 0)
            self.assertEqual(cc.pin_file(reassembled), pin_data["sessionPin"])

    def test_live_capture_rejects_runtime_exception_and_preserves_raw_log(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)
            pkg = "web/shipping/native"
            build = builds[pkg]
            http_path = root / "http.json"
            http_pin = _write_json(http_path, _make_http_capture(mpin, pkg, build))
            raw_cdp_path = root / "failed_raw.ndjson"
            out_session = root / "should_not_exist.json"

            with _MockCdpServer(pkg_key=pkg, build=build, inject_exception=True) as srv:
                rc = cc.main([
                    "capture",
                    "--cdp-port", str(srv.port),
                    "--timeout", "10",
                    "--raw-cdp-out", str(raw_cdp_path),
                    "--matrix", str(mpath),
                    "--matrix-pin", mpin,
                    "--http-capture", str(http_path),
                    "--http-pin", http_pin,
                    "--out", str(out_session),
                ])
                self.assertEqual(rc, 1)

            self.assertTrue(raw_cdp_path.is_file(), "failed raw CDP log should be preserved for diagnosis")
            self.assertFalse(out_session.exists(), "invalid session.json must not be emitted")

    def test_websocket_protocol_security_checks(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _, _, builds = _make_synthetic_matrix(root)
            pkg = "web/shipping/native"
            build = builds[pkg]

            # Non-loopback host refused by default
            with self.assertRaises(cc.CdpCaptureError):
                cc.CdpSessionClient("ws://192.0.2.10:9222/devtools/page/1")

            # Bad Sec-WebSocket-Accept rejected
            with _MockCdpServer(pkg_key=pkg, build=build, bad_accept=True) as srv:
                with self.assertRaises(cc.CdpCaptureError):
                    cc.capture_live_cdp(f"ws://127.0.0.1:{srv.port}/devtools/page/mock-page-1", timeout_seconds=5)

            # Masked server frame rejected per RFC 6455
            with _MockCdpServer(pkg_key=pkg, build=build, send_masked_server_frame=True) as srv:
                with self.assertRaises(cc.CdpCaptureError):
                    cc.capture_live_cdp(f"ws://127.0.0.1:{srv.port}/devtools/page/mock-page-1", timeout_seconds=5)


class TestCli(unittest.TestCase):
    def test_parse_log_and_assemble_cli_exit_codes(self):
        script = _HERE / "cdp_capture.py"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)
            pkg = "web/shipping/managed"
            build = builds[pkg]
            http_path = root / "http.json"
            http_pin = _write_json(http_path, _make_http_capture(mpin, pkg, build))
            cdp_path = root / "cdp.ndjson"
            cdp_pin = _write_ndjson(cdp_path, _make_cdp_trace(pkg, build))
            out_path = root / "assembled.json"

            # parse-log OK
            r_ok = subprocess.run(
                [sys.executable, "-B", str(script), "parse-log", "--cdp-log", str(cdp_path), "--cdp-pin", cdp_pin],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_ok.returncode, 0, r_ok.stderr)
            parsed = json.loads(r_ok.stdout)
            self.assertEqual(parsed["status"], "OK")
            self.assertTrue(parsed["hasStopped"])

            # parse-log wrong pin -> exit 1
            r_bad_pin = subprocess.run(
                [sys.executable, "-B", str(script), "parse-log", "--cdp-log", str(cdp_path), "--cdp-pin", "0" * 64],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_bad_pin.returncode, 1)

            # assemble OK
            r_asm = subprocess.run(
                [
                    sys.executable, "-B", str(script), "assemble",
                    "--matrix", str(mpath), "--matrix-pin", mpin,
                    "--http-capture", str(http_path), "--http-pin", http_pin,
                    "--cdp-log", str(cdp_path), "--cdp-pin", cdp_pin,
                    "--out", str(out_path),
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_asm.returncode, 0, r_asm.stderr)
            asm_out = json.loads(r_asm.stdout)
            self.assertEqual(asm_out["status"], "OK")
            self.assertEqual(asm_out["verdict"]["status"], "PASSED")

            # assemble refuses overwrite -> exit 1
            r_overwrite = subprocess.run(
                [
                    sys.executable, "-B", str(script), "assemble",
                    "--matrix", str(mpath), "--matrix-pin", mpin,
                    "--http-capture", str(http_path), "--http-pin", http_pin,
                    "--cdp-log", str(cdp_path), "--cdp-pin", cdp_pin,
                    "--out", str(out_path),
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_overwrite.returncode, 1)


if __name__ == "__main__":
    unittest.main()
