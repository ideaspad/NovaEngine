"""Compile schema-1 project contexts into static Runtime2D bindings (RFC-0019)."""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import re

from .path_safety import safe_join


def _require(condition, message):
    if not condition:
        raise ValueError(f"actionMapJson: {message}")


def _unique(pairs):
    result = {}
    for name, value in pairs:
        _require(name not in result, f"duplicate field {name}")
        result[name] = value
    return result


def _keyboard():
    # Share the physical-key vocabulary with the platform bridges. No OS key codes.
    try:
        header = (Path(__file__).resolve().parents[3] / "engine/input/key_codes.hpp").read_text("utf-8")
    except (OSError, UnicodeError) as exc:
        raise ValueError("actionMapJson requires the matching engine/input/key_codes.hpp") from exc
    body = header.split("enum class PhysicalKey", 1)[-1].split("};", 1)[0]
    return {key for key, number in re.findall(r"^\s*(\w+)\s*=\s*(\d+)u,", body, re.MULTILINE)
            if 0 < int(number) < 256}


def _name(obj):
    name = obj.get("name")
    _require(isinstance(name, str) and name.strip() and "\0" not in name, "missing or invalid name")
    return name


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


def compile_project_map(obj, variable: str) -> str:
    _require(isinstance(obj, dict) and set(obj) == {"schemaVersion", "contexts"}
             and type(obj["schemaVersion"]) is int and obj["schemaVersion"] == 1, "expected schemaVersion 1")
    contexts = obj["contexts"]
    _require(isinstance(contexts, list) and contexts, "expected nonempty contexts")
    keyboard = _keyboard()
    actions, bindings = [], []
    action_ids, binding_ids, groups = set(), set(), set()
    fields = {"Button": {"keys", "mouseButtons"}, "Pointer": {"mouse", "touchSlot"},
              "Axis1D": {"keys", "axes"}, "Axis2D": {"keys"}}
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
            _require(isinstance(kind, str) and kind in fields and
                     set(row) <= fields[kind] | {"actionId", "valueType", "name", "bufferTicks"},
                     f"invalid fields for {name}")
            _require(type(aid) is int and 0 < aid < 2**64 and aid not in action_ids and name not in names,
                     f"invalid or duplicate action {name}")
            _require(len(actions) < 64, "too many actions")
            action_ids.add(aid)
            names.add(name)
            ticks = row.get("bufferTicks", 0)
            _require(type(ticks) is int and 0 <= ticks < 2**32, "invalid bufferTicks")
            aggregate = {"Pointer": "LastChanged", "Button": "MaxMagnitude"}.get(kind, "SumClamp")
            actions.append(f"{{{aid}ull, nova::input::ActionValueType::{kind}, "
                           f"nova::input::AggregateMode::{aggregate}, {ticks}u, {index}u}}")
            start = len(bindings)
            for device, controls in _bindings(row, kind, keyboard):
                _require(len(bindings) < 256, "too many bindings")
                for key in controls:
                    _require((device, key) not in occupied, f"conflicting control {key} in {group}")
                    occupied.add((device, key))
                # Stable when the author reorders unrelated actions or bindings.
                identity = ":".join((str(aid), device, *controls)).encode("ascii")
                binding = int.from_bytes(hashlib.sha256(identity).digest()[:8], "little")
                _require(binding and binding not in binding_ids, "duplicate stable binding ID")
                binding_ids.add(binding)
                codes = ", ".join("nova::input::" + key if key.startswith("k") else
                                  f"nova::input::ControlCode(nova::input::PhysicalKey::{key})" for key in controls)
                bindings.append(f"{{{binding}ull, {aid}ull, nova::input::DeviceKind::{device}, {codes}}}")
            _require(len(bindings) > start, f"missing bindings for {name}")
    return "\n    ".join([
        "static constexpr nova::input::ActionDef projectActions[] = {",
        "    " + ",\n        ".join(actions), "};",
        "static constexpr nova::input::InputBinding projectBindings[] = {",
        "    " + ",\n        ".join(bindings), "};",
        f"{variable}.inputMappingPolicy = nova::runtime2d::RuntimeInputMappingPolicy::ExplicitRequired;",
        f"{variable}.modalInputGroup = {modal_group}u;",
        f"{variable}.customActions = {{projectActions, {len(actions)}u}};",
        f"{variable}.customBindings = {{projectBindings, {len(bindings)}u}};",
    ])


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
    return compile_project_map(json.loads(data.decode("utf-8"), object_pairs_hook=_unique), variable)
