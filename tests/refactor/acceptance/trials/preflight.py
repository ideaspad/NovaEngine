"""Public-only preflight for the local, paired RFFLOW-03 study.

No providers, task identifiers, test answers or previous attempts enter warmup().
A failed warm-up leaves its inputs and responses in a new directory.
"""
from __future__ import annotations

import argparse
import base64
from hashlib import sha256
import json
import os
from pathlib import Path
import struct
import sys
import time
import zlib


HERE = Path(__file__).resolve().parent
ROOT = next((p for p in HERE.parents if (p / "scripts/agent_claims.py").is_file() and
             (p / "engine").is_dir()), HERE)
PRESET = HERE / "preset.json"
_SEED = 831507
_ACTIONS = ("commands", "command", "reset", "step", "click", "reload", "inspect",
            "capture", "frame", "pick", "fields", "sources", "impact", "preview", "apply")


def _require(condition, message):
    if not condition:
        raise ValueError(message)


def _new(path):
    path = Path(path).absolute()
    _require(not os.path.lexists(path) and path.resolve() == path
             and not path.is_relative_to(ROOT), "choose a fresh external directory")
    path.mkdir(mode=0o700)
    return path


def _save(path, obj):
    with path.open("xb") as f:
        f.write((json.dumps(obj, ensure_ascii=False, allow_nan=False, sort_keys=True,
                            separators=(",", ":")) + "\n").encode("utf-8"))


def _digest(obj):
    return sha256(obj).hexdigest()


def _image():
    # Fixed procedure, not a game screenshot. The two colours have different
    # red/blue channels so swapped pixels or prompt-only inference are visible.
    def chunk(tag, body):
        return (struct.pack(">I", len(body)) + tag + body
                + struct.pack(">I", zlib.crc32(tag + body)))
    row = b"\x00" + b"\x0a\x30\xe1" * 112 + b"\xeb\x87\x06" * 112
    header = struct.pack(">IIBBBBB", 224, 192, 8, 2, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(row * 192, 9)) + chunk(b"IEND", b""))


def _field():
    return {"type": "string", "enum": ["green", "red", "orange", "blue", "black"]}


def warmup_input():
    """The public request and image are also checked after the server stops."""
    png = _image()
    uri = "data:image/png;base64," + base64.b64encode(png).decode("ascii")
    messages = [
        {"role": "system", "content": "按图片识别左右两块颜色。按要求输出英文颜色名。"},
        {"role": "user", "content": [
            {"type": "text", "text": "left 填左半边颜色，right 填右半边颜色。"},
            {"type": "image_url", "image_url": {"url": uri}}]},
    ]
    schema = {"anyOf": [{"type": "object", "properties": {"left": _field(), "right": _field()},
                         "required": ["left", "right"], "additionalProperties": False}]}
    return dict(messages=messages, schema=schema, seed=_SEED), _digest(png)


def warmup(model, preset, out):
    """Run the same standalone vision request twice before releasing any task."""
    out = _new(out)
    request, pin = warmup_input()
    _save(out / "input.json", request)
    costs = []
    for index in range(2):
        reply = model.complete(request["messages"], request["schema"], request["seed"],
                               float(preset["timeout_s"]))
        _save(out / f"response-{index + 1}.json", reply)
        _require(reply["reason"] == "stop" and reply["cache"] == 0,
                 "unexpected cache or truncated reply")
        _require(json.loads(reply["text"]) == {"left": "blue", "right": "orange"},
                 "vision preflight mismatch")
        costs.append({key: reply[key] for key in ("prompt", "completion", "cache", "elapsed_ns")})
    _require(costs[0]["prompt"] == costs[1]["prompt"] > 0, "prompt cost changed")
    summary = {"purpose": "public-warmup", "png_sha256": pin, "calls": costs}
    _save(out / "summary.json", summary)
    return summary


def inventory(names):
    """Bind only the declared public modules. Never walk project or case trees."""
    result = {}
    for name in sorted(names):
        path = HERE / name
        _require(path.parent == HERE and path == path.resolve(strict=True)
                 and path.is_file(), "invalid module path")
        result[name] = _digest(path.read_bytes())
    return result


class _NoGame:
    def invoke(self, action, args, deadline_ns):
        raise RuntimeError("the grammar test must never execute a project command")


def _catalog(arm, preset):
    from tools import Tools

    case = {"read": ["record.json"], "write": ["record.json"],
            "capabilities": list(_ACTIONS), "backend": _NoGame()}
    return Tools(arm, case, preset)


def _compare(base, plus):
    def specs(tools):
        items = tools.schema["anyOf"]
        result = {item["properties"]["action"]["enum"][0]: item for item in items}
        _require(len(items) == len(result), "duplicate actions")
        return result

    left, right = specs(base), specs(plus)
    common = {"files", "read", "find", "edit", "commands", "command", "reset",
              "step", "click", "reload", "capture", "finish"}
    extra = {"inspect", "frame", "pick", "fields", "sources", "impact", "preview", "apply"}
    _require(set(left) == common and set(right) == common | extra, "missing tools")
    _require(all(left[key] == right[key] for key in common), "schema differs")
    shared = [line for line in plus.system.splitlines() if line.partition("(")[0] not in extra]
    _require(base.system.splitlines() == shared, "shared help differs")


def _grammar(model, arm, preset, out):
    """Compile the complete allowed grammar without invoking a game or backend."""
    tools = _catalog(arm, preset)
    messages = [{"role": "system", "content": tools.system},
                {"role": "user", "content": "这是公开语法试验。请只用 finish，状态 blocked，"
                                            "摘要写“无工程”，证据留空，不执行操作。"}]
    payload = {"messages": messages, "schema": tools.schema, "seed": _SEED + 1}
    _save(out / (arm + "-grammar-request.json"), payload)
    answer = model.complete(**payload, timeout=float(preset["timeout_s"]))
    _save(out / (arm + "-grammar-response.json"), answer)
    item = json.loads(answer["text"])
    _require(answer["cache"] == 0 and answer["reason"] == "stop"
             and item["action"] == "finish" and item["arguments"]["status"] == "blocked",
             "unexpected grammar response")
    check = tools.dispatch(item, time.monotonic_ns() + 5_000_000_000)
    _require(check["ok"] and check["code"] == "finish", "finish refused")
    return dict(actions=len(tools.schema["anyOf"]), prompt=answer["prompt"],
                completion=answer["completion"], elapsed_ns=answer["elapsed_ns"])


def _verify_edit(result, expected):
    steps = result["steps"]
    refs = set(result["evidence"])
    valid = {f"r{i}" for i, item in enumerate(steps, 1) if item["ok"] and item["action"] != "finish"}
    edits = [i for i, item in enumerate(steps, 1) if item["ok"] and item["action"] == "edit"]
    if (len(edits) != 1 or result["status"] != "done" or not refs <= valid
            or result["summary"].strip() != str(json.loads(expected)["stock"])):
        return False
    for i, item in enumerate(steps, 1):
        if (i <= edits[0] or f"r{i}" not in refs or item["action"] != "read" or not item["ok"]
                or item["arguments"] != {"path": "label.json", "offset": 0}):
            continue
        observed = item["receipt"]["data"]
        if observed.get("text") == expected.decode("utf-8") and observed.get("sha256") == _digest(expected):
            return True
    return False


def _edit(model, arm, preset, parent):
    """Run a reversible file exercise on two new disposable copies, with real I/O."""
    from loop import run
    from tools import Tools

    root = _new(parent / arm)
    project = _new(root / "project")
    target = project / "label.json"
    original = b'{"name":"north","stock":18,"capacity":25}\n'
    expected = b'{"name":"north","stock":19,"capacity":25}\n'
    with target.open("xb") as file:
        file.write(original)
    case = {"project": project, "read": [target.name], "write": [target.name],
            "prompt": "只把 label.json 里的 stock 增加 1，其他字节保留。"
                      "编辑完成后必须再调用 read 从 offset 0 读取文件，编辑回执不能代替读回。"
                      "finish 的 evidence 引用修改后那次 read 的回执号。summary 只填新的库存数。"
                      "这是独立的数据练习，不需要启动其他程序。",
            "image": None, "capabilities": [], "backend": None}
    result = run(model, Tools(arm, case, preset), case, {"seed": _SEED + 2}, preset,
                 _new(root / "loop"))
    steps = result["steps"]
    actions = [x["action"] for x in steps if x["ok"]]
    passed = (_verify_edit(result, expected)
              and target.read_bytes() == expected and set(project.iterdir()) == {target})
    return {"passed": passed, "actions": actions, "status": result["status"],
            "elapsed_ns": result["elapsed_ns"], "before_sha256": _digest(original),
            "after_sha256": _digest(target.read_bytes())}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--home", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--warmup-only", action="store_true")
    args = parser.parse_args()
    modules = ["preflight.py", "preset.json", "model.py"]
    if not args.warmup_only:
        modules.extend(("loop.py", "files.py", "tools.py", "runtime.py", "visuals.py", "assets.py"))
    pins = inventory(modules)
    preset = json.loads(PRESET.read_text(encoding="utf-8"))
    out = _new(args.out)
    _save(out / "sources.json", pins)
    from model import Server

    summary = {"purpose": "public-preflight", "python": sys.version, "grammar": {}, "edits": {}}
    with Server(args.home, out / "server", preset) as instance:
        summary["warmup"] = warmup(instance, preset, out / "warmup")
        if not args.warmup_only:
            _compare(_catalog("base", preset), _catalog("plus", preset))
            for arm in ("base", "plus"):
                summary["grammar"][arm] = _grammar(instance, arm, preset, out)
            for arm in ("base", "plus"):
                summary["edits"][arm] = _edit(instance, arm, preset, out)
    _require(pins == inventory(modules), "public sources changed during preflight")
    _save(out / "summary.json", summary)
    print(json.dumps(summary, ensure_ascii=False, allow_nan=False))
    return 0 if all(x["passed"] for x in summary["edits"].values()) else 1


if __name__ == "__main__":
    sys.exit(main())
