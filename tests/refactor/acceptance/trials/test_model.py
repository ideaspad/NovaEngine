"""Synthetic unit tests. Neither the real executable, a TCP port nor trial data is used."""
import base64
import hashlib
import io
from itertools import count
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

import model


PRESET = json.loads(Path(__file__).with_name("preset.json").read_bytes())
PORT = PRESET["port"]
PID = 213
REQUEST_STEP_NS = 1_000_000
PROMPT = [{"role": "user", "content": "synthetic color"}]
SCHEMA = {"anyOf": [{"type": "object", "properties": {"color": {"type": "string"}}}]}


def request_clock():
    # Charge 1 ms per simulated request checkpoint within complete()'s 2 s budget.
    # Replace only model's binding so host timers keep their own clock.
    ticks = count(0, REQUEST_STEP_NS)
    return patch.object(model, "time", SimpleNamespace(monotonic_ns=ticks.__next__))


def canonical_hash(value):
    encoded = json.dumps(value, sort_keys=True, ensure_ascii=False, allow_nan=False, separators=(",", ":"))
    return hashlib.sha256(encoded.encode("utf8")).hexdigest()


def response(*, reason="stop", cache=0):
    return {
        "choices": [{"message": {"role": "assistant", "content": '{"color":"blue"}'},
                     "finish_reason": reason}],
        "usage": {"prompt_tokens": 279, "completion_tokens": 8, "total_tokens": 287,
                  "prompt_tokens_details": {"cached_tokens": cache}},
        "timings": {"cache_n": cache, "prompt_n": 279 - cache, "predicted_n": 8},
    }


def table(pid=PID, client_port=56789, state=5):
    addr = socket.inet_aton("127.0.0.1")
    return struct.pack("<II4sI4sII", 1, state, addr, socket.htons(PORT),
                       addr, socket.htons(client_port), pid)


class Engine(unittest.TestCase):
    def setUp(self):
        # Always install both transport doubles before constructing a Server.
        self.spawn = self.enterContext(patch.object(model.subprocess, "Popen", side_effect=self._spawn))
        self.http = self.enterContext(patch.object(model.http.client, "HTTPConnection",
                                                   side_effect=self._connection))
        self.bind = self.enterContext(patch.object(model.socket, "socket"))
        self.tcp = self.enterContext(patch.object(model, "_tcp_rows", return_value=table()))
        self.enterContext(patch.object(model.socket, "SO_EXCLUSIVEADDRUSE", -5, create=True))
        self.enterContext(patch.object(model.subprocess, "CREATE_NO_WINDOW", 0, create=True))
        self.enterContext(patch.dict(os.environ, SystemRoot="C:\\Windows", HTTP_PROXY="unused"))
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        self.home, self.out = self.root / "home", self.root / "private"
        pins = {}
        for key in ("server", "model", "projector"):
            path = self.home / PRESET[key]
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"unit test stub")
            pins[path] = PRESET[key + "_sha256"]
        self.digest = self.enterContext(patch.object(model, "_digest", side_effect=pins.__getitem__))
        self.proc = Mock(pid=PID, returncode=None)
        self.proc.poll.side_effect = lambda: self.proc.returncode
        self.proc.terminate.side_effect = lambda: setattr(self.proc, "returncode", 1)
        self.replies = [(200, {"status": "ok"}), (401, {})]
        self.calls = []
        self.instance = model.Server(self.home, self.out, PRESET)

    def _spawn(self, args, **kwargs):
        key = kwargs["env"]["LLAMA_API_KEY"]
        self.proc.stdout = io.BytesIO((
            f"init: api_keys: ****{key[-4:]}\n"
            f"Authorization: Bearer {key}\n"
            f"main: server is listening on http://127.0.0.1:{PORT}\n"
            "ignored log content\n"
        ).encode())
        return self.proc

    def _connection(self, host, port, timeout):
        self.assertEqual((host, port), ("127.0.0.1", PORT))
        self.assertGreater(timeout, 0)
        conn = Mock()
        conn.sock.getsockname.return_value = (host, 56789)
        conn.sock.getpeername.return_value = (host, port)

        def send(method, path, body, headers):
            self.assertFalse(conn.auto_open)
            self.calls.append((method, path, body, headers))

        def receive():
            step = self.replies.pop(0)
            if isinstance(step, Exception):
                raise step
            status, payload = step
            reply = Mock(status=status)
            reply.read.return_value = payload if type(payload) is bytes else model._encode(payload)
            context = Mock()
            context.__enter__ = Mock(return_value=reply)
            context.__exit__ = Mock(return_value=False)
            return context

        conn.request.side_effect = send
        conn.getresponse.side_effect = receive
        return conn

    def check_error(self, code, fn, *args):
        with self.assertRaises(model.ModelError) as caught:
            fn(*args)
        self.assertEqual(caught.exception.code, code)
        self.assertEqual(str(caught.exception), code)
        return caught.exception

    def complete(self):
        return self.instance.complete(PROMPT, SCHEMA, 125, 2.0)

    def test_presentation_timing_requires_a_boolean_keyword(self):
        with self.assertRaises(TypeError):
            model.Server(self.home, self.out, PRESET, True)
        for value in (None, 0, 1, "true", lambda: 0):
            with self.subTest(value=value), self.assertRaises(model.ModelError) as caught:
                model.Server(self.home, self.out, PRESET, presentation_timing=value)
            self.assertEqual(caught.exception.code, "invalid")
        self.spawn.assert_not_called()

    def _check_server_clock(self, server, presentation):
        # Deliberately separate the origins and resolutions, even on hosts where they coincide.
        coarse, fine = 15_625_000, 123_400
        mono = Mock(side_effect=count(900_000_000_000, coarse))
        qpc = Mock(side_effect=count(1_000_000_000, fine))
        clock, unused, step = (qpc, mono, fine) if presentation else (mono, qpc, coarse)
        self.replies.extend([(200, response()), (200, response(cache=18)), ConnectionResetError()])
        with patch.object(model, "time", SimpleNamespace(monotonic_ns=mono, perf_counter_ns=qpc)), server:
            menu = clock()
            result = server.complete(PROMPT, SCHEMA, 125, 2.0)
            decision = clock()
            self.assertLess(result["elapsed_ns"], decision - menu)
            self.assertEqual(result["elapsed_ns"], 4 * step)
            self.assertEqual(self.http.call_args.kwargs["timeout"], (2_000_000_000 - 2 * step) / 1e9)
            cached = self.check_error("cache", server.complete, PROMPT, SCHEMA, 126, 2.0)
            self.assertEqual(cached.metrics["elapsed_ns"], 4 * step)
            failed = self.check_error("server", server.complete, PROMPT, SCHEMA, 127, 2.0)
            self.assertIsNone(failed.metrics)
        unused.assert_not_called()
        rows = [json.loads(line) for line in (self.out / "requests.jsonl").read_bytes().splitlines()]
        self.assertEqual([(r["code"], r["elapsed_ns"]) for r in rows],
                         [("ok", 4 * step), ("cache", 4 * step), ("server", 5 * step)])
        lifecycle = json.loads((self.out / "lifecycle.json").read_bytes())
        self.assertGreater(lifecycle["startup_ns"], 0)
        self.assertEqual(lifecycle["startup_ns"] % step, 0)

    def test_three_argument_server_retains_monotonic_timing(self):
        self._check_server_clock(self.instance, False)

    def test_presentation_server_uses_performance_counter_throughout(self):
        server = model.Server(self.home, self.out, PRESET, presentation_timing=True)
        self._check_server_clock(server, True)

    def test_late_presentation_reply_keeps_exact_cost_without_authorizing_an_action(self):
        server = model.Server(self.home, self.out, PRESET, presentation_timing=True)
        start = 20_000_000_000
        deadline = start + 10_000_000
        clocks = SimpleNamespace(monotonic_ns=Mock(return_value=0),
                                 perf_counter_ns=Mock(side_effect=[start, start + 1, deadline + 1, deadline + 2]))
        with server, patch.object(model, "time", clocks):
            with patch.object(server, "_exchange", return_value=response()) as exchange:
                error = self.check_error("timeout", server.complete, PROMPT, SCHEMA, 1, 0.01)
        clocks.monotonic_ns.assert_not_called()
        exchange.assert_called_once()
        self.assertEqual(exchange.call_args.args[2], deadline)
        self.assertEqual(error.raw, response())
        self.assertEqual(error.metrics, dict(prompt=279, completion=8, cache=0, elapsed_ns=10_000_001))
        record = json.loads((self.out / "requests.jsonl").read_bytes())
        self.assertEqual((record["code"], record["elapsed_ns"]), ("timeout", 10_000_001))
        self.assertEqual(record["response_sha256"], canonical_hash(error.raw))

    def test_static_process_contract_and_no_secret_or_input_in_output(self):
        original = dict(os.environ)
        with self.instance as server, request_clock():
            self.assertIs(server, self.instance)
            self.assertEqual([(x[0], x[1]) for x in self.calls],
                             [("GET", "/health"), ("POST", "/v1/chat/completions")])
            self.assertNotIn("Authorization", self.calls[1][-1])
            self.replies.append((200, response()))
            result = self.complete()
            self.assertEqual(set(result), {"text", "reason", "prompt", "completion", "cache", "elapsed_ns", "raw"})
            self.assertEqual((result["text"], result["reason"], result["prompt"], result["completion"],
                              result["cache"]), ('{"color":"blue"}', "stop", 279, 8, 0))
            self.assertIs(type(result["elapsed_ns"]), int)
            self.assertGreater(result["elapsed_ns"], 0)
            self.assertGreaterEqual(result["elapsed_ns"], REQUEST_STEP_NS)
            self.assertLess(result["elapsed_ns"], 2_000_000_000)
            self.assertEqual(result["raw"], response())
        self.assertEqual(original, dict(os.environ))
        self.assertIsNone(server._key)
        self.proc.terminate.assert_called_once()
        self.proc.wait.assert_called_once()
        self.check_error("server", self.complete)
        self.assertEqual(len(self.calls), 3)
        args = self.spawn.call_args.args[0]
        env = self.spawn.call_args.kwargs["env"]
        self.assertNotIn("HTTP_PROXY", env)
        self.assertTrue(env["LLAMA_OFFLINE"] == "1" and len(env["LLAMA_API_KEY"]) == 64)
        self.assertTrue(self.calls[-1][-1].get("Authorization") == "Bearer " + env["LLAMA_API_KEY"])
        self.assertEqual(args[0], str(self.home / PRESET["server"]))
        for option, value in (("--host", "127.0.0.1"), ("--port", str(PORT)), ("-c", "12288"),
                              ("-ngl", "99"), ("--parallel", "1"), ("--cache-ram", "0"),
                              ("--image-min-tokens", "256"), ("--image-max-tokens", "1024")):
            self.assertEqual(args[args.index(option) + 1], value)
        for option in ("--offline", "--no-slots", "--no-cache-prompt", "--no-context-shift",
                       "--no-webui", "--no-webui-mcp-proxy", "--no-warmup"):
            self.assertIn(option, args)
        request = json.loads(self.calls[-1][2])
        self.assertEqual(request, dict(model=PRESET["model"], messages=PROMPT, seed=125,
                                       response_format={"type": "json_object", "schema": SCHEMA},
                                       max_tokens=512, cache_prompt=False, temperature=.4, top_p=.95, top_k=20))
        self.assertEqual(args, json.loads((self.out / "command.json").read_bytes()))
        logs = b"\n".join(p.read_bytes() for p in self.out.iterdir() if p.is_file())
        for value in (env["LLAMA_API_KEY"].encode(), b"api_keys:", b"Bearer ", b"ignored log",
                      b"synthetic color", b"blue"):
            self.assertFalse(value in logs)
        self.assertEqual(self.tcp.call_count, 3)

    def test_image_and_truncated_reply_are_passed_through(self):
        png = base64.b64encode(b"\x89PNG\r\n\x1a\n\0\0\0\rIHDR" + bytes(17)).decode()
        image = {"type": "image_url", "image_url": {"url": "data:image/png;base64," + png}}
        msg = [{"role": "system", "content": "test"}, {"role": "user", "content": [
            {"type": "text", "text": "测试"}, image]}]
        self.replies.append((200, response(reason="length")))
        with self.instance as server:
            item = server.complete(msg, SCHEMA, 10, 2)
        self.assertEqual(item["reason"], "length")
        self.assertEqual(json.loads(self.calls[-1][2])["messages"], msg)

    def test_hashes_cover_full_json_without_transport_headers_or_formatting(self):
        reply = response()
        reply["choices"][0]["message"]["content"] = '{"color":"蓝"}'
        reply["other"] = {"z": 4, "a": ["图片", "\n"]}
        wire = json.dumps(reply, ensure_ascii=True, indent=2).encode() + b"\n"
        self.replies.extend([(200, wire), (200, dict(reversed(list(reply.items()))))])
        prompt = [{"role": "user", "content": "色块的颜色？"}]
        with self.instance as server:
            for seed in (10, 11):
                server.complete(prompt, SCHEMA, seed, 2.0)
        records = [json.loads(line) for line in (self.out / "requests.jsonl").read_bytes().splitlines()]
        self.assertEqual(len(records), 2)
        for record, call in zip(records, self.calls[2:], strict=True):
            self.assertEqual(set(record), {"request", "code", "prompt", "completion", "cache", "elapsed_ns",
                                           "request_sha256", "response_sha256"})
            self.assertEqual(record["request_sha256"], canonical_hash(json.loads(call[2])))
            self.assertEqual(record["response_sha256"], canonical_hash(reply))
            self.assertNotEqual(record["response_sha256"], hashlib.sha256(wire).hexdigest())
            self.assertNotEqual(record["response_sha256"], canonical_hash(dict(reply, other={})))
        self.assertNotEqual(records[0]["request_sha256"], records[1]["request_sha256"])

    def test_missing_digests_track_exchange_boundaries(self):
        incomplete_usage = response()
        del incomplete_usage["timings"]["predicted_n"]
        self.replies.extend([TimeoutError(), (200, b'{"usage":'), (200, incomplete_usage)])
        with self.instance as server:
            self.check_error("invalid", server.complete, PROMPT, {}, 1, 2.0)
            self.check_error("timeout", server.complete, PROMPT, SCHEMA, 1, 0)
            self.check_error("timeout", self.complete)
            self.check_error("invalid", self.complete)
            self.check_error("invalid", self.complete)
        rows = [json.loads(line) for line in (self.out / "requests.jsonl").read_bytes().splitlines()]
        self.assertEqual(len(self.calls), 5)
        sent = canonical_hash(json.loads(self.calls[2][2]))
        self.assertEqual([r["request_sha256"] for r in rows], [None, None, sent, sent, sent])
        self.assertEqual([r["response_sha256"] for r in rows],
                         [None, None, None, None, canonical_hash(incomplete_usage)])

    def test_preflight_denies_invalid_seeds_attachments_and_deadlines(self):
        with self.instance as server:
            for seed in (True, -1, 2**31, "4"):
                self.check_error("invalid", server.complete, PROMPT, SCHEMA, seed, 1)
            self.check_error("timeout", server.complete, PROMPT, SCHEMA, 1, 0)
            self.check_error("invalid", server.complete, PROMPT, SCHEMA, 1, float("nan"))
            for schema in ({}, {"anyOf": []}, {"anyOf": [1]}, {"anyOf": [{}], "extra": True},
                           {"anyOf": [{"$ref": "https://example.invalid/schema"}]}):
                self.check_error("invalid", server.complete, PROMPT, schema, 1, 1)
            for url in ("file:///out.png", "https://example.invalid/input", "data:image/png;base64,!",
                        "data:image/png;base64,AAAA", "data:image/png;base64," + "A" * 2_800_000):
                msg = [{"role": "user", "content": [{"type": "text", "text": "test"},
                        {"type": "image_url", "image_url": {"url": url}}]}]
                self.check_error("invalid", server.complete, msg, SCHEMA, 1, 1)
            for msg in ([], PROMPT * 33, [{"role": "user", "content": "test", "tools": []}]):
                self.check_error("invalid", server.complete, msg, SCHEMA, 1, 1)
        self.assertEqual(len(self.calls), 2)

    def test_cache_rejected_with_evidence_and_no_retry(self):
        rejected = response(cache=18)
        self.replies.append((200, rejected))
        with self.instance:
            error = self.check_error("cache", self.complete)
            self.assertEqual(error.raw, rejected)
            self.assertEqual(set(error.metrics), {"elapsed_ns", "prompt", "completion", "cache"})
            self.assertEqual(error.metrics["cache"], 18)
        self.assertEqual(len(self.calls), 3)
        record = json.loads((self.out / "requests.jsonl").read_bytes())
        self.assertEqual((record["code"], record["cache"]), ("cache", 18))
        self.assertEqual(record["request_sha256"], canonical_hash(json.loads(self.calls[-1][2])))
        self.assertEqual(record["response_sha256"], canonical_hash(error.raw))

    def test_late_complete_response_preserves_measured_cost_without_authorizing_an_action(self):
        with self.instance as server:
            with patch.object(server, "_exchange", return_value=response()) as exchange:
                with patch.object(model.time, "monotonic_ns",
                                  side_effect=[100, 100, 10_000_101, 10_000_102]):
                    error = self.check_error("timeout", server.complete, PROMPT, SCHEMA, 1, 0.01)
                exchange.assert_called_once()
            self.assertEqual(error.raw, response())
            self.assertEqual(error.metrics, dict(prompt=279, completion=8, cache=0, elapsed_ns=10_000_001))
        record = json.loads((self.out / "requests.jsonl").read_bytes())
        self.assertEqual((record["code"], record["prompt"]), ("timeout", 279))
        self.assertEqual(record["request_sha256"], canonical_hash(json.loads(exchange.call_args.args[1])))
        self.assertEqual(record["response_sha256"], canonical_hash(error.raw))

    def test_context_overflow_is_distinct_from_length(self):
        raw = response()
        raw["usage"].update(prompt_tokens=12284, total_tokens=12292)
        raw["timings"]["prompt_n"] = 12284
        self.replies.append((200, raw))
        with self.instance:
            error = self.check_error("context", self.complete)
        self.assertEqual(error.metrics["completion"], 8)
        self.assertEqual(error.raw, raw)

    def test_missing_duplicate_and_conflicting_counts(self):
        with self.instance:
            for group, key in [("usage", "completion_tokens"), ("usage", "prompt_tokens_details"),
                               ("timings", "prompt_n"), ("timings", "cache_n")]:
                raw = response()
                del raw[group][key]
                self.replies.append((200, raw))
                self.check_error("invalid", self.complete)
            for group, key, value, code in [
                ("usage", "prompt_tokens", True, "invalid"), ("timings", "cache_n", False, "invalid"),
                ("timings", "cache_n", 8, "cache"), ("usage", "completion_tokens", -1, "invalid"),
                ("timings", "predicted_n", 42, "invalid"), ("usage", "total_tokens", 17, "invalid"),
                ("timings", "prompt_n", 278, "invalid"),
            ]:
                raw = response()
                raw[group][key] = value
                self.replies.append((200, raw))
                self.check_error(code, self.complete)
            for body in (b'{"a":1,"a":2}', b"[]", b"{}", b'{"a":NaN}', b"abc", b"x" * (1024 * 1024 + 1),
                         response(reason="tool_calls"), self.instance._key.encode()):
                self.replies.append((200, body))
                self.check_error("invalid", self.complete)

    def test_no_redirect_retry_or_invented_metrics(self):
        with self.instance, request_clock():
            for code, item in [
                ("server", (302, {"Location": "https://example.invalid/"})),
                ("context", (400, {"error": {"type": "exceed_context_size_error"}})),
                ("server", (500, b"error")), ("timeout", TimeoutError()), ("server", ConnectionResetError()),
            ]:
                count = len(self.calls)
                self.replies.append(item)
                error = self.check_error(code, self.complete)
                self.assertIsNone(error.metrics)
                self.assertEqual(len(self.calls), count + 1)
        rows = [json.loads(line) for line in (self.out / "requests.jsonl").read_bytes().splitlines()]
        self.assertEqual(len(rows), 5)
        self.assertTrue(all(row["prompt"] is None and row["completion"] is None and
                            row["cache"] is None and row["elapsed_ns"] > 0 for row in rows))
        for row in rows:
            self.assertGreaterEqual(row["elapsed_ns"], REQUEST_STEP_NS)
            self.assertLess(row["elapsed_ns"], 2_000_000_000)

    def test_exact_connection_and_pid_required_before_writing(self):
        with self.instance:
            for rows in (table(pid=PID + 1), table(client_port=123), table(state=2),
                         b"", b"\2\0\0\0" + table()[4:] * 2, table()[:-1]):
                self.tcp.return_value = rows
                self.check_error("server", self.complete)
            self.proc.returncode = 3
            self.check_error("server", self.complete)
        self.assertEqual(len(self.calls), 2)
        self.proc.terminate.assert_not_called()

    def test_auth_must_reject_and_failed_start_cleans_up(self):
        self.replies[1] = (200, {"status": "ok"})
        self.check_error("server", self.instance.__enter__)
        self.assertEqual(len(self.calls), 2)
        self.proc.terminate.assert_called_once()
        self.assertEqual(json.loads((self.out / "lifecycle.json").read_bytes())["code"], "server")

    def test_missing_auth_marker_stops_without_any_request(self):
        self.spawn.side_effect = None
        self.spawn.return_value = self.proc
        self.proc.stdout = io.BytesIO(f"server is listening on http://127.0.0.1:{PORT}\n".encode())
        self.check_error("server", self.instance.__enter__)
        self.proc.terminate.assert_called_once()
        self.assertFalse(self.calls)

    def test_wrong_peer_or_occupied_port_sends_nothing(self):
        self.bind.return_value.__enter__.return_value.bind.side_effect = OSError()
        self.check_error("server", self.instance.__enter__)
        self.spawn.assert_not_called()
        self.bind.return_value.__enter__.return_value.bind.side_effect = None
        self.tcp.return_value = table(pid=PID + 1)
        other = model.Server(self.home, self.root / "wrong", PRESET)
        self.check_error("server", other.__enter__)
        self.assertFalse(self.calls)
        self.proc.terminate.assert_called_once()

    def test_reject_modified_filenames_pins_bytes_and_backend_dll(self):
        for i, name in enumerate(("server", "model", "projector")):
            for field, value in ((name, "../other"), (name + "_sha256", "0" * 64)):
                changed = dict(PRESET, **{field: value})
                other = model.Server(self.home, self.root / field, changed)
                self.check_error("invalid", other.__enter__)
            original = self.digest.side_effect
            self.digest.side_effect = lambda p: "0" * 64 if p == self.home / PRESET[name] else original(p)
            other = model.Server(self.home, self.root / str(i), PRESET)
            self.check_error("invalid", other.__enter__)
            self.digest.side_effect = original
        (self.home / PRESET["server"]).with_suffix(".dll").touch()
        self.check_error("invalid", self.instance.__enter__)
        self.spawn.assert_not_called()

    def test_log_directory_is_private_fresh_and_outside_home(self):
        self.out.mkdir()
        self.check_error("server", self.instance.__enter__)
        self.assertFalse(list(self.out.iterdir()))
        under_home = model.Server(self.home, self.home / "results", PRESET)
        self.check_error("invalid", under_home.__enter__)
        self.assertFalse((self.home / "results").exists())
        self.spawn.assert_not_called()

    def test_caller_exception_still_stops_only_the_owned_process(self):
        self.proc.wait.side_effect = [subprocess.TimeoutExpired("stub", 12), 1]
        with self.assertRaises(KeyboardInterrupt):
            with self.instance:
                raise KeyboardInterrupt()
        self.proc.terminate.assert_called_once()
        self.proc.kill.assert_called_once()
        self.assertEqual(self.proc.wait.call_count, 2)
        self.assertIsNone(self.instance._key)
        self.assertTrue(self.proc.stdout.closed)


if __name__ == "__main__":
    unittest.main()
