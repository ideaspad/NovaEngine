"""Schema-1 action contexts, typed controls and signed-input boundaries."""
import copy
import hashlib
import json
import re
from pathlib import Path
import tempfile
import unittest

from nova_builder.action_map import check_input_templates, compile_project_map, project_input_code
from nova_builder.native_runtime import _content
from nova_builder.pipeline import PipelineError, _cook_runtime2d_assets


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
