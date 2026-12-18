"""Regression checks for the WASM OOM verifier without a compiler or device."""
import importlib.util
from pathlib import Path
import unittest

spec = importlib.util.spec_from_file_location("stress_wasm_oom_verify", Path(__file__).with_name("verify.py"))
verify = importlib.util.module_from_spec(spec)
spec.loader.exec_module(verify)


class OomReportTests(unittest.TestCase):
    def test_heap_stub_must_itself_return_false(self):
        imports = [{"module": "env", "name": "emscripten_resize_heap"}]
        classic = "function _emscripten_resize_heap(size) { return false; }"
        arrow = "var _emscripten_resize_heap=requestedSize=>{var oldSize=HEAPU8.length;requestedSize>>>=0;return false};"
        for good in (classic, arrow):
            verify.validate_wasm_glue("release", imports, good)
        for bad in (classic.replace("false", "true") + "function unrelated(){return false}",
                    arrow.replace("return", "abort();return"), "wasmMemory.grow(1);" + arrow):
            with self.subTest(bad=bad), self.assertRaises(RuntimeError):
                verify.validate_wasm_glue("release", imports, bad)
        with self.assertRaisesRegex(RuntimeError, "unexpected wasm imports"):
            verify.validate_wasm_glue("release", [{"module": "unexpected", "name": "x"}], arrow)

    def test_output_may_share_drive_but_not_source_tree(self):
        root = verify.ROOT
        sibling = root.parent / "NovaChecks" / "oom"
        self.assertEqual(verify.validate_output(sibling), sibling.resolve())
        for path in (root, root / "tests", root.parent / "NovaChecks" / ".." / root.name / "build"):
            with self.subTest(path=path), self.assertRaisesRegex(RuntimeError, "out-of-tree"):
                verify.validate_output(path)

    def test_scenarios_require_distinct_coverage_and_consistent_totals(self):
        names = ("S1_ASSET_OOM_HYDRATION", "S3_SCENE_OOM_ROLLBACK",
                 "S4_VFX_OOM_PRESSURE", "S7_CROSS_SUBSYSTEM_ENDURANCE")
        lines = [f"SCENARIO {name} status=PASS checks=5 failures=0 injected=2 recoveries=1 leaks=0"
                 for name in names]
        summary = dict(scenarios="4", checks="20", failures="0", injected="8", recoveries="4", leaks="0")
        verify.validate_scenarios("release", lines, summary)
        for bad in (lines[:-1], lines[:-1] + lines[:1], lines + lines[:1]):
            with self.subTest(bad=bad), self.assertRaisesRegex(RuntimeError, "scenarios"):
                verify.validate_scenarios("release", bad, summary)
        for field in ("checks", "injected", "recoveries"):
            with self.subTest(field=field), self.assertRaisesRegex(RuntimeError, field):
                verify.validate_scenarios("release", lines, {**summary, field: "0"})

    def test_release_requires_real_wasm32_exhaustion(self):
        line = ("TARGET_CAP_PROBE target=wasm32_capped_release ptr_bits=32 huge_rejected=1 "
                "exhausted_1mib=16 recovered=1 leaks=0")
        verify.validate_cap("wasm_capped_release", line, [])
        for bad in (line.replace("bits=32", "bits=64"), line.replace("16", "15"),
                    line.replace("16", "32"), line.replace("recovered=1", "recovered=0")):
            with self.subTest(bad=bad), self.assertRaises(RuntimeError):
                verify.validate_cap("wasm_capped_release", bad, [])

    def test_sanitizer_requires_its_own_probe_and_one_clean_lsan_result(self):
        line = ("TARGET_CAP_PROBE target=wasm32_asan_ubsan_lsan ptr_bits=32 huge_rejected=1 "
                "exhausted_1mib=0 recovered=1 leaks=0")
        clean = ["SANITIZER_LSAN_CHECK status=CLEAN"]
        verify.validate_cap("wasm_asan_ubsan_lsan", line, clean)
        for bad, lsan in ((line, []), (line, clean * 2), (line.replace("1mib=0", "1mib=16"), clean),
                          (line.replace("asan_ubsan_lsan", "capped_release"), clean)):
            with self.subTest(bad=bad, lsan=lsan), self.assertRaises(RuntimeError):
                verify.validate_cap("wasm_asan_ubsan_lsan", bad, lsan)


if __name__ == "__main__":
    unittest.main()
