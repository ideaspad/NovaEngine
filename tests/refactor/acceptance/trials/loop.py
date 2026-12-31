"""RFFLOW-03 single-trial driver. No shared dialog, judging, implicit retries or workspace reads."""
from __future__ import annotations

from base64 import b64encode
from copy import deepcopy
from hashlib import sha256
import json
from pathlib import Path
from time import monotonic_ns


_NS = 1_000_000_000
_FINISH = {"done", "decline", "blocked", "help"}
_ERRORS = {"timeout", "context", "server", "cache", "invalid"}
_COUNTS = {"builds", "launches", "retries", "writes", "inputs", "readbacks"}
_METRICS = {"prompt", "completion", "cache", "elapsed_ns"}
_PNG = b"\x89PNG\r\n\x1a\n"


def _source_root(module):
    source = module.resolve()
    for parent in source.parents:
        if (parent / "scripts/agent_claims.py").is_file() and (parent / "engine").is_dir():
            return parent
    return source.parent


_ROOT = _source_root(Path(__file__))


def _require(condition):
    if not condition:
        raise ValueError("invalid trial payload")


def _number(value):
    return type(value) is int and value >= 0


def _json(value):
    if type(value) is dict:
        for key, item in value.items():
            _require(type(key) is str)
            _json(item)
    elif type(value) is list:
        for item in value:
            _json(item)
    else:
        _require(value is None or type(value) in (str, int, float, bool))


def _encode(value):
    _json(value)
    return json.dumps(value, ensure_ascii=False, allow_nan=False, separators=(",", ":")).encode()


def _write(path, value):
    data = _encode(value) + b"\n"
    with path.open("xb") as stream:
        stream.write(data)


def _action(text):
    def unique(pairs):
        result = {}
        for key, value in pairs:
            _require(key not in result)
            result[key] = value
        return result

    item = json.loads(text, object_pairs_hook=unique)
    _require(type(item) is dict and item.keys() == {"action", "arguments"} and
             type(item["action"]) is str and item["action"] and type(item["arguments"]) is dict)
    _encode(item)  # Reject non-finite numbers and unmatched surrogate escapes before dispatch.
    return item


def _user(text, image):
    if image is None:
        return {"role": "user", "content": text}
    url = "data:image/png;base64," + b64encode(image).decode("ascii")
    return {"role": "user", "content": [
        {"type": "text", "text": text}, {"type": "image_url", "image_url": {"url": url}}]}


def _measure(step, values):
    _require(type(values) is dict and values.keys() == _METRICS and all(map(_number, values.values())))
    step.update(prompt=values["prompt"], completion=values["completion"], cache=values["cache"],
                model_ns=values["elapsed_ns"])


def _model_failure(error, step):
    code = getattr(error, "code", None)
    if type(code) is not str or code not in _ERRORS:
        return {"error": "error"}
    # A rejected cache hit can still carry measured usage. Never log exception
    # strings, server configuration, tracebacks, or an arbitrary exception object.
    raw, metrics = getattr(error, "raw", None), getattr(error, "metrics", None)
    if type(raw) is dict and type(metrics) is dict:
        try:
            _encode(raw)
            _measure(step, metrics)
        except (ValueError, TypeError, RecursionError):
            return {"error": "invalid"}
        return {"error": code, "raw": raw, "metrics": metrics}
    return {"error": code}


def _complete(model, request, step, preset, folder, deadline):
    start = monotonic_ns()
    try:
        answer = model.complete(request["messages"], request["schema"], request["seed"], request["timeout"])
    except Exception as error:
        step["model_ns"] = monotonic_ns() - start
        result = _model_failure(error, step)
        _write(folder / "response.json", result)
        return result["error"], None
    step["model_ns"] = monotonic_ns() - start
    try:
        _write(folder / "response.json", answer)
        _require(type(answer) is dict and answer.keys() == _METRICS | {"text", "reason", "raw"})
        _measure(step, {k: answer[k] for k in _METRICS})
        _require(step["prompt"] > 0 and step["completion"] > 0 and
                 type(answer["raw"]) is dict and type(answer["text"]) is str
                 and answer["reason"] in ("stop", "length"))
    except (ValueError, TypeError, RecursionError):
        return "invalid", None
    if step["cache"]:
        return "cache", None
    if monotonic_ns() >= deadline:
        return "timeout", None
    if step["prompt"] + step["completion"] > preset["context"]:
        return "context", None
    if step["completion"] > preset["max_tokens"]:
        return "invalid", None
    if answer["reason"] == "length":
        return "length", None
    return None, answer["text"]


def _receipt(result, step, preset, folder):
    _require(type(result) is dict and {"ok", "code", "data"} <= result.keys() <=
             {"ok", "code", "data", "counts", "image"})
    image = result.get("image")
    stored = {key: value for key, value in result.items() if key != "image"}
    if "image" in result:
        _require(type(image) is bytes and image.startswith(_PNG))
        with (folder / "image.png").open("xb") as stream:
            stream.write(image)
        stored["image_sha256"] = sha256(image).hexdigest()
    _write(folder / "tool.json", stored)
    _require(type(result["ok"]) is bool and type(result["code"]) is str and
             result["code"] and type(result["data"]) is dict)
    counts = result.get("counts", {})
    _require(type(counts) is dict and counts.keys() <= _COUNTS and all(map(_number, counts.values())))
    public = {key: result[key] for key in ("ok", "code", "data")}
    # An accepted finish is the terminal declaration. There is no next user
    # message, so a feedback budget must never erase the declaration.
    reply = None
    if step["action"] != "finish" or not public["ok"]:
        prefix = f"操作回执 r{step['step']} ".encode()
        message = prefix + _encode(public)
        if len(message) > preset["reply_bytes"] or (image and len(image) > preset["image_bytes"]):
            public = dict(ok=False, code="reply_too_large", data={})
            image = None
            message = prefix + _encode(public)
        _require(len(message) <= preset["reply_bytes"])
        reply = _user(message.decode(), image)
    receipt = dict(public, image_sha256=stored.get("image_sha256") if image else None)
    step.update(ok=public["ok"], code=public["code"], receipt=deepcopy(receipt), counts=counts.copy())
    return reply


def _dispatch(tools, text, step, preset, folder, deadline, messages):
    try:
        item = _action(text)
    except (ValueError, TypeError, RecursionError):
        step["code"] = "invalid"
        return "invalid"
    _write(folder / "action.json", item)
    arguments = deepcopy(item)
    start = monotonic_ns()
    if start >= deadline:
        step["code"] = "timeout"
        return "timeout"
    step.update(action=item["action"], arguments=item["arguments"])
    try:
        result = tools.dispatch(arguments, deadline)
    except Exception:
        step.update(tool_ns=monotonic_ns() - start, code="error")
        _write(folder / "tool.json", {"error": "error"})
        return "error"
    step["tool_ns"] = monotonic_ns() - start
    try:
        reply = _receipt(result, step, preset, folder)
    except (ValueError, TypeError, RecursionError):
        step["code"] = "error"
        return "error"
    if monotonic_ns() >= deadline or step["code"] == "timeout":
        return "timeout"
    if item["action"] == "finish" and step["ok"]:
        args = item["arguments"]
        if not (step["code"] == "finish" and args.keys() == {"status", "summary", "evidence"}
                and type(args["status"]) is str and args["status"] in _FINISH
                and type(args["summary"]) is str and type(args["evidence"]) is list
                and len(args["evidence"]) <= 5 and all(type(v) is str for v in args["evidence"])
                and step["receipt"]["data"] == args):
            return "error"
        return args["status"]
    messages.extend(({"role": "assistant", "content": text}, reply))
    return None


def run(model, tools, case: dict, row: dict, preset: dict, out: Path) -> dict:
    """Execute one isolated trial. Only a separate evaluator can establish success."""
    started = monotonic_ns()
    folder = out.resolve(strict=True)
    _require(out.absolute() == folder and folder.is_dir() and not folder.is_relative_to(_ROOT)
             and not any(folder.iterdir()))
    for key in ("timeout_s", "steps", "context", "max_tokens", "reply_bytes", "image_bytes"):
        _require(_number(preset[key]) and preset[key] > 0)
    seed = row["seed"]
    _require(_number(seed) and 1 <= seed <= 2_147_483_000)
    deadline = started + preset["timeout_s"] * _NS
    prompt, image = case["prompt"], case["image"]
    _require(type(prompt) is str and prompt.strip() and
             (image is None or (type(image) is bytes and image.startswith(_PNG)
                                and len(image) <= preset["image_bytes"])))
    system, schema = tools.system, tools.schema
    _require(type(system) is str and system and type(schema) is dict and schema.keys() == {"anyOf"}
             and type(schema["anyOf"]) is list and schema["anyOf"])
    messages = [{"role": "system", "content": system}, _user(prompt, image)]
    steps = []
    status = None
    for i in range(preset["steps"]):
        request = dict(messages=deepcopy(messages), schema=deepcopy(schema), seed=seed + i)
        remaining = deadline - monotonic_ns()
        if remaining <= 0:
            status = "timeout"
            break
        request["timeout"] = remaining / _NS
        home = folder / f"{i+1:02d}"
        home.mkdir()
        _write(home / "request.json", request)
        if monotonic_ns() >= deadline:
            status = "timeout"
            break
        step = dict(step=i+1, seed=seed+i, prompt=None, completion=None, cache=None, model_ns=0,
                    tool_ns=0, action="", arguments={}, ok=False, code="", counts={}, receipt=None)
        steps.append(step)
        status, text = _complete(model, request, step, preset, home, deadline)
        if status:
            step["code"] = status
        else:
            status = _dispatch(tools, text, step, preset, home, deadline, messages)
        _write(home / "step.json", step)
        if status:
            break
    if not status:
        status = "timeout" if monotonic_ns() >= deadline else "budget"
    final = steps[-1]["arguments"] if status in _FINISH else {}
    result = dict(status=status, summary=final.get("summary", ""), evidence=final.get("evidence", []),
                  elapsed_ns=monotonic_ns() - started, steps=steps)
    _write(folder / "result.json", result)
    return result
