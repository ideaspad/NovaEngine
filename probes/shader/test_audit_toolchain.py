"""Unit tests for probes/shader/audit_toolchain.py (SH-01 / TASK-001-04)."""

from __future__ import annotations

import json
from pathlib import Path
import tempfile
import unittest

import audit_toolchain as at


VULKANINFO_WITH_VALIDATION = """\
==========
VULKANINFO
==========

Vulkan Instance Version: 1.4.363

Instance Layers: count = 2
--------------------------
VK_LAYER_KHRONOS_validation    Khronos Validation Layer              1.4.363  version 1
VK_LAYER_RENDERDOC_Capture     Debugging capture layer for RenderDoc 1.4.324  version 46

Devices:
========
GPU0:
\tapiVersion         = 1.4.357
\tdriverVersion      = 621.24.0.0
\tvendorID           = 0x10de
\tdeviceID           = 0x1f02
\tdeviceType         = PHYSICAL_DEVICE_TYPE_DISCRETE_GPU
\tdeviceName         = NVIDIA GeForce RTX 2070
\tdriverID           = DRIVER_ID_NVIDIA_PROPRIETARY
\tdriverName         = NVIDIA
\tdriverInfo         = 621.24
\tconformanceVersion = 1.4.3.3
"""

VULKANINFO_NO_VALIDATION = """\
WARNING: [Loader Message] Code 0 : windows_read_data_files_in_registry: Registry lookup failed to get layer manifest files.
==========
VULKANINFO
==========

Vulkan Instance Version: 1.4.357

Instance Layers: count = 5
--------------------------
VK_LAYER_NV_optimus            NVIDIA Optimus layer                  1.4.357  version 1
VK_LAYER_NV_present            NVIDIA Presentation Layer             1.4.357  version 1
VK_LAYER_RENDERDOC_Capture     Debugging capture layer for RenderDoc 1.4.324  version 46
VK_LAYER_VALVE_steam_fossilize Steam Pipeline Caching Layer          1.4.303  version 1
VK_LAYER_VALVE_steam_overlay   Steam Overlay Layer                   1.3.207  version 1

Devices:
========
GPU0:
\tapiVersion         = 1.4.357
\tdriverVersion      = 621.24.0.0
\tvendorID           = 0x10de
\tdeviceID           = 0x1f02
\tdeviceType         = PHYSICAL_DEVICE_TYPE_DISCRETE_GPU
\tdeviceName         = NVIDIA GeForce RTX 2070
\tdriverID           = DRIVER_ID_NVIDIA_PROPRIETARY
\tdriverName         = NVIDIA
\tdriverInfo         = 621.24
\tconformanceVersion = 1.4.3.3
"""


def make_mock_env(
    *,
    present_tools: set[str],
    vulkaninfo_output: str | None = VULKANINFO_WITH_VALIDATION,
    vulkaninfo_rc: int = 0,
):
    paths = {
        "slangc": "/mock/bin/slangc",
        "spirv-cross": "/mock/bin/spirv-cross",
        "spirv-val": "/mock/bin/spirv-val",
        "glslangValidator": "/mock/bin/glslangValidator",
        "glslc": "/mock/bin/glslc",
        "vulkaninfo": "/mock/bin/vulkaninfo",
    }

    def which_fn(name: str) -> str | None:
        if name == "vulkaninfo":
            return paths[name] if vulkaninfo_output is not None else None
        return paths[name] if name in present_tools else None

    def run_fn(cmd: list[str], timeout: int = 20) -> at.CommandResult:
        exe = cmd[0]
        if exe == paths["slangc"]:
            return at.CommandResult(0, "2026.21\n", "")
        if exe == paths["spirv-cross"]:
            return at.CommandResult(0, "Git commit: vulkan-sdk-1.4.363.0\nUsage: spirv-cross\n", "")
        if exe == paths["spirv-val"]:
            return at.CommandResult(0, "SPIRV-Tools v2026.1\n", "")
        if exe == paths["glslangValidator"]:
            return at.CommandResult(0, "Glslang Version: 11:16.5.0\n", "")
        if exe == paths["glslc"]:
            return at.CommandResult(0, "shaderc v2026.1\n", "")
        if exe == paths["vulkaninfo"]:
            return at.CommandResult(vulkaninfo_rc, vulkaninfo_output or "", "")
        return at.CommandResult(127, "", f"unexpected command: {cmd}")

    def mock_sdk(_env: dict[str, str]) -> dict[str, object]:
        return {
            "status": "Present",
            "vulkan_sdk_env": "/mock/VulkanSDK/1.4.363.0",
            "vk_layer_path_env": None,
            "vk_add_layer_path_env": None,
            "headers_available": True,
            "header_paths": ["/mock/VulkanSDK/1.4.363.0/Include/vulkan/vulkan.h"],
            "import_lib_available": True,
            "import_lib_paths": ["/mock/VulkanSDK/1.4.363.0/Lib/vulkan-1.lib"],
            "runtime_loader": {"available": True, "path": "/mock/vulkan-1.dll", "size_bytes": 1024},
        }

    def mock_browser(**_kwargs) -> dict[str, object]:
        return {
            "status": "Available",
            "webgl2_available": True,
            "browsers": {"chrome": {"status": "Present", "path": "/mock/chrome"}},
            "playwright": {"python_package": False, "cli_path": None, "status": "Missing"},
            "headless_probes": {"chrome": {"ok": True, "version": "WebGL 2.0"}},
        }

    def mock_off_path(**_kwargs) -> dict[str, object]:
        return {
            "counts_toward_required_gate": False,
            "note": "Mock off-PATH note",
            "package_managers": {"winget": {"status": "Present", "path": "/mock/winget"}},
            "off_path_discoveries": [
                {
                    "tool": "spirv-cross",
                    "category": "shader_transpiler",
                    "origin": "RenderDoc bundled plugin",
                    "path": "/mock/RenderDoc/spirv-cross.exe",
                    "version": "Git commit: mock",
                }
            ],
        }

    return which_fn, run_fn, mock_sdk, mock_browser, mock_off_path


class AuditToolchainTests(unittest.TestCase):
    def test_full_present_passes_gate(self) -> None:
        which_fn, run_fn, mock_sdk, mock_browser, mock_off_path = make_mock_env(
            present_tools={"slangc", "spirv-cross", "spirv-val", "glslangValidator", "glslc"},
            vulkaninfo_output=VULKANINFO_WITH_VALIDATION,
        )
        report, raw_vk, _ = at.evaluate_audit(
            which_fn=which_fn,
            run_fn=run_fn,
            env={"VULKAN_SDK": "/mock/VulkanSDK/1.4.363.0"},
            record_only=False,
            sdk_probe_fn=mock_sdk,
            browser_probe_fn=mock_browser,
            off_path_probe_fn=mock_off_path,
        )
        self.assertIsNotNone(raw_vk)
        self.assertEqual(report["status"], "PASS")
        self.assertTrue(report["ready_for_sh02_to_sh05"])
        self.assertEqual(report["missing_required"], [])
        self.assertEqual(report["exit_code"], 0)
        self.assertEqual(report["tools"]["required"]["slangc"]["version"], "2026.21")
        self.assertEqual(report["vulkan"]["instance_version"], "1.4.363")
        self.assertTrue(report["vulkan"]["validation_layer"]["present"])
        self.assertEqual(report["vulkan"]["devices"][0]["deviceName"], "NVIDIA GeForce RTX 2070")

    def test_missing_single_tool_blocks_gate(self) -> None:
        which_fn, run_fn, mock_sdk, mock_browser, mock_off_path = make_mock_env(
            present_tools={"spirv-cross", "spirv-val"},
            vulkaninfo_output=VULKANINFO_WITH_VALIDATION,
        )
        report, _, _ = at.evaluate_audit(
            which_fn=which_fn,
            run_fn=run_fn,
            env={},
            record_only=False,
            sdk_probe_fn=mock_sdk,
            browser_probe_fn=mock_browser,
            off_path_probe_fn=mock_off_path,
        )
        self.assertEqual(report["status"], "BLOCKED")
        self.assertFalse(report["ready_for_sh02_to_sh05"])
        self.assertEqual(report["missing_required"], ["slangc"])
        self.assertEqual(report["tools"]["required"]["slangc"]["status"], "Missing")
        self.assertNotEqual(report["exit_code"], 0)

    def test_missing_validation_layer_blocks_even_when_all_cli_tools_present(self) -> None:
        which_fn, run_fn, mock_sdk, mock_browser, mock_off_path = make_mock_env(
            present_tools={"slangc", "spirv-cross", "spirv-val"},
            vulkaninfo_output=VULKANINFO_NO_VALIDATION,
        )
        report, _, _ = at.evaluate_audit(
            which_fn=which_fn,
            run_fn=run_fn,
            env={},
            record_only=False,
            sdk_probe_fn=mock_sdk,
            browser_probe_fn=mock_browser,
            off_path_probe_fn=mock_off_path,
        )
        self.assertEqual(report["status"], "BLOCKED")
        self.assertFalse(report["ready_for_sh02_to_sh05"])
        self.assertEqual(report["missing_required"], ["VK_LAYER_KHRONOS_validation"])
        self.assertEqual(len(report["vulkan"]["instance_layers"]), 5)
        self.assertEqual(len(report["vulkan"]["loader_warnings"]), 1)
        self.assertNotEqual(report["exit_code"], 0)

    def test_partial_missing_and_record_only_never_reports_pass(self) -> None:
        which_fn, run_fn, mock_sdk, mock_browser, mock_off_path = make_mock_env(
            present_tools={"slangc"},
            vulkaninfo_output=VULKANINFO_NO_VALIDATION,
        )
        report, _, _ = at.evaluate_audit(
            which_fn=which_fn,
            run_fn=run_fn,
            env={},
            record_only=True,
            sdk_probe_fn=mock_sdk,
            browser_probe_fn=mock_browser,
            off_path_probe_fn=mock_off_path,
        )
        # --record-only exits 0 so evidence can be archived cleanly, but MUST NOT report PASS.
        self.assertEqual(report["exit_code"], 0)
        self.assertNotEqual(report["status"], "PASS")
        self.assertEqual(report["status"], "BLOCKED")
        self.assertFalse(report["ready_for_sh02_to_sh05"])
        self.assertEqual(
            report["missing_required"],
            ["spirv-cross", "spirv-val", "VK_LAYER_KHRONOS_validation"],
        )
        # Off-PATH discovery must never mask missing required items.
        self.assertFalse(report["environment_notes"]["counts_toward_required_gate"])
        self.assertEqual(len(report["environment_notes"]["off_path_discoveries"]), 1)

    def test_all_required_missing_and_vulkaninfo_absent(self) -> None:
        which_fn, run_fn, mock_sdk, mock_browser, mock_off_path = make_mock_env(
            present_tools=set(),
            vulkaninfo_output=None,
        )
        report, raw_vk, _ = at.evaluate_audit(
            which_fn=which_fn,
            run_fn=run_fn,
            env={},
            record_only=False,
            sdk_probe_fn=mock_sdk,
            browser_probe_fn=mock_browser,
            off_path_probe_fn=mock_off_path,
        )
        self.assertIsNone(raw_vk)
        self.assertEqual(report["status"], "BLOCKED")
        self.assertFalse(report["ready_for_sh02_to_sh05"])
        self.assertEqual(
            report["missing_required"],
            ["slangc", "spirv-cross", "spirv-val", "VK_LAYER_KHRONOS_validation"],
        )
        self.assertEqual(report["vulkan"]["vulkaninfo"]["status"], "Missing")
        self.assertEqual(report["exit_code"], 2)

    def test_output_directory_guard_and_artifact_write(self) -> None:
        inside_repo = at.REPO_ROOT / "probes" / "shader" / "bad_out"
        with self.assertRaises(ValueError):
            at.resolve_output_dir(str(inside_repo))

        which_fn, run_fn, mock_sdk, mock_browser, mock_off_path = make_mock_env(
            present_tools=set(),
            vulkaninfo_output=VULKANINFO_NO_VALIDATION,
        )
        report, raw_vk, logs = at.evaluate_audit(
            which_fn=which_fn,
            run_fn=run_fn,
            env={},
            record_only=True,
            sdk_probe_fn=mock_sdk,
            browser_probe_fn=mock_browser,
            off_path_probe_fn=mock_off_path,
        )
        with tempfile.TemporaryDirectory(prefix="nova-sh01-test-") as tmp:
            out_dir = at.resolve_output_dir(tmp)
            written = at.write_outputs(out_dir, report, raw_vk, logs)
            saved = json.loads(Path(written["report_path"]).read_text(encoding="utf-8"))
            self.assertEqual(saved["status"], "BLOCKED")
            self.assertFalse(saved["ready_for_sh02_to_sh05"])
            self.assertTrue((out_dir / "vulkaninfo_summary.txt").is_file())
            self.assertTrue((out_dir / "commands.log").is_file())
            self.assertIn("vulkaninfo_summary.txt", saved["artifacts"])
            self.assertIn("commands.log", saved["artifacts"])


if __name__ == "__main__":
    unittest.main()
