"""Reject shader link dependencies even on rows whose offsets spell D3D12."""
from pathlib import Path
import runpy
import unittest


ROOT = Path(__file__).resolve().parents[1]
VERIFIER = runpy.run_path(str(ROOT / "tests/shader_runtime/verify.py"))
MAP_NAMES = runpy.run_path(str(ROOT / "scripts/wasm_link_map.py"))["wasm_link_names"]
HEADER = "    Addr     Off    Size Out     In     Symbol\r\n"
ENGINE = ("rhi/libnova_rhi.a(device_base.cpp.o):(.text)\n"
          "- 10 4 libnova_shader_runtime.a(shader.cpp.o)\n"
          "- 14 4 libnova_foundation.a(base.cpp.o)\n")


class ShaderLinkMapTest(unittest.TestCase):
    def check_map(self, text):
        VERIFIER["check_shader_link_map"]("sample", text)

    def test_real_offsets_are_not_dependencies(self):
        text = HEADER + "  -   d3d12  25f    " + ENGINE + " - d3d12 25f   nova::rhi::DeviceBase::DiscardSwapchainImages\r\n"
        names = MAP_NAMES(text)
        self.assertEqual(len(text), len(names))
        self.assertEqual(text.index("DeviceBase"), names.index("DeviceBase"))
        self.assertNotIn("d3d12", names.lower())
        self.check_map(text)

    def test_all_three_numeric_columns(self):
        self.check_map(HEADER + "\td3d9\tD3D11\td3D12\t" + ENGINE)

    def test_forbidden_library_symbol_or_path_after_valid_numbers(self):
        for token in ("d3d12", "user32.lib", "libd3d12.a", "dxgi.dll", "D3D12CreateDevice",
                      "driver/d3d12/device.o", "app.o:(D3D11)", "RmlUi", "WebGL", "vulkan-1.dll"):
            with self.subTest(token=token), self.assertRaisesRegex(RuntimeError, "forbidden dependency"):
                self.check_map(HEADER + "- d3d12 25f " + ENGINE + f"- d3d12 25f {token}\n")

    def test_missing_or_incomplete_numeric_columns_remain_visible(self):
        for row in ("- d3d12\n", "1 2 d3d12.dll\n", "not_hex d3d12 25f symbol\n", "d3d12  xyz 3\n"):
            with self.subTest(row=row), self.assertRaisesRegex(RuntimeError, "forbidden dependency"):
                self.check_map(HEADER + "- 9 3 " + ENGINE + row)

    def test_unknown_format_is_unchanged(self):
        for header in ("", "Off Size Addr Out In Symbol\n", "Addr Off Size Out In\n"):
            text = header + "- d3d12 25f " + ENGINE
            self.assertEqual(MAP_NAMES(text), text)
            with self.assertRaisesRegex(RuntimeError, "forbidden dependency"):
                self.check_map(text)

    def test_required_archives_are_still_checked(self):
        with self.assertRaisesRegex(RuntimeError, "missing required engine archive"):
            self.check_map(HEADER + "- d3d12 1 " + ENGINE.replace("libnova_rhi.a", "other.a"))


if __name__ == "__main__":
    unittest.main()
