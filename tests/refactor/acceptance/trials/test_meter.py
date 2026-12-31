"""Bind the preheat, real request shape, usage counters and ordering on public data."""
from copy import deepcopy
from hashlib import sha256
import json
from pathlib import Path
import tempfile
import unittest

import meter
import model
import preflight
import schedule


def _write(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False), encoding="utf-8")


def _pin(value):
    return sha256(json.dumps(value, sort_keys=True, separators=(",", ":"), ensure_ascii=False).encode()).hexdigest()


class Meter(unittest.TestCase):
    def setUp(self):
        self.preset = json.loads(preflight.PRESET.read_bytes())
        self.query, _ = preflight.warmup_input()
        self.text = '{"left":"blue","right":"orange"}'
        self.reply = dict(raw=dict(
            usage=dict(prompt_tokens=11, completion_tokens=3, total_tokens=14,
                       prompt_tokens_details=dict(cached_tokens=0)),
            timings=dict(prompt_n=11, predicted_n=3, cache_n=0),
            choices=[dict(message=dict(content=self.text), finish_reason="stop")]),
            text=self.text, reason="stop", elapsed_ns=17, prompt=11, completion=3, cache=0)
        self.entry = self.make_entry(1, self.query)
        self.step = dict(model_ns=17, prompt=11, completion=3, cache=0)

    def make_entry(self, index, req):
        body = model._request(self.preset, req["messages"], req["schema"], req["seed"])
        return dict(request=index, code="ok", request_sha256=_pin(json.loads(body)),
                    response_sha256=_pin(self.reply["raw"]), elapsed_ns=17, prompt=11, completion=3, cache=0)

    def test_match_and_spliced_counterexamples(self):
        entry = self.entry
        meter._match(1, entry, self.query, self.reply, self.preset, self.step)
        for field, wrong in (("request", True), ("request", 2), ("request_sha256", None),
                             ("response_sha256", "0"*64), ("code", "timeout"), ("cache", False),
                             ("completion", 4), ("elapsed_ns", 16)):
            with self.subTest(field=field), self.assertRaises(ValueError):
                meter._match(1, entry | {field: wrong}, self.query, self.reply, self.preset, self.step)
        with self.assertRaises(ValueError):
            meter._match(1, entry, self.query | {"seed": 1}, self.reply, self.preset)
        with self.assertRaises(ValueError):
            meter._match(1, entry, self.query, self.reply, self.preset, self.step | {"cache": False})
        raw = deepcopy(self.reply["raw"])
        raw["timings"]["prompt_n"] -= 1
        with self.assertRaises(ValueError):
            meter._match(1, entry | dict(response_sha256=_pin(raw)), self.query,
                         self.reply | dict(raw=raw), self.preset)

    def test_no_usage_does_not_mean_zero_tokens(self):
        missing = self.entry | dict(code="timeout", response_sha256=None, prompt=None,
                                    completion=None, cache=None)
        elapsed = dict(prompt=None, completion=None, cache=None, model_ns=25)
        meter._match(1, missing, self.query, dict(error="timeout"), self.preset, elapsed)
        totals = meter._total([missing, self.entry])
        self.assertIsNone(totals["totals"])
        self.assertEqual(totals["known"]["prompt"], 11)
        self.assertEqual((totals["calls"], totals["failed_calls"], totals["unknown_calls"]), (2, 1, 1))
        with self.assertRaises(ValueError):
            meter._match(1, missing, self.query, dict(error="timeout"), self.preset, elapsed | {"model_ns": 2})

    def test_bad_server_usage_is_not_a_verified_response(self):
        entry = self.entry | dict(code="invalid", prompt=None, completion=None, cache=None)
        step = dict(prompt=None, completion=None, cache=None, model_ns=28)
        meter._match(1, entry, self.query, dict(error="invalid"), self.preset, step)
        bill = meter._total([entry, self.entry])
        self.assertEqual((bill["failed_calls"], bill["unverified_responses"]), (1, 1))
        self.assertIsNone(bill["totals"])
        for bad in (None, "?", "A"*64):
            with self.assertRaises(ValueError):
                meter._match(1, entry | {"response_sha256": bad or ""}, self.query,
                             dict(error="invalid"), self.preset, step)

    def test_late_but_metered_response(self):
        late = self.entry | dict(code="timeout")
        answer = dict(error="timeout", metrics={k: self.reply[k] for k in meter._METRICS},
                      raw=self.reply["raw"])
        meter._match(1, late, self.query, answer, self.preset, self.step)
        self.assertEqual(meter._total([late])["totals"]["completion"], 3)

    def test_full_order_and_omissions(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        server, warmup, study = [root / k for k in ("server", "warmup", "study")]
        server.mkdir()
        study.mkdir()
        fake = type("Responder", (), {"complete": lambda obj, *args: self.reply})()
        preflight.warmup(fake, self.preset, warmup)
        rows = schedule.make_schedule([f"{i:032x}" for i in range(12)], self.preset["seed"])
        _write(study / "schedule.json", rows)
        _write(study / "preset.json", self.preset)
        p = self.preset
        command = [r"C:\Trial\vk\build01\bin\llama-server.exe", "-m", "C:\\Trial\\" + p["model"],
                   "--mmproj", "C:\\Trial\\" + p["projector"], "--host", "127.0.0.1", "--port", str(p["port"]),
                   "--offline", "-ngl", "99", "--threads-http", "2", "--threads-batch", "6",
                   "--no-webui-mcp-proxy", "--perf", "-t", "6", "--image-min-tokens", "256",
                   "--image-max-tokens", "1024", "--parallel", "1", "-c", str(p["context"]),
                   "--no-webui", "--no-slots", "--no-context-shift", "--no-cache-prompt",
                   "--cache-ram", "0", "--no-warmup"]
        _write(server / "command.json", command)
        (server / "logs.txt").write_bytes(b"ready pid_verified auth_required warmup_disabled\n")
        ledger = [self.entry, self.entry | {"request": 2}]
        for row in rows:
            home = study / row["run_id"]
            home.mkdir()
            if row["pair"] == 2:
                _write(home / "record.json", dict(row=row, result=None, error="prepare"))
                continue
            result = dict(steps=[self.step | dict(step=1, seed=row["seed"])])
            _write(home / "record.json", dict(row=row, result=result))
            step_dir = home / "loop" / "01"
            step_dir.mkdir(parents=True)
            req = self.query | dict(seed=row["seed"])
            _write(step_dir / "request.json", req)
            _write(step_dir / "response.json", self.reply)
            ledger.append(self.make_entry(len(ledger)+1, req))
        lifecycle = dict(code="closed", pid=101, calls=len(ledger), startup_ns=87, exit_code=1)
        _write(server / "lifecycle.json", lifecycle)

        def save(entries):
            (server / "requests.jsonl").write_bytes(b"".join(
                json.dumps(item).encode("ascii") + b"\n" for item in entries))

        save(ledger)
        result = meter.reconcile(server, warmup, study)
        self.assertEqual(result["trials"]["calls"], 118)
        self.assertEqual(result["warmup"]["calls"], 2)
        self.assertEqual(result["arms"]["base"]["totals"]["prompt"], 59*11)
        self.assertNotIn(rows[0]["run_id"], str(result))
        for records in (ledger[:-1], ledger+[ledger[-1]], ledger[::-1]):
            save(records)
            with self.assertRaisesRegex(ValueError, "^server ledger and trial archive do not agree$"):
                meter.reconcile(server, warmup, study)
        # Reorder two different requests but also renumber their log entries.
        swapped = deepcopy(ledger)
        swapped[2]["request_sha256"], swapped[-1]["request_sha256"] = (
            swapped[-1]["request_sha256"], swapped[2]["request_sha256"])
        save(swapped)
        with self.assertRaises(ValueError):
            meter.reconcile(server, warmup, study)
        save(ledger)
        _write(server / "command.json", command[:-1])
        with self.assertRaises(ValueError):
            meter.reconcile(server, warmup, study)

    def test_duplicate_fields_and_nonfinite_rejected(self):
        for raw in (b'{"cache":1,"cache":0}', b'{"elapsed":NaN}', b'{"n":1e999}'):
            with self.assertRaises(ValueError):
                meter._decode(raw)


if __name__ == "__main__":
    unittest.main()
