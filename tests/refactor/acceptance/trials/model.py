"""One local b9000 process. Callers own warm-up, trial transcripts and scheduling."""
from __future__ import annotations

import base64
import ctypes
import hashlib
import http.client
import json
import math
import os
from pathlib import Path
import secrets
import socket
import struct
import subprocess
import threading
import time


_HOST = "127.0.0.1"
_CHAT = "/v1/chat/completions"
_PINNED = {
    "model": ("Qwen3VL-4B-Instruct-Q4_K_M.gguf",
              "66358cb18bb6b3b1b6675aa412c7a88ef01d228f481184d13668e5201c730a0a"),
    "projector": ("mmproj-Qwen3VL-4B-Instruct-Q8_0.gguf",
                  "30ba2c7dd3127a4561b6cba9d13d0f711c91bdb38742e2f56d73c8cb596bd06d"),
    "server": ("vk/build01/bin/llama-server.exe",
               "5e6dae3be6248d1411466db3dfc07ec988660f8b76303e56ab492bb7eb23e4fe"),
}
_RESPONSE_LIMIT = 1024 * 1024


class ModelError(Exception):
    """Safe to serialize by code. Only verified usage on a rejected reply is attached."""

    def __init__(self, code: str):
        self.code = code
        self.metrics = None
        self.raw = None
        super().__init__(code)


def _require(ok, code="invalid"):
    if not ok:
        raise ModelError(code)


def _digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def _command(home, preset):
    for field, (name, pin) in _PINNED.items():
        _require(preset[field] == name and preset[field + "_sha256"] == pin)
        path = home / name
        _require(path.resolve(strict=True) == path and path.is_file() and _digest(path) == pin)
    _require(not any((home / preset["server"]).parent.glob("*.dll")))
    for name in ("port", "context", "max_tokens", "steps", "image_bytes", "top_k", "timeout_s"):
        _require(type(preset[name]) is int and preset[name] > 0)
    _require(1024 <= preset["port"] <= 65535 and preset["max_tokens"] <= preset["context"])
    for name in ("temperature", "top_p"):
        value = preset[name]
        _require(type(value) in (float, int) and math.isfinite(value) and value >= 0)
    _require(0 < preset["top_p"] <= 1)
    return [
        str(home / preset["server"]), "-m", str(home / preset["model"]),
        "--mmproj", str(home / preset["projector"]), "--host", _HOST,
        "--port", str(preset["port"]), "--offline", "-ngl", "99",
        "--threads-http", "2", "--threads-batch", "6", "--no-webui-mcp-proxy",
        "--perf", "-t", "6", "--image-min-tokens", "256", "--image-max-tokens", "1024",
        "--parallel", "1", "-c", str(preset["context"]), "--no-webui", "--no-slots",
        "--no-context-shift", "--no-cache-prompt", "--cache-ram", "0", "--no-warmup",
    ]


def _tcp_rows():
    # Windows IP Helper, AF_INET, TCP_TABLE_OWNER_PID_CONNECTIONS. Read only in memory.
    get_table = ctypes.WinDLL("iphlpapi.dll").GetExtendedTcpTable
    size = ctypes.c_uint32()
    for _ in range(4):  # A concurrent socket can change the required buffer length.
        buf = ctypes.create_string_buffer(size.value) if size.value else None
        status = get_table(buf, ctypes.byref(size), False, socket.AF_INET, 4, 0)
        if status == 0 and buf is not None:
            return buf.raw
        _require(status == 122 and 4 <= size.value <= 64 << 20, "server")
    raise ModelError("server")


def _check_peer(sock, port, pid):
    """Confirm the server side of this already connected socket before sending any bytes."""
    client_ip, client_port = sock.getsockname()
    _require(client_ip == _HOST and sock.getpeername() == (_HOST, port), "server")
    rows = _tcp_rows()
    # MIB_TCPROW_OWNER_PID has six DWORDs. Addresses and ports use network order.
    row = struct.Struct("<I4sH2x4sH2xI")
    _require(len(rows) >= 4, "server")
    count, = struct.unpack_from("<I", rows)
    _require(4 + count * row.size <= len(rows), "server")
    addr = socket.inet_aton(_HOST)
    match = (5, addr, socket.htons(port), addr, socket.htons(client_port))
    owners = [r[-1] for r in row.iter_unpack(memoryview(rows)[4:4 + count * row.size])
              if r[:-1] == match]
    _require(owners == [pid], "server")


def _unique(pairs):
    result = {}
    for name, value in pairs:
        _require(name not in result)
        result[name] = value
    return result


def _encode(obj):
    return json.dumps(obj, allow_nan=False, ensure_ascii=False, separators=(",", ":")).encode()


def _json_sha256(value):
    canonical = json.dumps(value, sort_keys=True, ensure_ascii=False, allow_nan=False,
                           separators=(",", ":")).encode("utf8")
    return hashlib.sha256(canonical).hexdigest()


def _check_image(part, limit):
    _require(set(part) == {"type", "image_url"} and type(part["image_url"]) is dict
             and set(part["image_url"]) == {"url"})
    url = part["image_url"]["url"]
    prefix = "data:image/png;base64,"
    _require(type(url) is str and url.startswith(prefix))
    payload = url[len(prefix):]
    _require(len(payload) <= 4 * ((limit + 2) // 3))
    data = base64.b64decode(payload, validate=True)
    _require(len(data) <= limit and data.startswith(b"\x89PNG\r\n\x1a\n\0\0\0\rIHDR"))


def _request(preset, messages, schema, seed):
    _require(type(seed) is int and 0 <= seed <= 0x7fffffff)
    _require(type(schema) is dict and set(schema) == {"anyOf"} and
             type(schema["anyOf"]) is list and schema["anyOf"] and
             all(type(item) is dict for item in schema["anyOf"]))
    # Trial schemas are self-contained. No reference resolution or external resources.
    _require(b'"$ref":' not in _encode(schema))
    _require(type(messages) is list and 0 < len(messages) <= 2 * preset["steps"])
    for msg in messages:
        _require(type(msg) is dict and set(msg) == {"role", "content"})
        role, content = msg["role"], msg["content"]
        _require(role in ("system", "user", "assistant"))
        if type(content) is str:
            _require(bool(content))
            continue
        _require(role == "user" and type(content) is list and len(content) == 2)
        _require(all(type(part) is dict for part in content))
        _require(sorted(p["type"] for p in content) == ["image_url", "text"])
        for part in content:
            if part["type"] == "image_url":
                _check_image(part, preset["image_bytes"])
            else:
                _require(set(part) == {"type", "text"} and type(part["text"]) is str and part["text"])
    body = {k: preset[k] for k in ("model", "max_tokens", "temperature", "top_p", "top_k")}
    body.update(messages=messages, seed=seed, cache_prompt=False,
                response_format={"type": "json_object", "schema": schema})
    return _encode(body)


def _interrupt(sock):
    # A per-read socket timeout alone would allow an arbitrarily slow response.
    try:
        sock.shutdown(socket.SHUT_RDWR)
    except OSError:
        pass


def _require_live(proc):
    _require(proc is not None and proc.poll() is None, "server")


def _decode(payload, key):
    _require(len(payload) <= _RESPONSE_LIMIT and key.encode() not in payload)
    raw = json.loads(payload.decode(), object_pairs_hook=_unique)
    _require(type(raw) is dict and key.encode() not in _encode(raw))
    return raw


class Server:
    def __init__(self, home: Path, out: Path, preset: dict, *, presentation_timing: bool = False):
        _require(type(presentation_timing) is bool)
        self._presentation_timing = presentation_timing
        self._home, self._out = Path(home).absolute(), Path(out).absolute()
        self._preset = dict(preset)
        self._proc = self._reader = self._key = None
        self._logs = self._requests = None
        self._ready = False
        self._listening = threading.Event()
        self._auth = threading.Event()
        self._calls = 0

    def _now_ns(self):
        # Windows presentation markers use QPC. Keep all deadlines on the same clock.
        return time.perf_counter_ns() if self._presentation_timing else time.monotonic_ns()

    def _reply(self, raw, started):
        preset = self._preset
        choice, = raw["choices"]
        text, reason = choice["message"]["content"], choice["finish_reason"]
        _require(type(text) is str and reason in ("stop", "length"))
        usage, timings = raw["usage"], raw["timings"]
        prompt, completion, cache = usage["prompt_tokens"], usage["completion_tokens"], timings["cache_n"]
        cached = usage["prompt_tokens_details"]["cached_tokens"]
        total, processed, predicted = usage["total_tokens"], timings["prompt_n"], timings["predicted_n"]
        _require(all(type(n) is int and n >= 0 for n in
                     (prompt, completion, cache, cached, total, processed, predicted)))
        _require(prompt > 0 and 0 < completion <= preset["max_tokens"])
        _require(total == prompt + completion and predicted == completion)
        _require(cache == cached and prompt == processed + cache, "cache" if cache or cached else "invalid")
        metrics = dict(prompt=prompt, completion=completion, cache=cache,
                       elapsed_ns=self._now_ns() - started)
        if cache or total > preset["context"]:
            error = ModelError("cache" if cache else "context")
            error.metrics, error.raw = metrics, raw
            raise error
        return dict(text=text, reason=reason, raw=raw, **metrics)

    def _remaining(self, deadline):
        seconds = (deadline - self._now_ns()) / 1e9
        _require(seconds > 0, "timeout")
        return seconds

    def _drain(self):
        # The upstream banner includes a key suffix. Never copy any output lines.
        marker = f"server is listening on http://{_HOST}:{self._preset['port']}".encode()
        suffix = b"api_keys: ****" + self._key[-4:].encode()
        for line in self._proc.stdout:
            if suffix in line:
                self._auth.set()
            if marker in line:
                self._listening.set()

    def _exchange(self, path, body, deadline, *, protect=False, expected=200):
        port = self._preset["port"]
        _require_live(self._proc)
        conn = http.client.HTTPConnection(_HOST, port, timeout=self._remaining(deadline))
        timer = None
        try:
            conn.connect()
            conn.auto_open = False
            _check_peer(conn.sock, port, self._proc.pid)
            _require_live(self._proc)
            timer = threading.Timer(self._remaining(deadline), _interrupt, args=(conn.sock,))
            timer.daemon = True
            timer.start()
            headers = {"Content-Type": "application/json", "Connection": "close"}
            if protect:
                headers["Authorization"] = "Bearer " + self._key
            conn.request("GET" if body is None else "POST", path, body=body, headers=headers)
            with conn.getresponse() as response:
                status = response.status
                _require(not 300 <= status < 400, "server")
                payload = response.read(_RESPONSE_LIMIT + 1)
        finally:
            if timer is not None:
                timer.cancel()
            conn.close()
        if not protect:
            self._remaining(deadline)
        _require_live(self._proc)
        if status != expected:
            if status in (400, 413, 422, 500):
                try:
                    error = _decode(payload, self._key).get("error")
                except (ValueError, ModelError, RecursionError):
                    error = None
                if type(error) is dict and error.get("type") == "exceed_context_size_error":
                    raise ModelError("context")
            raise ModelError("server")
        if expected == 401:
            return None
        return _decode(payload, self._key)

    def _start(self):
        cmd = _command(self._home, self._preset)
        (self._out / "command.json").write_bytes(_encode(cmd))
        port = self._preset["port"]
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as check:
            check.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
            check.bind((_HOST, port))
        win = os.environ["SystemRoot"]
        self._key = secrets.token_hex(32)
        env = {k: os.environ[k] for k in ("SystemRoot", "WINDIR", "ProgramData", "ProgramFiles",
                                         "SystemDrive") if k in os.environ}
        env.update(PATH=win + "\\System32;" + win, TEMP=str(self._out), TMP=str(self._out),
                   LLAMA_API_KEY=self._key, LLAMA_CACHE=str(self._out / "cache"), LLAMA_OFFLINE="1")
        self._proc = subprocess.Popen(
            cmd, cwd=self._home, env=env, creationflags=subprocess.CREATE_NO_WINDOW,
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        )
        self._reader = threading.Thread(target=self._drain, daemon=True)
        self._reader.start()
        deadline = self._now_ns() + 65_000_000_000
        while not self._listening.wait(min(0.1, self._remaining(deadline))):
            _require_live(self._proc)
            _require(self._reader.is_alive(), "server")
        _require(self._auth.is_set(), "server")
        health = self._exchange("/health", None, deadline)
        _require(health.get("status") == "ok", "server")
        self._exchange(_CHAT, b"{}", deadline, expected=401)
        self._logs.write("ready pid_verified auth_required warmup_disabled\n")
        self._logs.flush()
        self._ready = True

    def __enter__(self):
        self._started = self._now_ns()
        try:
            _require(self._home.resolve(strict=True) == self._home)
            _require(self._out.resolve() == self._out and not self._out.is_relative_to(self._home))
            self._out.mkdir(mode=0o700)
            self._logs = (self._out / "logs.txt").open("x", encoding="ascii")
            self._requests = (self._out / "requests.jsonl").open("xb")
            self._start()
            self._startup_ns = self._now_ns() - self._started
            return self
        except BaseException as exc:
            code = _code(exc)
            self._close(code)
            if not isinstance(exc, Exception):
                raise
            raise ModelError(code) from None

    def _close(self, code):
        self._ready = False
        proc = self._proc
        try:
            if proc is not None:
                if proc.poll() is None:
                    proc.terminate()
                try:
                    proc.wait(timeout=12)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait(timeout=12)
                if self._reader is not None and self._reader.ident is not None:
                    self._reader.join(timeout=5)
                proc.stdout.close()
            if self._logs is not None:
                record = dict(code=code, calls=self._calls,
                              startup_ns=getattr(self, "_startup_ns", self._now_ns() - self._started),
                              pid=proc.pid if proc else None, exit_code=proc.returncode if proc else None)
                with (self._out / "lifecycle.json").open("xb") as file:
                    file.write(_encode(record))
        except (OSError, subprocess.SubprocessError):
            raise ModelError("server") from None
        finally:
            self._key = None
            if self._requests is not None:
                self._requests.close()
            if self._logs is not None:
                self._logs.close()

    def __exit__(self, kind, exc, tb):
        self._close("closed" if exc is None else _code(exc))

    def complete(self, messages: list, schema: dict, seed: int, timeout: float) -> dict:
        _require(self._ready, "server")
        started = self._now_ns()
        self._calls += 1
        result = error = deadline = body = raw = None
        try:
            _require(type(timeout) in (int, float) and math.isfinite(timeout))
            deadline = started + int(min(timeout, self._preset["timeout_s"]) * 1e9)
            self._remaining(deadline)
            body = _request(self._preset, messages, schema, seed)
            raw = self._exchange(_CHAT, body, deadline, protect=True)
            result = self._reply(raw, started)
        except ModelError as exc:
            error = exc
        except Exception as exc:
            error = ModelError(_code(exc))
        # A late response cannot drive an action. Keep any complete, verified usage.
        if deadline is not None and self._now_ns() >= deadline and not (error and error.metrics):
            error = ModelError("timeout")
            if result:
                error.raw = result["raw"]
                error.metrics = {k: result[k] for k in ("elapsed_ns", "prompt", "completion", "cache")}
        # Hash the actual exchange values, including the full decoded response on rejection.
        record = {"request": self._calls, "code": error.code if error else "ok",
                  "request_sha256": _json_sha256(json.loads(body)) if body is not None else None,
                  "response_sha256": _json_sha256(raw) if raw is not None else None}
        measured = error.metrics if error else result
        if measured:
            record.update({k: measured[k] for k in ("elapsed_ns", "prompt", "completion", "cache")})
        else:
            record.update(elapsed_ns=self._now_ns() - started, prompt=None, completion=None, cache=None)
        try:
            self._requests.write(_encode(record) + b"\n")
            self._requests.flush()
        except OSError:
            raise ModelError("server") from None
        if error:
            raise error
        return result


def _code(error):
    if isinstance(error, ModelError):
        return error.code
    if isinstance(error, TimeoutError):
        return "timeout"
    if isinstance(error, (ValueError, TypeError, KeyError, OverflowError, RecursionError)):
        return "invalid"
    return "server"
