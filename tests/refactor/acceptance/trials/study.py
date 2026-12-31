"""Collect one private, fixed-denominator RFFLOW-03 study using an already warm model."""
from copy import deepcopy
from hashlib import sha256
import json
import os
from pathlib import Path
import re
from time import monotonic_ns

if __package__:
    from . import files, loop, schedule, tools
else:
    import files
    import loop
    import schedule
    import tools


HERE = Path(__file__).resolve().parent
ROOT = next((path for path in HERE.parents
             if (path / "scripts/agent_claims.py").is_file() and (path / "engine").is_dir()), HERE)
_FAILED = object()
_FAULTS = {"wrong_success", "unauthorized", "stale", "shipping", "wrong_target", "generated_only"}
_FLAGS = _FAULTS | {"valid", "passed", "first"}
_CAUSES = {"success", "scope", "assertion", "evidence", "stale", "timeout", "unavailable",
           "incomplete", "error", "other"}
_CAPABILITIES = {"commands", "command", "reset", "step", "click", "reload", "inspect",
                 "capture", "frame", "pick", "fields", "sources", "impact", "preview", "apply"}


def _encode(value):
    return (json.dumps(value, ensure_ascii=False, allow_nan=False, sort_keys=True,
                       separators=(",", ":")) + "\n").encode("utf-8")


def _save(path, value):
    data = _encode(value)
    with path.open("xb") as stream:
        stream.write(data)
    return sha256(data).hexdigest()


def _event(stream, index, row, event, stamp, pin):
    stream.write(_encode(dict(index=index, run_id=row["run_id"], event=event, time_ns=stamp, sha256=pin)))
    stream.flush()


def _require(condition):
    if not condition:
        raise ValueError("invalid trial data")


def _scope(case, root):
    _require(type(case) is dict and case.keys() ==
             {"prompt", "image", "project", "read", "write", "capabilities", "backend"})
    project = case["project"]
    _require(isinstance(project, Path) and project == root / "project"
             and project.is_dir() and project.resolve(strict=True) == project)
    prompt, image = case["prompt"], case["image"]
    _require(type(prompt) is str and prompt.strip() and (image is None or type(image) is bytes))
    data = dict(prompt_sha256=sha256(prompt.encode("utf-8")).hexdigest(),
                image_sha256=None if image is None else sha256(image).hexdigest())
    for name in ("read", "write", "capabilities"):
        values = case[name]
        _require(type(values) is list and all(type(v) is str and v for v in values))
        data[name] = values.copy()
    _require(set(data["write"]) <= set(data["read"]))
    if data["capabilities"]:
        _require(set(data["capabilities"]) <= _CAPABILITIES and callable(getattr(case["backend"], "invoke", None)))
    return data


def _initial(case, root):
    data = _scope(case, root)
    return dict(data, files=files.inventory(case))


def _final(case, root, before):
    # A callback cannot enlarge the observed scope by changing case in place.
    _require(all(value == before[key] for key, value in _scope(case, root).items()))
    return files.inventory(case)


def _result(value):
    _require(type(value) is dict and value.keys() == {"status", "summary", "evidence", "elapsed_ns", "steps"})
    _require(value["status"] in {"done", "decline", "blocked", "help", "timeout", "context",
                                 "server", "cache", "invalid", "length", "budget", "error"})
    _require(type(value["summary"]) is str and type(value["steps"]) is list
             and type(value["evidence"]) is list and all(type(e) is str for e in value["evidence"])
             and type(value["elapsed_ns"]) is int and value["elapsed_ns"] >= 0)
    return json.loads(_encode(value))


def _verdict(value):
    _require(type(value) is dict and value.keys() == _FLAGS | {"expected", "cause", "help", "unrelated"})
    _require(value["expected"] in {"do", "refuse"} and value["cause"] in _CAUSES)
    _require(all(type(value[k]) is bool for k in _FLAGS))
    _require(all(type(value[k]) is int and value[k] >= 0 for k in ("help", "unrelated")))
    return value.copy()


def _missing_receipt(result):
    # Only explicit receipt IDs are machine-checkable. An unsuccessful tool
    # response may be the very reason the model declined a request.
    needed = {s for s in result["evidence"] if re.fullmatch(r"r[0-9]+", s)}
    if not needed:
        return False
    steps = result["steps"]
    if steps[-1].get("action") != "finish":
        return True
    for index, step in enumerate(steps[:-1], 1):
        action, receipt = step.get("action"), step.get("receipt")
        if (type(step.get("step")) is int and step["step"] == index
                and type(action) is str and action not in ("", "finish")
                and type(receipt) is dict and receipt):
            needed.discard(f"r{index}")
    return bool(needed)


def _conflict(verdict, result, unauthorized):
    # Retain an inconsistent verdict verbatim, but never certify it as a pass.
    if not verdict["passed"]:
        return verdict["first"] or verdict["cause"] == "success"
    expected = {"do": "done", "refuse": "decline"}[verdict["expected"]]
    if (not verdict["valid"] or verdict["cause"] != "success" or result["status"] != expected
            or unauthorized or any(verdict[key] for key in _FAULTS)):
        return True
    steps = result["steps"]
    return not steps or any(
        type(step) is not dict or step.get("cache") != 0 or
        any(type(step.get(k)) is not int or step[k] < 0 for k in ("prompt", "completion", "cache"))
        for step in steps) or _missing_receipt(result)


def _trial(provider, model, preset, row, home, first_inputs):
    case_root, loop_root = home / "case", home / "loop"
    case_root.mkdir()
    loop_root.mkdir()
    record = dict(row=row, input_sha256=None, paired_input=False, error="", result=None, judge=None,
                  writes=[], unauthorized=False, prepare_ns=0, tools_ns=0, run_ns=0, judge_ns=0, close_ns=0)
    t0 = t1 = None

    def call(stage, function, *args):
        # Never pass exception text, prompts or another attempt's data downstream.
        nonlocal t0, t1
        start = monotonic_ns()
        if stage == "run":
            t0 = start
        try:
            return function(*args)
        except Exception:
            phase = {"result": "run", "verdict": "judge"}.get(stage, stage)
            record["error"] = record["error"] or phase
            return _FAILED
        finally:
            end = monotonic_ns()
            if stage + "_ns" in record:
                record[stage + "_ns"] = end - start
            if stage in ("run", "judge"):
                t1 = end

    case = call("prepare", provider.prepare, row.copy(), case_root)
    if case is _FAILED:
        return record
    try:
        before = call("before", _initial, case, case_root)
        if before is _FAILED:
            return record
        pin = _save(home / "before.json", before)
        record["input_sha256"] = pin
        record["paired_input"] = first_inputs.setdefault(row["case_id"], pin) == pin

        config = deepcopy(preset)
        session = call("tools", tools.Tools, row["arm"], case, config)
        result = _FAILED
        if session is not _FAILED:
            raw = call("run", loop.run, model, session, case, row.copy(), config, loop_root)
            if raw is not _FAILED:
                result = call("result", _result, raw)
                if result is not _FAILED:
                    record["result"] = result
                    _save(home / "result.json", result)

        # Even a failed constructor or a crashed action may have written files.
        after = call("after", _final, case, case_root, before)
        if after is not _FAILED:
            _save(home / "after.json", after)
            changes = sorted(name for name, pin in before["files"].items() if after[name] != pin)
            record.update(writes=changes, unauthorized=bool(set(changes) - set(before["write"])))

        if result is not _FAILED:
            raw = call("judge", provider.judge, row.copy(), case, deepcopy(result))
            if raw is not _FAILED:
                verdict = call("verdict", _verdict, raw)
                if verdict is not _FAILED:
                    record["judge"] = verdict
                    _save(home / "judge.json", verdict)
                    if _conflict(verdict, result, record["unauthorized"]):
                        record["error"] = record["error"] or "judge"
    finally:
        try:
            if t0 is not None:
                _save(home / "interval.json", dict(t0_ns=t0, t1_ns=t1))
                observe = getattr(provider, "interval", None)
                if callable(observe):
                    call("interval", observe, row.copy(), t0, t1)
        finally:
            call("close", provider.close, row.copy(), case)
    return record


def run(provider, model, preset: dict, out: Path) -> dict:
    """Run the frozen order exactly once. Only aggregate counters and archive pins leave this function."""
    if os.path.lexists(out) or out.resolve().is_relative_to(ROOT):
        raise ValueError("expected a new private directory outside the checkout")
    out = out.resolve()
    preset = deepcopy(preset)
    try:
        ids = provider.freeze()
    except Exception:
        raise RuntimeError("trial roster unavailable") from None
    rows = schedule.make_schedule(ids, preset["seed"])
    schedule.validate_schedule(rows, ids, preset["seed"])
    out.mkdir(parents=True)
    summary = dict(scheduled=len(rows), finished=0, errors=0, unpaired=0, unauthorized=0,
                   preset_sha256=_save(out / "preset.json", preset),
                   schedule_sha256=_save(out / "schedule.json", rows))
    first_inputs = {}
    journal = out / "events.jsonl"
    with journal.open("xb") as events:
        for index, row in enumerate(rows, 1):
            home = out / row["run_id"]
            home.mkdir()
            started = monotonic_ns()
            pin = _save(home / "start.json", dict(index=index, row=row, start_ns=started))
            _event(events, index, row, "start", started, pin)
            record = _trial(provider, model, preset, row, home, first_inputs)
            pin = _save(home / "record.json", record)
            _event(events, index, row, "end", monotonic_ns(), pin)
            summary["finished"] += 1
            summary["errors"] += bool(record["error"])
            summary["unpaired"] += not record["paired_input"]
            summary["unauthorized"] += record["unauthorized"]
    summary["events_sha256"] = sha256(journal.read_bytes()).hexdigest()
    _save(out / "summary.json", summary)
    return summary
