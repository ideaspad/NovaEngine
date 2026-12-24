"""Regression cases for the CI CTest discovery and execution checks (ADR-0021 / ADR-0026)."""
from collections import Counter
from pathlib import Path
from runpy import run_path
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
import xml.etree.ElementTree as ET


CI = Path(__file__).resolve().parents[1] / "ci"
checker = run_path(str(CI / "check_ctest.py"))
PLATFORM = checker["PLATFORM"]
WINDOWS_PLATFORM = checker["WINDOWS_PLATFORM"]
target_profile = checker["target_profile"]
expected_tests = checker["expected_tests"]
check_discovery = checker["check_discovery"]
check_results = checker["check_results"]


def pe32_plus_executable(*, machine=0x8664, characteristics=0x0022, opt_magic=0x020B):
    dos = bytearray(64)
    dos[:2] = b"MZ"
    struct.pack_into("<I", dos, 60, 64)
    pe = bytearray(26)
    pe[:4] = b"PE\0\0"
    struct.pack_into("<H", pe, 4, machine)
    struct.pack_into("<H", pe, 22, characteristics)
    struct.pack_into("<H", pe, 24, opt_magic)
    return bytes(dos) + bytes(pe)


def discovery(build, default=False, *, platform=PLATFORM, with_artifacts=False):
    tests = []
    for name, group in expected_tests(default=default, platform=platform).items():
        if platform == WINDOWS_PLATFORM:
            binary = build / (name + ".exe")
            if with_artifacts:
                binary.write_bytes(pe32_plus_executable())
            else:
                binary.touch()
            command = [str(binary)]
        else:
            binary = build / (name + ".js")
            if with_artifacts:
                binary.write_text("// launcher\n", encoding="ascii")
                binary.with_suffix(".wasm").write_bytes(b"\x00asm\x01\x00\x00\x00")
            else:
                binary.touch()
            command = ["node", str(binary)]
        labels = {"name": "LABELS", "value": [platform, group]}
        tests.append({"name": name, "command": command, "properties": [labels]})
    return {"tests": tests}


def report(default=False, *, platform=PLATFORM, with_attrs=False):
    names = list(expected_tests(default=default, platform=platform))
    attrs = (
        dict(tests=str(len(names)), failures="0", errors="0", skipped="0", disabled="0")
        if with_attrs
        else {}
    )
    root = ET.Element("testsuite", attrs)
    for name in names:
        ET.SubElement(root, "testcase", name=name, status="run")
    return root


class CTestDiscoveryTest(unittest.TestCase):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.build = Path(folder.name).resolve() / "build"
        self.build.mkdir()

    def test_platform_contracts(self):
        self.assertEqual(Counter(expected_tests().values()), dict(unit=19, purity=11))
        self.assertEqual(expected_tests().keys(), expected_tests(True).keys())
        self.assertEqual(len(expected_tests()), 30)
        self.assertNotIn("nova_save_tests", expected_tests())
        self.assertNotIn("nova_save_process", expected_tests())
        self.assertNotIn("nova_animation_tests", expected_tests())
        self.assertNotIn("nova_animation_purity_probe", expected_tests())
        self.assertNotIn("nova_ui_win32_tests", expected_tests())
        self.assertEqual(Counter(expected_tests(default=True).values()), dict(unit=11, purity=5))
        for default in (False, True):
            self.assertIn("nova_script_capacity_tests", expected_tests(default=default))
            check_discovery(discovery(self.build, default), build_dir=self.build, default=default)
        check_results(report())
        # ADR-0021: legacy Native Windows mode must fail closed across API and CLI.
        with self.assertRaisesRegex(ValueError, "ADR-0021"):
            expected_tests(wasm=False)
        with self.assertRaisesRegex(ValueError, "ADR-0021"):
            check_discovery(discovery(self.build), wasm=False, build_dir=self.build)
        with self.assertRaisesRegex(ValueError, "ADR-0021"):
            check_results(report(), wasm=False)
        for cli_flags in (["--native"], ["--platform", "windows-x64-mingw"]):
            with self.subTest(cli_flags=cli_flags):
                proc = subprocess.run(
                    [sys.executable, "-B", str(CI / "check_ctest.py"), str(self.build), *cli_flags],
                    capture_output=True,
                    text=True,
                )
                self.assertNotEqual(proc.returncode, 0)
                self.assertIn("ADR-0021", proc.stderr)

    def test_target_profiles_and_unsupported_platforms(self):
        self.assertEqual(target_profile("web"), (PLATFORM, "WebGL2", "nova_rhi_webgl2"))
        self.assertEqual(target_profile("web", "WebGL2"), (PLATFORM, "WebGL2", "nova_rhi_webgl2"))
        self.assertEqual(target_profile("windows"), (WINDOWS_PLATFORM, "D3D12", "nova_rhi_d3d12"))
        self.assertEqual(target_profile("android", "GLES3"), ("android-arm64-v8a", "GLES3", "nova_rhi_gles3"))
        self.assertEqual(target_profile("android", "Vulkan"), ("android-arm64-v8a", "Vulkan", "nova_rhi_vulkan"))
        self.assertEqual(target_profile("ios"), ("ios-arm64", "Metal", "nova_rhi_metal"))

        for bad_target in ("linux", "harmony", ""):
            with self.subTest(bad_target=bad_target), self.assertRaisesRegex(ValueError, "unsupported target"):
                target_profile(bad_target)
        for target, bad_backend in (
            ("web", "Vulkan"),
            ("windows", "OpenGL"),
            ("android", None),
            ("android", "Metal"),
            ("ios", "GLES3"),
        ):
            with self.subTest(target=target, bad_backend=bad_backend), self.assertRaisesRegex(ValueError, "requires --backend"):
                target_profile(target, bad_backend)

        for mobile_or_unknown in ("android-arm64-v8a", "ios-arm64", "linux-x64"):
            with self.subTest(platform=mobile_or_unknown), self.assertRaisesRegex(ValueError, "no host CTest profile"):
                expected_tests(platform=mobile_or_unknown)

    def test_partial_suite_or_duplicate(self):
        data = discovery(self.build)
        data["tests"] = [test for test in data["tests"] if test["name"] != "nova_input_tests"]
        with self.assertRaisesRegex(ValueError, "nova_input_tests"):
            check_discovery(data, build_dir=self.build)
        data["tests"].append(data["tests"][0])
        with self.assertRaisesRegex(ValueError, "duplicated=.*nova_foundation_tests"):
            check_discovery(data, build_dir=self.build)
        extra = discovery(self.build)
        extra_entry = dict(extra["tests"][0], name="nova_unexpected_extra_tests")
        extra["tests"].append(extra_entry)
        with self.assertRaisesRegex(ValueError, "unexpected=.*nova_unexpected_extra_tests"):
            check_discovery(extra, build_dir=self.build)

    def test_wrong_platform_disabled_or_wrong_binary(self):
        for update in (
            {"properties": [{"name": "LABELS", "value": ["unit", "windows-x64-mingw"]}]},
            {"properties": [{"name": "LABELS", "value": ["unit", "android-arm64-v8a"]}]},
            {"properties": [{"name": "LABELS", "value": ["purity", "wasm32-emscripten"]}]},
            {"properties": [{"name": "LABELS", "value": ["unit", "wasm32-emscripten", "extra"]}]},
            {"properties": [{"name": "LABELS", "value": ["unit", "wasm32-emscripten"]},
                            {"name": "LABELS", "value": ["unit", "wasm32-emscripten"]}]},
            {"properties": [{"name": "LABELS", "value": ["unit", "wasm32-emscripten"]},
                            {"name": "DISABLED", "value": True}]},
            {"command": []},
            {"command": [str(self.build / "nova_foundation_tests.exe")]},
            {"command": ["node", str(self.build / "nova_input_tests.js")]},
            {"command": ["node", "nova_foundation_tests.js"]},
            {"command": ["cmake", "-E", "echo", str(self.build / "nova_foundation_tests.js")]},
        ):
            with self.subTest(update=update), self.assertRaisesRegex(ValueError, "nova_foundation_tests"):
                data = discovery(self.build)
                data["tests"][0].update(update)
                check_discovery(data, build_dir=self.build)

    def test_stale_binary_or_wrong_launcher(self):
        data = discovery(self.build)
        command = data["tests"][0]["command"]
        stale = self.build.parent / Path(command[-1]).name
        stale.touch()
        command[-1] = str(stale)
        with self.assertRaisesRegex(ValueError, "outside this build"):
            check_discovery(data, build_dir=self.build)
        data = discovery(self.build)
        command = next(t["command"] for t in data["tests"] if t["name"] == "nova_script_capacity_tests")
        command[0] = "cmake"
        with self.assertRaisesRegex(ValueError, "nova_script_capacity_tests"):
            check_discovery(data, build_dir=self.build)
        data = discovery(self.build)
        command = next(t["command"] for t in data["tests"] if t["name"] == "nova_script_capacity_tests")
        command.insert(1, "--eval")
        with self.assertRaisesRegex(ValueError, "nova_script_capacity_tests"):
            check_discovery(data, build_dir=self.build)

    def test_wasm_node_flags_and_artifact_verification(self):
        data = discovery(self.build, with_artifacts=True)
        for idx, runner in enumerate(("node", "node.exe", "nodejs", "nodejs.exe")):
            data["tests"][idx]["command"] = [
                runner,
                "--experimental-wasm-threads",
                "--no-experimental-fetch",
                data["tests"][idx]["command"][-1],
            ]
        check_discovery(data, build_dir=self.build, verify_artifacts=True)

        # Empty JS launcher fails artifact verification.
        empty_js = self.build / "nova_foundation_tests.js"
        empty_js.write_bytes(b"")
        with self.assertRaisesRegex(ValueError, "missing or foreign JS/WASM pair"):
            check_discovery(data, build_dir=self.build, verify_artifacts=True)
        empty_js.write_text("// launcher\n", encoding="ascii")

        # Corrupt WASM magic header fails artifact verification.
        wasm_file = self.build / "nova_foundation_tests.wasm"
        wasm_file.write_bytes(b"\x00asm\x02\x00\x00\x00")
        with self.assertRaisesRegex(ValueError, "invalid WASM header"):
            check_discovery(data, build_dir=self.build, verify_artifacts=True)

        # Missing WASM module fails artifact verification.
        wasm_file.unlink()
        with self.assertRaisesRegex(ValueError, "missing or foreign JS/WASM pair"):
            check_discovery(data, build_dir=self.build, verify_artifacts=True)

    def test_windows_msvc_profile_and_pe_artifact_checks(self):
        self.assertEqual(
            Counter(expected_tests(platform=WINDOWS_PLATFORM).values()),
            dict(unit=11, purity=5),
        )
        self.assertEqual(
            expected_tests(default=False, platform=WINDOWS_PLATFORM),
            expected_tests(default=True, platform=WINDOWS_PLATFORM),
        )
        data = discovery(self.build, platform=WINDOWS_PLATFORM, with_artifacts=True)
        check_discovery(data, build_dir=self.build, platform=WINDOWS_PLATFORM, verify_artifacts=True)
        check_results(report(platform=WINDOWS_PLATFORM, with_attrs=True), platform=WINDOWS_PLATFORM)

        # Multi-argument command or foreign/relative executable fails closed.
        for bad_cmd in (
            [str(self.build / "nova_foundation_tests.exe"), "--flag"],
            ["nova_foundation_tests.exe"],
            [str(self.build / "nova_input_tests.exe")],
        ):
            with self.subTest(bad_cmd=bad_cmd), self.assertRaisesRegex(ValueError, "nova_foundation_tests"):
                bad = discovery(self.build, platform=WINDOWS_PLATFORM, with_artifacts=True)
                bad["tests"][0]["command"] = bad_cmd
                check_discovery(bad, build_dir=self.build, platform=WINDOWS_PLATFORM, verify_artifacts=True)

        # PE32+ executable artifact negative cases.
        exe_path = self.build / "nova_foundation_tests.exe"
        for label, payload in (
            ("empty", b""),
            ("not_mz", b"ELF" + bytes(90)),
            ("x86_machine", pe32_plus_executable(machine=0x014C)),
            ("pe32_opt_magic", pe32_plus_executable(opt_magic=0x010B)),
            ("dll_flag_set", pe32_plus_executable(characteristics=0x2002)),
            ("non_executable", pe32_plus_executable(characteristics=0x0000)),
        ):
            with self.subTest(label=label), self.assertRaisesRegex(ValueError, "PE32\\+ x64 executable"):
                exe_path.write_bytes(payload)
                check_discovery(data, build_dir=self.build, platform=WINDOWS_PLATFORM, verify_artifacts=True)

    def test_unexecuted_and_failed_cases(self):
        check_results(report(with_attrs=True))
        check_results(report(default=True, with_attrs=True), default=True)

        cases = report()
        cases.remove(cases[0])
        with self.assertRaisesRegex(ValueError, "missing=.*nova_foundation_tests"):
            check_results(cases)
        for tag in ("failure", "error", "skipped"):
            cases = report()
            ET.SubElement(cases[0], tag)
            with self.subTest(tag=tag), self.assertRaisesRegex(ValueError, "nova_foundation_tests"):
                check_results(cases)
        cases = report()
        cases[0].set("status", "notrun")
        with self.assertRaisesRegex(ValueError, "nova_foundation_tests"):
            check_results(cases)
        cases = report()
        del cases[0].attrib["status"]
        with self.assertRaisesRegex(ValueError, "nova_foundation_tests"):
            check_results(cases)

        # Non-testsuite wrapper or nested testsuite must fail closed.
        wrapper = ET.Element("testsuites")
        wrapper.append(report())
        with self.assertRaisesRegex(ValueError, "single CTest testsuite"):
            check_results(wrapper)
        nested = report()
        ET.SubElement(nested, "testsuite")
        with self.assertRaisesRegex(ValueError, "single CTest testsuite"):
            check_results(nested)

        # JUnit aggregate summary attribute mismatch must fail closed.
        for attr, bad_val in (
            ("tests", "29"),
            ("failures", "1"),
            ("errors", "1"),
            ("skipped", "1"),
            ("disabled", "1"),
        ):
            with self.subTest(attr=attr, bad_val=bad_val), self.assertRaisesRegex(ValueError, f"JUnit {attr}="):
                bad_report = report(with_attrs=True)
                bad_report.set(attr, bad_val)
                check_results(bad_report)

    def test_cli_argument_validation_and_zero_pycache(self):
        cases = (
            (["--backend", "WebGL2"], "--backend requires --target"),
            (["--target", "windows", "--wasm"], "--wasm conflicts"),
            (["--target", "web", "--platform", WINDOWS_PLATFORM], "requires --platform"),
            (["--target", "android"], "requires --backend"),
            (["--target", "android", "--backend", "Vulkan"], "device runner"),
            (["--target", "ios"], "device runner"),
            (["--platform", "android-arm64-v8a"], "device runner"),
            (["--platform", "ios-arm64"], "device runner"),
            (["--platform", "linux-x64"], "unsupported platform"),
            (["--plat", PLATFORM], "unrecognized arguments"),
        )
        for flags, expect_err in cases:
            with self.subTest(flags=flags):
                proc = subprocess.run(
                    [sys.executable, "-B", str(CI / "check_ctest.py"), str(self.build), *flags],
                    capture_output=True,
                    text=True,
                )
                self.assertNotEqual(proc.returncode, 0)
                self.assertIn(expect_err, proc.stderr)
        self.assertFalse((CI / "__pycache__").exists())
