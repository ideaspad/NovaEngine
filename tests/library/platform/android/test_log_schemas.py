"""Unit, negative mutation, and live-repo parity tests for check_log_schemas.py."""
from __future__ import annotations

import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

_HERE = Path(__file__).resolve().parent
_REPO_ROOT = _HERE.parents[3]
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import check_log_schemas as cls

_CLONED_FILES = (
    *cls.CPP_SOURCES.keys(),
    "shells/ios/library/host.hpp",
    *cls.PYTHON_VERIFIERS,
)


def _clone_fixture_repo(dest: Path) -> Path:
    for rel in _CLONED_FILES:
        src = _REPO_ROOT / rel
        dst = dest / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dst)
    return dest


def _finding_codes(report: dict) -> set[str]:
    return {item["code"] for item in report["findings"]}


class LogSchemaParityTests(unittest.TestCase):
    # --- Live repo & clean baseline tests ---

    def test_01_live_repo_scan_passes_with_zero_findings(self):
        report = cls.audit_repo(_REPO_ROOT)
        self.assertTrue(report["ok"], f"unexpected findings: {report['findings']}")
        self.assertEqual(report["findingCount"], 0)
        self.assertEqual(report["cppSourcesScanned"], 6)
        self.assertEqual(report["pythonVerifiersScanned"], 4)

        streams = report["streams"]
        self.assertEqual(streams["NOVA_VULKAN"]["emitterStatus"], "emitted_in_source")
        self.assertEqual(streams["NOVA_VULKAN"]["events"]["<root>"]["fieldCount"], 10)
        self.assertEqual(streams["NOVA_ANDROID"]["emitterStatus"], "emitted_in_source")
        self.assertEqual(
            set(streams["NOVA_ANDROID"]["events"].keys()),
            {"application", "state", "input", "receipt", "present", "release"},
        )
        self.assertEqual(streams["NOVA_IOS"]["emitterStatus"], "emitted_in_source")
        self.assertEqual(
            set(streams["NOVA_IOS"]["events"].keys()),
            {"application", "state", "input", "receipt", "present", "interrupted", "release", "staticPolicyViolation"},
        )
        self.assertEqual(streams["NOVA_GLES3"]["emitterStatus"], "emitted_in_source")
        self.assertEqual(streams["NOVA_GLES3"]["events"]["<root>"]["fieldCount"], 9)
        self.assertEqual(streams["NOVA_METAL"]["emitterStatus"], "emitted_in_source")
        record = streams["NOVA_METAL"]["events"]["<root>"]
        self.assertEqual(record["source"], "shells/ios/library/host.mm")
        self.assertEqual(record["fields"], {
            "gpuFamily": "string", "mslVersion": "string", "osVersion": "string", "deviceName": "string",
            "backend": "string", "ready": "bool", "simulator": "bool", "readbackSupported": "bool",
        })

    def test_02_cloned_fixture_baseline_passes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_fixture_repo(Path(tmp))
            report = cls.audit_repo(root)
            self.assertTrue(report["ok"], report["findings"])
            self.assertEqual(report["findingCount"], 0)

    # --- NOVA_VULKAN drift & type negative tests ---

    def test_03_detect_extra_field_in_vulkan_cpp(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_fixture_repo(Path(tmp))
            vk_cpp = root / "engine/rendering/library/src/vulkan.cpp"
            text = vk_cpp.read_text(encoding="utf-8")
            mutated = text.replace(
                '\\"driver\\":\\"0x%x\\"}',
                '\\"driver\\":\\"0x%x\\",\\"extraFlag\\":%u}',
                1,
            )
            self.assertNotEqual(text, mutated)
            vk_cpp.write_text(mutated, encoding="utf-8")
            report = cls.audit_repo(root)
            self.assertFalse(report["ok"])
            self.assertIn("VULKAN_SCHEMA_DRIFT", _finding_codes(report))

    def test_04_detect_removed_field_in_vulkan_cpp(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_fixture_repo(Path(tmp))
            vk_cpp = root / "engine/rendering/library/src/vulkan.cpp"
            text = vk_cpp.read_text(encoding="utf-8")
            mutated = text.replace(',\\"driver\\":\\"0x%x\\"', "", 1)
            self.assertNotEqual(text, mutated)
            vk_cpp.write_text(mutated, encoding="utf-8")
            report = cls.audit_repo(root)
            self.assertFalse(report["ok"])
            codes = _finding_codes(report)
            self.assertIn("VULKAN_SCHEMA_DRIFT", codes)
            self.assertIn("RUNNER_UNKNOWN_VULKAN_FIELD", codes)

    def test_05_detect_vulkan_value_type_drift(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_fixture_repo(Path(tmp))
            vk_cpp = root / "engine/rendering/library/src/vulkan.cpp"
            text = vk_cpp.read_text(encoding="utf-8")
            # Quoting %s turns JSON bool into JSON string!
            mutated = text.replace('\\"ready\\":%s', '\\"ready\\":\\"%s\\"', 1)
            self.assertNotEqual(text, mutated)
            vk_cpp.write_text(mutated, encoding="utf-8")
            report = cls.audit_repo(root)
            self.assertFalse(report["ok"])
            self.assertIn("VULKAN_TYPE_DRIFT", _finding_codes(report))

    def test_06_detect_duplicate_key_in_cpp_format_string(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_fixture_repo(Path(tmp))
            vk_cpp = root / "engine/rendering/library/src/vulkan.cpp"
            text = vk_cpp.read_text(encoding="utf-8")
            mutated = text.replace('\\"stage\\":%u', '\\"stage\\":%u,\\"stage\\":%u', 1)
            self.assertNotEqual(text, mutated)
            vk_cpp.write_text(mutated, encoding="utf-8")
            report = cls.audit_repo(root)
            self.assertFalse(report["ok"])
            self.assertIn("DUPLICATE_CPP_JSON_KEY", _finding_codes(report))

    # --- NOVA_ANDROID & GLES3 drift negative tests ---

    def test_07_detect_removed_field_in_android_host_cpp(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_fixture_repo(Path(tmp))
            host_cpp = root / "shells/android/library/host.cpp"
            text = host_cpp.read_text(encoding="utf-8")
            mutated = text.replace(',\\"sourceReferences\\":%" PRIu64 "', "", 1)
            self.assertNotEqual(text, mutated)
            host_cpp.write_text(mutated, encoding="utf-8")
            report = cls.audit_repo(root)
            self.assertFalse(report["ok"])
            codes = _finding_codes(report)
            self.assertIn("ANDROID_FIELD_SET_DRIFT", codes)
            self.assertIn("RUNNER_UNKNOWN_FIELD", codes)

    def test_08_detect_unknown_event_in_android_host_cpp(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_fixture_repo(Path(tmp))
            host_cpp = root / "shells/android/library/host.cpp"
            text = host_cpp.read_text(encoding="utf-8")
            mutated = text.replace(
                '"NOVA_ANDROID {\\"event\\":\\"receipt\\"',
                '"NOVA_ANDROID {\\"event\\":\\"receipt_v2\\"',
                1,
            )
            self.assertNotEqual(text, mutated)
            host_cpp.write_text(mutated, encoding="utf-8")
            report = cls.audit_repo(root)
            self.assertFalse(report["ok"])
            codes = _finding_codes(report)
            self.assertIn("ANDROID_EVENT_SET_DRIFT", codes)
            self.assertIn("RUNNER_EVENT_SET_DRIFT", codes)

    def test_09_detect_verify_gles3_log_schema_drift(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_fixture_repo(Path(tmp))
            gles_py = root / "tests/library/platform/android/verify_gles3_log.py"
            text = gles_py.read_text(encoding="utf-8")
            mutated = text.replace('"sourceReferences",', '"sourceReferences", "phantomField",', 1)
            self.assertNotEqual(text, mutated)
            gles_py.write_text(mutated, encoding="utf-8")
            report = cls.audit_repo(root)
            self.assertFalse(report["ok"])
            self.assertIn("ANDROID_FIELD_SET_DRIFT", _finding_codes(report))

    def test_10_detect_android_runner_phantom_field_access(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_fixture_repo(Path(tmp))
            runner = root / "tests/library/platform/android/run_device.py"
            text = runner.read_text(encoding="utf-8")
            mutated = text.replace(
                'tgen = evt.get("targetGeneration")',
                'tgen = evt.get("targetGeneration"); _ = evt.get("nonexistentSurfaceMetric")',
                1,
            )
            self.assertNotEqual(text, mutated)
            runner.write_text(mutated, encoding="utf-8")
            report = cls.audit_repo(root)
            self.assertFalse(report["ok"])
            self.assertIn("RUNNER_UNKNOWN_FIELD", _finding_codes(report))

    # --- NOVA_IOS & NOVA_METAL drift negative tests ---

    def test_11_detect_removed_field_in_ios_host_mm(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_fixture_repo(Path(tmp))
            host_mm = root / "shells/ios/library/host.mm"
            text = host_mm.read_text(encoding="utf-8")
            mutated = text.replace(',\\"consumed\\":%s', "", 1)
            self.assertNotEqual(text, mutated)
            host_mm.write_text(mutated, encoding="utf-8")
            report = cls.audit_repo(root)
            self.assertFalse(report["ok"])
            self.assertIn("RUNNER_UNKNOWN_FIELD", _finding_codes(report))

    def test_12_detect_inconsistent_multi_site_ios_event_schema(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_fixture_repo(Path(tmp))
            host_mm = root / "shells/ios/library/host.mm"
            text = host_mm.read_text(encoding="utf-8")
            mutated = text.replace(
                '\\"reason\\":\\"vmInNativeBuild\\"}',
                '\\"reason\\":\\"vmInNativeBuild\\",\\"image\\":\\"%s\\"}',
                1,
            )
            self.assertNotEqual(text, mutated)
            host_mm.write_text(mutated, encoding="utf-8")
            report = cls.audit_repo(root)
            self.assertFalse(report["ok"])
            self.assertIn("INCONSISTENT_MULTI_SITE_SCHEMA", _finding_codes(report))

    def test_13_detect_ios_runner_phantom_field_access(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_fixture_repo(Path(tmp))
            ios_runner = root / "tests/library/platform/ios/run_device.py"
            text = ios_runner.read_text(encoding="utf-8")
            mutated = text.replace(
                'lost = evt.get("lost")',
                'lost = evt.get("lost"); _ = evt.get("phantomIosKey")',
                1,
            )
            self.assertNotEqual(text, mutated)
            ios_runner.write_text(mutated, encoding="utf-8")
            report = cls.audit_repo(root)
            self.assertFalse(report["ok"])
            self.assertIn("RUNNER_UNKNOWN_FIELD", _finding_codes(report))

    def test_14_metal_missing_valid_and_invalid_contracts(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_fixture_repo(Path(tmp))
            host = root / "shells/ios/library/host.mm"
            host.write_text(host.read_text(encoding="utf-8").replace("NOVA_METAL ", "NO_METAL "), encoding="utf-8")
            self.assertIn("METAL_MISSING_EMITTER", _finding_codes(cls.audit_repo(root)))
            metal_mm = root / "engine/rendering/library/src/metal.mm"
            base_text = metal_mm.read_text(encoding="utf-8")

            # Valid NOVA_METAL emitter matches ios/run_device.py _verify_metal_records()
            valid_log = (
                '\nstatic void _LogTest() { const char* s = '
                '"NOVA_METAL {\\"ready\\":%s,\\"backend\\":\\"metal\\",\\"gpuFamily\\":\\"%s\\",'
                '\\"mslVersion\\":\\"%s\\",\\"osVersion\\":\\"%s\\",\\"deviceName\\":\\"%s\\",'
                '\\"nvshVersion\\":%u,\\"readbackSupported\\":%s}"; (void)s; }\n'
            )
            metal_mm.write_text(base_text + valid_log, encoding="utf-8")
            ok_rep = cls.audit_repo(root)
            self.assertTrue(ok_rep["ok"], ok_rep["findings"])
            self.assertEqual(ok_rep["streams"]["NOVA_METAL"]["emitterStatus"], "emitted_in_source")

            # Invalid NOVA_METAL emitter missing required mslVersion & quoting ready
            bad_log = (
                '\nstatic void _LogTest() { const char* s = '
                '"NOVA_METAL {\\"ready\\":\\"%s\\",\\"gpuFamily\\":\\"%s\\",'
                '\\"osVersion\\":\\"%s\\",\\"deviceName\\":\\"%s\\"}"; (void)s; }\n'
            )
            metal_mm.write_text(base_text + bad_log, encoding="utf-8")
            bad_rep = cls.audit_repo(root)
            self.assertFalse(bad_rep["ok"])
            codes = _finding_codes(bad_rep)
            self.assertIn("METAL_MISSING_REQUIRED_FIELD", codes)
            self.assertIn("METAL_TYPE_DRIFT", codes)

    # --- Backend isolation & flag constant parity negative tests ---

    def test_gles3_live_context_required_on_real_window(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_fixture_repo(Path(tmp))
            path = root / "engine/rendering/library/src/gles3.cpp"
            source = path.read_text("utf-8")
            for field, change, code in (
                ("NOVA_GLES3 ", "NO_CONTEXT ", "GLES3_MISSING_EMITTER"),
                ("rendererHex", "model", "GLES3_SCHEMA_DRIFT"),
                (r'\"pbuffer\":%s', r'\"pbuffer\":\"%s\"', "GLES3_TYPE_DRIFT"),
            ):
                with self.subTest(code=code):
                    self.assertIn(field, source)
                    path.write_text(source.replace(field, change), encoding="utf-8")
                    self.assertIn(code, _finding_codes(cls.audit_repo(root)))
            path.write_text(source, encoding="utf-8")
            self.assertTrue(cls.audit_repo(root)["ok"])

    def test_15_detect_gles3_cpp_emitting_nova_vulkan(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_fixture_repo(Path(tmp))
            gles_cpp = root / "engine/rendering/library/src/gles3.cpp"
            text = gles_cpp.read_text(encoding="utf-8")
            injected = (
                '\nstatic const char* kBad = '
                '"NOVA_VULKAN {\\"ready\\":false,\\"stage\\":0,\\"loaderApi\\":\\"0x0\\",'
                '\\"instanceApi\\":\\"0x0\\",\\"deviceApi\\":\\"0x0\\",\\"enabledApi\\":\\"0x0\\",'
                '\\"policy\\":\\"none\\",\\"vendor\\":\\"0x0\\",\\"device\\":\\"0x0\\",\\"driver\\":\\"0x0\\"}";\n'
            )
            gles_cpp.write_text(text + injected, encoding="utf-8")
            report = cls.audit_repo(root)
            self.assertFalse(report["ok"])
            self.assertIn("BACKEND_STREAM_ISOLATION_VIOLATION", _finding_codes(report))

    def test_16_detect_android_and_ios_flag_constant_drift(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_fixture_repo(Path(tmp))
            gles_py = root / "tests/library/platform/android/verify_gles3_log.py"
            orig_gles = gles_py.read_text(encoding="utf-8")
            gles_py.write_text(orig_gles.replace("FLAG_CANCEL = 16", "FLAG_CANCEL = 32", 1), encoding="utf-8")
            rep1 = cls.audit_repo(root)
            self.assertFalse(rep1["ok"])
            self.assertIn("FLAG_CONSTANT_DRIFT", _finding_codes(rep1))
            gles_py.write_text(orig_gles, encoding="utf-8")

            ios_runner = root / "tests/library/platform/ios/run_device.py"
            orig_ios = ios_runner.read_text(encoding="utf-8")
            ios_runner.write_text(orig_ios.replace("FLAG_INTERRUPTED = 32", "FLAG_INTERRUPTED = 64", 1), encoding="utf-8")
            rep2 = cls.audit_repo(root)
            self.assertFalse(rep2["ok"])
            self.assertIn("FLAG_CONSTANT_DRIFT", _finding_codes(rep2))
            ios_runner.write_text(orig_ios, encoding="utf-8")

            # Clean restore passes
            self.assertTrue(cls.audit_repo(root)["ok"])

    def test_17_detect_malformed_gles3_template_and_comments_ignored(self):
        # Comments containing NOVA_VULKAN must not trigger false positives
        recs, fnds = cls.extract_cpp_log_schemas(
            '// NOVA_VULKAN {"ready":true}\n/* NOVA_GLES3 {broken */\nconst char* ok = "hello";\n',
            "test.cpp",
        )
        self.assertEqual(recs, [])
        self.assertEqual(fnds, [])

        # Malformed NOVA_GLES3 template in a real string literal MUST be flagged
        _, bad_fnds = cls.extract_cpp_log_schemas(
            'const char* bad = "NOVA_GLES3 {\\"event\\":\\"state\\",\\"bad\\":%u,}";\n',
            "gles3.cpp",
        )
        self.assertTrue(any(f.code == "TRAILING_COMMA_CPP_JSON" for f in bad_fnds))

    def test_18_path_safety_and_cli_modes(self):
        # Drive-relative path rejected
        with self.assertRaisesRegex(cls.SchemaParityError, "drive-relative path rejected"):
            cls.audit_repo(Path("C:relative_repo"))

        script = _HERE / "check_log_schemas.py"
        with tempfile.TemporaryDirectory() as tmp:
            out_json = Path(tmp) / "parity.json"
            proc = subprocess.run(
                [sys.executable, "-B", str(script), "--repo-root", str(_REPO_ROOT),
                 "--json", "--out", str(out_json)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr)
            parsed = json.loads(proc.stdout)
            self.assertTrue(parsed["ok"])
            self.assertEqual(json.loads(out_json.read_text(encoding="utf-8")), parsed)

            # Refuse overwrite of existing --out
            overwrite = subprocess.run(
                [sys.executable, "-B", str(script), "--repo-root", str(_REPO_ROOT), "--out", str(out_json)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(overwrite.returncode, 1)
            self.assertIn("refusing to overwrite", overwrite.stderr)

            # Failing mutated clone exits 1
            bad_root = _clone_fixture_repo(Path(tmp) / "bad_repo")
            (bad_root / "engine/rendering/library/src/vulkan.cpp").unlink()
            bad_proc = subprocess.run(
                [sys.executable, "-B", str(script), "--repo-root", str(bad_root)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(bad_proc.returncode, 1)
            self.assertIn("MISSING_CPP_SOURCE", bad_proc.stderr)


if __name__ == "__main__":
    unittest.main()
