"""Schema-1 action contexts, typed controls and signed-input boundaries."""
import copy
import hashlib
import json
import re
from pathlib import Path
import sys
import tempfile
import unittest

_BUILDER_DIR = str(Path(__file__).resolve().parent)
if _BUILDER_DIR not in sys.path:
    sys.path.insert(0, _BUILDER_DIR)

from nova_builder.action_map import (
    check_input_templates,
    compile_project_map,
    export_project_input_config,
    project_input_code,
    validate_analog_calibration,
    validate_project_map,
)
from nova_builder.atlas_tiles import (
    normalize_atlas_entry,
    parse_atlas_tiles,
    validate_flipbook,
    validate_nine_slice,
)
from nova_builder.native_runtime import _content
from nova_builder.pipeline import PipelineError, _cook_runtime2d_assets, _validate_atlas_manifest
from nova_builder.scaffold import _render_actions_json


def button(action_id=2, keys=("ShiftLeft", "Space")):
    return dict(actionId=action_id, name=f"button{action_id}", valueType="Button", keys=list(keys), bufferTicks=4)


def project():
    return dict(schemaVersion=1, contexts=[
        dict(name="gameplay", actions=[
            dict(actionId=1, name="move", valueType="Axis2D", keys=dict(
                posX=["KeyD", "ArrowRight"], negX=["KeyA", "ArrowLeft"],
                negY=["KeyW", "ArrowUp"], posY=["KeyS", "ArrowDown"])),
            button(), dict(button(3, ["KeyJ"]), mouseButtons=["MouseLeft"]),
            dict(actionId=6, name="aim", valueType="Pointer", mouse="HoverAndButtons"),
            dict(actionId=7, name="zoom", valueType="Axis1D", keys=dict(pos=["Equal"], neg=["Minus"]),
                 axes=["MouseWheelY"]),
            dict(actionId=11, name="moveTouch", valueType="Pointer", touchSlot=0),
            dict(actionId=12, name="fireTouch", valueType="Pointer", touchSlot=9),
        ]),
        dict(name="ui_modal", actions=[button(101, ["Space", "Enter"])]),
    ])


class ProjectInputMapTests(unittest.TestCase):
    def test_generated_axes_modal_and_stable_bindings(self):
        value = project()
        code = compile_project_map(value, "cfg")
        for text in ("cfg.modalInputGroup = 2u;", "PhysicalKey::ShiftLeft", "PhysicalKey::ArrowRight",
                     "kTouchSlotBase + 0u", "kTouchSlotBase + 9u", "kMouseWheelY", "kMouseHoverAndButtons",
                     "PhysicalKey::MouseLeft", "AggregateMode::LastChanged", "RuntimeInputMappingPolicy::ExplicitRequired"):
            self.assertIn(text, code)
        self.assertEqual(code.count("PhysicalKey::Space"), 2)
        self.assertEqual(code.count("7ull, nova::input::DeviceKind::"), 2)
        self.assertLess(code.index("PhysicalKey::KeyW"), code.index("PhysicalKey::KeyS"))
        self.assertLess(code.index("PhysicalKey::Equal"), code.index("PhysicalKey::Minus"))
        value["contexts"][0]["actions"].reverse()
        value["contexts"][0]["actions"][1]["name"] = '"}; #error'
        changed = compile_project_map(value, "cfg")
        self.assertNotIn("#error", changed)
        for token in ("KeyD", "ShiftLeft", "kTouchSlotBase"):
            self.assertCountEqual([line.strip().rstrip(",") for line in changed.splitlines() if token in line],
                             [line.strip().rstrip(",") for line in code.splitlines() if token in line])

    def test_android_and_web_share_the_project_keyboard_codes(self):
        root = Path(__file__).resolve().parents[2]
        native = (root / "engine/input/key_codes.hpp").read_text(encoding="utf-8")
        android = (root / "templates/android/GameActivity.java.tmpl").read_text(encoding="utf-8")
        web = (root / "templates/web/runtime2d_host.js.tmpl").read_text(encoding="utf-8")
        key_ids = dict(re.findall(r"^\s*(\w+)\s*=\s*(\d+)u,", native, re.MULTILINE))
        android_keys = re.findall(r"case KeyEvent\.KEYCODE_(\w+):\s*code\s*=\s*(\d+);", android)
        self.assertEqual(len(android_keys), len(dict(android_keys)))
        web_keys = dict(re.findall(r"^\s*(\w+):\s*(\d+),", web, re.MULTILINE))
        for name, os_key in (
            ("ShiftLeft", "SHIFT_LEFT"), ("ShiftRight", "SHIFT_RIGHT"),
            ("ControlLeft", "CTRL_LEFT"), ("ControlRight", "CTRL_RIGHT"),
            ("Equal", "EQUALS"), ("Minus", "MINUS"), ("Space", "SPACE"),
            ("Enter", "ENTER"), ("NumpadEnter", "NUMPAD_ENTER"),
            ("ArrowDown", "DPAD_DOWN"), ("Tab", "TAB"), ("Escape", "ESCAPE"),
        ):
            with self.subTest(key=name):
                self.assertEqual(dict(android_keys)[os_key], key_ids[name])
                self.assertEqual(web_keys[name], key_ids[name])

    def test_invalid_controls_and_conflicts(self):
        for i, override in [
            (0, dict(keys=dict(posX=["KeyD"], negX=["KeyA"], negY=["KeyW"], posY=["KeyS", "KeyQ"]))),
            (0, dict(keys=dict(posX=["KeyD"], negX=["KeyA"], posY=["KeyS"]))),
            (1, dict(keys=["KeyA"])), (1, dict(keys=["ShiftLeft", "ShiftLeft"])),
            (1, dict(actionId=True)), (1, dict(actionId=1 << 64)), (1, dict(actionId=101)),
            (1, dict(valueType=[])), (1, dict(keys=["Shift"])), (1, dict(keys=["MouseLeft"])),
            (1, dict(bufferTicks=-1)), (1, dict(bufferTicks=True)), (1, dict(bufferTicks=2**32)),
            (1, dict(keys=[])), (1, dict(unknown=True)), (1, dict(keys=["ShiftLeft); #error"])),
            (2, dict(mouseButtons=["MouseWheel"])), (3, dict(touchSlot=0)), (3, dict(mouse="Hover")),
            (4, dict(axes=["MouseWheelX"])), (4, dict(axes=["MouseWheelY"]*2)),
            (5, dict(touchSlot=-1)), (5, dict(touchSlot=True)), (5, dict(touchSlot=10)), (5, dict(touchSlot=9)),
        ]:
            value = project()
            value["contexts"][0]["actions"][i].update(override)
            with self.subTest(i=i, override=override), self.assertRaises(ValueError):
                compile_project_map(value, "cfg")

    def test_schema_and_limits(self):
        for obj in (None, {}, dict(project(), schemaVersion=True), dict(project(), contexts=[]),
                    dict(project(), contexts=[{}]), dict(project(), contexts=project()["contexts"] * 2)):
            with self.assertRaises(ValueError):
                compile_project_map(obj, "cfg")
        contexts = [dict(name=f"context{i}", actions=[button(i+1, ["KeyA", "KeyB", "KeyC", "KeyD"])])
                    for i in range(64)]
        data = dict(schemaVersion=1, contexts=contexts)
        text = compile_project_map(data, "cfg")
        self.assertIn("projectActions, 64u", text)
        self.assertIn("projectBindings, 256u", text)
        contexts[0]["actions"][0]["keys"].append("KeyX")
        with self.assertRaisesRegex(ValueError, "bindings"):
            compile_project_map(data, "cfg")
        contexts[0]["actions"][0]["keys"].pop()
        contexts.append(dict(name="extra", actions=[button(65)]))
        with self.assertRaisesRegex(ValueError, "actions"):
            compile_project_map(data, "cfg")

    def test_map_identity_and_all_native_consumers(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "content").mkdir()
            assets = {}
            meta = dict(initialLevelId=1, initialSceneName="a", initialLocale="zh-Hans")

            def add(key, name, data):
                sha = hashlib.sha256(data).hexdigest()
                (root / name).write_bytes(data)
                assets[key] = dict(path=name, sha256=sha, sizeBytes=len(data))
                return sha

            add("uiRml", "a.rml", b"<rml/>")
            add("uiRcss", "a.rcss", b"body {}")
            self.assertEqual(project_input_code(root, assets, meta, "cfg"), "")
            self.assertNotIn("customActions", _content(root, assets, meta, b"a", b"b")["PREPARE_CONTENT"])
            meta["actionMapJson"] = "map.json"
            meta["actionMapSha256"] = add("json:map.json", "content/map.json", json.dumps(project()).encode())
            code = project_input_code(root, assets, meta, "cfg")
            for target in ("windows", "android", "ios"):
                with self.subTest(target=target):
                    native = _content(root, assets, meta, b"a", b"b", presentation={"TARGET": target})
                    self.assertIn(code.replace("cfg.", "config."), native["PREPARE_CONTENT"])
            other = copy.deepcopy(project())
            other["contexts"][0]["actions"][1]["keys"][0] = "ShiftRight"
            (root / "content/map.json").write_text(json.dumps(other), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "content mismatch"):
                project_input_code(root, assets, meta, "cfg")
            add("json:map.json", "content/map.json", json.dumps(other).encode())
            with self.assertRaisesRegex(ValueError, "metadata mismatch"):
                project_input_code(root, assets, meta, "cfg")
            meta["actionMapSha256"] = add("json:map.json", "content/map.json", b'{"a":1,"a":2}')
            with self.assertRaisesRegex(ValueError, "duplicate"):
                project_input_code(root, assets, meta, "cfg")

    def test_old_template_cannot_silently_discard_the_map(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            files = {
                "web/runtime2d_main.cpp.tmpl": "{{APPLY_PROJECT_INPUT_MAP}}",
                "web/runtime2d_host.js.tmpl": "{{PROJECT_INPUT_MAP_SHA256}}",
                "native/native_package.cpp.tmpl": "{{PREPARE_CONTENT}}",
            }
            for name, slot in files.items():
                (root / name).parent.mkdir(exist_ok=True)
                (root / name).write_text(slot, encoding="utf-8")
            for name, slot in files.items():
                target = "web" if name.startswith("web/") else "windows"
                check_input_templates(root, target)
                for malformed in ("legacy", slot + slot):
                    (root / name).write_text(malformed, encoding="utf-8")
                    with self.subTest(name=name, malformed=malformed), self.assertRaisesRegex(ValueError, "slot"):
                        check_input_templates(root, target)
                (root / name).write_text(slot, encoding="utf-8")

    def test_stage04_checks_sources_and_metadata(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            content = root / "content"
            content.mkdir()
            config = dict(simulationMode="script-driven", entryScript="play.das", uiRml="a.rml", uiRcss="a.rcss",
                          runtime2d={"actionMapJson": "map.json"})
            payloads = {"play.das": b"options gen2\n[export]\ndef on_step(var ctx : Runtime2DStepCtx) {}\n",
                        "a.rml": b"<rml><body>ok</body></rml>", "a.rcss": b"body { color: #fff; }",
                        "map.json": json.dumps(project()).encode()}
            deps = {k: root / k for k in payloads}
            hashes = {k: hashlib.sha256(v).hexdigest() for k, v in payloads.items()}
            for name, value in payloads.items():
                deps[name].write_bytes(value)

            def cook(cfg=config, mode="interpreter"):
                return _cook_runtime2d_assets(cfg, deps, hashes, content, dynamic_script_allowed=mode=="interpreter",
                                               web_script_profile=mode)

            for mode in ("interpreter", "nano-aot"):
                meta, assets, _, _ = cook(mode=mode)
                self.assertEqual(meta["actionMapSha256"], hashes["map.json"])
                self.assertEqual(meta["actionMapJson"], "map.json")
                self.assertIn("ShiftLeft", project_input_code(root, assets, meta, "cfg"))
                for f in content.rglob("*"):
                    if f.is_file():
                        f.unlink()
            for bad in (None, "absent.json", "../map.json", "a.rml", [], ""):
                with self.subTest(bad=bad), self.assertRaises(PipelineError) as failure:
                    cook(dict(config, runtime2d={"actionMapJson": bad}))
                self.assertEqual(failure.exception.code, "invalid_runtime2d_assets")
            deps["map.json"].write_bytes(b'{"schemaVersion":1,"schemaVersion":1,"contexts":[]}')
            with self.assertRaises(PipelineError) as failure:
                cook()
            self.assertEqual(failure.exception.code, "source_changed")
            hashes["map.json"] = hashlib.sha256(deps["map.json"].read_bytes()).hexdigest()
            with self.assertRaisesRegex(PipelineError, "duplicate"):
                cook()


class Wave9InputSchemaTests(unittest.TestCase):
    def test_valid_profiles_analog_and_combos_compile_and_cook(self):
        doc = project()
        doc["contexts"][0]["actions"][0]["analogCalibration"] = {
            "innerDeadzone": 0.12,
            "outerThreshold": 0.92,
            "responseGamma": 1.75,
            "axialSnap": True,
        }
        doc["analogCalibration"] = {
            "innerDeadzone": 0.15,
            "outerThreshold": 0.95,
            "axialDeadzone": 0.08,
            "responseGamma": 2.0,
            "axialSnap": True,
            "clampToUnitCircle": True,
        }
        doc["profiles"] = [
            {
                "name": "left_handed",
                "overrides": [
                    {"actionId": 2, "keys": ["KeyL", "KeyP"]},
                    {"actionId": 101, "keys": ["KeyL", "Enter"]},
                ],
            },
            {
                "name": "swapped-buttons.v1",
                "overrides": [
                    {"actionId": 2, "keys": ["KeyJ"]},
                    {"actionId": 3, "keys": ["ShiftLeft"], "mouseButtons": ["MouseRight"]},
                ],
            },
        ]
        doc["combos"] = [
            {
                "name": "super_burst",
                "kind": "chord",
                "steps": [2, 3],
                "requiredModifiers": ["Shift", "Control"],
                "maxStepGapMs": 80,
                "maxTotalWindowMs": 120,
                "priority": 10,
            },
            {
                "name": "mod_single_chord",
                "kind": "chord",
                "steps": [3],
                "requiredModifiers": ["Alt"],
            },
            {
                "comboId": 77,
                "name": "dash_double_tap",
                "kind": "sequence",
                "steps": [2, 2, 3],
                "maxStepGapMs": 250,
                "maxTotalWindowMs": 600,
                "strictOrder": True,
                "consumeOnTrigger": False,
                "priority": -5,
            },
        ]

        validated = validate_project_map(doc)
        self.assertEqual(validated["analogCalibration"]["innerDeadzone"], 0.15)
        self.assertEqual(validated["analogCalibration"]["outerThreshold"], 0.95)
        self.assertEqual(validated["analogCalibration"]["responseGamma"], 2.0)
        self.assertTrue(validated["analogCalibration"]["axialSnap"])
        self.assertEqual(validated["actions"][0]["analogCalibration"]["innerDeadzone"], 0.12)
        self.assertEqual([p["name"] for p in validated["profiles"]], ["left_handed", "swapped-buttons.v1"])
        self.assertEqual(validated["combos"][0]["requiredModifiers"], ["Shift", "Ctrl"])
        self.assertEqual(validated["combos"][2]["comboId"], 77)

        code = compile_project_map(doc, "cfg")
        for snippet in (
            "nova::input::AnalogStickConfig projectAnalogCalibration = {0.15f, 0.95f, 0.08f, 2.0f, true, true};",
            "projectProfileBindings0",
            "projectProfileBindings1",
            '"left_handed"',
            '"swapped-buttons.v1"',
            "nova::input::ComboPattern projectCombos[]",
            "nova::input::ComboKind::Chord",
            "nova::input::ComboKind::Sequence",
            "nova::input::kModShift | nova::input::kModCtrl",
            "250000000ull, 600000000ull, true, false, -5",
        ):
            self.assertIn(snippet, code)

        # Ensure Stage 04 asset cooking accepts the upgraded Wave 9 action map end-to-end.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            content = root / "content"
            content.mkdir()
            payloads = {
                "play.das": b"options gen2\n[export]\ndef on_step(var ctx : Runtime2DStepCtx) {}\n",
                "a.rml": b"<rml><body>ok</body></rml>",
                "a.rcss": b"body { color: #fff; }",
                "map.json": json.dumps(doc).encode("utf-8"),
            }
            deps = {k: root / k for k in payloads}
            hashes = {k: hashlib.sha256(v).hexdigest() for k, v in payloads.items()}
            for name, raw in payloads.items():
                deps[name].write_bytes(raw)
            config = dict(
                simulationMode="script-driven",
                entryScript="play.das",
                uiRml="a.rml",
                uiRcss="a.rcss",
                runtime2d={"actionMapJson": "map.json"},
            )
            meta, assets, _, _ = _cook_runtime2d_assets(
                config, deps, hashes, content, dynamic_script_allowed=True, web_script_profile="interpreter"
            )
            self.assertIn("projectCombos", project_input_code(root, assets, meta, "cfg"))

    def test_invalid_profiles_rejected_fail_closed(self):
        cases = [
            ("not_list", {"name": "p1"}, "array"),
            ("too_many", [
                {"name": f"p{i}", "overrides": [{"actionId": 2, "keys": ["KeyP"]}]} for i in range(9)
            ], "max 8"),
            ("bad_name_empty", [{"name": "", "overrides": [{"actionId": 2, "keys": ["KeyP"]}]}], "name"),
            ("bad_name_injection", [{"name": 'a"}; #error', "overrides": [{"actionId": 2, "keys": ["KeyP"]}]}], "name"),
            ("bad_name_too_long", [{"name": "a" * 32, "overrides": [{"actionId": 2, "keys": ["KeyP"]}]}], "name"),
            ("duplicate_profile_name", [
                {"name": "alt", "overrides": [{"actionId": 2, "keys": ["KeyP"]}]},
                {"name": "alt", "overrides": [{"actionId": 2, "keys": ["KeyO"]}]},
            ], "duplicate profile name"),
            ("empty_overrides", [{"name": "alt", "overrides": []}], "nonempty"),
            ("unknown_action_id", [{"name": "alt", "overrides": [{"actionId": 999, "keys": ["KeyP"]}]}], "unknown action"),
            ("bool_action_id", [{"name": "alt", "overrides": [{"actionId": True, "keys": ["KeyP"]}]}], "unknown action"),
            ("duplicate_action_override", [
                {"name": "alt", "overrides": [
                    {"actionId": 2, "keys": ["KeyP"]},
                    {"actionId": 2, "keys": ["KeyO"]},
                ]}
            ], "duplicate override"),
            ("wrong_field_for_action_type", [
                {"name": "alt", "overrides": [{"actionId": 2, "touchSlot": 1}]}
            ], "invalid control fields"),
            ("duplicate_key_within_override", [
                {"name": "alt", "overrides": [{"actionId": 2, "keys": ["KeyP", "KeyP"]}]}
            ], "conflicting control"),
            ("conflict_with_base_action_in_same_context", [
                {"name": "alt", "overrides": [{"actionId": 2, "keys": ["KeyA"]}]}
            ], "conflicting control KeyA in gameplay"),
            ("conflict_between_two_overrides_in_same_context", [
                {"name": "alt", "overrides": [
                    {"actionId": 2, "keys": ["KeyP"]},
                    {"actionId": 3, "keys": ["KeyP"]},
                ]}
            ], "conflicting control KeyP in gameplay"),
            ("extra_profile_field", [
                {"name": "alt", "overrides": [{"actionId": 2, "keys": ["KeyP"]}], "extra": 1}
            ], "exact fields"),
        ]
        for label, profiles, pattern in cases:
            doc = project()
            doc["profiles"] = profiles
            with self.subTest(case=label), self.assertRaisesRegex(ValueError, pattern):
                compile_project_map(doc, "cfg")

    def test_analog_calibration_bounds_and_aliases(self):
        # Canonical boundary values and alias normalization.
        norm = validate_analog_calibration({"inner": 0, "outer": 1})
        self.assertEqual(norm, {
            "innerDeadzone": 0.0,
            "outerThreshold": 1.0,
            "axialDeadzone": 0.0,
            "responseGamma": 1.0,
            "axialSnap": False,
            "clampToUnitCircle": True,
        })
        norm2 = validate_analog_calibration({
            "innerDeadzone": 0.2,
            "outerSaturation": 0.9,
            "responseGamma": 16.0,
            "axialSnap": True,
            "axialDeadzone": 0.1,
            "clampToUnitCircle": False,
        })
        self.assertEqual(norm2["outerThreshold"], 0.9)
        self.assertTrue(norm2["axialSnap"])
        self.assertFalse(norm2["clampToUnitCircle"])

        invalid_cases = [
            ("not_dict", []),
            ("unknown_key", {"innerDeadzone": 0.1, "outerThreshold": 0.9, "bogus": 1}),
            ("missing_inner", {"outerThreshold": 0.9}),
            ("duplicate_inner_alias", {"inner": 0.1, "innerDeadzone": 0.1, "outerThreshold": 0.9}),
            ("missing_outer", {"innerDeadzone": 0.1}),
            ("duplicate_outer_alias", {"innerDeadzone": 0.1, "outer": 0.9, "outerThreshold": 0.9}),
            ("inner_negative", {"innerDeadzone": -0.01, "outerThreshold": 0.9}),
            ("inner_one", {"innerDeadzone": 1.0, "outerThreshold": 1.0}),
            ("inner_nan", {"innerDeadzone": float("nan"), "outerThreshold": 0.9}),
            ("inner_bool", {"innerDeadzone": False, "outerThreshold": 0.9}),
            ("outer_equal_inner", {"innerDeadzone": 0.5, "outerThreshold": 0.5}),
            ("outer_below_inner", {"innerDeadzone": 0.5, "outerThreshold": 0.4}),
            ("outer_above_one", {"innerDeadzone": 0.1, "outerThreshold": 1.01}),
            ("outer_inf", {"innerDeadzone": 0.1, "outerThreshold": float("inf")}),
            ("gamma_below_one", {"innerDeadzone": 0.1, "outerThreshold": 0.9, "responseGamma": 0.99}),
            ("gamma_above_max", {"innerDeadzone": 0.1, "outerThreshold": 0.9, "responseGamma": 16.1}),
            ("gamma_bool", {"innerDeadzone": 0.1, "outerThreshold": 0.9, "responseGamma": True}),
            ("axial_snap_not_bool", {"innerDeadzone": 0.1, "outerThreshold": 0.9, "axialSnap": 1}),
            ("axial_deadzone_negative", {"innerDeadzone": 0.1, "outerThreshold": 0.9, "axialDeadzone": -0.05}),
            ("axial_deadzone_ge_outer", {"innerDeadzone": 0.1, "outerThreshold": 0.9, "axialDeadzone": 0.9}),
            ("clamp_not_bool", {"innerDeadzone": 0.1, "outerThreshold": 0.9, "clampToUnitCircle": "yes"}),
        ]
        for label, raw in invalid_cases:
            doc = project()
            doc["analogCalibration"] = raw
            with self.subTest(case=label), self.assertRaises(ValueError):
                compile_project_map(doc, "cfg")

        # Per-action analogCalibration rejected on non-axis actions.
        doc = project()
        doc["contexts"][0]["actions"][1]["analogCalibration"] = {"innerDeadzone": 0.1, "outerThreshold": 0.9}
        with self.assertRaisesRegex(ValueError, "invalid fields"):
            compile_project_map(doc, "cfg")

    def test_invalid_combos_rejected_fail_closed(self):
        cases = [
            ("not_list", {}, "array"),
            ("too_many", [
                {"name": f"c{i}", "kind": "chord", "steps": [2, 3]} for i in range(33)
            ], "max 32"),
            ("missing_identity", [{"kind": "chord", "steps": [2, 3]}], "name or comboId"),
            ("bad_kind", [{"name": "c", "kind": "hold", "steps": [2, 3]}], "chord.*sequence"),
            ("unknown_action_in_chord", [{"name": "c", "kind": "chord", "steps": [2, 999]}], "unknown actionId"),
            ("unknown_action_in_sequence", [{"name": "c", "kind": "sequence", "steps": [2, 888]}], "unknown actionId"),
            ("empty_steps", [{"name": "c", "kind": "sequence", "steps": []}], "steps"),
            ("too_many_steps", [{"name": "c", "kind": "sequence", "steps": [2] * 9}], "1..8"),
            ("single_action_chord_without_mod", [{"name": "c", "kind": "chord", "steps": [2]}], "2 actions or a requiredModifier"),
            ("duplicate_chord_action", [{"name": "c", "kind": "chord", "steps": [2, 2]}], "duplicate action"),
            ("single_step_sequence", [{"name": "c", "kind": "sequence", "steps": [2]}], "at least 2 steps"),
            ("seq_gap_zero", [
                {"name": "c", "kind": "sequence", "steps": [2, 3], "maxStepGapMs": 0, "maxTotalWindowMs": 500}
            ], "maxStepGapMs"),
            ("seq_gap_exceeds_total", [
                {"name": "c", "kind": "sequence", "steps": [2, 3], "maxStepGapMs": 600, "maxTotalWindowMs": 400}
            ], "cannot exceed maxTotalWindowMs"),
            ("seq_total_bool", [
                {"name": "c", "kind": "sequence", "steps": [2, 3], "maxStepGapMs": 100, "maxTotalWindowMs": True}
            ], "maxTotalWindowMs"),
            ("chord_strict_order_disallowed", [
                {"name": "c", "kind": "chord", "steps": [2, 3], "strictOrder": True}
            ], "unknown field"),
            ("unknown_modifier", [
                {"name": "c", "kind": "chord", "steps": [2], "requiredModifiers": ["Hyper"]}
            ], "unknown modifier"),
            ("duplicate_modifier_alias", [
                {"name": "c", "kind": "chord", "steps": [2], "requiredModifiers": ["Ctrl", "Control"]}
            ], "duplicate modifier"),
            ("duplicate_combo_name", [
                {"name": "dup", "kind": "chord", "steps": [2, 3]},
                {"name": "dup", "kind": "sequence", "steps": [2, 3]},
            ], "duplicate combo name"),
            ("duplicate_combo_id", [
                {"comboId": 5, "kind": "chord", "steps": [2, 3]},
                {"comboId": 5, "kind": "sequence", "steps": [2, 3]},
            ], "duplicate comboId"),
            ("bad_priority_bool", [
                {"name": "c", "kind": "chord", "steps": [2, 3], "priority": True}
            ], "priority"),
        ]
        for label, combos, pattern in cases:
            doc = project()
            doc["combos"] = combos
            with self.subTest(case=label), self.assertRaisesRegex(ValueError, pattern):
                compile_project_map(doc, "cfg")


class AtlasMetadataTests(unittest.TestCase):
    def test_valid_nineslice_and_flipbook_normalization_and_parse_compat(self):
        texture = {
            "textureAssetId": 1001,
            "path": "sprites/ui_atlas.png",
            "width": 128,
            "height": 64,
            "premultiplied": False,
            "nineSlice": [8, 8, 8, 8],
            "flipbook": {"cols": 4, "rows": 2, "fps": 12},
            "tiles": [
                {
                    "index": 10,
                    "x": 64,
                    "y": 0,
                    "w": 64,
                    "h": 64,
                    "flipbook": {"cols": 4, "rows": 4, "frameCount": 14, "fps": 24, "loop": False},
                },
                {
                    "index": 2,
                    "x": 0,
                    "y": 0,
                    "w": 32,
                    "h": 16,
                    "u0": 0.0,
                    "v0": 0.0,
                    "u1": 0.25,
                    "v1": 0.25,
                    "nineSlice": [16, 8, 16, 8],
                },
            ],
        }
        # Existing 5-tuple contract remains 100% preserved and sorted by index.
        self.assertEqual(parse_atlas_tiles(texture), [(2, 0, 0, 32, 16), (10, 64, 0, 64, 64)])

        norm = normalize_atlas_entry(texture)
        self.assertEqual(norm["nineSlice"], [8, 8, 8, 8])
        self.assertEqual(norm["flipbook"], {"cols": 4, "rows": 2, "frameCount": 8, "fps": 12.0, "loop": True})
        self.assertEqual([t["index"] for t in norm["tiles"]], [2, 10])
        self.assertEqual(norm["tiles"][0]["nineSlice"], [16, 8, 16, 8])
        self.assertEqual(norm["tiles"][0]["u1"], 0.25)
        self.assertNotIn("flipbook", norm["tiles"][0])
        self.assertEqual(norm["tiles"][1]["flipbook"], {
            "cols": 4, "rows": 4, "frameCount": 14, "fps": 24.0, "loop": False,
        })
        self.assertEqual(norm["tiles"][1]["u0"], 0.5)
        self.assertEqual(norm["tiles"][1]["u1"], 1.0)
        self.assertNotIn("nineSlice", norm["tiles"][1])

        # Stage 04 _validate_atlas_manifest accepts texture + tile nineSlice/flipbook metadata.
        _validate_atlas_manifest(
            "atlas.json",
            {"schemaVersion": 1, "textures": [texture]},
            {"sprites/ui_atlas.png": (128, 64)},
        )

    def test_invalid_nineslice_margins_fail_closed_with_diagnostics(self):
        base_tex = {"width": 64, "height": 32}
        invalid_tile_cases = [
            ("wrong_type", {"left": 1, "top": 1, "right": 1, "bottom": 1}, r"tiles\[0\]\.nineSlice"),
            ("short_list", [4, 4, 4], r"tiles\[0\]\.nineSlice"),
            ("long_list", [4, 4, 4, 4, 0], r"tiles\[0\]\.nineSlice"),
            ("negative_margin", [-1, 0, 0, 0], r"tiles\[0\]\.nineSlice\[0\] \(left\)"),
            ("float_margin", [0, 2.0, 0, 0], r"tiles\[0\]\.nineSlice\[1\] \(top\)"),
            ("bool_margin", [0, 0, True, 0], r"tiles\[0\]\.nineSlice\[2\] \(right\)"),
            ("horizontal_overflow", [17, 0, 16, 0], r"tiles\[0\]\.nineSlice horizontal margins.*33.*exceed.*32"),
            ("vertical_overflow", [0, 10, 0, 7], r"tiles\[0\]\.nineSlice vertical margins.*17.*exceed.*16"),
        ]
        for label, margins, pattern in invalid_tile_cases:
            tex = dict(base_tex, tiles=[{"index": 0, "x": 0, "y": 0, "w": 32, "h": 16, "nineSlice": margins}])
            with self.subTest(case=label), self.assertRaisesRegex(ValueError, pattern):
                parse_atlas_tiles(tex)

        # Texture-level nineSlice out-of-bounds also fails closed through _validate_atlas_manifest.
        bad_manifest = {
            "schemaVersion": 1,
            "textures": [{
                "textureAssetId": 1,
                "path": "panel.png",
                "width": 32,
                "height": 32,
                "nineSlice": [20, 4, 13, 4],
            }],
        }
        with self.assertRaises(PipelineError) as exc:
            _validate_atlas_manifest("atlas.json", bad_manifest, {"panel.png": (32, 32)})
        self.assertEqual(exc.exception.code, "invalid_runtime2d_assets")
        self.assertIn("textures[0].nineSlice", str(exc.exception))

        # Direct boundary check.
        self.assertEqual(validate_nine_slice([0, 0, 0, 0], 1, 1), [0, 0, 0, 0])
        self.assertEqual(validate_nine_slice([1, 0, 0, 1], 1, 1), [1, 0, 0, 1])

    def test_invalid_flipbook_metadata_fails_closed_with_diagnostics(self):
        base_tex = {"width": 64, "height": 64}
        invalid_cases = [
            ("not_dict", [4, 4], r"tiles\[0\]\.flipbook must be an object"),
            ("unknown_field", {"cols": 2, "rows": 2, "stride": 1}, r"tiles\[0\]\.flipbook.*unknown field"),
            ("cols_zero", {"cols": 0, "rows": 2}, r"tiles\[0\]\.flipbook\.cols"),
            ("cols_bool", {"cols": True, "rows": 2}, r"tiles\[0\]\.flipbook\.cols"),
            ("rows_negative", {"cols": 2, "rows": -1}, r"tiles\[0\]\.flipbook\.rows"),
            ("frame_count_zero", {"cols": 2, "rows": 2, "frameCount": 0}, r"tiles\[0\]\.flipbook\.frameCount"),
            ("frame_count_overflow", {"cols": 2, "rows": 3, "frameCount": 7}, r"tiles\[0\]\.flipbook\.frameCount.*\[1, 6\]"),
            ("frame_count_bool", {"cols": 2, "rows": 2, "frameCount": True}, r"tiles\[0\]\.flipbook\.frameCount"),
            ("fps_negative", {"cols": 2, "rows": 2, "fps": -0.1}, r"tiles\[0\]\.flipbook\.fps"),
            ("fps_nan", {"cols": 2, "rows": 2, "fps": float("nan")}, r"tiles\[0\]\.flipbook\.fps"),
            ("fps_inf", {"cols": 2, "rows": 2, "fps": float("inf")}, r"tiles\[0\]\.flipbook\.fps"),
            ("fps_bool", {"cols": 2, "rows": 2, "fps": True}, r"tiles\[0\]\.flipbook\.fps"),
            ("loop_int", {"cols": 2, "rows": 2, "loop": 1}, r"tiles\[0\]\.flipbook\.loop"),
            ("loop_str", {"cols": 2, "rows": 2, "loop": "true"}, r"tiles\[0\]\.flipbook\.loop"),
        ]
        for label, fb, pattern in invalid_cases:
            tex = dict(base_tex, tiles=[{"index": 0, "x": 0, "y": 0, "w": 64, "h": 64, "flipbook": fb}])
            with self.subTest(case=label), self.assertRaisesRegex(ValueError, pattern):
                parse_atlas_tiles(tex)

        # Direct normalization & unknown tile field fail-closed check.
        self.assertEqual(
            validate_flipbook({"cols": 3, "rows": 2, "fps": 0, "loop": False}),
            {"cols": 3, "rows": 2, "frameCount": 6, "fps": 0.0, "loop": False},
        )
        with self.assertRaisesRegex(ValueError, r"tiles\[0\].*unknown field"):
            parse_atlas_tiles(dict(base_tex, tiles=[{"index": 0, "x": 0, "y": 0, "w": 16, "h": 16, "nine_slice": [1, 1, 1, 1]}]))


class Core01InputExportTests(unittest.TestCase):
    """CORE-01 regression coverage: per-action calibration, 64-bit combos, profiles, gamepad & fail-closed checks."""

    def test_core01_counterexample_move_inner_deadzone_012_vs_032(self):
        doc_012 = _render_actions_json()
        validated_012 = validate_project_map(doc_012)
        self.assertEqual(len(validated_012["combos"]), 1)
        combo = validated_012["combos"][0]
        self.assertEqual(combo["name"], "dash_strike")
        self.assertEqual(combo["comboId"], 9337575035492887576)
        self.assertEqual(hex(combo["comboId"]), "0x8195bb05ae1bec18")
        self.assertGreater(combo["comboId"], 0xFFFFFFFF)
        self.assertTrue(combo["consumeOnTrigger"])
        self.assertEqual(combo["maxStepGapMs"], 120)
        self.assertEqual(combo["maxTotalWindowMs"], 180)

        cpp_012 = compile_project_map(doc_012, "cfg")
        self.assertEqual(cpp_012, compile_project_map(doc_012, "cfg"))
        exported_012 = export_project_input_config(doc_012)

        doc_032 = copy.deepcopy(doc_012)
        doc_032["contexts"][0]["actions"][0]["analogCalibration"]["innerDeadzone"] = 0.32
        cpp_032 = compile_project_map(doc_032, "cfg")
        self.assertEqual(cpp_032, compile_project_map(doc_032, "cfg"))
        exported_032 = export_project_input_config(doc_032)

        # Exact CORE-01 counterexample: 0.12 vs 0.32 MUST produce distinct generated artifacts.
        self.assertNotEqual(cpp_012, cpp_032)
        self.assertNotEqual(exported_012["compiledCppSha256"], exported_032["compiledCppSha256"])

        # Never silently discard via legacy (void) dead-constant suppressions.
        for dead_drop in ("(void)projectAnalogCalibration;", "(void)projectInputProfiles;", "(void)projectCombos;"):
            self.assertNotIn(dead_drop, cpp_012)
            self.assertNotIn(dead_drop, cpp_032)

        # Per-action analogCalibration reflected in both InputBinding::calibration and projectActionAnalogCalibrations.
        self.assertIn("{1ull, {0.12f, 0.94f, 0.0f, 1.5f, false, true}}", cpp_012)
        self.assertIn("{0.12f, 0.94f, 1.0f, 0.5f, 0.4f, nova::input::Deadzone::Radial, 1.5f}", cpp_012)
        self.assertNotIn("{1ull, {0.32f, 0.94f, 0.0f, 1.5f, false, true}}", cpp_012)

        self.assertIn("{1ull, {0.32f, 0.94f, 0.0f, 1.5f, false, true}}", cpp_032)
        self.assertIn("{0.32f, 0.94f, 1.0f, 0.5f, 0.4f, nova::input::Deadzone::Radial, 1.5f}", cpp_032)
        self.assertNotIn("{1ull, {0.12f, 0.94f, 0.0f, 1.5f, false, true}}", cpp_032)

        # Full 64-bit combo ID, global calibration, profiles, gamepad controls, and unified ProjectInputConfigDef.
        for snippet in (
            "nova::input::DeviceKind::Gamepad, 201u",
            "nova::input::AnalogStickConfig projectAnalogCalibration = {0.15f, 0.95f, 0.08f, 1.6f, true, true};",
            "projectActionAnalogCalibrations[]",
            "projectInputProfiles[]",
            '"default"',
            '"gamepad"',
            "9337575035492887576ull, nova::input::ComboKind::Chord, 2u, {2ull, 3ull}, nova::input::kModNone, 120000000ull, 180000000ull, false, true, 10",
            "ProjectInputConfigDef projectInputConfig",
        ):
            self.assertIn(snippet, cpp_012)
            self.assertIn(snippet, cpp_032)

        # Exported JSON preserves lossless 64-bit comboId strings and per-action deadzone values.
        self.assertEqual(exported_012["actionAnalogCalibrations"][0]["config"]["innerDeadzone"], 0.12)
        self.assertEqual(exported_032["actionAnalogCalibrations"][0]["config"]["innerDeadzone"], 0.32)
        self.assertEqual(exported_012["combos"][0]["comboId"], "9337575035492887576")
        self.assertEqual(exported_012["combos"][0]["comboIdHex"], "0x8195bb05ae1bec18")
        self.assertTrue(exported_012["combos"][0]["consumeOnTrigger"])
        self.assertEqual(exported_012["combos"][0]["maxStepGapMs"], 120)

    def test_outer_deadzone_alias_and_gamepad_controls_and_precedence(self):
        norm = validate_analog_calibration({"innerDeadzone": 0.14, "outerDeadzone": 0.92, "responseGamma": 1.8})
        self.assertEqual(norm["innerDeadzone"], 0.14)
        self.assertEqual(norm["outerThreshold"], 0.92)
        self.assertEqual(norm["responseGamma"], 1.8)
        with self.assertRaisesRegex(ValueError, "exactly one"):
            validate_analog_calibration({"innerDeadzone": 0.1, "outerThreshold": 0.9, "outerDeadzone": 0.9})
        with self.assertRaisesRegex(ValueError, "outerDeadzone"):
            validate_analog_calibration({"innerDeadzone": 0.4, "outerDeadzone": 0.4})

        doc = project()
        doc["contexts"][0]["actions"][0]["gamepadSticks"] = ["LeftStick"]
        doc["contexts"][0]["actions"][1]["gamepadButtons"] = ["South", "RightShoulder"]
        doc["contexts"][0]["actions"][4]["gamepadAxes"] = ["RightTrigger"]
        doc["analogCalibration"] = {"innerDeadzone": 0.18, "outerDeadzone": 0.96, "responseGamma": 2.0}
        code = compile_project_map(doc, "cfg")
        self.assertIn("DeviceKind::Gamepad, 201u, 0u, 0u, 0u, nova::input::kNoSlot, {0.18f, 0.96f, 1.0f, 0.5f, 0.4f, nova::input::Deadzone::Radial, 2.0f}", code)
        self.assertIn("DeviceKind::Gamepad, 1u", code)
        self.assertIn("DeviceKind::Gamepad, 6u", code)
        self.assertIn("DeviceKind::Gamepad, 102u, 0u, 0u, 0u, nova::input::kNoSlot, {0.18f, 0.96f, 1.0f, 0.5f, 0.4f, nova::input::Deadzone::Radial, 2.0f}", code)
        # MouseWheelY should not inherit global stick deadzone unless explicitly calibrated on the action.
        wheel_lines = [line for line in code.splitlines() if "kMouseWheelY" in line]
        self.assertEqual(len(wheel_lines), 1)
        self.assertNotIn("0.18f", wheel_lines[0])

        # Unknown gamepad controls and same-context gamepad conflicts fail closed.
        bad_stick = copy.deepcopy(doc)
        bad_stick["contexts"][0]["actions"][0]["gamepadSticks"] = ["UnknownStick"]
        with self.assertRaises(ValueError):
            compile_project_map(bad_stick, "cfg")

        bad_conflict = copy.deepcopy(doc)
        bad_conflict["contexts"][0]["actions"][2]["gamepadButtons"] = ["South"]
        with self.assertRaisesRegex(ValueError, "conflicting control"):
            compile_project_map(bad_conflict, "cfg")

    def test_native_runtime_content_reflects_deadzone_and_rejects_compiled_digest_drift(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "content").mkdir()

            def build_native_prepare(inner_dz: float):
                doc = _render_actions_json()
                doc["contexts"][0]["actions"][0]["analogCalibration"]["innerDeadzone"] = inner_dz
                raw = json.dumps(doc).encode("utf-8")
                exported = export_project_input_config(doc)
                (root / "content/actions.json").write_bytes(raw)
                (root / "a.rml").write_bytes(b"<rml/>")
                (root / "a.rcss").write_bytes(b"body {}")
                assets = {
                    "uiRml": {"path": "a.rml", "sha256": hashlib.sha256(b"<rml/>").hexdigest(), "sizeBytes": 6},
                    "uiRcss": {"path": "a.rcss", "sha256": hashlib.sha256(b"body {}").hexdigest(), "sizeBytes": 7},
                    "json:actions.json": {
                        "path": "content/actions.json",
                        "sha256": hashlib.sha256(raw).hexdigest(),
                        "sizeBytes": len(raw),
                    },
                }
                meta = {
                    "initialLevelId": 1,
                    "initialSceneName": "stage_01",
                    "initialLocale": "zh-Hans",
                    "actionMapJson": "actions.json",
                    "actionMapSha256": assets["json:actions.json"]["sha256"],
                    "actionMapCompiledSha256": exported["compiledCppSha256"],
                }
                return _content(root, assets, meta, b"manifest", b"bundle")["PREPARE_CONTENT"], assets, meta

            prep_012, _, _ = build_native_prepare(0.12)
            prep_032, assets, meta = build_native_prepare(0.32)
            self.assertNotEqual(prep_012, prep_032)
            self.assertIn("{1ull, {0.12f, 0.94f, 0.0f, 1.5f, false, true}}", prep_012)
            self.assertIn("{1ull, {0.32f, 0.94f, 0.0f, 1.5f, false, true}}", prep_032)

            # Tampering actionMapCompiledSha256 fails closed.
            bad_meta = dict(meta, actionMapCompiledSha256="0" * 64)
            with self.assertRaisesRegex(ValueError, "compiled input map digest mismatch"):
                project_input_code(root, assets, bad_meta, "config")
