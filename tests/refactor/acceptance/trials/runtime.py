"""RFFLOW-03 project actions. Only a prepared controller can perform them.

The controller owns the project's command declarations, active session, build,
generation and input limits. It must check those preconditions before applying
an action. Its receipt is the only source of observations and action counts.
"""

from copy import deepcopy
import time

from tools import checked_json, valid_parameter


_ACTIONS = {
    "commands": {"help": "列出项目公开命令、参数和前置条件", "params": {}},
    "command": {
        "help": "调用已声明的项目命令，parameters 填 JSON 对象字符串，无参数填 {}",
        "params": {
            "name": {"type": "string", "minLength": 1},
            "parameters": {"type": "string", "minLength": 2},
        },
    },
    "reset": {"help": "重置当前游戏会话", "params": {}},
    "step": {
        "help": "推进游戏指定步数，至少一步",
        "params": {"count": {"type": "integer", "minimum": 1}},
    },
    "click": {
        "help": "按非负整数坐标点击当前游戏",
        "params": {"x": {"type": "integer", "minimum": 0}, "y": {"type": "integer", "minimum": 0}},
    },
    "reload": {"help": "请求当前游戏重新加载工程", "params": {}},
    "inspect": {
        "help": "只读查询当前运行状态、声明、版本或条件",
        "params": {"query": {"type": "string", "minLength": 1}},
    },
}


def _allowed(arm, case):
    caps = case.get("capabilities")
    if (arm not in ("base", "plus") or type(caps) is not list
            or not all(type(name) is str for name in caps)
            or not callable(getattr(case.get("backend"), "invoke", None))):
        return ()
    return tuple(name for name in _ACTIONS if name in caps and (name != "inspect" or arm == "plus"))


def definitions(arm, case):
    return {name: deepcopy(_ACTIONS[name]) for name in _allowed(arm, case)}


def _reject(code):
    return {"ok": False, "code": code, "data": {}}


def execute(action, args, case, state):
    arm = state.get("arm")
    allowed = _allowed(arm, case)
    if type(action) is not str or action not in allowed:
        return _reject("unavailable")
    params = _ACTIONS[action]["params"]
    if (type(args) is not dict or args.keys() != params.keys()
            or not all(valid_parameter(spec, args[key]) for key, spec in params.items())):
        return _reject("invalid_arguments")
    if action == "command" and not checked_json(args["parameters"], object_only=True):
        return _reject("invalid_parameters")

    # Pin the trial, not the game's generation. A legitimate reset/reload can
    # change the latter. Only the same controller may validate that transition.
    backend = case["backend"]
    deadline = state.get("deadline_ns")
    if type(deadline) is not int or time.monotonic_ns() >= deadline:
        return _reject("timeout")
    owner, controller, group, grants = state.setdefault("runtime", (case, backend, arm, allowed))
    if owner is not case or controller is not backend or group != arm or grants != allowed:
        return _reject("denied")

    # No command lookup by model-supplied name, implicit discovery, retries or
    # inferred success. Tools validates the reply and keeps uncertain failures.
    return backend.invoke(action, args, deadline)
