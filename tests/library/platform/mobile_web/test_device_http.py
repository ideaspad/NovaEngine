"""Exercise the real in-memory server on ephemeral host loopback ports, without ADB."""
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager, ExitStack
from http.client import HTTPConnection, HTTPResponse
import os
from pathlib import Path
import runpy
import socket
import struct
import subprocess
import tempfile
import threading
import unittest


HERE = Path(__file__).resolve().parent
SOURCE = HERE / "device_http.cpp"
LOOPBACK = "127.0.0.1"


def build_host(work: Path) -> Path:
    discover = runpy.run_path(str(HERE.parent / "android/run_native_activity_contracts.py"))["_discover_compiler"]
    kind, compiler, env = discover(work)
    host = work / ("device_http.exe" if os.name == "nt" else "device_http")
    env = dict(env, TEMP=str(work), TMP=str(work), TMPDIR=str(work))
    if kind == "msvc":
        flags = ["/nologo", "/std:c++20", "/O2", "/W4", "/WX", "/utf-8", "/permissive-",
                 "/GR-", "/EHs-c-", "/Fe:" + str(host), str(SOURCE), "ws2_32.lib"]
    else:
        flags = ["-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-pedantic",
                 "-fno-exceptions", "-fno-rtti", "-o", str(host), str(SOURCE)]
        if os.name == "nt":
            flags.append("-lws2_32")
    subprocess.run([compiler, *flags], cwd=work, env=env, check=True, timeout=180)
    return host


def stream(items):
    return f"NOVAHTTP1 {len(items)}\n".encode() + b"".join(
        f"{name} {len(body)}\n".encode() + body for name, body in items
    )


def text_stream(items, eol):
    data = bytearray(f"NOVAHTTP2 {len(items)}".encode() + eol)
    for name, body in items:
        data += f"{name} {len(body)}".encode() + eol
        for start in range(0, len(body), 192):
            data += body[start:start + 192].hex().encode() + eol
    return data


def request(port, path, headers=None, method="GET"):
    conn = HTTPConnection(LOOPBACK, port, timeout=10)
    try:
        conn.request(method, path, headers=headers or {})
        reply = conn.getresponse()
        return reply.status, dict(reply.headers), reply.read()
    finally:
        conn.close()


class DeviceHttpTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        directory = tempfile.TemporaryDirectory(prefix="nova-device-http-")
        cls.addClassCleanup(directory.cleanup)
        cls.host = build_host(Path(directory.name))

    @contextmanager
    def server(self, items, *, eof=False, invalid=False, text_eol=None):
        with subprocess.Popen([self.host], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as process:
            watchdog = threading.Timer(45, process.kill)
            watchdog.start()
            try:
                process.stdin.write(stream(items) if text_eol is None else text_stream(items, text_eol))
                process.stdin.flush()
                total = sum(len(body) for _, body in items)
                self.assertEqual(process.stdout.readline(), f"ECHO {total}\n".encode())
                for _, data in items:
                    if text_eol is None:
                        self.assertEqual(process.stdout.read(len(data)), data)
                    else:
                        for start in range(0, len(data), 192):
                            self.assertEqual(process.stdout.readline(386), data[start:start + 192].hex().encode() + b"\n")
                ready = process.stdout.readline()
                self.assertRegex(ready, rb"^READY [1-9][0-9]{3,4}\n$")
                port = int(ready.split()[1])
                self.assertTrue(1024 <= port <= 65535)
                expected = []
                yield port, expected
                if not eof:
                    process.stdin.write(b"NOPE\n" if invalid else b"STOP" + (text_eol or b"\n"))
                    process.stdin.flush()
                process.stdin.close()
                transcript = process.stdout.read().splitlines()
                status = process.wait(10)
                if invalid:
                    self.assertNotEqual(status, 0)
                    self.assertEqual(transcript, [])
                else:
                    self.assertEqual(status, 0)
                    self.assertEqual(transcript[-1], f"DONE {len(expected)}".encode())
                    self.assertEqual(Counter(transcript[:-1]), Counter(f"SENT {i}".encode() for i in expected))
                with self.assertRaises(OSError):
                    with socket.create_connection((LOOPBACK, port), timeout=1):
                        self.fail("listener survived process exit")
            finally:
                watchdog.cancel()
                if process.poll() is None:
                    process.kill()
                    process.wait(10)
                watchdog.join()

    def test_all_mime_types_and_opaque_body(self):
        table = [
            ("index.html", "text/html; charset=utf-8"),
            ("_framework/Test+1.wasm", "application/wasm"),
            ("p/catalog.json", "application/json; charset=utf-8"),
            ("main.js", "text/javascript; charset=utf-8"),
            ("other.MJS", "text/javascript; charset=utf-8"),
            ("manifest.webmanifest", "application/manifest+json; charset=utf-8"),
            ("q/onDemand.pack", "application/octet-stream"),
            ("nova-deadbeef.html", "text/html; charset=utf-8"),
        ]
        items = [(path, bytes([index]) + bytes(range(256)) * 11) for index, (path, _) in enumerate(table)]
        with self.server(items) as (port, expected):
            for index, (path, mime) in enumerate(table):
                status, headers, body = request(port, "/" + path + "?query=1")
                self.assertEqual((status, body), (200, items[index][1]))
                self.assertEqual(headers["Content-Type"], mime)
                self.assertEqual(headers["Content-Length"], str(len(body)))
                self.assertEqual(headers["Cache-Control"], "no-store")
                self.assertEqual(headers["Connection"], "close")
                expected.append(index)
            self.assertEqual(request(port, "/")[2], items[0][1])
            expected.append(0)
            self.assertEqual(request(port, "/favicon.ico")[0], 204)

    def test_blocked_paths_methods_and_host_never_get_receipts(self):
        with self.server([("index.html", b"approved")]) as (port, expected):
            for path in ("/../index.html", "/./index.html", "/%2e%2e/index.html",
                         "/index.htm", "/foo/index.html", "/a%2findex.html", r"/..\index.html"):
                self.assertEqual(request(port, path)[0], 404, path)
            self.assertEqual(request(port, "/", {"Host": "example.invalid"})[0], 400)
            self.assertEqual(request(port, "/", method="POST")[0], 400)
            self.assertEqual(request(port, "/")[2], b"approved")
            expected.append(0)

    def test_parallel_prefetch_large_wasm_and_interrupted_preconnect(self):
        items = [("app.wasm", bytes(range(256)) * 8192), ("other.json", b"{}")]
        with self.server(items) as (port, expected), ExitStack() as stack:
            for i in range(8):
                client = stack.enter_context(socket.create_connection((LOOPBACK, port), timeout=5))
                if i % 2:
                    client.sendall(b"GET /app.wasm HTTP/1.1\r\n")
            with ThreadPoolExecutor(max_workers=8) as pool:
                indices = list(range(2)) * 6
                jobs = [pool.submit(request, port, "/" + items[i][0]) for i in indices]
                for index, job in zip(indices, jobs):
                    status, _, body = job.result(timeout=15)
                    self.assertEqual(status, 200)
                    self.assertEqual(body, items[index][1])
                    expected.append(index)

    def test_fragmented_header_empty_body_and_explicit_favicon(self):
        with self.server([("entry", b""), ("favicon.ico", b"ico")]) as (port, expected):
            with socket.create_connection((LOOPBACK, port), timeout=5) as client:
                for part in (b"GET /en", b"try HTTP/1.1\r\nhoST: ", f"{LOOPBACK}:{port}".encode(), b"\r\n\r\n"):
                    client.sendall(part)
                with HTTPResponse(client) as reply:
                    reply.begin()
                    self.assertEqual((reply.status, reply.read()), (200, b""))
            self.assertEqual(request(port, "/favicon.ico")[2], b"ico")
            expected.extend((0, 1))

    def test_interrupted_response_is_not_a_completed_delivery(self):
        # Stop reading a body much larger than the receive window. Only the two
        # unrelated successful requests may enter the server's completion log.
        with self.server([("bulk.wasm", bytes(16 * 1024 * 1024)), ("index.html", b"ok")]) as (port, expected):
            with socket.socket() as stalled:
                stalled.settimeout(8)
                stalled.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 2048)
                linger = struct.pack("HH" if os.name == "nt" else "ii", 1, 0)
                stalled.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, linger)
                stalled.connect((LOOPBACK, port))
                stalled.sendall(f"GET /bulk.wasm HTTP/1.1\r\nHost: {LOOPBACK}:{port}\r\n\r\n".encode())
                with stalled.makefile("rb") as reader:
                    self.assertEqual(reader.readline(128), b"HTTP/1.1 200 OK\r\n")
                self.assertEqual(request(port, "/")[2], b"ok")
                expected.append(1)
            self.assertEqual(request(port, "/")[2], b"ok")
            expected.append(1)

    def test_owner_eof_and_stop_release_even_with_clients(self):
        for eof in (True, False):
            with self.subTest(eof=eof), ExitStack() as stack:
                with self.server([("index.html", b"ok")], eof=eof) as (port, _):
                    stack.enter_context(socket.create_connection((LOOPBACK, port), timeout=5))
        with self.server([("index.html", b"ok")], invalid=True):
            pass

    def test_bounded_table_and_paths(self):
        entries = [("a" * 480, b"ok")] + [(str(i), b"") for i in range(1023)]
        with self.server(entries) as (port, expected):
            self.assertEqual(request(port, "/" + entries[0][0])[2], b"ok")
            self.assertEqual(request(port, "/" + entries[-1][0])[0], 200)
            expected.extend((0, 1023))

    def test_incomplete_and_noncanonical_manifests_never_serve(self):
        invalid = [
            b"", b"NOVAHTTP1 0\n", b"NOVAHTTP1 1025\n", b"NOVAHTTP1 -1\n", b"NOVAHTTP1 01\n",
            b"NOVAHTTP3 1\nindex.html 0\n", b"NOVAHTTP1 1\na 10\nshort", b"NOVAHTTP1 2\na 1\nx",
            b"NOVAHTTP1 1\nitem 268435457\n", b"NOVAHTTP1 2\na 1\nxb 268435456\n",
            b"NOVAHTTP1 1\na 99999999999999999999\n", b"NOVAHTTP1 1\na 00\n",
            b"NOVAHTTP1 1\na +1\nx", b"NOVAHTTP1 1\na -1\nx", stream([("a", b"1"), ("a", b"2")]),
        ]
        invalid.extend(stream([(path, b"x")]) for path in (
            "", "a" * 481, "b" * 1024, "/a", "a/", "a//b", ".", "..", "a/..", "a/./b", "a b",
            "a:b", "a\\b", "a?b", "a%2fb", "a#b", "a\x00b", "a\r", "a\nb", "测试",
        ))
        for raw in invalid:
            with self.subTest(header=raw[:60]):
                result = subprocess.run([self.host], input=raw, capture_output=True, timeout=10)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(result.stdout, b"")

    def test_line_transport_keeps_original_lengths_and_bytes(self):
        # This exact stream used to be the unknown-version case. It is now the
        # smallest valid empty item and must not consume an extra payload line.
        empty = b"NOVAHTTP2 1\nindex.html 0\n"
        result = subprocess.run([self.host], input=empty + b"STOP\n", capture_output=True, timeout=10)
        self.assertEqual(result.returncode, 0)
        self.assertRegex(result.stdout, rb"^ECHO 0\nREADY [0-9]+\nDONE 0\n$")
        items = [("index.html", b"\n~.\n\r\n\x1a\x00\xff")]
        items += [(f"p/{n}.pack", bytes(range(256))[:n]) for n in (0, 1, 191, 192, 193)]
        items.append(("large.wasm", bytes(range(256)) * 1024 + b"\n~.\n"))
        for eol in (b"\n", b"\r\n"):
            with self.subTest(eol=eol), self.server(items, text_eol=eol) as (port, expected):
                for i, (name, body) in enumerate(items):
                    status, headers, raw = request(port, "/" + name)
                    self.assertEqual((status, raw), (200, body))
                    self.assertEqual(headers["Content-Length"], str(len(body)))
                    expected.append(i)

    def test_line_transport_rejects_invalid_digits_and_chunk_boundaries(self):
        prefix = b"NOVAHTTP2 1\nindex.html "
        invalid = [
            b"1\nA0\n", b"1\nxa\n", b"1\ng7\n", b"1\n9\n", b"1\n00ff\n", b"1\n00",
            b"1\n00\r", b"1\n00\r\r\n", b"1\n 0\n", b"1\n\x001\n", b"1\n\n",
            b"193\n" + b"ab" * 193 + b"\n", b"193\n" + b"ab" * 191 + b"\n0000\n",
            b"193\n" + b"ab" * 192 + b"\n", b"193\n" + b"ab" * 192 + b"\nFF\n",
        ]
        for item in invalid:
            with self.subTest(frame=item[:30]):
                result = subprocess.run([self.host], input=prefix + item, capture_output=True, timeout=10)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(result.stdout, b"")


if __name__ == "__main__":
    unittest.main()
