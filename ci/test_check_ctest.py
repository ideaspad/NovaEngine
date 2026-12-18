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
    def test_target_matrix_rejects_ambiguous_and_foreign_backends(self):
        profile = checker["target_profile"]
        for target, backend, label, archive in (
            ("web", "WebGL2", "wasm32-emscripten", "nova_rhi_webgl2"),
            ("android", "GLES3", "android-arm64-v8a", "nova_rhi_gles3"),
            ("android", "Vulkan", "android-arm64-v8a", "nova_rhi_vulkan"),
            ("windows", "D3D12", "windows-x64-msvc", "nova_rhi_d3d12"),
            ("ios", "Metal", "ios-arm64", "nova_rhi_metal"),
        ):
            with self.subTest(target=target, backend=backend):
                self.assertEqual(profile(target, backend), (label, backend, archive))
                if target != "android":
                    self.assertEqual(profile(target), profile(target, backend))
        for target, backend in (("android", None), ("android", "WebGL2"), ("web", "GLES3"),
                                ("windows", "Vulkan"), ("windows", "d3d12"), ("ios", ""),
                                ("Windows", "D3D12"), ("unknown", None)):
            with self.subTest(target=target, backend=backend), self.assertRaises(ValueError):
                profile(target, backend)
        for label in ("android-arm64-v8a", "ios-arm64"):
            with self.assertRaisesRegex(ValueError, "device runner"):
                expected_tests(platform=label)

    def test_windows_profile_rejects_mislabeled_or_foreign_binaries_and_incomplete_runs(self):
        platform = "windows-x64-msvc"
        names = expected_tests(platform=platform)
        self.assertEqual(len(names), 16)
        report = ET.Element("testsuite", tests="16")
        with TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            tests = []
            header = bytearray(90)
            header[:2], header[60] = b"MZ", 64
            header[64:70] = b"PE\0\0\x64\x86"
            header[86], header[88:90] = 2, b"\x0b\x02"
            for name, group in names.items():
                path = root / (name + ".exe")
                path.write_bytes(header)
                tests.append(dict(name=name, command=[str(path)],
                                  properties=[dict(name="LABELS", value=[group, platform])]))
                ET.SubElement(report, "testcase", name=name, status="run")

            def verify():
                check_discovery({"tests": tests}, build_dir=root, verify_artifacts=True, platform=platform)

            verify()
            check_results(report, platform=platform)
            report[-1].set("status", "notrun")
            with self.assertRaisesRegex(ValueError, "successful execution"):
                check_results(report, platform=platform)
            first = tests[0]
            exe = Path(first["command"][0])
            first["properties"][0]["value"][1] = "wasm32-emscripten"
            with self.assertRaisesRegex(ValueError, "wrong labels"):
                verify()
            first["properties"][0]["value"][1] = platform
            for command in (["node", str(exe)], [str(root.parent / exe.name)], [str(exe.with_suffix(".js"))]):
                first["command"] = command
                with self.subTest(command=command), self.assertRaises(ValueError):
                    verify()
            first["command"] = [str(exe)]
            for pos, value in ((68, 0x4c), (87, 0x20), (89, 1)):
                bad = header.copy()
                bad[pos] = value
                exe.write_bytes(bad)
                with self.subTest(pos=pos), self.assertRaisesRegex(ValueError, "PE32"):
                    verify()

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
