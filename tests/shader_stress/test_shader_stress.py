"""P0-4 offline stage interface checks without an installed shader toolchain."""

import importlib.util
from pathlib import Path
import unittest


spec = importlib.util.spec_from_file_location("nova_shader_stress", Path(__file__).with_name("verify.py"))
verify = importlib.util.module_from_spec(spec)
spec.loader.exec_module(verify)


class StageInterfaceTests(unittest.TestCase):
    def setUp(self):
        self.raw = {
            "inputs": [
                {"location": 1, "type": "vec4", "name": "color"},
                {"name": "gl_FragCoord", "type": "vec4"},
                {"location": 0, "type": "vec2", "name": "uv"},
            ],
            "outputs": [{"location": 0, "type": "vec4"}],
        }
        self.refl = {
            "request": {"shaderId": "parity_slang"},
            "stage": "fragment",
            "stageInterface": {
                "inputs": [{"location": 0, "type": "vec2"}, {"location": 1, "type": "vec4"}],
                "outputs": [{"location": 0, "type": "vec4"}],
            },
        }

    def test_location_order_and_builtins(self):
        verify.check_stage_interface(self.refl, self.raw)

    def test_fragment_varying_type_drift(self):
        self.refl["stageInterface"]["inputs"][0]["type"] = "ivec3"
        with self.assertRaisesRegex(RuntimeError, r"parity_slang fragment: stageInterface\.inputs"):
            verify.check_stage_interface(self.refl, self.raw)

    def test_output_location_drift(self):
        for location in (1, False):
            with self.subTest(location=location):
                self.refl["stageInterface"]["outputs"][0]["location"] = location
                with self.assertRaisesRegex(RuntimeError, r"stageInterface\.outputs"):
                    verify.check_stage_interface(self.refl, self.raw)

    def test_duplicate_location_in_spirv(self):
        self.raw["inputs"].append({"location": 0, "type": "vec2"})
        with self.assertRaisesRegex(RuntimeError, "duplicate SPIR-V inputs location=0"):
            verify.check_stage_interface(self.refl, self.raw)

    def test_missing_interface(self):
        del self.refl["stageInterface"]
        with self.assertRaisesRegex(RuntimeError, "missing stageInterface"):
            verify.check_stage_interface(self.refl, self.raw)
