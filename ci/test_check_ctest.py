"""C26-01 regression cases for the full Emscripten CTest contract."""
from __future__ import annotations

import os
from pathlib import Path
from runpy import run_path
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest import mock
import xml.etree.ElementTree as ET

sys.dont_write_bytecode = True
os.environ.setdefault("PYTHONDONTWRITEBYTECODE", "1")


CI_DIR = Path(__file__).resolve().parent
CHECK_CTEST_PATH = CI_DIR / "check_ctest.py"
checker = run_path(str(CHECK_CTEST_PATH))
check_results = checker["check_results"]
check_discovery = checker["check_discovery"]
expected_tests = checker["expected_tests"]
parse_strict_json = checker["parse_strict_json"]
load_junit_xml = checker["load_junit_xml"]


def _safe_env() -> dict[str, str]:
    env = os.environ.copy()
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def _create_dir_link(link_path: Path, target_dir: Path) -> bool:
    if os.name == "nt":
        proc = subprocess.run(
            ["cmd.exe", "/c", "mklink", "/J", str(link_path), str(target_dir)],
            shell=False,
            capture_output=True,
            text=True,
            timeout=15,
            env=_safe_env(),
            check=False,
        )
        return proc.returncode == 0
    try:
        os.symlink(target_dir, link_path, target_is_directory=True)
        return True
    except OSError:
        return False


def _remove_dir_link(link_path: Path) -> None:
    if os.name == "nt" and link_path.exists():
        subprocess.run(
            ["cmd.exe", "/c", "rmdir", str(link_path)],
            shell=False,
            capture_output=True,
            text=True,
            timeout=15,
            env=_safe_env(),
            check=False,
        )
    elif link_path.is_symlink():
        link_path.unlink()


def _make_pe32_plus(*, pe_offset: int = 64, machine: int = 0x8664,
                    characteristics: int = 0x0002, opt_magic: int = 0x020B) -> bytes:
    header = bytearray(max(pe_offset + 26, 90))
    header[:2] = b"MZ"
    struct.pack_into("<I", header, 60, pe_offset)
    if pe_offset >= 64 and pe_offset + 26 <= len(header):
        header[pe_offset:pe_offset + 4] = b"PE\0\0"
        struct.pack_into("<H", header, pe_offset + 4, machine)
        struct.pack_into("<H", header, pe_offset + 22, characteristics)
        struct.pack_into("<H", header, pe_offset + 24, opt_magic)
    return bytes(header)


def junit():
    report = ET.Element("testsuite", tests="30", failures="0", skipped="0", disabled="0")
    for name in expected_tests():
        ET.SubElement(report, "testcase", name=name, status="run")
    return report


def _make_wasm_discovery(folder: Path, *, default: bool = False) -> list[dict]:
    tests = []
    for name, group in expected_tests(default=default).items():
        launcher = folder / (name + ".js")
        launcher.write_text("// test launcher", encoding="utf-8")
        module = launcher.with_suffix(".wasm")
        module.write_bytes(b"\0asm\1\0\0\0")
        tests.append(dict(name=name, command=["node", str(launcher)], properties=[
            dict(name="LABELS", value=[group, "wasm32-emscripten"])]))
    return tests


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
            header = bytearray(_make_pe32_plus())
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
            # PE header offset boundary cases (overlapping DOS header, EOF overflow, truncated).
            for label, payload in (
                ("truncated_dos", b"MZ" + b"\x00" * 10),
                ("overlapping_pe_offset", _make_pe32_plus(pe_offset=32)),
                ("pe_offset_past_eof", _make_pe32_plus(pe_offset=4096)[:90]),
                ("truncated_pe_table", bytes(header[:80])),
            ):
                exe.write_bytes(payload)
                with self.subTest(pe_case=label), self.assertRaisesRegex(ValueError, "PE32"):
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
            tests = _make_wasm_discovery(folder)

            def check():
                check_discovery({"tests": tests}, build_dir=folder, verify_artifacts=True)

            check()
            tests[0]["properties"].insert(0, dict(name="LABELS", value=["unit", "windows-x64-mingw"]))
            with self.assertRaisesRegex(ValueError, "duplicate CTest properties"):
                check()
            tests[0]["properties"].pop(0)
            module = Path(tests[-1]["command"][-1]).with_suffix(".wasm")
            module.unlink()
            with self.assertRaisesRegex(ValueError, "missing or foreign"):
                check()
            module.write_bytes(b"MZ")
            with self.assertRaisesRegex(ValueError, "invalid WASM header"):
                check()

    def test_strict_json_rejects_nan_infinity_duplicates_and_oversized(self):
        self.assertEqual(parse_strict_json(b'{"tests": []}'), {"tests": []})
        for label, payload in (
            ("nan", b'{"value": NaN}'),
            ("inf", b'{"value": Infinity}'),
            ("neg_inf", b'{"value": -Infinity}'),
            ("overflow_pos", b'{"value": 1e999}'),
            ("overflow_neg", b'{"value": -1e999}'),
            ("dup_top", b'{"tests": [], "tests": []}'),
            ("dup_nested", b'{"tests": [{"name": "a", "name": "b"}]}'),
            ("malformed", b'{"tests": [}'),
            ("bad_utf8", b'\xff\xfe{"tests": []}'),
        ):
            with self.subTest(case=label), self.assertRaises(ValueError):
                parse_strict_json(payload)
        with self.assertRaisesRegex(ValueError, "exceeds"):
            parse_strict_json(b'{"tests": []}', max_bytes=4)
        with self.assertRaisesRegex(ValueError, "max_bytes"):
            parse_strict_json(b"{}", max_bytes=0)

    def test_path_guards_reject_traversal_symlinks_and_junctions(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            build_dir = root / "build"
            sub_dir = build_dir / "sub"
            sub_dir.mkdir(parents=True)
            tests = _make_wasm_discovery(build_dir)

            # '..' traversal rejected even when resolving inside build_dir.
            traversal_path = f"{sub_dir}{os.sep}..{os.sep}nova_foundation_tests.js"
            bad_traversal = [dict(t) for t in tests]
            bad_traversal[0] = dict(tests[0], command=["node", traversal_path])
            with self.assertRaisesRegex(ValueError, "traversal"):
                check_discovery({"tests": bad_traversal}, build_dir=build_dir, verify_artifacts=True)

            # Junctioned build_dir, junction-ancestor build_dir (junc/sub), and junctioned JUnit ancestor rejected.
            junction_root = root / "build_junction"
            if _create_dir_link(junction_root, build_dir):
                try:
                    with self.assertRaisesRegex(ValueError, "symlink or junction"):
                        check_discovery({"tests": tests}, build_dir=junction_root, verify_artifacts=True)
                    with self.assertRaisesRegex(ValueError, "symlink or junction"):
                        check_discovery({"tests": tests}, build_dir=junction_root / "sub", verify_artifacts=True)
                    nested_junit = sub_dir / "nested_junit.xml"
                    nested_junit.write_text(ET.tostring(junit(), encoding="unicode"), encoding="utf-8")
                    with self.assertRaisesRegex(ValueError, "symlink or junction"):
                        load_junit_xml(junction_root / "sub" / "nested_junit.xml")
                finally:
                    _remove_dir_link(junction_root)

            inner_target = root / "external_dir"
            inner_target.mkdir()
            (inner_target / "nova_foundation_tests.js").write_text("// js", encoding="utf-8")
            (inner_target / "nova_foundation_tests.wasm").write_bytes(b"\0asm\1\0\0\0")
            inner_junction = build_dir / "linked_sub"
            if _create_dir_link(inner_junction, inner_target):
                try:
                    bad_inner = [dict(t) for t in tests]
                    bad_inner[0] = dict(tests[0], command=["node", str(inner_junction / "nova_foundation_tests.js")])
                    with self.assertRaises(ValueError):
                        check_discovery({"tests": bad_inner}, build_dir=build_dir, verify_artifacts=True)
                finally:
                    _remove_dir_link(inner_junction)

            # Mocked symlink on target .js / .wasm file is rejected fail-closed.
            target_js = Path(tests[0]["command"][-1])
            orig_is_symlink = Path.is_symlink
            with mock.patch.object(
                Path, "is_symlink",
                autospec=True,
                side_effect=lambda p: True if p == target_js else orig_is_symlink(p),
            ):
                with self.assertRaisesRegex(ValueError, "symlink or junction"):
                    check_discovery({"tests": tests}, build_dir=build_dir, verify_artifacts=True)

            # JUnit XML path/content guards: traversal, DOCTYPE/ENTITY, oversized, malformed.
            junit_file = root / "junit.xml"
            junit_file.write_text(ET.tostring(junit(), encoding="unicode"), encoding="utf-8")
            check_results(load_junit_xml(junit_file))

            with self.assertRaisesRegex(ValueError, "traversal"):
                load_junit_xml(root / "build" / ".." / "junit.xml")
            with self.assertRaisesRegex(ValueError, "exceeds"):
                load_junit_xml(junit_file, max_bytes=16)

            for label, content in (
                ("doctype", '<!DOCTYPE testsuite [<!ENTITY x "boom">]><testsuite/>'),
                ("entity", '<!ENTITY a "b"><testsuite/>'),
                ("malformed_xml", "<testsuite><testcase></testsuite>"),
            ):
                bad_xml = root / f"{label}.xml"
                bad_xml.write_text(content, encoding="utf-8")
                with self.subTest(xml_case=label), self.assertRaises(ValueError):
                    load_junit_xml(bad_xml)

    def test_malformed_discovery_and_junit_structures_fail_closed(self):
        with TemporaryDirectory() as tmp:
            folder = Path(tmp).resolve()
            base_tests = _make_wasm_discovery(folder)

            for bad_doc in ([], "bad", {}, {"tests": "not-a-list"}, {"tests": ["bad"]}, {"tests": [{"name": ""}]}):
                with self.subTest(bad_doc=bad_doc), self.assertRaises(ValueError):
                    check_discovery(bad_doc, build_dir=folder)

            for label, mutate in (
                ("non_list_properties", lambda t: t.update(properties="bad")),
                ("malformed_property", lambda t: t.update(properties=[{"name": "LABELS"}])),
                ("non_list_labels", lambda t: t.update(properties=[{"name": "LABELS", "value": "unit"}])),
                ("duplicate_labels", lambda t: t.update(
                    properties=[{"name": "LABELS", "value": ["unit", "unit", "wasm32-emscripten"]}])),
                ("non_str_command_arg", lambda t: t.update(command=["node", 123, t["command"][-1]])),
                ("nul_in_command", lambda t: t.update(command=["node", t["command"][-1] + "\x00"])),
                ("disallowed_node_flag_eq", lambda t: t.update(
                    command=["node", "--experimental-loader=/evil.mjs", t["command"][-1]])),
                ("empty_experimental_flag", lambda t: t.update(
                    command=["node", "--experimental-", t["command"][-1]])),
            ):
                mutated = [dict(item) for item in base_tests]
                mutated[0] = dict(base_tests[0])
                mutate(mutated[0])
                with self.subTest(case=label), self.assertRaises(ValueError):
                    check_discovery({"tests": mutated}, build_dir=folder, verify_artifacts=True)

            # JUnit malformed / nested testcase / missing name / deterministic sorted error.
            with self.assertRaises(ValueError):
                check_results("not-an-element")
            nested = junit()
            wrapper = ET.SubElement(nested, "wrapper")
            ET.SubElement(wrapper, "testcase", name="extra", status="run")
            with self.assertRaisesRegex(ValueError, "direct testcase"):
                check_results(nested)
            nameless = junit()
            nameless[0].attrib.pop("name")
            with self.assertRaisesRegex(ValueError, "missing valid name"):
                check_results(nameless)

            # Deterministic sorted error output regardless of testcase order.
            rep_a = junit()
            rep_a.remove(rep_a[0])
            rep_a.remove(rep_a[-1])
            ET.SubElement(rep_a, "testcase", name="z_extra", status="run")
            ET.SubElement(rep_a, "testcase", name="a_extra", status="run")
            rep_b = ET.Element("testsuite")
            for elem in reversed(list(rep_a)):
                rep_b.append(elem)
            with self.assertRaises(ValueError) as err_a:
                check_results(rep_a)
            with self.assertRaises(ValueError) as err_b:
                check_results(rep_b)
            self.assertEqual(str(err_a.exception), str(err_b.exception))
            self.assertIn("unexpected=['a_extra', 'z_extra']", str(err_a.exception))

    def test_cli_subprocess_timeout_guards_and_zero_pycache(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            build_dir = root / "build"
            build_dir.mkdir()
            for bad_timeout in ("0", "-5", "nan", "inf"):
                with self.subTest(timeout=bad_timeout):
                    proc = subprocess.run(
                        [sys.executable, "-B", str(CHECK_CTEST_PATH), str(build_dir), "--timeout", bad_timeout],
                        shell=False,
                        capture_output=True,
                        text=True,
                        timeout=30,
                        env=_safe_env(),
                        check=False,
                    )
                    self.assertEqual(proc.returncode, 2)
                    self.assertIn("--timeout", proc.stderr)

            missing_dir = root / "does_not_exist"
            proc_missing = subprocess.run(
                [sys.executable, "-B", str(CHECK_CTEST_PATH), str(missing_dir)],
                shell=False,
                capture_output=True,
                text=True,
                timeout=30,
                env=_safe_env(),
                check=False,
            )
            self.assertEqual(proc_missing.returncode, 1)
            self.assertIn("build_dir", proc_missing.stderr)

            proc_native = subprocess.run(
                [sys.executable, "-B", str(CHECK_CTEST_PATH), str(build_dir), "--native"],
                shell=False,
                capture_output=True,
                text=True,
                timeout=30,
                env=_safe_env(),
                check=False,
            )
            self.assertEqual(proc_native.returncode, 2)
            self.assertIn("ADR-0021", proc_native.stderr)
        self.assertFalse((CI_DIR / "__pycache__").exists())


if __name__ == "__main__":
    unittest.main()
