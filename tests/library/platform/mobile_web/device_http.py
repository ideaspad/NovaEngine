"""Serve a frozen LBSHIP-03 package on the reserved Android device, without reverse.

The caller validates the package against the matrix and reserves the physical
device. Only a pinned ARM64 program is pushed. The site itself is streamed to
memory and read back before Chrome is given the local listening port.
"""
from __future__ import annotations

import binascii
from contextlib import contextmanager
from dataclasses import dataclass, field
import hashlib
import json
import math
from pathlib import Path
import re
import secrets
import socket
import subprocess
import tempfile
import threading

from verify_mobile import MobileWebError, _check_plain


def _require(condition, message):
    if not condition:
        raise MobileWebError(message)


def _sha(data):
    return hashlib.sha256(data).hexdigest()


def _inventory(store, landing_path):
    _require(isinstance(store, dict) and "index.html" in store, "Missing frozen site index")
    for name, data in store.items():
        _require(type(name) is str and re.fullmatch(r"[A-Za-z0-9_.+/-]{1,480}", name)
                 and all(part not in ("", ".", "..") for part in name.split("/"))
                 and type(data) is bytes, "Invalid frozen HTTP entry")
    entries = sorted(store.items())
    if landing_path is not None:
        _require(isinstance(landing_path, str)
                 and re.fullmatch(r"/nova-landing-[a-f0-9]{32}\.html", landing_path)
                 and landing_path[1:] not in store, "Invalid or conflicting landing page")
        entries.append((landing_path[1:], b"<!doctype html><meta charset=utf-8><title>Nova</title>"))
    total = sum(len(data) for _, data in entries)
    _require(len(entries) <= 1024 and total <= 256 * 1024 * 1024, "Device HTTP capacity exceeded")
    return entries, total


@dataclass
class DeviceSite:
    summary: dict
    port: int = 0
    responses: list[dict] = field(default_factory=list)


def _startup_message(line, summary):
    # Never retain arbitrary stdout. Its next bytes may be the game itself.
    line = line.rstrip(b"\r\n")
    if (summary is not None and re.fullmatch(rb"[\t -~]{1,512}", line)
            and re.match(rb"(?:CANNOT LINK EXECUTABLE|(?:/system/bin/)?sh: |"
                         rb"(?:linker64|linker|adb(?:\.exe)?): )", line)
            and re.search(rb"cannot link|cannot locate|cannot execute|not found|no such file|"
                          rb"permission denied|inaccessible|exec format|failed to exec", line, re.I)):
        summary["launchError"] = line.decode("ascii")


def _line(stream, version, limit=512):
    line = stream.readline(limit + 2)
    if version == 2 and line.endswith(b"\r\n"):
        return line[:-2] + b"\n"
    return line


def _number(stream, verb, summary=None, *, version=1):
    line = _line(stream, version)
    match = re.fullmatch(verb + rb" (0|[1-9][0-9]{0,9})\n", line)
    if not match and verb == b"ECHO":
        _startup_message(line, summary)
    _require(match, "Invalid device HTTP " + verb.decode("ascii") + " record")
    return int(match[1])


_BLOCK = 192
_BATCH = 160 * _BLOCK


def _send_body(writer, data, version):
    if version == 1:
        writer.write(data)
        return
    # Some Windows adb clients translate binary bytes on the shell channel.
    # Coalesce complete ASCII lines, never a second file on the phone.
    for start in range(0, len(data), _BATCH):
        end = min(start + _BATCH, len(data))
        writer.write(b"".join(binascii.hexlify(data[i:i + _BLOCK]) + b"\n"
                              for i in range(start, end, _BLOCK)))


def _read_body(reader, name, data, version):
    if version == 1:
        received = reader.read(len(data))
        _require(received == data, f"Wrong HTTP echo for {name}")
        return _sha(received)
    digest = hashlib.sha256()
    for offset in range(0, len(data), _BLOCK):
        expected = data[offset:offset + _BLOCK]
        line = _line(reader, version, 2 * len(expected))
        _require(line == binascii.hexlify(expected) + b"\n",
                 f"Wrong HTTP echo for {name} at byte {offset}")
        digest.update(binascii.unhexlify(line[:-1]))
    return digest.hexdigest()


def _transfer(writer, reader, entries, total, summary=None, *, version=1):
    _require(type(version) is int and version in (1, 2), "Unsupported device HTTP protocol")
    try:
        writer.write(f"NOVAHTTP{version} {len(entries)}\n".encode("ascii"))
        for name, data in entries:
            writer.write(f"{name} {len(data)}\n".encode("ascii"))
            _send_body(writer, data, version)
        writer.flush()
    except OSError as exc:
        if summary is not None:
            summary["inputFailure"] = dict(type=type(exc).__name__, errno=exc.errno)
        raise
    _require(_number(reader, b"ECHO", summary, version=version) == total, "Wrong HTTP echo length")
    manifest = []
    for name, data in entries:
        digest = _read_body(reader, name, data, version)
        manifest.append(dict(path=name, bytes=len(data), sha256=digest))
    port = _number(reader, b"READY", version=version)
    _require(1024 <= port <= 65535, "Invalid device HTTP port")
    return manifest, port


def _collect(reader, site, app_count, stopping, *, version=1):
    manifest = site.summary["echo"]
    sent = site.summary["sent"]
    while True:
        line = _line(reader, version, 64)
        if line.startswith(b"DONE "):
            _require(stopping.is_set() and line == f"DONE {len(sent)}\n".encode("ascii")
                     and reader.read(1) == b"", "Premature or inconsistent HTTP shutdown")
            site.summary["done"] = len(sent)
            return
        match = re.fullmatch(rb"SENT (0|[1-9][0-9]{0,3})\n", line)
        _require(match and int(match[1]) < len(manifest) and len(sent) < 16384,
                 "Invalid HTTP response sequence")
        idx = int(match[1])
        sent.append(idx)
        if idx < app_count:
            site.responses.append(dict(manifest[idx], status=200))


@contextmanager
def _session(command, site, entries, total, app_count, timeout, folder, *, version=1):
    """One bounded bulk handshake and one bounded stop around the caller's live run."""
    ready = threading.Event()
    stopping = threading.Event()
    errors = []

    def transfer():
        try:
            manifest, port = _transfer(child.stdin, child.stdout, entries, total, site.summary,
                                       version=version)
            site.port = port
            site.summary.update(echo=manifest, port=port)
            ready.set()
            _collect(child.stdout, site, app_count, stopping, version=version)
        except Exception as exc:
            errors.append(exc)
        finally:
            ready.set()

    with tempfile.TemporaryFile(dir=folder) as stderr:
        child = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=stderr)
        thread = threading.Thread(target=transfer, name="nova-device-http", daemon=True)
        try:
            thread.start()
            _require(ready.wait(timeout), "Timed out verifying device HTTP contents")
            if errors:
                raise errors[0]
            try:
                yield
            finally:
                stopping.set()
                if not errors:
                    child.stdin.write(b"STOP\n")
                    child.stdin.close()
                thread.join(min(timeout, 20))
                _require(not thread.is_alive(), "Timed out closing device HTTP")
                if errors:
                    raise errors[0]
                _require(child.wait(timeout=min(timeout, 10)) == 0, "Device HTTP process failed")
                site.summary["serverClosed"] = True
        finally:
            # Only this adb shell client is ours. EOF also stops the guest on
            # an interrupted handshake. Never stop an adb server or other app.
            if errors and child.poll() is None:
                try:
                    child.wait(timeout=min(timeout, 2))
                except subprocess.TimeoutExpired:
                    pass
            if child.poll() is None:
                site.summary["interruptedClient"] = True
                child.kill()
                child.wait(timeout=10)
            if thread.is_alive():
                thread.join(10)
            site.summary["exitCode"] = child.returncode
            stderr.seek(0)
            diagnostic = stderr.read(1024)
            if diagnostic:
                site.summary["stderr"] = diagnostic.decode("utf8", errors="replace")
            if not thread.is_alive():
                if "inputFailure" in site.summary:
                    # The upload failed before we consumed any stdout.
                    try:
                        _startup_message(child.stdout.readline(512), site.summary)
                    except OSError:
                        pass
                for name, pipe in (("stdin", child.stdin), ("stdout", child.stdout)):
                    try:
                        pipe.close()
                    except OSError as exc:
                        # A second flush on a broken Windows pipe can return EINVAL.
                        # Keep the first error, including its original traceback.
                        site.summary.setdefault("pipeCloseErrors", []).append(
                            dict(stream=name, type=type(exc).__name__, errno=exc.errno))


class _Deployment:
    def __init__(self, adb, serial, port, timeout, summary):
        self.port = port
        self.serial = serial
        self.cmd = [str(adb), "-P", str(port), "-s", serial]
        self.timeout = min(timeout, 40)
        self.summary = summary
        self.folder = "/data/local/tmp/nova-http-" + secrets.token_hex(16)
        self.path = self.folder + "/serve"
        summary.update(directory=self.folder, serverClosed=False, cleaned=False, sent=[])

    def command(self, *args):
        # A departed shared server must not be restarted as part of cleanup.
        with socket.create_connection(("127.0.0.1", self.port), timeout=2):
            pass
        return self.cmd + list(args)

    def run(self, *args):
        proc = subprocess.run(self.command(*args), capture_output=True, stdin=subprocess.DEVNULL,
                              timeout=self.timeout, check=False)
        _require(proc.returncode == 0, f"Device HTTP adb {args[0]} failed ({proc.returncode})")
        return proc.stdout.decode("utf8", errors="strict").strip()

    def shell(self, cmd):
        # Remote command text contains only constants and locally generated
        # hex path components. No package paths are passed to the shell.
        return self.run("shell", "-T", cmd)

    def _directory(self):
        d = self.folder
        identity = self.shell(f"test -d {d} && test ! -L {d} && stat -c %d:%i {d}")
        _require(re.fullmatch(r"[0-9]+:[0-9]+", identity), "Missing HTTP directory identity")
        return identity

    def _binary(self):
        p = self.path
        lines = self.shell(f"test -f {p} && test ! -L {p} && stat -c %d:%i {p} && sha256sum {p}").splitlines()
        _require(len(lines) == 2 and re.fullmatch(r"[0-9]+:[0-9]+", lines[0])
                 and lines[1].split() == [self.summary["binaryPin"], p], "Unexpected device HTTP file")
        return lines[0]

    def deploy(self, binary):
        _require(self.run("get-serialno") == self.serial, "Changed Android target")
        props = self.shell("getprop ro.product.cpu.abi; getprop ro.kernel.qemu; getprop ro.boot.qemu")
        _require(props.splitlines()[0:1] == ["arm64-v8a"]
                 and all(item in ("", "0") for item in props.splitlines()[1:]),
                 "Device HTTP requires a physical ARM64 device")
        self.shell(f"mkdir -m 700 {self.folder}")
        self.summary["directoryId"] = self._directory()
        self.run("push", str(binary.resolve()), self.path)
        self.summary["fileId"] = self._binary()
        _require(self._directory() == self.summary["directoryId"], "Changed HTTP directory")
        self.shell(f"chmod 500 {self.path}")
        _require(self._binary() == self.summary["fileId"], "Changed HTTP executable")

    def cleanup(self):
        if "directoryId" not in self.summary:
            return
        _require(self._directory() == self.summary["directoryId"], "Refusing changed HTTP directory")
        if "fileId" in self.summary:
            _require(self._binary() == self.summary["fileId"], "Refusing changed HTTP file")
            self.shell(f"rm {self.path}")
        self.shell(f"rmdir {self.folder}")
        self.shell(f"test ! -e {self.folder} && test ! -L {self.folder}")
        self.summary["cleaned"] = True


@contextmanager
def device_site(device_http: Path, device_http_pin: str, store: dict[str, bytes], adb: Path,
                serial: str, adb_port: int | None, out: Path, *, landing_path: str | None = None,
                timeout: float = 120.0, version: int = 2):
    """Yield the port and subsequently the complete responses from this HTTP process."""
    port = 5037 if adb_port is None else adb_port
    _require(type(port) is int and 1 <= port <= 65535 and isinstance(serial, str)
             and re.fullmatch(r"[A-Za-z0-9_.:-]+", serial) and not serial.startswith("emulator-"),
             "Invalid device HTTP target")
    _require(type(timeout) in (int, float) and math.isfinite(timeout) and 0 < timeout <= 3600,
             "Invalid device HTTP timeout")
    _require(type(version) is int and version in (1, 2), "Unsupported device HTTP protocol")
    _check_plain(device_http)
    binary = device_http.read_bytes()
    _require(_sha(binary) == device_http_pin and len(binary) >= 64
             and binary[:7] == b"\x7fELF\x02\x01\x01" and binary[16:20] == b"\x03\x00\xb7\x00",
             "Expected a pinned Android ARM64 PIE HTTP executable")
    entries, total = _inventory(store, landing_path)
    summary = dict(schema="nova.platform.mobile_web.device_http.v1", deviceId=serial, adbPort=port,
                   binaryPin=device_http_pin, appCount=len(store), protocol=f"NOVAHTTP{version}")
    site = DeviceSite(summary)
    driver = _Deployment(adb, serial, port, timeout, summary)
    out.parent.mkdir(parents=True, exist_ok=True)
    with out.open("x", encoding="utf8", newline="\n") as audit:
        def record():
            audit.seek(0)
            json.dump(summary, audit, indent=2, sort_keys=True)
            audit.write("\n")
            audit.truncate()
            audit.flush()

        record()
        try:
            try:
                driver.deploy(device_http)
                record()
                command = driver.command("shell", "-T", driver.path)
                with _session(command, site, entries, total, len(store), timeout, out.parent,
                              version=version):
                    yield site
            finally:
                driver.cleanup()
        except BaseException as exc:
            summary["failure"] = type(exc).__name__
            if isinstance(exc, (OSError, subprocess.SubprocessError)):
                raise MobileWebError(f"Device HTTP transport failed ({type(exc).__name__})") from exc
            raise
        finally:
            record()
