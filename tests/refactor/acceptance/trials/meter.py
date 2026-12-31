"""Reconcile the local server ledger against an independently audited private study.

The caller keeps all three directories private. Only grouped costs, counts and
archive pins leave this module. No model, tools, game or provider are launched.
"""
from __future__ import annotations

from hashlib import sha256
import json
from pathlib import Path, PureWindowsPath
import re
import stat

import preflight
import schedule


_KEYS = ("prompt", "completion", "cache")
_METRICS = (*_KEYS, "elapsed_ns")
_CODES = {"ok", "invalid", "timeout", "server", "context", "cache"}


def _require(ok):
    if not ok:
        raise ValueError("meter mismatch")


def _pack(data):
    return json.dumps(data, ensure_ascii=False, separators=(",", ":"), allow_nan=False,
                      sort_keys=True).encode("utf-8")


def _entries(pairs):
    obj = dict(pairs)
    _require(len(pairs) == len(obj))
    return obj


def _decode(raw):
    value = json.loads(raw.decode("utf-8"), object_pairs_hook=_entries)
    _pack(value)  # Reject non-finite values and invalid Unicode.
    return value


def _read(path):
    info = path.lstat()
    _require(stat.S_ISREG(info.st_mode) and info.st_nlink == 1
             and not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT)
    return path.read_bytes()


def _load(path):
    return _decode(_read(path))


def _equal(left, right):
    _require(_pack(left) == _pack(right))


def _pin(obj):
    return sha256(_pack(obj)).hexdigest()


def _number(n):
    return type(n) is int and n >= 0


def _host(server, preset):
    # Recheck the recorded command without touching any recorded external path.
    command = _load(server / "command.json")
    executable = PureWindowsPath(command[0])
    relative = PureWindowsPath(preset["server"])
    _require(executable.is_absolute() and ".." not in executable.parts)
    home = executable.parents[len(relative.parts) - 1]
    _equal(command, [
        str(home / relative), "-m", str(home / preset["model"]),
        "--mmproj", str(home / preset["projector"]), "--host", "127.0.0.1",
        "--port", str(preset["port"]), "--offline", "-ngl", "99",
        "--threads-http", "2", "--threads-batch", "6", "--no-webui-mcp-proxy",
        "--perf", "-t", "6", "--image-min-tokens", "256", "--image-max-tokens", "1024",
        "--parallel", "1", "-c", str(preset["context"]), "--no-webui", "--no-slots",
        "--no-context-shift", "--no-cache-prompt", "--cache-ram", "0", "--no-warmup",
    ])
    _require(_read(server / "logs.txt").splitlines() == [b"ready pid_verified auth_required warmup_disabled"])
    info = _load(server / "lifecycle.json")
    _require(info.keys() == {"code", "calls", "pid", "startup_ns", "exit_code"})
    _require(info["code"] == "closed" and type(info["exit_code"]) is int and info["exit_code"] in (0, 1))
    _require(all(_number(info[k]) and info[k] for k in ("calls", "pid", "startup_ns")))
    ledger = _read(server / "requests.jsonl")
    _require(ledger.endswith(b"\n"))
    entries = [_decode(line) for line in ledger.splitlines()]
    _require(len(entries) == info["calls"])
    return entries, dict(startup_ns=info["startup_ns"], controller_closed=True,
                         exit_code=info["exit_code"], calls=info["calls"],
                         ledger_sha256=sha256(ledger).hexdigest(), command_sha256=_pin(command))


def _body(preset, req):
    body = {k: preset[k] for k in ("model", "max_tokens", "temperature", "top_p", "top_k")}
    return dict(body, messages=req["messages"], seed=req["seed"], cache_prompt=False,
                response_format={"type": "json_object", "schema": req["schema"]})


def _match(index, entry, request, response, preset, step=None):
    _require(set(entry) == {"request", "code", "request_sha256", "response_sha256", *_METRICS})
    _require(_number(entry["request"]) and entry["request"] == index and _number(entry["elapsed_ns"]))
    code = response.get("error", "ok")
    _require(code in _CODES and entry["code"] == code)
    if entry["request_sha256"] is None:
        _require(code in ("invalid", "timeout", "server") and set(response) == {"error"})
    else:
        _require(entry["request_sha256"] == _pin(_body(preset, request)))
    if "raw" not in response:
        _require(step is not None and code != "ok" and set(response) == {"error"})
        # A syntactically complete but invalid response can have a server-side
        # digest without verified usage. Its body never reaches the loop. Keep
        # the failed call and withhold the aggregate token total.
        pin = entry["response_sha256"]
        _require(pin is None or (entry["request_sha256"] is not None and type(pin) is str
                                 and re.fullmatch("[0-9a-f]{64}", pin)))
        _require(all(entry[k] is None and step[k] is None for k in _KEYS))
        # On request failure, the caller times the wrapper and its error handling.
        _require(_number(step["model_ns"]) and entry["elapsed_ns"] <= step["model_ns"])
        return
    data = response if code == "ok" else response["metrics"]
    raw = response["raw"]
    _require(entry["response_sha256"] == _pin(raw))
    _require(all(_number(entry[k]) for k in _METRICS))
    _equal([entry[k] for k in _METRICS], [data[k] for k in _METRICS])
    if step is not None:
        _equal([entry[k] for k in _METRICS], [*(step[k] for k in _KEYS), step["model_ns"]])
    usage = raw["usage"]
    timing = raw["timings"]
    p, c, hit = [entry[k] for k in _KEYS]
    _require(p and 0 < c <= preset["max_tokens"] and hit <= p)
    _equal([p, c, hit, p + c, p - hit, c, hit],
           [usage["prompt_tokens"], usage["completion_tokens"], usage["prompt_tokens_details"]["cached_tokens"],
            usage["total_tokens"], timing["prompt_n"], timing["predicted_n"], timing["cache_n"]])
    if code == "ok":
        choice, = raw["choices"]
        _equal([response["text"], response["reason"]], [choice["message"]["content"], choice["finish_reason"]])


def _total(entries):
    measured = [e for e in entries if e["prompt"] is not None]
    known = {k: sum(e[k] for e in measured) for k in _KEYS}
    complete = len(measured) == len(entries)
    return dict(calls=len(entries), unknown_calls=len(entries) - len(measured),
                failed_calls=sum(e["code"] != "ok" for e in entries),
                unverified_responses=sum(e["response_sha256"] is not None and e["prompt"] is None
                                         for e in entries),
                unformed_calls=sum(e["request_sha256"] is None for e in entries),
                elapsed_ns=sum(e["elapsed_ns"] for e in entries),
                known=known, totals=known.copy() if complete else None)


def _preheat(folder, entries, preset):
    request = _load(folder / "input.json")
    expected, pin = preflight.warmup_input()
    _equal(request, expected)
    costs = []
    for i in (1, 2):
        answer = _load(folder / f"response-{i}.json")
        _match(i, entries[i - 1], request, answer, preset)
        _require(answer["cache"] == 0 and answer["reason"] == "stop")
        _equal(_decode(answer["text"].encode("utf-8")), {"left": "blue", "right": "orange"})
        costs.append({k: answer[k] for k in _METRICS})
    _require(costs[0]["prompt"] == costs[1]["prompt"])
    _equal(_load(folder / "summary.json"), dict(purpose="public-warmup", png_sha256=pin, calls=costs))


def _reconcile(server, warmup, study):
    for folder in (server, warmup, study):
        _require(folder.absolute() == folder.resolve(strict=True) and folder.is_dir())
    preset = _load(study / "preset.json")
    _equal(preset, _load(preflight.PRESET))
    rows = _load(study / "schedule.json")
    ids = sorted({r["case_id"] for r in rows})
    schedule.validate_schedule(rows, ids, preset["seed"])
    entries, meta = _host(server, preset)
    _preheat(warmup, entries, preset)
    used = 2
    arms = {"base": [], "plus": []}
    for row in rows:
        home = study / row["run_id"]
        record = _load(home / "record.json")
        _equal(row, record["row"])
        result = record["result"]
        if result is None:
            _require(record["error"] != "")
            continue
        _require(len(result["steps"]) <= preset["steps"])
        for i, step in enumerate(result["steps"], 1):
            path = home / "loop" / f"{i:02d}"
            request = _load(path / "request.json")
            response = _load(path / "response.json")
            _equal([step["step"], step["seed"], request["seed"]], [i, row["seed"]+i-1, row["seed"]+i-1])
            _match(used + 1, entries[used], request, response, preset, step)
            arms[row["arm"]].append(entries[used])
            used += 1
    _require(used == len(entries))
    cost = _total(entries[2:])
    return dict(complete=bool(cost["calls"]) and not (cost["unknown_calls"] or cost["known"]["cache"]),
                server=meta, warmup=_total(entries[:2]), trials=cost,
                arms={key: _total(value) for key, value in arms.items()})


def reconcile(server: Path, warmup: Path, study: Path) -> dict:
    """Run after audit.audit(study). Return no prompts, paths, task IDs or per-case scores."""
    try:
        return _reconcile(Path(server), Path(warmup), Path(study))
    except Exception:
        raise ValueError("server ledger and trial archive do not agree") from None
