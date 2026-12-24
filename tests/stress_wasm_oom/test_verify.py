"""Regression checks for the WASM OOM verifier without a compiler or device."""
import importlib.util
from pathlib import Path
import sys
import unittest

sys.dont_write_bytecode = True

spec = importlib.util.spec_from_file_location("stress_wasm_oom_verify", Path(__file__).with_name("verify.py"))
verify = importlib.util.module_from_spec(spec)
spec.loader.exec_module(verify)


class OomReportTests(unittest.TestCase):
    def test_require_raises_on_false_with_detail(self):
        verify.require(True, "should not raise")
        with self.assertRaisesRegex(RuntimeError, "exact failure detail"):
            verify.require(False, "exact failure detail")

    def test_zero_stl_scanner_enforces_adr0012_boundary(self):
        allowed_snippets = (
            "std::move(a); std::forward<T>(b); std::swap(a, b);",
            "std::atomic<uint64_t> n; std::atomic_flag f; n.load(std::memory_order_relaxed);",
            "static_assert(std::is_trivially_copyable_v<int>); auto m = std::numeric_limits<uint64_t>::max();",
            "#include <stdint.h>\n#include <stddef.h>\n#include <string.h>\n#include <foundation.hpp>",
        )
        for snippet in allowed_snippets:
            with self.subTest(allowed=snippet):
                self.assertTrue(verify.check_zero_stl_text(snippet))

        forbidden_snippets = (
            "#include <vector>",
            '#include "string"',
            "#  include <unordered_map>",
            "#include <memory>",
            "#include <algorithm>",
            "#include <thread>",
            "#include <mutex>",
            "std::vector<int> v;",
            "std::string s;",
            "std::unique_ptr<int> p;",
            "std::function<void()> fn;",
            "std::sort(a, b);",
            "std::cout << 1;",
        )
        for snippet in forbidden_snippets:
            with self.subTest(forbidden=snippet):
                self.assertFalse(verify.check_zero_stl_text(snippet))

    def test_audit_zero_stl_passes_on_suite_sources(self):
        audited = verify.audit_zero_stl()
        self.assertGreaterEqual(len(audited), 5)
        for required_file in ("main.cpp", "stress_harness.hpp", "oom_allocator.hpp"):
            self.assertIn(required_file, audited)

    def test_stl_symbol_and_forbidden_link_scanners(self):
        for bad_sym in (
            "std::__2::vector<int>",
            "std::basic_string<char>",
            "std::unordered_map<int, int>",
            "std::shared_ptr<Foo>",
            "std::function<void()>",
        ):
            with self.subTest(bad_sym=bad_sym):
                self.assertIsNotNone(verify.STL_SYMBOLS.search(bad_sym))
        for clean_sym in (
            "nova::Array<uint8_t>",
            "nova::stress_oom::StreamHasher::MixBytes(void const*, unsigned long)",
            "std::atomic<unsigned long long>",
        ):
            with self.subTest(clean_sym=clean_sym):
                self.assertIsNone(verify.STL_SYMBOLS.search(clean_sym))

        for bad_dep in ("user32.dll", "vulkan-1", "WebGL", "d3d12.lib", "daScript", "RmlUi", "jolt"):
            with self.subTest(bad_dep=bad_dep):
                self.assertIsNotNone(verify.FORBIDDEN_LINK.search(bad_dep))
        for clean_dep in ("nova_foundation", "nova_scene", "nova_rhi", "nova_asset", "nova_vfx"):
            with self.subTest(clean_dep=clean_dep):
                self.assertIsNone(verify.FORBIDDEN_LINK.search(clean_dep))

    def test_parse_kv_extracts_pairs_and_skips_bare_tokens(self):
        parsed = verify.parse_kv("SCENARIO S1 status=PASS checks=42 note=a=b bare_token digest=0123456789abcdef")
        self.assertEqual(
            parsed,
            {
                "status": "PASS",
                "checks": "42",
                "note": "a=b",
                "digest": "0123456789abcdef",
            },
        )
        self.assertEqual(verify.parse_kv("HEADER_ONLY"), {})
        self.assertEqual(verify.parse_kv("   "), {})

    def test_heap_stub_must_itself_return_false(self):
        imports = [
            {"module": "env", "name": "emscripten_resize_heap"},
            {"module": "wasi_snapshot_preview1", "name": "fd_write"},
        ]
        classic = "function _emscripten_resize_heap(size) { return false; }"
        arrow = "var _emscripten_resize_heap=requestedSize=>{var oldSize=HEAPU8.length;requestedSize>>>=0;return false};"
        paren_arrow = "var _emscripten_resize_heap = (requestedSize) => { return false; };"
        for good in (classic, arrow, paren_arrow):
            with self.subTest(good=good):
                verify.validate_wasm_glue("release", imports, good)
        verify.validate_wasm_glue("release", [], classic)

        for bad in (
            classic.replace("false", "true") + "function unrelated(){return false}",
            arrow.replace("return", "abort();return"),
            arrow.replace("return", "throw new Error();return"),
            arrow.replace("return", "abortOnCannotGrowMemory(requestedSize);return"),
            "wasmMemory.grow(1);" + arrow,
            "wasmMemory . grow(1);" + arrow,
            "function other(){return false;}",
        ):
            with self.subTest(bad=bad), self.assertRaises(RuntimeError):
                verify.validate_wasm_glue("release", imports, bad)
        with self.assertRaisesRegex(RuntimeError, "unexpected wasm imports"):
            verify.validate_wasm_glue("release", [{"module": "unexpected", "name": "x"}], arrow)

    def test_output_may_share_drive_but_not_source_tree(self):
        root = verify.ROOT
        sibling = root.parent / "NovaChecks" / "oom"
        self.assertEqual(verify.validate_output(sibling), sibling.resolve())
        for path in (
            root,
            root / "tests",
            root / "tests" / "stress_wasm_oom" / "run",
            root.parent / "NovaChecks" / ".." / root.name / "build",
        ):
            with self.subTest(path=path), self.assertRaisesRegex(RuntimeError, "out-of-tree"):
                verify.validate_output(path)

    def test_scenarios_require_distinct_coverage_and_consistent_totals(self):
        names = (
            "S1_ASSET_OOM_HYDRATION",
            "S3_SCENE_OOM_ROLLBACK",
            "S4_VFX_OOM_PRESSURE",
            "S7_CROSS_SUBSYSTEM_ENDURANCE",
        )
        lines = [
            f"SCENARIO {name} status=PASS checks=5 failures=0 injected=2 recoveries=1 leaks=0"
            for name in names
        ]
        summary = dict(scenarios="4", checks="20", failures="0", injected="8", recoveries="4", leaks="0")
        verify.validate_scenarios("release", lines, summary)
        # Order of the 4 distinct scenarios must not matter.
        verify.validate_scenarios("release", list(reversed(lines)), summary)

        for bad in (
            lines[:-1],
            lines[:-1] + lines[:1],
            lines + lines[:1],
            [*lines[:-1], "SCENARIO S9_UNKNOWN status=PASS checks=5 failures=0 injected=2 recoveries=1 leaks=0"],
        ):
            with self.subTest(bad=bad), self.assertRaisesRegex(RuntimeError, "scenarios"):
                verify.validate_scenarios("release", bad, summary)

        for bad_summary in (
            {**summary, "scenarios": "3"},
            {**summary, "failures": "1"},
            {**summary, "leaks": "1"},
            {k: v for k, v in summary.items() if k != "leaks"},
        ):
            with self.subTest(bad_summary=bad_summary), self.assertRaisesRegex(RuntimeError, "summary"):
                verify.validate_scenarios("release", lines, bad_summary)

        for bad_line in (
            lines[0].replace("status=PASS", "status=FAIL"),
            lines[0].replace("failures=0", "failures=1"),
            lines[0].replace("leaks=0", "leaks=1"),
        ):
            with self.subTest(bad_line=bad_line), self.assertRaisesRegex(RuntimeError, "scenario failure"):
                verify.validate_scenarios("release", [bad_line, *lines[1:]], summary)

        for field in ("checks", "injected", "recoveries"):
            for bad_val in ("0", "-1", "abc"):
                mutated = lines[0].replace(f"{field}=", f"{field}={bad_val}_drop_").split("_drop_")[0]
                tail = lines[0].split(f"{field}=", 1)[1].split(" ", 1)[1]
                bad_line = f"{mutated} {tail}"
                with self.subTest(field=field, bad_val=bad_val), self.assertRaisesRegex(RuntimeError, field):
                    verify.validate_scenarios("release", [bad_line, *lines[1:]], summary)
            with self.subTest(field=field), self.assertRaisesRegex(RuntimeError, field):
                verify.validate_scenarios("release", lines, {**summary, field: "0"})

    def test_release_requires_real_wasm32_exhaustion(self):
        line = (
            "TARGET_CAP_PROBE target=wasm32_capped_release ptr_bits=32 huge_rejected=1 "
            "exhausted_1mib=16 recovered=1 leaks=0"
        )
        verify.validate_cap("wasm_capped_release", line, [])
        verify.validate_cap("wasm_capped_release", line.replace("16", "31"), [])
        for bad, lsan in (
            (line.replace("bits=32", "bits=64"), []),
            (line.replace("wasm32_capped_release", "wasm32_asan_ubsan_lsan"), []),
            (line.replace("huge_rejected=1", "huge_rejected=0"), []),
            (line.replace("leaks=0", "leaks=1"), []),
            (line.replace("16", "15"), []),
            (line.replace("16", "32"), []),
            (line.replace("16", "abc"), []),
            (line.replace("recovered=1", "recovered=0"), []),
            (line, ["SANITIZER_LSAN_CHECK status=CLEAN"]),
        ):
            with self.subTest(bad=bad, lsan=lsan), self.assertRaises(RuntimeError):
                verify.validate_cap("wasm_capped_release", bad, lsan)

    def test_sanitizer_requires_its_own_probe_and_one_clean_lsan_result(self):
        line = (
            "TARGET_CAP_PROBE target=wasm32_asan_ubsan_lsan ptr_bits=32 huge_rejected=1 "
            "exhausted_1mib=0 recovered=1 leaks=0"
        )
        clean = ["SANITIZER_LSAN_CHECK status=CLEAN"]
        verify.validate_cap("wasm_asan_ubsan_lsan", line, clean)
        for bad, lsan in (
            (line, []),
            (line, clean * 2),
            (line, ["SANITIZER_LSAN_CHECK status=LEAK"]),
            (line.replace("bits=32", "bits=64"), clean),
            (line.replace("huge_rejected=1", "huge_rejected=0"), clean),
            (line.replace("recovered=1", "recovered=0"), clean),
            (line.replace("leaks=0", "leaks=1"), clean),
            (line.replace("1mib=0", "1mib=1"), clean),
            (line.replace("1mib=0", "1mib=16"), clean),
            (line.replace("asan_ubsan_lsan", "capped_release"), clean),
        ):
            with self.subTest(bad=bad, lsan=lsan), self.assertRaises(RuntimeError):
                verify.validate_cap("wasm_asan_ubsan_lsan", bad, lsan)
        with self.assertRaises(KeyError):
            verify.validate_cap("unknown_cfg", line, [])


if __name__ == "__main__":
    unittest.main()
