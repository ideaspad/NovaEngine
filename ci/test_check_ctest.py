"""C26-01 regression cases for the full Emscripten CTest contract."""
from pathlib import Path
from runpy import run_path
from tempfile import TemporaryDirectory
import unittest
import xml.etree.ElementTree as ET


checker = run_path(str(Path(__file__).with_name("check_ctest.py")))
check_results = checker["check_results"]
check_discovery = checker["check_discovery"]
expected_tests = checker["expected_tests"]


def junit():
    report = ET.Element("testsuite", tests="30", failures="0", skipped="0", disabled="0")
    for name in expected_tests():
        ET.SubElement(report, "testcase", name=name, status="run")
    return report


class CTestEvidenceTests(unittest.TestCase):
    def test_execution_denominator_and_recovery(self):
        with self.assertRaisesRegex(ValueError, "missing="):
            check_results(ET.Element("testsuite", tests="0"))
        report = junit()
        report[-1].set("name", report[0].get("name"))
        with self.assertRaisesRegex(ValueError, "missing=.*nova_vfx_purity_probe.*duplicated=.*nova_foundation_tests"):
            check_results(report)
        check_results(junit())

    def test_inconsistent_junit_totals(self):
        for field in ("tests", "failures", "errors", "skipped", "disabled"):
            report = junit()
            report.set(field, "0" if field == "tests" else "1")
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, field):
                check_results(report)

    def test_two_partial_runs_do_not_make_a_full_run(self):
        merged = ET.Element("testsuites")
        cases = list(junit())
        for half in (cases[:15], cases[15:]):
            ET.SubElement(merged, "testsuite", tests="15").extend(half)
        with self.assertRaisesRegex(ValueError, "single CTest"):
            check_results(merged)

    def test_full_discovery_requires_wasm_pairs_and_unambiguous_labels(self):
        with TemporaryDirectory() as tmp:
            folder = Path(tmp).resolve()
            tests = []
            for name, group in expected_tests().items():
                launcher = folder / (name + ".js")
                launcher.write_text("// test launcher", encoding="utf-8")
                module = launcher.with_suffix(".wasm")
                module.write_bytes(b"\0asm\1\0\0\0")
                tests.append(dict(name=name, command=["node", str(launcher)], properties=[
                    dict(name="LABELS", value=[group, "wasm32-emscripten"])]))

            def check():
                check_discovery({"tests": tests}, build_dir=folder, verify_artifacts=True)

            check()
            tests[0]["properties"].insert(0, dict(name="LABELS", value=["unit", "windows-x64-mingw"]))
            with self.assertRaisesRegex(ValueError, "duplicate CTest properties"):
                check()
            tests[0]["properties"].pop(0)
            module.unlink()
            with self.assertRaisesRegex(ValueError, "missing or foreign"):
                check()
            module.write_bytes(b"MZ")
            with self.assertRaisesRegex(ValueError, "invalid WASM header"):
                check()
