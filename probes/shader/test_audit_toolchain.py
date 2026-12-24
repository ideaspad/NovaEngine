"""Unit tests for probes/shader/{audit_toolchain,fixtures,reflection}.py (SH-01 / TASK-001-04)."""

from __future__ import annotations

import os
import sys

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

import copy
import json
from pathlib import Path
import stat
import subprocess
import tempfile
import unittest
from unittest.mock import patch

_SHADER_DIR = str(Path(__file__).resolve().parent)
if _SHADER_DIR not in sys.path:
    sys.path.insert(0, _SHADER_DIR)

import audit_toolchain as at
import fixtures as fx
import reflection as refl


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


def make_valid_reflection(slang: bool = True) -> tuple[dict[str, object], dict[str, object]]:
    block_name = "Frame_std140" if slang else "Frame"
    if slang:
        tint_member = {"name": "tint", "type": "_arr_tint", "offset": 64}
        types = {
            "_frame": {
                "members": [
                    {
                        "name": "M",
                        "type": "mat4",
                        "offset": 0,
                        "matrix_stride": 16,
                        "row_major": True,
                    },
                    tint_member,
                ]
            },
            "_arr_tint": {
                "members": [
                    {
                        "name": "data",
                        "type": "vec4",
                        "offset": 0,
                        "array": [2],
                        "array_stride": 16,
                    }
                ]
            },
        }
    else:
        types = {
            "_frame": {
                "members": [
                    {
                        "name": "M",
                        "type": "mat4",
                        "offset": 0,
                        "matrix_stride": 16,
                    },
                    {
                        "name": "tint",
                        "type": "vec4",
                        "offset": 64,
                        "array": [2],
                        "array_stride": 16,
                    },
                ]
            }
        }

    vert = {
        "ubos": [{"set": 0, "binding": 0, "name": block_name, "type": "_frame", "block_size": 96}],
        "inputs": [
            {"location": 0, "type": "vec4"},
            {"location": 1, "type": "vec3"},
            {"location": 2, "type": "vec4"},
        ],
        "outputs": [
            {"location": 0, "type": "vec3"},
            {"location": 1, "type": "vec4"},
        ],
        "types": types,
    }
    frag = {
        "separate_images": [{"set": 0, "binding": 1, "name": "atlas"}],
        "separate_samplers": [
            {"set": 0, "binding": 2, "name": "pointFilter"},
            {"set": 0, "binding": 3, "name": "linearFilter"},
        ],
        "inputs": [
            {"location": 0, "type": "vec3"},
            {"location": 1, "type": "vec4"},
        ],
        "outputs": [
            {"location": 0, "type": "vec4"},
        ],
    }
    return vert, frag


def create_junction(test_case: unittest.TestCase, link_path: Path, target_path: Path) -> None:
    subprocess.run(
        ["cmd", "/c", "mklink", "/J", str(link_path), str(target_path)],
        check=True,
        capture_output=True,
        timeout=15,
        shell=False,
    )
    test_case.addCleanup(lambda: link_path.rmdir() if link_path.exists() else None)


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

    def test_bytecode_suppression_enabled_and_no_pycache_on_cli_help(self) -> None:
        self.assertTrue(sys.dont_write_bytecode)
        self.assertEqual(os.environ.get("PYTHONDONTWRITEBYTECODE"), "1")
        self.assertTrue(at.sys.dont_write_bytecode)
        self.assertTrue(fx.sys.dont_write_bytecode)
        self.assertTrue(refl.sys.dont_write_bytecode)

        pycache_dir = Path(_SHADER_DIR) / "__pycache__"
        before_pyc = (
            {p.name for p in pycache_dir.iterdir()} if pycache_dir.is_dir() else set()
        )
        env = dict(os.environ)
        env.pop("PYTHONDONTWRITEBYTECODE", None)
        proc = subprocess.run(
            [sys.executable, str(Path(_SHADER_DIR) / "audit_toolchain.py"), "--help"],
            capture_output=True,
            text=True,
            timeout=15,
            shell=False,
            env=env,
            check=False,
        )
        self.assertEqual(proc.returncode, 0)
        after_pyc = (
            {p.name for p in pycache_dir.iterdir()} if pycache_dir.is_dir() else set()
        )
        self.assertEqual(after_pyc, before_pyc)
        for mod_prefix in ("audit_toolchain.", "fixtures.", "reflection."):
            self.assertFalse(
                any(name.startswith(mod_prefix) for name in after_pyc),
                f"Unexpected bytecode written for {mod_prefix}: {sorted(after_pyc)}",
            )

    def test_default_run_cmd_enforces_shell_false_and_positive_timeouts(self) -> None:
        for bad_timeout in (0, -1, -0.25, True, False, float("nan"), float("inf"), "10"):
            with self.subTest(timeout=bad_timeout), self.assertRaises(ValueError):
                at.default_run_cmd(["tool", "--version"], timeout=bad_timeout)  # type: ignore[arg-type]

        for bad_cmd in ([], "echo hi", [""], ["   "], ["tool", "arg\x00bad"], [123]):
            with self.subTest(command=bad_cmd), self.assertRaises(ValueError):
                at.default_run_cmd(bad_cmd, timeout=5)  # type: ignore[arg-type]

        completed = subprocess.CompletedProcess(["mock-tool", "--version"], 0, "v1.0\n", "")
        with patch("audit_toolchain.subprocess.run", return_value=completed) as mock_run:
            res = at.default_run_cmd(["mock-tool", "--version"], timeout=12)
            self.assertEqual(res, at.CommandResult(0, "v1.0\n", ""))
            mock_run.assert_called_once()
            _, kwargs = mock_run.call_args
            self.assertIs(kwargs["shell"], False)
            self.assertEqual(kwargs["timeout"], 12.0)
            self.assertEqual(kwargs["stdin"], subprocess.DEVNULL)
            self.assertEqual(kwargs["env"]["PYTHONDONTWRITEBYTECODE"], "1")

        with patch("audit_toolchain.subprocess.run", side_effect=FileNotFoundError("no exe")):
            self.assertEqual(at.default_run_cmd(["missing-tool"], timeout=5).returncode, 127)
        with patch(
            "audit_toolchain.subprocess.run",
            side_effect=subprocess.TimeoutExpired(["slow-tool"], 5),
        ):
            timed = at.default_run_cmd(["slow-tool"], timeout=5)
            self.assertEqual(timed.returncode, 124)
            self.assertIn("Timed out after 5s", timed.stderr)
        with patch("audit_toolchain.subprocess.run", side_effect=OSError("bad exec")):
            self.assertEqual(at.default_run_cmd(["bad-tool"], timeout=5).returncode, 126)

    def test_unusable_or_timed_out_required_tool_blocks_gate(self) -> None:
        for rc, out in ((127, ""), (126, "perm denied"), (124, "Timed out"), (1, "")):
            with self.subTest(rc=rc, out=out):
                which_fn, base_run, mock_sdk, mock_browser, mock_off_path = make_mock_env(
                    present_tools={"slangc", "spirv-cross", "spirv-val"},
                    vulkaninfo_output=VULKANINFO_WITH_VALIDATION,
                )

                def failing_run(cmd: list[str], timeout: int = 20) -> at.CommandResult:
                    if cmd[0].endswith("slangc"):
                        return at.CommandResult(rc, out, "")
                    return base_run(cmd, timeout)

                report, _, _ = at.evaluate_audit(
                    which_fn=which_fn,
                    run_fn=failing_run,
                    env={},
                    record_only=False,
                    sdk_probe_fn=mock_sdk,
                    browser_probe_fn=mock_browser,
                    off_path_probe_fn=mock_off_path,
                )
                self.assertEqual(report["tools"]["required"]["slangc"]["status"], "Error")
                self.assertEqual(report["status"], "BLOCKED")
                self.assertIn("slangc", report["missing_required"])
                self.assertEqual(report["exit_code"], 2)

        logs: list[str] = []
        blank_res = at.probe_cli_tool(
            "slangc",
            required=True,
            which_fn=lambda _n: "   ",
            run_fn=lambda _c, _t: at.CommandResult(0, "ok", ""),
            log_lines=logs,
        )
        self.assertEqual(blank_res["status"], "Missing")

    def test_strict_json_rejects_nan_infinity_and_duplicate_keys(self) -> None:
        for bad_json in (
            '{"a": NaN}',
            '{"a": Infinity}',
            '{"a": -Infinity}',
            '{"a": 1e500}',
            '{"a": -1e500}',
            '{"dup": 1, "dup": 2}',
            '{"nested": {"k": 1, "k": 2}}',
        ):
            with self.subTest(payload=bad_json), self.assertRaises(ValueError):
                at.loads_strict_json(bad_json)
            with self.subTest(refl_payload=bad_json), self.assertRaises(ValueError):
                refl.loads_strict_json(bad_json)

        with self.assertRaises(ValueError):
            at.loads_strict_json(123)  # type: ignore[arg-type]
        with self.assertRaises(ValueError):
            refl.loads_strict_json("[1, 2, 3]")

        for bad_val in (float("nan"), float("inf"), float("-inf")):
            with self.subTest(val=bad_val), self.assertRaises(ValueError):
                at.dumps_strict_json({"metric": bad_val})

        dumped = at.dumps_strict_json({"z": 1, "a": {"d": 2, "b": 3}})
        self.assertEqual(list(json.loads(dumped).keys()), ["a", "z"])
        self.assertEqual(list(json.loads(dumped)["a"].keys()), ["b", "d"])

    def test_webgl2_probe_rejects_nan_duplicate_keys_and_non_object_json(self) -> None:
        for title_payload in (
            '{"ok": true, "score": NaN}',
            '{"ok": true, "score": Infinity}',
            '{"ok": true, "score": 1e500}',
            '{"ok": true, "ok": false}',
            "[1, 2, 3]",
        ):
            with self.subTest(title_payload=title_payload):
                logs: list[str] = []
                res = at._probe_chromium_webgl2(
                    "/mock/chrome",
                    run_fn=lambda _c, _t: at.CommandResult(
                        0, f"<html><head><title>{title_payload}</title></head></html>", ""
                    ),
                    log_lines=logs,
                )
                self.assertFalse(res["ok"])

    def test_write_outputs_rejects_nan_and_sorts_deterministic_output(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-sh01-test-") as tmp:
            out_dir = at.resolve_output_dir(tmp)
            with self.assertRaises(ValueError):
                at.write_outputs(out_dir, {"bad": float("nan")}, None, [])

            raw_unsorted = (
                "Vulkan Instance Version: 1.4.363\n"
                "Instance Layers: count = 2\n"
                "--------------------------\n"
                "VK_LAYER_Z_last   Last Layer   1.4.0  version 1\n"
                "VK_LAYER_A_first  First Layer  1.4.0  version 1\n"
                "Devices:\n"
                "========\n"
                "GPU2:\n\tdeviceName = Second\n"
                "GPU0:\n\tdeviceName = First\n"
            )
            parsed = at.parse_vulkaninfo_summary(raw_unsorted)
            self.assertEqual(
                [layer["name"] for layer in parsed["instance_layers"]],
                ["VK_LAYER_A_first", "VK_LAYER_Z_last"],
            )
            self.assertEqual([d["gpu_id"] for d in parsed["devices"]], ["GPU0", "GPU2"])

            written = at.write_outputs(
                out_dir, {"z_key": 1, "a_key": 2}, "vk-summary", ["line1"]
            )
            self.assertEqual(
                list(written["artifacts"].keys()),
                ["commands.log", "vulkaninfo_summary.txt"],
            )
            saved_text = Path(written["report_path"]).read_text(encoding="utf-8")
            self.assertLess(saved_text.index('"a_key"'), saved_text.index('"z_key"'))

    def test_output_path_containment_traversal_symlink_and_ntfs_junctions(self) -> None:
        for bad_arg in (
            "",
            "   ",
            "bad\x00path",
            r"\\?\C:\Windows\Temp",
            r"\\server\share\out",
            "//server/share/out",
            "D:escaped_out",
            "C:relative_out",
            r"D:\nova-tmp\out:ads",
            "relative:stream",
            str(at.REPO_ROOT),
            str(at.REPO_ROOT.parent),
            str(at.REPO_ROOT / "probes" / ".." / "probes" / "shader" / "bad"),
        ):
            with self.subTest(bad_arg=bad_arg), self.assertRaises(ValueError):
                at.resolve_output_dir(bad_arg)
            with self.subTest(fx_bad_arg=bad_arg), self.assertRaises(ValueError):
                fx.write_inputs(bad_arg)
            with self.subTest(refl_bad_arg=bad_arg), self.assertRaises(ValueError):
                refl.load_reflection_json(bad_arg)

        with tempfile.TemporaryDirectory(prefix="nova-sh01-test-") as tmp:
            tmp_root = Path(tmp)
            with self.assertRaises(ValueError):
                at.resolve_output_dir(str(tmp_root / "sub" / ".." / "other"))

            regular_file = tmp_root / "not_a_dir.txt"
            regular_file.write_text("x", encoding="utf-8")
            with self.assertRaises(ValueError):
                at.resolve_output_dir(str(regular_file))

            # Mocked symlink on a lexical ancestor must be rejected before creating directories.
            ancestor_dir = tmp_root / "fake_link_ancestor"
            ancestor_dir.mkdir()
            real_lstat = os.lstat

            def fake_lstat(path, *args, **kwargs):
                st = real_lstat(path, *args, **kwargs)
                if Path(path).name == "fake_link_ancestor":
                    return os.stat_result((stat.S_IFLNK | 0o777, *st[1:]))
                return st

            with patch("audit_toolchain.os.lstat", side_effect=fake_lstat):
                with self.assertRaisesRegex(ValueError, "Symlink|junction"):
                    at.resolve_output_dir(str(ancestor_dir / "nested"))

            if sys.platform == "win32":
                # Junction pointing into REPO_ROOT must be rejected (both leaf and nested).
                junc_in_repo = tmp_root / "junc_to_repo"
                create_junction(self, junc_in_repo, at.REPO_ROOT / "probes")
                with self.assertRaisesRegex(ValueError, "Symlink|junction|repository"):
                    at.resolve_output_dir(str(junc_in_repo))
                with self.assertRaisesRegex(ValueError, "Symlink|junction|repository"):
                    at.resolve_output_dir(str(junc_in_repo / "shader" / "escape"))

                # Junction pointing outside REPO_ROOT must STILL be rejected as a lexical ancestor.
                outside_target = tmp_root / "real_target"
                outside_target.mkdir()
                existing_sub = outside_target / "existing_sub"
                existing_sub.mkdir()
                junc_outside = tmp_root / "junc_outside"
                create_junction(self, junc_outside, outside_target)
                with self.assertRaisesRegex(ValueError, "Symlink|junction"):
                    at.resolve_output_dir(str(junc_outside))
                with self.assertRaisesRegex(ValueError, "Symlink|junction"):
                    at.resolve_output_dir(str(junc_outside / "nested_child"))
                with self.assertRaisesRegex(ValueError, "Symlink|junction"):
                    at.resolve_output_dir(str(junc_outside / "existing_sub" / "out"))
                with self.assertRaisesRegex(ValueError, "Symlink|junction"):
                    at.write_outputs(junc_outside, {"status": "BLOCKED"}, None, [])

                # Drive-relative path after chdir into a junction must NEVER bypass junction checks.
                drive = junc_outside.drive
                if drive:
                    orig_cwd = os.getcwd()
                    try:
                        os.chdir(junc_outside)
                        os.chdir(orig_cwd)
                        with self.assertRaisesRegex(ValueError, "Drive-relative"):
                            at.resolve_output_dir(f"{drive}escaped_out")
                        with self.assertRaisesRegex(ValueError, "Drive-relative"):
                            fx.write_inputs(f"{drive}escaped_fx")
                        with self.assertRaisesRegex(ValueError, "Drive-relative"):
                            refl.load_reflection_json(f"{drive}escaped.json")
                    finally:
                        os.chdir(orig_cwd)
                    self.assertFalse((outside_target / "escaped_out").exists())

                # Pre-existing junction at artifact target inside output dir must be rejected.
                poisoned_dir = tmp_root / "poisoned_out"
                poisoned_dir.mkdir()
                create_junction(self, poisoned_dir / "commands.log", outside_target)
                with self.assertRaisesRegex(ValueError, "Symlink|junction|regular file"):
                    at.write_outputs(poisoned_dir, {"status": "BLOCKED"}, None, ["log"])

    def test_fixtures_hardening_and_junction_rejection(self) -> None:
        with self.assertRaises(ValueError):
            fx.triangle(fx.WHITE, z=float("nan"))
        with self.assertRaises(ValueError):
            fx.triangle(fx.WHITE, uv=(float("inf"), 0.5))
        with self.assertRaises(ValueError):
            fx.triangle((255, 0, 0, True))
        with self.assertRaises(ValueError):
            fx.raster(fx.quadrant, h=0)
        with self.assertRaises(ValueError):
            fx.raster(fx.quadrant, h=True)

        with self.assertRaises(ValueError):
            fx.write_inputs(at.REPO_ROOT / "probes" / "shader")
        with self.assertRaises(ValueError):
            fx.write_inputs("bad\x00dir")

        with tempfile.TemporaryDirectory(prefix="nova-sh01-fx-") as tmp:
            tmp_root = Path(tmp)
            with self.assertRaises(ValueError):
                fx.write_inputs(tmp_root / "a" / ".." / "b")
            with self.assertRaises(ValueError):
                fx.write_inputs(tmp_root / "does_not_exist")

            valid_dir = tmp_root / "inputs"
            valid_dir.mkdir()
            cases, vertices, expected = fx.write_inputs(valid_dir)
            self.assertEqual(len(cases), 26)
            self.assertTrue((valid_dir / "vertices.bin").is_file())
            self.assertTrue((valid_dir / "ubo.bin").is_file())
            cases_bytes = (valid_dir / "cases.txt").read_bytes()
            self.assertNotIn(b"\r\n", cases_bytes)
            self.assertEqual(len(cases_bytes.splitlines()), len(cases))
            self.assertEqual(len(vertices) % 11, 0)
            for name in expected:
                self.assertTrue((valid_dir / f"{name}.expected.rgba").is_file())

            if sys.platform == "win32":
                junc_fx = tmp_root / "junc_fx"
                create_junction(self, junc_fx, valid_dir)
                with self.assertRaisesRegex(ValueError, "Symlink|junction"):
                    fx.write_inputs(junc_fx)

    def test_reflection_valid_and_malformed_inputs(self) -> None:
        for slang in (True, False):
            vert, frag = make_valid_reflection(slang=slang)
            verified = refl.verify(vert, frag, slang)
            self.assertEqual(verified["vertexStride"], fx.STRIDE)
            self.assertEqual(
                verified["slots"],
                [
                    (0, 0, "ubos", "Frame_std140" if slang else "Frame"),
                    (0, 1, "separate_images", "atlas"),
                    (0, 2, "separate_samplers", "pointFilter"),
                    (0, 3, "separate_samplers", "linearFilter"),
                ],
            )

        # Malformed resources() inputs.
        for bad_mod in (
            "not-a-dict",
            {"ubos": "not-a-list"},
            {"ubos": ["not-a-dict"]},
            {"ubos": [{"set": True, "binding": 0, "name": "Frame"}]},
            {"ubos": [{"set": -1, "binding": 0, "name": "Frame"}]},
            {"ubos": [{"set": 0, "binding": "0", "name": "Frame"}]},
            {"ubos": [{"set": 0, "binding": 0, "name": ""}]},
            {"ubos": [{"set": 0, "binding": 0}]},
        ):
            with self.subTest(bad_mod=bad_mod), self.assertRaises(ValueError):
                refl.resources(bad_mod)

        # Malformed interface() inputs.
        for bad_stage in (
            "not-a-dict",
            {},
            {"inputs": "not-a-list"},
            {"inputs": ["not-a-dict"]},
            {"inputs": [{"location": False, "type": "vec4"}]},
            {"inputs": [{"location": -1, "type": "vec4"}]},
            {"inputs": [{"location": 0, "type": ""}]},
            {"inputs": [{"location": 0, "type": "vec4"}, {"location": 0, "type": "vec3"}]},
        ):
            with self.subTest(bad_stage=bad_stage), self.assertRaises(ValueError):
                refl.interface(bad_stage, "inputs")

        # Bool-vs-int confusion in check_fields().
        with self.assertRaisesRegex(ValueError, "M.offset: expected 0, got False"):
            refl.check_fields({"M.offset": False}, {"M.offset": 0})
        with self.assertRaisesRegex(ValueError, "M.rowMajor: expected True, got 1"):
            refl.check_fields({"M.rowMajor": 1}, {"M.rowMajor": True})
        with self.assertRaisesRegex(ValueError, "bytes: expected 96, got None"):
            refl.check_fields({}, {"bytes": 96})

        # Malformed verify() cases.
        vert, frag = make_valid_reflection(slang=True)
        with self.assertRaises(ValueError):
            refl.verify(vert, frag, 1)  # type: ignore[arg-type]

        # Extra unexpected resource category.
        bad_extra = copy.deepcopy(frag)
        bad_extra["ssbos"] = [{"set": 0, "binding": 4, "name": "sneaky"}]
        with self.assertRaisesRegex(ValueError, "unexpected frag.ssbos"):
            refl.verify(vert, bad_extra, True)

        # LAYOUT_DRIFT (3 members shifting tint offset from 64 to 80) reports exact first mismatch.
        drift_vert = copy.deepcopy(vert)
        drift_vert["types"]["_frame"]["members"].insert(
            1, {"name": "padding", "type": "vec4", "offset": 64}
        )
        drift_vert["types"]["_frame"]["members"][-1]["offset"] = 80
        drift_vert["ubos"][0]["block_size"] = 112
        with self.assertRaisesRegex(ValueError, "^tint.offset: expected 64, got 80$"):
            refl.verify(drift_vert, frag, True)

        # Extra member that keeps offsets unchanged is still caught.
        extra_member_vert = copy.deepcopy(vert)
        extra_member_vert["types"]["_frame"]["members"].insert(
            1, {"name": "hidden", "type": "vec4", "offset": 48}
        )
        with self.assertRaisesRegex(ValueError, "extra UBO members"):
            refl.verify(extra_member_vert, frag, True)

        # Too few UBO members (0 or 1).
        one_member_vert = copy.deepcopy(vert)
        one_member_vert["types"]["_frame"]["members"] = [one_member_vert["types"]["_frame"]["members"][0]]
        with self.assertRaisesRegex(ValueError, "at least two UBO members"):
            refl.verify(one_member_vert, frag, True)

        # String offset / bool row_major / bad wrapped offset.
        str_offset_vert = copy.deepcopy(vert)
        str_offset_vert["types"]["_frame"]["members"][-1]["offset"] = "64"
        with self.assertRaisesRegex(ValueError, "tint.offset"):
            refl.verify(str_offset_vert, frag, True)

        bad_wrap_vert = copy.deepcopy(vert)
        bad_wrap_vert["types"]["_arr_tint"]["members"][0]["offset"] = 16
        with self.assertRaisesRegex(ValueError, "tint.data.offset"):
            refl.verify(bad_wrap_vert, frag, True)

    def test_reflection_load_json_and_remap_guards(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova-sh01-refl-") as tmp:
            tmp_root = Path(tmp)
            valid_json = tmp_root / "vert.json"
            vert, _ = make_valid_reflection(slang=True)
            valid_json.write_text(json.dumps(vert), encoding="utf-8")
            loaded = refl.load_reflection_json(valid_json)
            self.assertEqual(loaded["ubos"][0]["name"], "Frame_std140")

            nan_json = tmp_root / "nan.json"
            nan_json.write_text('{"ubos": [], "x": NaN}', encoding="utf-8")
            with self.assertRaises(ValueError):
                refl.load_reflection_json(nan_json)

            dup_json = tmp_root / "dup.json"
            dup_json.write_text('{"ubos": [], "ubos": []}', encoding="utf-8")
            with self.assertRaises(ValueError):
                refl.load_reflection_json(dup_json)

            fake_dll = tmp_root / "fake_spvc.dll"
            fake_dll.write_bytes(b"MZ")
            out_es = tmp_root / "out.es"

            # Invalid SPIR-V magic / truncated binary / inside-repo save rejected BEFORE loading DLL.
            with patch("reflection.ct.CDLL") as mock_cdll:
                with self.assertRaisesRegex(ValueError, "4-byte aligned"):
                    refl.remap(fake_dll, b"\x03\x02\x23\x07", "uniform highp sampler2D a;", out_es)
                with self.assertRaisesRegex(ValueError, "SPIR-V magic"):
                    refl.remap(fake_dll, b"\x00" * 24, "uniform highp sampler2D a;", out_es)
                with self.assertRaisesRegex(ValueError, "repository root"):
                    refl.remap(
                        fake_dll,
                        b"\x03\x02\x23\x07" + b"\x00" * 20,
                        "uniform highp sampler2D a;",
                        at.REPO_ROOT / "probes" / "shader" / "bad.es",
                    )
                with self.assertRaisesRegex(ValueError, "missing or unreadable"):
                    refl.remap(
                        tmp_root / "missing.dll",
                        b"\x03\x02\x23\x07" + b"\x00" * 20,
                        "uniform highp sampler2D a;",
                        out_es,
                    )
                mock_cdll.assert_not_called()

            if sys.platform == "win32":
                junc_dir = tmp_root / "junc_refl"
                target_dir = tmp_root / "target_refl"
                target_dir.mkdir()
                (target_dir / "v.json").write_text('{"ok": true}', encoding="utf-8")
                create_junction(self, junc_dir, target_dir)
                with self.assertRaisesRegex(ValueError, "Symlink|junction"):
                    refl.load_reflection_json(junc_dir / "v.json")
                with patch("reflection.ct.CDLL") as mock_cdll:
                    with self.assertRaisesRegex(ValueError, "Symlink|junction"):
                        refl.remap(
                            fake_dll,
                            b"\x03\x02\x23\x07" + b"\x00" * 20,
                            "uniform highp sampler2D a;",
                            junc_dir / "out.es",
                        )
                    mock_cdll.assert_not_called()


if __name__ == "__main__":
    unittest.main()
