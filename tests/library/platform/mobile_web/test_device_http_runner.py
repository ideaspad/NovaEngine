"""Offline Android site deployment tests. The guest is a local pipe fixture, never adb."""
import hashlib
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import device_http as http


_GUEST = r"""
import sys, time
mode = sys.argv[1]
reader, writer = sys.stdin.buffer, sys.stdout.buffer
if mode == 'early_exit':
    sys.stderr.buffer.write(b'launch failed\n' + b'x' * 2048)
    writer.write(b'/system/bin/sh: serve: inaccessible or not found\nnot a diagnostic\n')
    sys.exit(37)
if mode == 'blocked':
    time.sleep(20)
magic, count = reader.readline().split()
if magic not in (b'NOVAHTTP1', b'NOVAHTTP2'):
    sys.exit(1)
text = magic == b'NOVAHTTP2'
nl = b'\r\n' if text else b'\n'
files = []
for i in range(int(count)):
    path, length = reader.readline().split()
    if text:
        data = bytearray()
        while len(data) < int(length):
            size = min(192, int(length) - len(data))
            line = reader.readline()
            part = bytes.fromhex(line.decode("ascii"))
            if len(part) != size or line != part.hex().encode("ascii") + b'\n':sys.exit(4)
            data.extend(part)
    else:
        data = reader.read(int(length))
    if len(data) != int(length): sys.exit(2)
    files.append(data)
payload = b''.join(files)
writer.write(b'ECHO %d' % len(payload) + nl)
if text:
    payload = b''.join(data[i:i+192].hex().encode("ascii") + nl for data in files
                       for i in range(0, len(data), 192))
writer.write(payload if mode != 'corrupt' else b'!' + payload[1:])
writer.write(b'READY 31982' + nl)
writer.flush()
if mode == 'premature':
    sys.exit(0)
if reader.readline() != b'STOP\n':
    sys.exit(3)
if mode == 'invalid_index':
    writer.write(b'SENT 9999' + nl)
else:
    for i in [1, 0, 1] + list(range(2, len(files))):
        writer.write(b'SENT %d' % i + nl)
writer.write(b'DONE %d' % (len(files) + (0 if mode == 'wrong_total' else 1)) + nl)
if mode == 'trailing': writer.write(b'trailing\n')
writer.flush()
sys.exit(23 if mode == 'bad_exit' else 0)
"""
_POPEN = subprocess.Popen


class DeploymentTests(unittest.TestCase):
    def setUp(self):
        self.folder = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.program = self.folder / "program"
        self.program.write_bytes(b"\x7fELF\x02\x01\x01" + b"\0" * 9 + b"\x03\x00\xb7\x00" + b"\0" * 44)
        self.pin = hashlib.sha256(self.program.read_bytes()).hexdigest()
        self.out = self.folder / "phone.json"
        self.store = {"index.html": b"page", "q/game.wasm": bytes(range(256)) * 1025}
        self.mode = "ok"
        self.serial = "unit-test"
        self.prefix = ["offline-adb", "-P", "5151", "-s", self.serial]
        self.calls = []
        self.device_dir = None
        self.guest_path = None
        self.done = False
        self.dir_id = "14:15001"
        self.file_id = "14:15002"
        self.remote_pin = self.pin
        self.enterContext(patch.object(http.socket, "create_connection"))
        self.enterContext(patch.object(http.subprocess, "run", self.adb))
        self.enterContext(patch.object(http.subprocess, "Popen", self.guest))

    def guest(self, cmd, **kwargs):
        self.assertEqual(cmd, self.prefix + ["shell", "-T", self.guest_path])
        self.calls.append("start")
        return _POPEN([sys.executable, "-B", "-c", _GUEST, self.mode], **kwargs)

    def adb(self, cmd, **kwargs):
        self.assertEqual(cmd[:5], self.prefix)
        self.assertEqual(kwargs["stdin"], subprocess.DEVNULL)
        self.assertGreater(kwargs["timeout"], 0)
        args = cmd[5:]
        self.calls.append(" ".join(args))
        result, code = "", 0
        if args == ["get-serialno"]:
            result = "changed" if self.mode == "other_device" else self.serial
        elif args[0] == "push":
            self.assertEqual(args[1:], [str(self.program.resolve()), self.guest_path])
        else:
            self.assertEqual(args[:2], ["shell", "-T"])
            op = args[2]
            if op.startswith("getprop "):
                result = "arm64-v8a\n0\n" + ("1" if self.mode == "qemu" else "0")
            elif op.startswith("mkdir "):
                self.assertRegex(op, r"^mkdir -m 700 /data/local/tmp/nova-http-[a-f0-9]{32}$")
                self.device_dir = op.split()[-1]
                self.guest_path = self.device_dir + "/serve"
                if self.mode == "collision":
                    code = 1
            elif op.startswith("test -d "):
                self.assertIn(self.device_dir, op)
                result = self.dir_id
            elif op.startswith("test -f "):
                self.assertIn(self.guest_path, op)
                result = f"{self.file_id}\n{self.remote_pin}  {self.guest_path}"
            elif op == f"chmod 500 {self.guest_path}":
                pass
            elif op == f"rm {self.guest_path}":
                self.done = True
            elif op == f"rmdir {self.device_dir}":
                if not self.done or self.mode == "nonempty":
                    code = 1
            elif op == f"test ! -e {self.device_dir} && test ! -L {self.device_dir}":
                self.assertTrue(self.done)
            else:
                self.fail(f"unexpected device command {op}")
        return subprocess.CompletedProcess(cmd, code, result.encode("ascii") + b"\n", b"")

    def site(self, **kwargs):
        settings = dict(device_http=self.program, device_http_pin=self.pin, store=self.store,
                        adb=Path("offline-adb"), serial=self.serial, adb_port=5151, out=self.out)
        return http.device_site(**{**settings, **kwargs})

    def record(self):
        return json.loads(self.out.read_bytes())

    def test_binary_echo_repeated_requests_and_hidden_landing(self):
        with self.site(version=1, landing_path="/nova-landing-" + "a" * 32 + ".html") as site:
            self.assertEqual(site.port, 31982)
            self.store.clear()  # Mutating the caller's dict cannot swap the in-flight inventory.
        self.assertEqual(site.summary["protocol"], "NOVAHTTP1")
        self.assertEqual([r["path"] for r in site.responses], ["q/game.wasm", "index.html", "q/game.wasm"])
        self.assertEqual(site.responses[1], dict(path="index.html", bytes=4, status=200,
                                                sha256=hashlib.sha256(b"page").hexdigest()))
        self.assertEqual(site.summary["sent"], [1, 0, 1, 2])
        self.assertEqual(site.summary["done"], 4)
        self.assertIs(site.summary["serverClosed"], True)
        self.assertIs(site.summary["cleaned"], True)
        self.assertEqual(self.record(), site.summary)
        self.assertTrue(self.done)

    def test_ascii_channel_returns_same_binary_bytes_and_accepts_crlf(self):
        self.store["q/game.wasm"] = bytes(range(256)) * 1024 + b"\n~.\n"
        self.store["zero"] = b""
        with self.site(landing_path="/nova-landing-" + "b" * 32 + ".html") as site:
            self.assertEqual(site.port, 31982)
        self.assertEqual(site.summary["protocol"], "NOVAHTTP2")
        self.assertEqual(site.summary["sent"], [1, 0, 1, 2, 3])
        self.assertEqual([r["path"] for r in site.responses],
                         ["q/game.wasm", "index.html", "q/game.wasm", "zero"])
        for response in site.responses:
            raw = self.store[response["path"]]
            self.assertEqual(response["bytes"], len(raw))
            self.assertEqual(response["sha256"], hashlib.sha256(raw).hexdigest())
        self.assertTrue(site.summary["serverClosed"])
        self.assertTrue(site.summary["cleaned"])

    def test_ascii_framing_boundaries_do_not_split_files_or_leak_raw_bytes(self):
        sizes = (0, 1, 191, 192, 193, 383, 384, 385, 30719, 30720, 30721)
        entries = [(f"a{i}", (bytes(range(256)) * 121)[:n]) for i, n in enumerate(sizes)]
        header = b"NOVAHTTP2 %d\n" % len(entries)
        blocks, manifest = [], []
        for name, data in entries:
            encoded = b"".join(data[i:i + 192].hex().encode() + b"\n" for i in range(0, len(data), 192))
            header += f"{name} {len(data)}\n".encode() + encoded
            blocks.append(encoded)
            manifest.append(dict(path=name, bytes=len(data), sha256=hashlib.sha256(data).hexdigest()))
        output = b"ECHO %d\n" % sum(sizes) + b"".join(blocks) + b"READY 45001\n"
        for response in (output, output.replace(b"\n", b"\r\n")):
            writer = io.BytesIO()
            result = http._transfer(writer, io.BytesIO(response), entries, sum(sizes), version=2)
            self.assertEqual(result, (manifest, 45001))
            self.assertEqual(writer.getvalue(), header)
            self.assertRegex(header, rb"\A[ -~\n]+\Z")

    def test_noncanonical_or_damaged_hex_never_reaches_ready(self):
        for bad in (b"FF\n", b"fe\n", b"f\n", b"ff\r\r\n", b"ff \n", b"fg\n", b"ff00\n",
                    b"\x1a\n", b"ff", b"ff\n00\n"):
            wire = io.BytesIO(b"ECHO 1\n" + bad + b"READY 33001\n")
            with self.assertRaises(http.MobileWebError):
                http._transfer(io.BytesIO(), wire, [("index.html", b"\xff")], 1, version=2)

    def test_browser_error_still_stops_and_cleans(self):
        with self.assertRaisesRegex(RuntimeError, "browser failed"):
            with self.site():
                raise RuntimeError("browser failed")
        self.assertIs(self.record()["serverClosed"], True)
        self.assertIs(self.record()["cleaned"], True)
        self.assertEqual(self.record()["failure"], "RuntimeError")

    def test_reject_preflight_without_adb(self):
        for invalid in (dict(serial="emulator-5554"), dict(serial=""), dict(adb_port=True),
                        dict(version=True), dict(version=3),
                        dict(adb_port=65536), dict(timeout=0), dict(timeout=float("nan")),
                        dict(device_http_pin="0" * 64), dict(store={"index.html": bytearray()}),
                        dict(landing_path="/index.html"), dict(store={}), dict(store={"index.html": b"",
                            **{str(i): b"" for i in range(1024)}})):
            with self.assertRaises(http.MobileWebError), self.site(**invalid):
                self.fail("preflight unexpectedly passed")
        for path in ("a b", "/a", "a?b", "x\n", "../b", "a/./b", "a//b", "a" * 481):
            with self.assertRaises(http.MobileWebError), self.site(store={**self.store, path: b""}):
                self.fail(path)
        self.out.write_text("preserve")
        with self.assertRaises(FileExistsError), self.site(device_http_pin=self.pin):
            self.fail()
        self.program.write_bytes(b"unusable format")
        with self.assertRaises(http.MobileWebError), self.site(device_http_pin=hashlib.sha256(
                self.program.read_bytes()).hexdigest()):
            self.fail()
        self.assertEqual(self.calls, [])

    def test_no_clobber_unauthorized_or_occupied(self):
        for mode in ("other_device", "qemu", "collision"):
            self.mode = mode
            with self.assertRaises(http.MobileWebError), self.site(out=self.folder / mode):
                self.fail()
        self.assertFalse(any("push " in cmd or "rm " in cmd or "rmdir " in cmd for cmd in self.calls))

    def test_absent_server_does_not_start_adb(self):
        with patch.object(http.socket, "create_connection", side_effect=ConnectionRefusedError):
            with self.assertRaises(http.MobileWebError), self.site():
                self.fail()
        self.assertFalse(self.calls)
        self.assertEqual(self.record()["failure"], "ConnectionRefusedError")

    def test_failed_transfer_without_execution_or_wrong_file_deletion(self):
        self.remote_pin = "f" * 64
        with self.assertRaises(http.MobileWebError), self.site():
            self.fail()
        self.assertNotIn("start", self.calls)
        self.assertFalse(self.done)
        self.assertFalse(self.record()["cleaned"])

    def test_wrong_identity_kept_and_nonempty_directory_fails(self):
        for change in ("dir_id", "file_id", "remote_pin", "nonempty"):
            self.done = False
            self.mode = change
            path = self.folder / change
            with self.assertRaises(http.MobileWebError), self.site(out=path):
                if change != "nonempty":
                    previous = getattr(self, change)
                    setattr(self, change, "b" * 64 if change == "remote_pin" else "14:99")
            if change != "nonempty":
                setattr(self, change, previous)
            self.assertEqual(self.done, change == "nonempty")
            self.assertFalse(json.loads(path.read_bytes())["cleaned"])

    def test_pipe_aborts_and_corruption(self):
        for mode in ("corrupt", "premature", "invalid_index", "wrong_total", "trailing", "bad_exit", "blocked"):
            self.mode = mode
            path = self.folder / mode
            with self.subTest(mode=mode):
                with self.assertRaises(http.MobileWebError):
                    with self.site(out=path, timeout=0.1 if mode == "blocked" else 15):
                        self.assertNotIn(mode, ("corrupt", "blocked"))
                summary = json.loads(path.read_bytes())
                self.assertIs(summary["serverClosed"], False)
                self.assertIs(summary["cleaned"], True)

    def test_guest_early_exit_retains_only_launch_diagnostics(self):
        self.mode = "early_exit"
        with self.assertRaises(http.MobileWebError), self.site():
            self.fail()
        report = self.record()
        self.assertEqual(report["exitCode"], 37)
        self.assertTrue(report["stderr"].startswith("launch failed\n"))
        self.assertEqual(len(report["stderr"]), 1024)
        self.assertEqual(report["launchError"], "/system/bin/sh: serve: inaccessible or not found")
        self.assertNotIn("not a diagnostic", json.dumps(report))
        self.assertTrue(report["cleaned"])
        self.assertFalse(report["serverClosed"])

    def test_final_close_cannot_replace_broken_pipe(self):
        first = BrokenPipeError(32, "pipe failed")
        child = Mock(returncode=31)
        child.poll.return_value = 31
        child.stdin.flush.side_effect = first
        child.stdin.close.side_effect = OSError(22, "close failed")
        child.stdout = io.BytesIO(b"CANNOT LINK EXECUTABLE serve\nmore\n")
        with patch.object(http.subprocess, "Popen", return_value=child):
            with self.assertRaises(http.MobileWebError) as failure, self.site():
                self.fail()
        self.assertIs(failure.exception.__cause__, first)
        report = self.record()
        self.assertEqual(report["failure"], "BrokenPipeError")
        self.assertEqual(report["inputFailure"], dict(type="BrokenPipeError", errno=32))
        self.assertEqual(report["pipeCloseErrors"], [dict(stream="stdin", type="OSError", errno=22)])
        self.assertEqual(report["exitCode"], 31)
        self.assertEqual(report["launchError"], "CANNOT LINK EXECUTABLE serve")
        self.assertTrue(report["cleaned"])

    def test_no_raw_binary_or_unrecognized_stdout_in_report(self):
        for line in (b"unrelated information\n", b"unrecognized: permission denied\n",
                     b"sh: unrelated output\n", b"sh: permission denied \x00\n", b"ECHO game data\n"):
            report = {}
            with self.assertRaises(http.MobileWebError):
                http._transfer(io.BytesIO(), io.BytesIO(line), [("index.html", b"")], 0, report)
            self.assertEqual(report, {})

    def test_wire_framing(self):
        for reply in (b"", b"ECHO 00\n", b"ECHO 1\n", b"ECHO 0\nREADY 1\n", b"ECHO 0\nREADY 65536\n"):
            with self.assertRaises(http.MobileWebError):
                http._transfer(io.BytesIO(), io.BytesIO(reply), [("index.html", b"")], 0)
        site = http.DeviceSite(dict(sent=[0] * 16384, echo=[{"path": "index.html"}]))
        with self.assertRaises(http.MobileWebError):
            http._collect(io.BytesIO(b"SENT 0\n"), site, 1, None)
        self.assertEqual(site.responses, [])


if __name__ == "__main__":
    unittest.main()
