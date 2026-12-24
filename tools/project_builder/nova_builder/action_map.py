"""Compile schema-1 project contexts into static Runtime2D bindings (RFC-0019 + Wave 9)."""
from __future__ import annotations

import hashlib
import json
import math
from pathlib import Path
import re

from .path_safety import safe_join

_MAX_ACTIONS = 64
_MAX_BINDINGS = 256
_MAX_BINDING_PROFILES = 8
_MAX_PROFILE_NAME_LENGTH = 32
_MAX_COMBO_PATTERNS = 32
_MAX_COMBO_STEPS = 8
_MAX_COMBO_WINDOW_MS = 60_000
_MAX_RESPONSE_GAMMA = 16.0
_PROFILE_NAME_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_.-]{0,30}$")

_ACTION_CONTROL_FIELDS = {
    "Button": {"keys", "mouseButtons", "gamepadButtons"},
    "Pointer": {"mouse", "touchSlot"},
    "Axis1D": {"keys", "axes", "gamepadAxes"},
    "Axis2D": {"keys", "gamepadSticks"},
}

_GAMEPAD_BUTTONS = {
    "South": 1,
    "East": 2,
    "West": 3,
    "North": 4,
    "LeftShoulder": 5,
    "RightShoulder": 6,
    "LeftTriggerButton": 7,
    "RightTriggerButton": 8,
    "Select": 9,
    "Start": 10,
    "LeftStickPress": 11,
    "RightStickPress": 12,
    "DpadUp": 13,
    "DpadDown": 14,
    "DpadLeft": 15,
    "DpadRight": 16,
    "Guide": 17,
}

_GAMEPAD_AXES_1D = {
    "LeftTrigger": 101,
    "RightTrigger": 102,
}

_GAMEPAD_STICKS_2D = {
    "LeftStick": 201,
    "RightStick": 202,
}

_GAMEPAD_CONTROL_CODES = {
    **_GAMEPAD_BUTTONS,
    **_GAMEPAD_AXES_1D,
    **_GAMEPAD_STICKS_2D,
}

_MODIFIER_MAP = {
    "Shift": ("Shift", "nova::input::kModShift"),
    "Ctrl": ("Ctrl", "nova::input::kModCtrl"),
    "Control": ("Ctrl", "nova::input::kModCtrl"),
    "Alt": ("Alt", "nova::input::kModAlt"),
    "Meta": ("Meta", "nova::input::kModMeta"),
    "CapsLock": ("CapsLock", "nova::input::kModCapsLock"),
    "NumLock": ("NumLock", "nova::input::kModNumLock"),
}


def _require(condition, message):
    if not condition:
        raise ValueError(f"actionMapJson: {message}")


def _unique(pairs):
    result = {}
    for name, value in pairs:
        _require(name not in result, f"duplicate field {name}")
        result[name] = value
    return result


def _reject_constant(token):
    raise ValueError(f"actionMapJson: non-finite JSON constant {token!r} is forbidden")


def _keyboard():
    # Share the physical-key vocabulary with the platform bridges. No OS key codes.
    try:
        header = (Path(__file__).resolve().parents[3] / "engine/input/key_codes.hpp").read_text("utf-8")
    except (OSError, UnicodeError) as exc:
        raise ValueError("actionMapJson requires the matching engine/input/key_codes.hpp") from exc
    body = header.split("enum class PhysicalKey", 1)[-1].split("};", 1)[0]
    return {key for key, number in re.findall(r"^\s*(\w+)\s*=\s*(\d+)u,", body, re.MULTILINE)
            if 0 < int(number) < 256}


def _name(obj, label="name"):
    name = obj.get("name")
    _require(isinstance(name, str) and name.strip() and "\0" not in name, f"missing or invalid {label}")
    return name


def _finite_number(value, label):
    _require(type(value) in (int, float) and math.isfinite(value), f"{label} must be a finite number")
    return float(value)


def _format_float_cpp(value: float) -> str:
    text = f"{float(value):.9g}"
    if "." not in text and "e" not in text and "E" not in text:
        text += ".0"
    return text + "f"


def _controls(value, allowed):
    _require(isinstance(value, list) and value and all(isinstance(key, str) and key in allowed for key in value),
             "expected nonempty control list with known physical codes")
    return value


def _bindings(row, kind, keyboard):
    if kind == "Pointer":
        if "mouse" in row:
            _require(row["mouse"] == "HoverAndButtons" and "touchSlot" not in row, "invalid mouse pointer")
            yield "Mouse", ("kMouseHoverAndButtons",)
        else:
            slot = row.get("touchSlot")
            _require(type(slot) is int and 0 <= slot < 10, "invalid touchSlot")
            yield "Touch", (f"kTouchSlotBase + {slot}u",)
        return
    if kind == "Button":
        if "keys" in row:
            for key in _controls(row["keys"], keyboard):
                yield "Keyboard", (key,)
        if "mouseButtons" in row:
            buttons = {"MouseLeft", "MouseRight", "MouseMiddle", "MouseBack", "MouseForward"}
            for key in _controls(row["mouseButtons"], buttons):
                yield "Mouse", (key,)
        if "gamepadButtons" in row:
            for btn in _controls(row["gamepadButtons"], _GAMEPAD_BUTTONS):
                yield "Gamepad", (f"gamepad:{btn}",)
        return
    if "keys" in row:
        keys = row["keys"]
        order = ("pos", "neg") if kind == "Axis1D" else ("posX", "negX", "negY", "posY")
        _require(isinstance(keys, dict) and set(keys) == set(order), "incomplete axis keys")
        columns = [_controls(keys[name], keyboard) for name in order]
        _require(len({len(column) for column in columns}) == 1, "unpaired axis keys")
        for controls in zip(*columns, strict=True):
            yield "Keyboard", controls
    if "axes" in row:
        _require(row["axes"] == ["MouseWheelY"], "invalid axes")
        yield "Mouse", ("kMouseWheelY",)
    if "gamepadAxes" in row:
        for axis in _controls(row["gamepadAxes"], _GAMEPAD_AXES_1D):
            yield "Gamepad", (f"gamepad:{axis}",)
    if "gamepadSticks" in row:
        for stick in _controls(row["gamepadSticks"], _GAMEPAD_STICKS_2D):
            yield "Gamepad", (f"gamepad:{stick}",)


def _stable_binding_id(aid: int, device: str, controls: tuple[str, ...]) -> int:
    # Stable when the author reorders unrelated actions or bindings.
    identity = ":".join((str(aid), device, *controls)).encode("ascii")
    return int.from_bytes(hashlib.sha256(identity).digest()[:8], "little")


def _format_control_cpp(key: str) -> str:
    if key.startswith("k"):
        return "nova::input::" + key
    if key.startswith("gamepad:"):
        name = key.split(":", 1)[1]
        return f"{_GAMEPAD_CONTROL_CODES[name]}u"
    return f"nova::input::ControlCode(nova::input::PhysicalKey::{key})"


def _format_calibration_cpp(cal: dict) -> str:
    deadzone_cpp = (
        "nova::input::Deadzone::Axial"
        if (cal["axialSnap"] or cal["axialDeadzone"] > 0.0)
        else "nova::input::Deadzone::Radial"
    )
    return (
        f"{{{_format_float_cpp(cal['innerDeadzone'])}, "
        f"{_format_float_cpp(cal['outerThreshold'])}, "
        f"1.0f, 0.5f, 0.4f, {deadzone_cpp}, "
        f"{_format_float_cpp(cal['responseGamma'])}}}"
    )


def _format_analog_stick_config_cpp(cal: dict) -> str:
    return (
        f"{{{_format_float_cpp(cal['innerDeadzone'])}, "
        f"{_format_float_cpp(cal['outerThreshold'])}, "
        f"{_format_float_cpp(cal['axialDeadzone'])}, "
        f"{_format_float_cpp(cal['responseGamma'])}, "
        f"{str(cal['axialSnap']).lower()}, "
        f"{str(cal['clampToUnitCircle']).lower()}}}"
    )


def _effective_binding_calibration(action_meta: dict, global_cal: dict | None, device: str) -> dict | None:
    """Precedence: per-action analogCalibration > global analogCalibration (Axis2D or Gamepad Axis1D) > default."""
    if action_meta["analogCalibration"] is not None:
        return action_meta["analogCalibration"]
    if global_cal is None:
        return None
    kind = action_meta["valueType"]
    if kind == "Axis2D" or (kind == "Axis1D" and device == "Gamepad"):
        return global_cal
    return None


def _format_binding_cpp(
    binding_id: int,
    aid: int,
    device: str,
    controls: tuple[str, ...],
    calibration: dict | None = None,
) -> str:
    formatted = [_format_control_cpp(key) for key in controls]
    if calibration is None:
        codes = ", ".join(formatted)
        return f"{{{binding_id}ull, {aid}ull, nova::input::DeviceKind::{device}, {codes}}}"
    padded = formatted + ["0u"] * (4 - len(formatted))
    codes = ", ".join(padded)
    return (
        f"{{{binding_id}ull, {aid}ull, nova::input::DeviceKind::{device}, {codes}, "
        f"nova::input::kNoSlot, {_format_calibration_cpp(calibration)}, nova::input::kModNone}}"
    )


def validate_analog_calibration(raw, *, label: str = "analogCalibration") -> dict:
    """Validate and normalize Wave 9 AnalogStickConfig calibration bounds."""
    _require(isinstance(raw, dict), f"{label} must be an object")
    allowed = {
        "innerDeadzone",
        "inner",
        "outerThreshold",
        "outer",
        "outerSaturation",
        "outerDeadzone",
        "responseGamma",
        "axialSnap",
        "axialDeadzone",
        "clampToUnitCircle",
    }
    unknown = sorted(set(raw) - allowed)
    _require(not unknown, f"{label} contains unknown field(s): {', '.join(unknown)}")

    inner_keys = [k for k in ("innerDeadzone", "inner") if k in raw]
    _require(len(inner_keys) == 1, f"{label} requires exactly one of innerDeadzone or inner")
    inner = _finite_number(raw[inner_keys[0]], f"{label}.{inner_keys[0]}")
    _require(0.0 <= inner < 1.0, f"{label}.{inner_keys[0]} must be in [0, 1)")

    outer_keys = [k for k in ("outerThreshold", "outer", "outerSaturation", "outerDeadzone") if k in raw]
    _require(len(outer_keys) == 1, f"{label} requires exactly one of outerThreshold, outer, outerSaturation, or outerDeadzone")
    outer = _finite_number(raw[outer_keys[0]], f"{label}.{outer_keys[0]}")
    _require(inner < outer <= 1.0, f"{label}.{outer_keys[0]} must be in (inner, 1]")

    gamma = 1.0
    if "responseGamma" in raw:
        gamma = _finite_number(raw["responseGamma"], f"{label}.responseGamma")
        _require(1.0 <= gamma <= _MAX_RESPONSE_GAMMA,
                 f"{label}.responseGamma must be in [1.0, {_MAX_RESPONSE_GAMMA}]")

    axial_snap = False
    if "axialSnap" in raw:
        _require(type(raw["axialSnap"]) is bool, f"{label}.axialSnap must be boolean")
        axial_snap = raw["axialSnap"]

    axial_deadzone = 0.0
    if "axialDeadzone" in raw:
        axial_deadzone = _finite_number(raw["axialDeadzone"], f"{label}.axialDeadzone")
        _require(0.0 <= axial_deadzone < outer, f"{label}.axialDeadzone must be in [0, outer)")

    clamp_unit = True
    if "clampToUnitCircle" in raw:
        _require(type(raw["clampToUnitCircle"]) is bool, f"{label}.clampToUnitCircle must be boolean")
        clamp_unit = raw["clampToUnitCircle"]

    return {
        "innerDeadzone": inner,
        "outerThreshold": outer,
        "axialDeadzone": axial_deadzone,
        "responseGamma": gamma,
        "axialSnap": axial_snap,
        "clampToUnitCircle": clamp_unit,
    }


def _validate_profiles(raw_profiles, action_order, action_meta, base_bindings_by_action, keyboard) -> list[dict]:
    _require(isinstance(raw_profiles, list), "profiles must be an array")
    _require(len(raw_profiles) <= _MAX_BINDING_PROFILES, f"too many profiles (max {_MAX_BINDING_PROFILES})")
    seen_names: set[str] = set()
    normalized: list[dict] = []
    for p_idx, entry in enumerate(raw_profiles):
        _require(isinstance(entry, dict) and set(entry) == {"name", "overrides"},
                 f"profiles[{p_idx}] must be an object with exact fields name and overrides")
        name = entry["name"]
        _require(
            isinstance(name, str)
            and "\0" not in name
            and len(name.encode("utf-8")) < _MAX_PROFILE_NAME_LENGTH
            and bool(_PROFILE_NAME_RE.fullmatch(name)),
            f"profiles[{p_idx}].name must match [A-Za-z0-9][A-Za-z0-9_.-]{{0,30}}",
        )
        _require(name not in seen_names, f"profiles[{p_idx}]: duplicate profile name '{name}'")
        seen_names.add(name)

        overrides = entry["overrides"]
        _require(isinstance(overrides, list) and len(overrides) > 0,
                 f"profiles[{p_idx}] ('{name}'): overrides must be a nonempty array")
        override_bindings_by_action: dict[int, list[tuple[str, tuple[str, ...]]]] = {}
        for o_idx, ov in enumerate(overrides):
            _require(isinstance(ov, dict), f"profiles[{p_idx}].overrides[{o_idx}] must be an object")
            aid = ov.get("actionId")
            _require(type(aid) is int and aid in action_meta,
                     f"profiles[{p_idx}].overrides[{o_idx}].actionId references unknown action {aid!r}")
            _require(aid not in override_bindings_by_action,
                     f"profiles[{p_idx}] ('{name}'): duplicate override for actionId {aid}")
            kind = action_meta[aid]["valueType"]
            _require(
                set(ov) <= _ACTION_CONTROL_FIELDS[kind] | {"actionId"},
                f"profiles[{p_idx}].overrides[{o_idx}] has invalid control fields for {kind} action {aid}",
            )
            ov_bindings = list(_bindings(ov, kind, keyboard))
            _require(len(ov_bindings) > 0,
                     f"profiles[{p_idx}].overrides[{o_idx}] missing bindings for actionId {aid}")
            override_bindings_by_action[aid] = ov_bindings

        occupied_by_group: dict[int, set[tuple[str, str]]] = {}
        binding_ids: set[int] = set()
        resolved_bindings: list[dict] = []
        for aid in action_order:
            meta = action_meta[aid]
            group_idx = meta["contextGroup"]
            group_name = meta["contextName"]
            occupied = occupied_by_group.setdefault(group_idx, set())
            action_bindings = override_bindings_by_action.get(aid, base_bindings_by_action[aid])
            for device, controls in action_bindings:
                _require(len(resolved_bindings) < _MAX_BINDINGS,
                         f"profiles[{p_idx}] ('{name}'): too many bindings (max {_MAX_BINDINGS})")
                for key in controls:
                    _require(
                        (device, key) not in occupied,
                        f"profiles[{p_idx}] ('{name}'): conflicting control {key} in {group_name}",
                    )
                    occupied.add((device, key))
                bid = _stable_binding_id(aid, device, controls)
                _require(bid and bid not in binding_ids,
                         f"profiles[{p_idx}] ('{name}'): duplicate stable binding ID")
                binding_ids.add(bid)
                resolved_bindings.append({
                    "bindingId": bid,
                    "actionId": aid,
                    "device": device,
                    "controls": list(controls),
                })

        normalized.append({
            "name": name,
            "overriddenActionIds": sorted(override_bindings_by_action),
            "bindings": resolved_bindings,
        })
    return normalized


def _validate_combos(raw_combos, action_meta) -> list[dict]:
    _require(isinstance(raw_combos, list), "combos must be an array")
    _require(len(raw_combos) <= _MAX_COMBO_PATTERNS, f"too many combos (max {_MAX_COMBO_PATTERNS})")
    seen_ids: set[int] = set()
    seen_names: set[str] = set()
    normalized: list[dict] = []
    for c_idx, entry in enumerate(raw_combos):
        _require(isinstance(entry, dict), f"combos[{c_idx}] must be an object")
        kind = entry.get("kind")
        _require(kind in ("chord", "sequence"), f"combos[{c_idx}].kind must be 'chord' or 'sequence'")
        allowed = {"name", "comboId", "kind", "steps", "requiredModifiers",
                   "maxStepGapMs", "maxTotalWindowMs", "consumeOnTrigger", "priority"}
        if kind == "sequence":
            allowed.add("strictOrder")
        unknown = sorted(set(entry) - allowed)
        _require(not unknown, f"combos[{c_idx}] contains unknown field(s): {', '.join(unknown)}")

        has_name = "name" in entry
        has_id = "comboId" in entry
        _require(has_name or has_id, f"combos[{c_idx}] requires name or comboId")
        name = None
        if has_name:
            name = _name(entry, f"combos[{c_idx}].name")
            _require(name not in seen_names, f"combos[{c_idx}]: duplicate combo name '{name}'")
            seen_names.add(name)
        if has_id:
            cid = entry["comboId"]
            _require(type(cid) is int and 0 < cid < 2**64, f"combos[{c_idx}].comboId must be uint64 > 0")
        else:
            cid = int.from_bytes(hashlib.sha256(f"combo:{name}".encode("utf-8")).digest()[:8], "little")
        _require(cid and cid not in seen_ids, f"combos[{c_idx}]: duplicate comboId {cid}")
        seen_ids.add(cid)

        modifiers: list[str] = []
        modifier_cpp: list[str] = []
        if "requiredModifiers" in entry:
            raw_mods = entry["requiredModifiers"]
            _require(isinstance(raw_mods, list), f"combos[{c_idx}].requiredModifiers must be an array")
            seen_mods: set[str] = set()
            for m_idx, token in enumerate(raw_mods):
                _require(isinstance(token, str) and token in _MODIFIER_MAP,
                         f"combos[{c_idx}].requiredModifiers[{m_idx}] unknown modifier {token!r}")
                canon, cpp_sym = _MODIFIER_MAP[token]
                _require(canon not in seen_mods,
                         f"combos[{c_idx}].requiredModifiers duplicate modifier '{canon}'")
                seen_mods.add(canon)
                modifiers.append(canon)
                modifier_cpp.append(cpp_sym)

        steps = entry.get("steps")
        _require(isinstance(steps, list) and 1 <= len(steps) <= _MAX_COMBO_STEPS,
                 f"combos[{c_idx}].steps must be an array of 1..{_MAX_COMBO_STEPS} action IDs")
        for s_idx, aid in enumerate(steps):
            _require(type(aid) is int and aid in action_meta,
                     f"combos[{c_idx}].steps[{s_idx}] references unknown actionId {aid!r}")
        if kind == "chord":
            _require(len(steps) >= 2 or len(modifiers) > 0,
                     f"combos[{c_idx}] chord requires at least 2 actions or a requiredModifier")
            _require(len(set(steps)) == len(steps),
                     f"combos[{c_idx}] chord cannot contain duplicate action IDs")
            max_gap_ms = entry.get("maxStepGapMs", 0)
            max_total_ms = entry.get("maxTotalWindowMs", 0)
            _require(type(max_gap_ms) is int and 0 <= max_gap_ms <= _MAX_COMBO_WINDOW_MS,
                     f"combos[{c_idx}].maxStepGapMs must be an integer in [0, {_MAX_COMBO_WINDOW_MS}]")
            _require(type(max_total_ms) is int and 0 <= max_total_ms <= _MAX_COMBO_WINDOW_MS,
                     f"combos[{c_idx}].maxTotalWindowMs must be an integer in [0, {_MAX_COMBO_WINDOW_MS}]")
            if max_gap_ms > 0 and max_total_ms > 0:
                _require(max_gap_ms <= max_total_ms,
                         f"combos[{c_idx}].maxStepGapMs ({max_gap_ms}) cannot exceed maxTotalWindowMs ({max_total_ms})")
            strict_order = False
        else:
            _require(len(steps) >= 2, f"combos[{c_idx}] sequence requires at least 2 steps")
            max_gap_ms = entry.get("maxStepGapMs", 300)
            max_total_ms = entry.get("maxTotalWindowMs", 1000)
            _require(type(max_gap_ms) is int and 1 <= max_gap_ms <= _MAX_COMBO_WINDOW_MS,
                     f"combos[{c_idx}].maxStepGapMs must be an integer in [1, {_MAX_COMBO_WINDOW_MS}]")
            _require(type(max_total_ms) is int and 1 <= max_total_ms <= _MAX_COMBO_WINDOW_MS,
                     f"combos[{c_idx}].maxTotalWindowMs must be an integer in [1, {_MAX_COMBO_WINDOW_MS}]")
            _require(max_gap_ms <= max_total_ms,
                     f"combos[{c_idx}].maxStepGapMs ({max_gap_ms}) cannot exceed maxTotalWindowMs ({max_total_ms})")
            strict_order = entry.get("strictOrder", False)
            _require(type(strict_order) is bool, f"combos[{c_idx}].strictOrder must be boolean")

        consume_on_trigger = entry.get("consumeOnTrigger", True)
        _require(type(consume_on_trigger) is bool, f"combos[{c_idx}].consumeOnTrigger must be boolean")
        priority = entry.get("priority", 0)
        _require(type(priority) is int and -(1 << 31) <= priority <= (1 << 31) - 1,
                 f"combos[{c_idx}].priority must be a signed 32-bit integer")

        normalized.append({
            "comboId": cid,
            "name": name if name is not None else f"combo_{cid}",
            "kind": kind,
            "steps": list(steps),
            "requiredModifiers": modifiers,
            "requiredModifiersCpp": modifier_cpp,
            "maxStepGapMs": max_gap_ms,
            "maxTotalWindowMs": max_total_ms,
            "strictOrder": strict_order,
            "consumeOnTrigger": consume_on_trigger,
            "priority": priority,
        })
    return normalized


def validate_project_map(obj) -> dict:
    """Validate schema-1 action map plus optional Wave 9 profiles, analogCalibration, and combos."""
    allowed_top = {"schemaVersion", "contexts", "profiles", "analogCalibration", "combos"}
    _require(
        isinstance(obj, dict)
        and {"schemaVersion", "contexts"} <= set(obj) <= allowed_top
        and type(obj["schemaVersion"]) is int
        and obj["schemaVersion"] == 1,
        "expected schemaVersion 1",
    )
    contexts = obj["contexts"]
    _require(isinstance(contexts, list) and contexts, "expected nonempty contexts")
    keyboard = _keyboard()
    actions_norm: list[dict] = []
    bindings_norm: list[dict] = []
    action_ids: set[int] = set()
    binding_ids: set[int] = set()
    groups: set[str] = set()
    action_order: list[int] = []
    action_meta: dict[int, dict] = {}
    base_bindings_by_action: dict[int, list[tuple[str, tuple[str, ...]]]] = {}
    modal_group = 0

    for index, context in enumerate(contexts, 1):
        _require(isinstance(context, dict) and set(context) == {"name", "actions"}
                 and isinstance(context["actions"], list) and context["actions"], "invalid context")
        group = _name(context)
        _require(group not in groups, f"duplicate context {group}")
        groups.add(group)
        if group == "ui_modal":
            modal_group = index
        names, occupied = set(), set()
        for row in context["actions"]:
            _require(isinstance(row, dict), "invalid action")
            name, aid, kind = _name(row), row.get("actionId"), row.get("valueType")
            _require(isinstance(kind, str) and kind in _ACTION_CONTROL_FIELDS, f"invalid fields for {name}")
            allowed_action_fields = _ACTION_CONTROL_FIELDS[kind] | {
                "actionId", "valueType", "name", "bufferTicks",
            }
            if kind in ("Axis1D", "Axis2D"):
                allowed_action_fields = allowed_action_fields | {"analogCalibration"}
            _require(set(row) <= allowed_action_fields, f"invalid fields for {name}")
            _require(type(aid) is int and 0 < aid < 2**64 and aid not in action_ids and name not in names,
                     f"invalid or duplicate action {name}")
            _require(len(actions_norm) < _MAX_ACTIONS, "too many actions")
            action_ids.add(aid)
            names.add(name)
            ticks = row.get("bufferTicks", 0)
            _require(type(ticks) is int and 0 <= ticks < 2**32, "invalid bufferTicks")
            action_cal = None
            if "analogCalibration" in row:
                action_cal = validate_analog_calibration(row["analogCalibration"], label=f"action '{name}'.analogCalibration")
            aggregate = {"Pointer": "LastChanged", "Button": "MaxMagnitude"}.get(kind, "SumClamp")
            meta_entry = {
                "actionId": aid,
                "name": name,
                "valueType": kind,
                "aggregate": aggregate,
                "bufferTicks": ticks,
                "contextGroup": index,
                "contextName": group,
                "analogCalibration": action_cal,
            }
            actions_norm.append(meta_entry)
            action_order.append(aid)
            action_meta[aid] = meta_entry
            start = len(bindings_norm)
            raw_action_bindings: list[tuple[str, tuple[str, ...]]] = []
            for device, controls in _bindings(row, kind, keyboard):
                _require(len(bindings_norm) < _MAX_BINDINGS, "too many bindings")
                for key in controls:
                    _require((device, key) not in occupied, f"conflicting control {key} in {group}")
                    occupied.add((device, key))
                binding = _stable_binding_id(aid, device, controls)
                _require(binding and binding not in binding_ids, "duplicate stable binding ID")
                binding_ids.add(binding)
                raw_action_bindings.append((device, controls))
                bindings_norm.append({
                    "bindingId": binding,
                    "actionId": aid,
                    "device": device,
                    "controls": list(controls),
                })
            _require(len(bindings_norm) > start, f"missing bindings for {name}")
            base_bindings_by_action[aid] = raw_action_bindings

    analog_calibration = None
    if "analogCalibration" in obj:
        analog_calibration = validate_analog_calibration(obj["analogCalibration"], label="analogCalibration")

    for meta_entry in actions_norm:
        kind = meta_entry["valueType"]
        if meta_entry["analogCalibration"] is not None:
            meta_entry["effectiveAnalogCalibration"] = dict(meta_entry["analogCalibration"])
        elif analog_calibration is not None and kind == "Axis2D":
            meta_entry["effectiveAnalogCalibration"] = dict(analog_calibration)
        else:
            meta_entry["effectiveAnalogCalibration"] = None

    for b in bindings_norm:
        b_cal = _effective_binding_calibration(action_meta[b["actionId"]], analog_calibration, b["device"])
        b["calibration"] = dict(b_cal) if b_cal is not None else None

    profiles = []
    if "profiles" in obj:
        profiles = _validate_profiles(obj["profiles"], action_order, action_meta, base_bindings_by_action, keyboard)
        for prof in profiles:
            for b in prof["bindings"]:
                b_cal = _effective_binding_calibration(action_meta[b["actionId"]], analog_calibration, b["device"])
                b["calibration"] = dict(b_cal) if b_cal is not None else None

    combos = []
    if "combos" in obj:
        combos = _validate_combos(obj["combos"], action_meta)

    action_calibrations = [
        {
            "actionId": a["actionId"],
            "name": a["name"],
            "config": dict(a["analogCalibration"]),
        }
        for a in actions_norm
        if a["analogCalibration"] is not None
    ]

    return {
        "schemaVersion": 1,
        "modalInputGroup": modal_group,
        "actions": actions_norm,
        "bindings": bindings_norm,
        "analogCalibration": analog_calibration,
        "actionAnalogCalibrations": action_calibrations,
        "profiles": profiles,
        "combos": combos,
    }


def compile_project_map(obj, variable: str) -> str:
    validated = validate_project_map(obj)
    actions = [
        f"{{{a['actionId']}ull, nova::input::ActionValueType::{a['valueType']}, "
        f"nova::input::AggregateMode::{a['aggregate']}, {a['bufferTicks']}u, {a['contextGroup']}u}}"
        for a in validated["actions"]
    ]
    bindings = [
        _format_binding_cpp(b["bindingId"], b["actionId"], b["device"], tuple(b["controls"]), b.get("calibration"))
        for b in validated["bindings"]
    ]
    lines = [
        "static constexpr nova::input::ActionDef projectActions[] = {",
        "    " + ",\n        ".join(actions),
        "};",
        "static constexpr nova::input::InputBinding projectBindings[] = {",
        "    " + ",\n        ".join(bindings),
        "};",
        f"{variable}.inputMappingPolicy = nova::runtime2d::RuntimeInputMappingPolicy::ExplicitRequired;",
        f"{variable}.modalInputGroup = {validated['modalInputGroup']}u;",
        f"{variable}.customActions = {{projectActions, {len(actions)}u}};",
        f"{variable}.customBindings = {{projectBindings, {len(bindings)}u}};",
    ]

    cal = validated["analogCalibration"]
    action_cals = validated["actionAnalogCalibrations"]
    profiles = validated["profiles"]
    combos = validated["combos"]
    has_extended = (cal is not None) or bool(action_cals) or bool(profiles) or bool(combos)

    if cal is not None:
        lines.append(
            f"static constexpr nova::input::AnalogStickConfig projectAnalogCalibration = "
            f"{_format_analog_stick_config_cpp(cal)};"
        )

    if has_extended:
        lines.append(
            "struct ProjectActionAnalogCalibration { nova::input::ActionId actionId; "
            "nova::input::AnalogStickConfig config; };"
        )

    if action_cals:
        action_cal_entries = [
            f"{{{entry['actionId']}ull, {_format_analog_stick_config_cpp(entry['config'])}}}"
            for entry in action_cals
        ]
        lines.extend([
            "static constexpr ProjectActionAnalogCalibration projectActionAnalogCalibrations[] = {",
            "    " + ",\n        ".join(action_cal_entries),
            "};",
        ])

    if has_extended:
        lines.append(
            "struct ProjectInputProfileDef { const char* name; "
            "nova::Span<const nova::input::InputBinding> bindings; };"
        )

    if profiles:
        profile_entries = []
        for idx, prof in enumerate(profiles):
            p_bindings = [
                _format_binding_cpp(
                    b["bindingId"], b["actionId"], b["device"], tuple(b["controls"]), b.get("calibration")
                )
                for b in prof["bindings"]
            ]
            lines.extend([
                f"static constexpr nova::input::InputBinding projectProfileBindings{idx}[] = {{",
                "    " + ",\n        ".join(p_bindings),
                "};",
            ])
            profile_entries.append(
                f"{{\"{prof['name']}\", {{projectProfileBindings{idx}, {len(p_bindings)}u}}}}"
            )
        lines.extend([
            "static constexpr ProjectInputProfileDef projectInputProfiles[] = {",
            "    " + ",\n        ".join(profile_entries),
            "};",
        ])

    if combos:
        combo_entries = []
        for combo in combos:
            kind_cpp = "nova::input::ComboKind::Chord" if combo["kind"] == "chord" else "nova::input::ComboKind::Sequence"
            steps_cpp = ", ".join(f"{aid}ull" for aid in combo["steps"])
            if combo["requiredModifiersCpp"]:
                mods_cpp = f"static_cast<uint8_t>({' | '.join(combo['requiredModifiersCpp'])})"
            else:
                mods_cpp = "nova::input::kModNone"
            gap_ns = combo["maxStepGapMs"] * 1_000_000
            total_ns = combo["maxTotalWindowMs"] * 1_000_000
            combo_entries.append(
                f"{{{combo['comboId']}ull, {kind_cpp}, {len(combo['steps'])}u, {{{steps_cpp}}}, "
                f"{mods_cpp}, {gap_ns}ull, {total_ns}ull, "
                f"{str(combo['strictOrder']).lower()}, {str(combo['consumeOnTrigger']).lower()}, {combo['priority']}}}"
            )
        lines.extend([
            "static constexpr nova::input::ComboPattern projectCombos[] = {",
            "    " + ",\n        ".join(combo_entries),
            "};",
        ])

    if has_extended:
        global_cal_expr = "projectAnalogCalibration" if cal is not None else "nova::input::AnalogStickConfig{}"
        action_cal_span = (
            f"{{projectActionAnalogCalibrations, {len(action_cals)}u}}" if action_cals else "{}"
        )
        profiles_span = f"{{projectInputProfiles, {len(profiles)}u}}" if profiles else "{}"
        combos_span = f"{{projectCombos, {len(combos)}u}}" if combos else "{}"
        lines.extend([
            "struct ProjectInputConfigDef {",
            "    bool hasGlobalAnalogCalibration;",
            "    nova::input::AnalogStickConfig globalAnalogCalibration;",
            "    nova::Span<const ProjectActionAnalogCalibration> actionAnalogCalibrations;",
            "    nova::Span<const ProjectInputProfileDef> profiles;",
            "    nova::Span<const nova::input::ComboPattern> combos;",
            "};",
            "[[maybe_unused]] static constexpr ProjectInputConfigDef projectInputConfig = {",
            f"    {str(cal is not None).lower()},",
            f"    {global_cal_expr},",
            f"    {action_cal_span},",
            f"    {profiles_span},",
            f"    {combos_span}",
            "};",
        ])

    return "\n    ".join(lines)


def export_project_input_config(obj) -> dict:
    """Export canonical, lossless JSON representation of the full validated input configuration."""
    validated = validate_project_map(obj)
    compiled_cpp = compile_project_map(obj, "cfg")
    compiled_sha = hashlib.sha256(compiled_cpp.encode("utf-8")).hexdigest()

    def _export_binding(b: dict) -> dict:
        return {
            "bindingId": str(b["bindingId"]),
            "actionId": b["actionId"],
            "device": b["device"],
            "controls": list(b["controls"]),
            "calibration": dict(b["calibration"]) if b.get("calibration") is not None else None,
        }

    return {
        "schemaVersion": 1,
        "modalInputGroup": validated["modalInputGroup"],
        "compiledCppSha256": compiled_sha,
        "analogCalibration": (
            dict(validated["analogCalibration"]) if validated["analogCalibration"] is not None else None
        ),
        "actionAnalogCalibrations": [
            {
                "actionId": entry["actionId"],
                "name": entry["name"],
                "config": dict(entry["config"]),
            }
            for entry in validated["actionAnalogCalibrations"]
        ],
        "actions": [
            {
                "actionId": a["actionId"],
                "name": a["name"],
                "valueType": a["valueType"],
                "aggregate": a["aggregate"],
                "bufferTicks": a["bufferTicks"],
                "contextGroup": a["contextGroup"],
                "contextName": a["contextName"],
                "analogCalibration": dict(a["analogCalibration"]) if a["analogCalibration"] is not None else None,
                "effectiveAnalogCalibration": (
                    dict(a["effectiveAnalogCalibration"]) if a["effectiveAnalogCalibration"] is not None else None
                ),
            }
            for a in validated["actions"]
        ],
        "bindings": [_export_binding(b) for b in validated["bindings"]],
        "profiles": [
            {
                "name": p["name"],
                "overriddenActionIds": list(p["overriddenActionIds"]),
                "bindings": [_export_binding(b) for b in p["bindings"]],
            }
            for p in validated["profiles"]
        ],
        "combos": [
            {
                "comboId": str(c["comboId"]),
                "comboIdHex": f"0x{c['comboId']:016x}",
                "name": c["name"],
                "kind": c["kind"],
                "steps": list(c["steps"]),
                "requiredModifiers": list(c["requiredModifiers"]),
                "maxStepGapMs": c["maxStepGapMs"],
                "maxTotalWindowMs": c["maxTotalWindowMs"],
                "strictOrder": c["strictOrder"],
                "consumeOnTrigger": c["consumeOnTrigger"],
                "priority": c["priority"],
            }
            for c in validated["combos"]
        ],
    }


def check_input_templates(templates_root, target):
    # A legacy renderer can otherwise produce a valid package with no map in the running host.
    required = (("web/runtime2d_main.cpp.tmpl", "{{APPLY_PROJECT_INPUT_MAP}}"),
                ("web/runtime2d_host.js.tmpl", "{{PROJECT_INPUT_MAP_SHA256}}")) if target == "web" else (
                    ("native/native_package.cpp.tmpl", "{{PREPARE_CONTENT}}"),)
    for name, marker in required:
        text = safe_join(templates_root, name, label="action map template").read_text("utf-8")
        _require(text.count(marker) == 1, f"{name} requires exactly one {marker} slot")


def project_input_code(package, assets, meta, variable):
    if "actionMapJson" not in meta:
        _require("actionMapSha256" not in meta, "orphan digest")
        return ""
    path = meta["actionMapJson"]
    entry = assets.get(f"json:{path}")
    _require(entry and entry["path"] == f"content/{path}" and entry["sha256"] == meta.get("actionMapSha256"),
             "map metadata mismatch")
    data = safe_join(package, entry["path"], label="project action map").read_bytes()
    _require(len(data) == entry["sizeBytes"] and hashlib.sha256(data).hexdigest() == entry["sha256"],
             "map content mismatch")
    parsed = json.loads(data.decode("utf-8"), object_pairs_hook=_unique, parse_constant=_reject_constant)
    expected_compiled_sha = meta.get("actionMapCompiledSha256")
    if expected_compiled_sha is not None:
        canonical_cpp = compile_project_map(parsed, "cfg")
        actual_sha = hashlib.sha256(canonical_cpp.encode("utf-8")).hexdigest()
        _require(actual_sha == expected_compiled_sha, "compiled input map digest mismatch")
        if variable == "cfg":
            return canonical_cpp
    return compile_project_map(parsed, variable)
