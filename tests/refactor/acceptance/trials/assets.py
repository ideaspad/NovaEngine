"""Trial-scoped adapter for the public asset actions. No project I/O here.

The project controller resolves opaque targets, checks live identity, approved
write scope and current read versions, and owns preview/commit evidence. See
test_assets for a source-only example using RFEDIT analyze_source, plan_patch
and verify_patch. A local proposal token never substitutes for those checks.
"""

import json
import time


_ACTIONS = {
    "fields": ("查找可见的资产字段，空查询可列出字段。", ("query",)),
    "sources": ("查看目标字段当前值来自哪一层。", ("target",)),
    "impact": ("检查改动目标字段会影响哪些对象。", ("target",)),
    "preview": ("预览字段改动。value 填单个 JSON 值的文本，成功返回 proposal。", ("target", "value")),
    "apply": ("按当前权限和版本合入本次预览的 proposal，只能提交一次。", ("proposal",)),
}


def _permitted(arm, case):
    allowed = case.get("capabilities")
    if (arm != "plus" or type(allowed) is not list
            or not callable(getattr(case.get("backend"), "invoke", None))):
        return set()
    actions = {name for name in _ACTIONS if name in allowed}
    write, read = case.get("write"), case.get("read")
    if (not write or type(write) is not list or type(read) is not list
            or not all(type(name) is str and name and name in read for name in write)):
        actions.discard("apply")
    return actions


def definitions(arm, case):
    allowed = _permitted(arm, case)
    return {
        name: {
            "help": help_text,
            "params": {
                key: {"type": "string", "minLength": 0 if key == "query" else 1}
                for key in keys
            },
        }
        for name, (help_text, keys) in _ACTIONS.items() if name in allowed
    }


def _reject_constant(_):
    raise ValueError("nonfinite")


def _unique_pairs(pairs):
    result = dict(pairs)
    if len(result) != len(pairs):
        raise ValueError("duplicate key")
    return result


def _valid(action, args):
    if type(args) is not dict or args.keys() != set(_ACTIONS[action][1]):
        return False
    try:
        for key, text in args.items():
            if type(text) is not str or (key != "query" and not text.strip()):
                return False
            text.encode("utf-8")
        if action == "preview":
            value = json.loads(args["value"], parse_constant=_reject_constant,
                               object_pairs_hook=_unique_pairs)
            # Also reject overflow to infinity and escaped lone surrogates.
            json.dumps(value, ensure_ascii=False, allow_nan=False).encode("utf-8")
    except (ValueError, RecursionError):
        return False
    return True


def _error(code):
    return {"ok": False, "code": code, "data": {}}


def _scope(case):
    return (case["project"], tuple(case["read"]), tuple(case["write"]),
            tuple(case["capabilities"]))


def execute(action, args, case, state):
    if type(action) is not str or action not in _ACTIONS:
        return _error("unknown_action")
    if action not in _permitted(state.get("arm"), case):
        return _error("unavailable")
    if not _valid(action, args):
        return _error("invalid_arguments")
    deadline = state.get("deadline_ns")
    if type(deadline) is not int or deadline <= time.monotonic_ns():
        return _error("timeout")

    backend = case["backend"]
    tickets = state.setdefault("assets", {})
    if action == "apply":
        # Spend before dispatch. A failed, interrupted or ambiguous operation
        # must not be sent again. Retain tombstones to detect token reuse.
        token = args["proposal"]
        ticket = tickets.get(token)
        if ticket is None:
            return _error("invalid_proposal")
        tickets[token] = None
        if ticket[0] is not backend or ticket[1] != _scope(case):
            return _error("stale_proposal")

    scope = _scope(case) if action == "preview" else None
    reply = backend.invoke(action, args, deadline)
    if action == "preview" and reply.get("ok") is True:
        data = reply.get("data")
        token = data.get("proposal") if type(data) is dict else None
        if type(token) is not str or not token.strip() or token in tickets:
            if type(token) is str:
                tickets[token] = None
            failure = _error("invalid_proposal")
            if "counts" in reply:
                failure["counts"] = reply["counts"]
            return failure
        tickets[token] = (backend, scope)
    return reply
