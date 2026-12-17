"""Regression cases for the CI CTest discovery and execution checks (ADR-0021: wasm32-emscripten)."""
from collections import Counter
from pathlib import Path
from runpy import run_path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
import xml.etree.ElementTree as ET


CI = Path(__file__).resolve().parents[1] / "ci"
checker = run_path(str(CI / "check_ctest.py"))
expected_tests = checker["expected_tests"]
check_discovery = checker["check_discovery"]
check_results = checker["check_results"]


def discovery(build, default=False):
    tests = []
    for name, group in expected_tests(default=default).items():
        binary = build / (name + ".js")
        binary.touch()
        command = ["node", str(binary)]
        labels = {"name": "LABELS", "value": ["wasm32-emscripten", group]}
        tests.append({"name": name, "command": command, "properties": [labels]})
    return {"tests": tests}


def report():
    root = ET.Element("testsuite")
    for name in expected_tests():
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

    def test_partial_suite_or_duplicate(self):
        data = discovery(self.build)
        data["tests"] = [test for test in data["tests"] if test["name"] != "nova_input_tests"]
        with self.assertRaisesRegex(ValueError, "nova_input_tests"):
            check_discovery(data, build_dir=self.build)
        data["tests"].append(data["tests"][0])
        with self.assertRaisesRegex(ValueError, "duplicated=.*nova_foundation_tests"):
            check_discovery(data, build_dir=self.build)

    def test_wrong_platform_disabled_or_wrong_binary(self):
        for update in (
            {"properties": [{"name": "LABELS", "value": ["unit", "windows-x64-mingw"]}]},
            {"properties": [{"name": "LABELS", "value": ["unit", "android-arm64-v8a"]}]},
            {"properties": [{"name": "LABELS", "value": ["unit", "wasm32-emscripten"]},
                            {"name": "DISABLED", "value": True}]},
            {"command": []},
            {"command": [str(self.build / "nova_foundation_tests.exe")]},
            {"command": ["node", str(self.build / "nova_input_tests.js")]},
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

    def test_unexecuted_and_failed_cases(self):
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
