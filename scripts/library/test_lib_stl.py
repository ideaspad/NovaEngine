"""Unit, negative, and live-repo tests for ADR-0012 SPEC-010 LIB zero-STL scanner."""

from __future__ import annotations

import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout

sys.dont_write_bytecode = True

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import check_lib_stl as scanner


class CheckLibStlUnitTests(unittest.TestCase):
    def setUp(self) -> None:
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()

    def _write(self, rel_path: str, content: str) -> Path:
        full = self.root / rel_path
        full.parent.mkdir(parents=True, exist_ok=True)
        full.write_text(content, encoding="utf-8")
        return full

    def _populate_all_default_targets(self) -> None:
        for target in scanner.FIXED_LIB_TARGETS:
            self._write(f"{target}/clean.hpp", "#pragma once\n#include <stdint.h>\n#include <stddef.h>\n")
        self._write("shells/windows_dx12/library/host.cpp", "#include <stdint.h>\n")
        self._write("shells/web/library/host.cpp", "#include <stddef.h>\n")
        self._write("shells/android/library/host.cpp", "#include <atomic>\n")

    # ------------------------------------------------------------------
    # Positive tests: allowed low-level primitives, comments, literals
    # ------------------------------------------------------------------

    def test_allowed_low_level_primitives_pass_with_zero_violations(self) -> None:
        source = """\
#pragma once
#include <new>
#include <utility>
#include <type_traits>
#include <initializer_list>
#include <limits>
#include <atomic>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <stdint.h>
#include <stddef.h>
#include <cstdint>
#include <cstddef>
#include <string.h>
#include <cstring>
#include <stdio.h>
#include <cstdio>
#include <stdlib.h>
#include <math.h>
#include <float.h>
#include <errno.h>
#include <cerrno>
#include <inttypes.h>
#include <assert.h>
#include <time.h>
#include <wchar.h>
#include "nova/array.hpp"
#include "nova/string.hpp"

namespace nova::test {
static_assert(std::is_trivially_copyable_v<uint32_t>);
static_assert(std::is_same_v<size_t, std::size_t>);

struct Counter {
    std::atomic<uint64_t> value{0};
    std::mutex lock;

    void Add(uint64_t delta) noexcept {
        value.fetch_add(delta, std::memory_order_relaxed);
    }

    uint64_t Load() const noexcept {
        return value.load(std::memory_order_acquire);
    }

    void Store(uint64_t next) noexcept {
        value.store(std::move(next), std::memory_order_release);
    }
};

template <typename T>
void SwapValues(T& a, T& b) noexcept {
    T tmp = std::move(a);
    a = std::move(b);
    b = std::move(tmp);
    std::swap(a, b);
}

inline void* AllocateNoThrow(size_t bytes) noexcept {
    return new (std::nothrow) uint8_t[bytes];
}

inline size_t Measure(const char* text) noexcept {
    return std::strlen(text);
}

// Engine-owned types sharing similar names must never be confused with std::
struct EngineTypes {
    nova::Array<uint32_t> items;
    nova::String label;
    nova::Span<const uint8_t> bytes;
    nova::Unique<Counter> counter;
};
} // namespace nova::test
"""
        violations, headers, symbols = scanner.scan_text("engine/library/src/clean.hpp", source)
        self.assertEqual(violations, [])
        for expected_hdr in ("<new>", "<utility>", "<type_traits>", "<atomic>", "<stdint.h>", "<stddef.h>", "<mutex>"):
            self.assertIn(expected_hdr, headers)
        for expected_sym in ("std::atomic", "std::move", "std::swap", "std::nothrow", "std::is_same_v", "std::mutex"):
            self.assertIn(expected_sym, symbols)

    def test_comments_and_string_literals_do_not_false_positive(self) -> None:
        source = r'''
// Forbidden in code, allowed in prose comments: #include <vector> std::string std::unique_ptr
/*
 * Multi-line comment:
 * #include <iostream>
 * using namespace std;
 * std::unordered_map<int, int> m;
 */
#include <stdint.h>
#include <string.h>
const char* a = "#include <vector> std::string std::shared_ptr<int>";
const char* b = "escaped quote \" std::vector<int> using namespace std;";
const char* c = R"delim(
#include <map>
std::iostream
std::unique_ptr<int>
using namespace std;
)delim";
const char* d = u8R"(std::vector<int>)";
constexpr char ch = 's';
int std_deviation = 42;
int zstd_frames = 7;
'''
        violations, _, _ = scanner.scan_text("engine/library/src/comments.cpp", source)
        self.assertEqual(violations, [])

    def test_private_bridge_may_include_vendor_header_without_direct_stl(self) -> None:
        source = """\
#include <atomic>
#include <new>
#include <stdint.h>
#include <spine/spine.h>

namespace nova::spine {
std::atomic<int64_t> g_live{0};
void* Alloc(size_t n) noexcept { return new (std::nothrow) uint8_t[n]; }
}
"""
        violations, _, _ = scanner.scan_text(
            "engine/extension/spine/private/spine_vendor_42_bridge.cpp",
            source,
            surface="private_bridge",
        )
        self.assertEqual(violations, [])

    def test_non_cpp_template_files_like_cmake_in_are_skipped(self) -> None:
        self._write("engine/library/NovaConfig.cmake.in", "#include <vector>\nstd::string\n")
        self._write("engine/library/generated.cpp.in", "#include <vector>\n")
        report = scanner.scan_repo(self.root, targets=["engine/library"])
        self.assertEqual(report.files_scanned, 1)
        self.assertEqual(len(report.violations), 1)
        self.assertEqual(report.violations[0].path, "engine/library/generated.cpp.in")

    # ------------------------------------------------------------------
    # Negative tests: forbidden STL headers across all categories
    # ------------------------------------------------------------------

    def test_forbidden_stl_headers_rejected_by_category(self) -> None:
        cases = [
            ("#include <vector>", "forbidden_container_header"),
            ("#include <array>", "forbidden_container_header"),
            ("#include <map>", "forbidden_container_header"),
            ("#include <unordered_map>", "forbidden_container_header"),
            ("#include <set>", "forbidden_container_header"),
            ("#include <deque>", "forbidden_container_header"),
            ("#include <list>", "forbidden_container_header"),
            ("#include <span >", "forbidden_container_header"),
            ('#include "string"', "forbidden_string_header"),
            ("#include <string_view>", "forbidden_string_header"),
            ("#include <regex>", "forbidden_string_header"),
            ("#include <format>", "forbidden_string_header"),
            ("#include <iostream>", "forbidden_stream_header"),
            ("#include <sstream>", "forbidden_stream_header"),
            ("#include <fstream>", "forbidden_stream_header"),
            ("#include <streambuf>", "forbidden_stream_header"),
            ("#include <filesystem>", "forbidden_stream_header"),
            ("#include <memory>", "forbidden_memory_header"),
            ("#include <memory_resource>", "forbidden_memory_header"),
            ("#include <functional>", "forbidden_vocabulary_header"),
            ("#include <optional>", "forbidden_vocabulary_header"),
            ("#include <variant>", "forbidden_vocabulary_header"),
            ("#include <tuple>", "forbidden_vocabulary_header"),
            ("#include <any>", "forbidden_vocabulary_header"),
            ("#include <stdexcept>", "forbidden_vocabulary_header"),
            ("#include <future>", "forbidden_vocabulary_header"),
            ("#include <chrono>", "forbidden_vocabulary_header"),
            ("#include <system_error>", "forbidden_vocabulary_header"),
            ("#include <exception>", "forbidden_vocabulary_header"),
            ("#include <typeinfo>", "forbidden_vocabulary_header"),
            ("#include <algorithm>", "forbidden_algorithm_header"),
            ("#include <iterator>", "forbidden_algorithm_header"),
            ("#include <ranges>", "forbidden_algorithm_header"),
            ("#include <random>", "forbidden_algorithm_header"),
            ("#include <bits/stdc++.h>", "forbidden_internal_stl_header"),
            ("#include <bits/stl_vector.h>", "forbidden_internal_stl_header"),
            ("#include <ext/hash_map>", "forbidden_internal_stl_header"),
            ("#include <experimental/filesystem>", "forbidden_internal_stl_header"),
            ("#include <experimental/optional>", "forbidden_internal_stl_header"),
            ("#include <experimental/simd>", "forbidden_internal_stl_header"),
            ("#include <__memory/unique_ptr.h>", "forbidden_internal_stl_header"),
            ("#include <xstring>", "forbidden_internal_stl_header"),
            ("#include <xmemory>", "forbidden_internal_stl_header"),
        ]
        for directive, expected_category in cases:
            with self.subTest(directive=directive):
                violations, _, _ = scanner.scan_text("engine/library/src/bad.cpp", directive + "\n")
                self.assertEqual(len(violations), 1, f"expected 1 violation for {directive}, got {violations}")
                self.assertEqual(violations[0].category, expected_category)
                self.assertEqual(violations[0].line, 1)

    def test_obfuscated_includes_and_line_continuations_preserve_line_numbers(self) -> None:
        cases = [
            ("// line 1\n#  include  /*gap*/ <memory>\n", 2, "forbidden_memory_header"),
            ("// line 1\n#include_next <vector>\n", 2, "forbidden_container_header"),
            ("// line 1\n#include <vec\\\ntor>\n", 2, "forbidden_container_header"),
            ("// line 1\nstd::\\\nvector<int> v;\n", 2, "forbidden_container_symbol"),
            ("// line 1\nimport <algorithm>;\n", 2, "forbidden_algorithm_header"),
            ("// line 1\nimport std;\n", 2, "forbidden_std_module"),
            ("// line 1\nexport import std.compat;\n", 2, "forbidden_std_module"),
        ]
        for code, expected_line, expected_category in cases:
            with self.subTest(code=code):
                violations, _, _ = scanner.scan_text("engine/scene/library/src/bad.cpp", code)
                self.assertGreaterEqual(len(violations), 1)
                self.assertEqual(violations[0].line, expected_line)
                self.assertEqual(violations[0].category, expected_category)

    # ------------------------------------------------------------------
    # Negative tests: forbidden std:: symbols, transitive leaks, aliases
    # ------------------------------------------------------------------

    def test_forbidden_std_symbols_even_with_allowed_headers(self) -> None:
        # <utility> is allowed, but std::pair / std::make_pair are forbidden by CPP_STYLE.md.
        cases = [
            ("std::vector<int> v;", "forbidden_container_symbol"),
            ("std::array<uint8_t, 4> a;", "forbidden_container_symbol"),
            ("std::unordered_map<int, int> m;", "forbidden_container_symbol"),
            ("std::span<const uint8_t> s;", "forbidden_container_symbol"),
            ("std::string name;", "forbidden_string_symbol"),
            ("std::string_view sv;", "forbidden_string_symbol"),
            ("std::u16string_view u16;", "forbidden_string_symbol"),
            ("std::wstring ws;", "forbidden_string_symbol"),
            ("auto s = std::to_string(42);", "forbidden_string_symbol"),
            ("std::cout << 1;", "forbidden_stream_symbol"),
            ("std::ostringstream oss;", "forbidden_stream_symbol"),
            ("std::ifstream in;", "forbidden_stream_symbol"),
            ("std::unique_ptr<int> p;", "forbidden_smart_pointer_symbol"),
            ("std::shared_ptr<int> sp;", "forbidden_smart_pointer_symbol"),
            ("auto u = std::make_unique<int>(1);", "forbidden_smart_pointer_symbol"),
            ("std::pmr::vector<int> pv;", "forbidden_smart_pointer_symbol"),
            ("std::pair<int, int> pr{1, 2};", "forbidden_vocabulary_symbol"),
            ("auto pr = std::make_pair(1, 2);", "forbidden_vocabulary_symbol"),
            ("std::optional<int> opt;", "forbidden_vocabulary_symbol"),
            ("std::variant<int, float> var;", "forbidden_vocabulary_symbol"),
            ("std::function<void()> cb;", "forbidden_vocabulary_symbol"),
            ("std::future<int> fut;", "forbidden_vocabulary_symbol"),
            ("std::chrono::milliseconds ms{1};", "forbidden_vocabulary_symbol"),
            ("std::error_code ec;", "forbidden_vocabulary_symbol"),
            ("std::exception_ptr ep;", "forbidden_vocabulary_symbol"),
            ("const std::type_info& ti = typeid(int);", "forbidden_vocabulary_symbol"),
            ("std::sort(a, b);", "forbidden_algorithm_symbol"),
            ("std::ranges::sort(a);", "forbidden_algorithm_symbol"),
            ("std::filesystem::path p;", "forbidden_algorithm_symbol"),
            ("std::__1::vector<int> v;", "forbidden_internal_stl_symbol"),
            ("std::__cxx11::basic_string<char> s;", "forbidden_internal_stl_symbol"),
            ("std::back_insert_iterator<int> it;", "forbidden_stl_spelling"),
            ("std::basic_ostringstream<char> b;", "forbidden_stl_spelling"),
        ]
        for stmt, expected_category in cases:
            with self.subTest(stmt=stmt):
                code = "#include <utility>\n" + stmt + "\n"
                violations, _, _ = scanner.scan_text("engine/asset/library/src/bad.cpp", code)
                self.assertGreaterEqual(len(violations), 1, f"missed violation for: {stmt}")
                self.assertEqual(violations[0].line, 2)
                self.assertEqual(violations[0].category, expected_category)

    def test_namespace_imports_aliases_macros_and_comment_split_qualifiers(self) -> None:
        cases = [
            "using namespace std;",
            "using namespace ::std;",
            "namespace std { struct Reopened {}; }",
            "namespace s = std;",
            "namespace s = ::std;",
            "#define NOVA_STD std",
            "using std::vector;",
            "using MyStr = ::std::string;",
            "typedef std::shared_ptr<int> IntPtr;",
            "std /* comment */ :: unique_ptr<int> p;",
            "std::runtime_error err(\"boom\");",
            "__gnu_cxx::hash_map<int, int> h;",
            "stdext::hash_map<int, int> h;",
        ]
        for line in cases:
            with self.subTest(line=line):
                violations, _, _ = scanner.scan_text("engine/bridges/resources/bad.cpp", "// hdr\n" + line + "\n")
                self.assertGreaterEqual(len(violations), 1, f"missed bypass: {line}")
                self.assertEqual(violations[0].line, 2)

    def test_private_bridge_direct_stl_use_is_rejected(self) -> None:
        code = "#include <spine/spine.h>\nstd::vector<int> local_items;\n"
        violations, _, _ = scanner.scan_text(
            "engine/extension/spine/private/bridge.cpp",
            code,
            surface="private_bridge",
        )
        self.assertEqual(len(violations), 1)
        self.assertEqual(violations[0].surface, "private_bridge")
        self.assertEqual(violations[0].category, "forbidden_container_symbol")

    # ------------------------------------------------------------------
    # Target discovery, surface classification, fail-closed, CLI tests
    # ------------------------------------------------------------------

    def test_target_discovery_and_missing_target_fail_closed(self) -> None:
        self._write("engine/library/src/runtime.cpp", "#include <atomic>\n")
        report = scanner.scan_repo(self.root, require_all_targets=True)
        self.assertFalse(report.ok)
        self.assertIn("engine/scene/library", report.missing_targets)
        self.assertEqual(report.files_scanned, 1)

        relaxed = scanner.scan_repo(self.root, require_all_targets=False)
        self.assertTrue(relaxed.ok)
        self.assertEqual(relaxed.missing_targets, ())

    def test_all_default_targets_and_dynamic_shells_library_discovered(self) -> None:
        self._populate_all_default_targets()
        # Non-LIB directories must NOT be scanned by default.
        self._write("engine/runtime_2d/legacy.cpp", "#include <vector>\n")
        self._write("shells/ios/legacy.mm", "#include <vector>\n")
        self._write("engine/bridges/spine_2d/legacy.hpp", "#include <vector>\n")

        report = scanner.scan_repo(self.root, require_all_targets=True)
        self.assertTrue(report.ok, f"unexpected failure: {report}")
        self.assertEqual(report.files_scanned, len(scanner.FIXED_LIB_TARGETS) + 3)
        self.assertIn("shells/windows_dx12/library", report.targets)
        self.assertIn("shells/web/library", report.targets)
        self.assertIn("shells/android/library", report.targets)

        # Inject a violation into a dynamic shell library target and confirm detection.
        self._write("shells/ios/library/host.mm", "#include <iostream>\n")
        report2 = scanner.scan_repo(self.root, require_all_targets=True)
        self.assertFalse(report2.ok)
        self.assertEqual(len(report2.violations), 1)
        self.assertEqual(report2.violations[0].path, "shells/ios/library/host.mm")
        self.assertEqual(report2.violations[0].surface, "shell")

    def test_surface_classification(self) -> None:
        self.assertEqual(scanner.classify_surface("engine/library/public/nova/runtime.hpp"), "public_header")
        self.assertEqual(scanner.classify_surface("engine/extension/nova_extension_api.h"), "public_header")
        self.assertEqual(scanner.classify_surface("engine/bridges/scene/world_draw.cpp"), "private_bridge")
        self.assertEqual(scanner.classify_surface("engine/extension/spine/private/bridge.cpp"), "private_bridge")
        self.assertEqual(scanner.classify_surface("shells/web/library/host.cpp"), "shell")
        self.assertEqual(scanner.classify_surface("templates/library/shared/content.cpp"), "template")
        self.assertEqual(scanner.classify_surface("tests/library/embed/main.cpp"), "test")
        self.assertEqual(scanner.classify_surface("engine/extension/tests/test_extension_main.cpp"), "test")
        self.assertEqual(scanner.classify_surface("engine/library/src/runtime.cpp"), "owned_source")

    def test_corrupt_utf8_source_fails_closed(self) -> None:
        bad = self.root / "engine/library/src/corrupt.cpp"
        bad.parent.mkdir(parents=True, exist_ok=True)
        bad.write_bytes(b"\xff\xfe\x00invalid_utf8")
        report = scanner.scan_repo(self.root, targets=["engine/library"])
        self.assertFalse(report.ok)
        self.assertEqual(len(report.violations), 1)
        self.assertEqual(report.violations[0].category, "unreadable_source")

    def test_nested_third_party_inside_lib_target_is_not_exempt(self) -> None:
        self._write("engine/library/third_party/vendored.cpp", "#include <vector>\n")
        report = scanner.scan_repo(self.root, targets=["engine/library"])
        self.assertFalse(report.ok)
        self.assertEqual(len(report.violations), 1)
        self.assertEqual(report.violations[0].path, "engine/library/third_party/vendored.cpp")

    def test_escaping_target_path_is_rejected(self) -> None:
        report = scanner.scan_repo(self.root, targets=["../outside"])
        self.assertFalse(report.ok)
        self.assertIn("../outside", report.missing_targets)

    def test_cli_json_output_and_exit_codes(self) -> None:
        self._populate_all_default_targets()
        stdout = io.StringIO()
        stderr = io.StringIO()
        with redirect_stdout(stdout), redirect_stderr(stderr):
            rc = scanner.main(["--root", str(self.root), "--json"])
        self.assertEqual(rc, 0)
        payload = json.loads(stdout.getvalue())
        self.assertTrue(payload["ok"])
        self.assertEqual(payload["violation_count"], 0)
        self.assertEqual(stderr.getvalue(), "")

        # Introduce violation and confirm non-zero exit code + JSON payload.
        self._write("templates/library/shared/bad.cpp", "#include <vector>\nstd::vector<int> x;\n")
        stdout2 = io.StringIO()
        stderr2 = io.StringIO()
        with redirect_stdout(stdout2), redirect_stderr(stderr2):
            rc2 = scanner.main(["--root", str(self.root), "--json"])
        self.assertEqual(rc2, 1)
        payload2 = json.loads(stdout2.getvalue())
        self.assertFalse(payload2["ok"])
        self.assertEqual(payload2["violation_count"], 2)


class LiveRepoLibStlTests(unittest.TestCase):
    """Run the scanner against the real NovaEngine SPEC-010 LIB repository."""

    def test_real_repo_lib_targets_have_zero_stl_violations(self) -> None:
        report = scanner.scan_repo(scanner.REPO_ROOT, require_all_targets=True)
        self.assertEqual(report.missing_targets, (), f"missing LIB targets: {report.missing_targets}")
        self.assertEqual(
            report.violations,
            (),
            "ADR-0012 violations found in live repo:\n" + "\n".join(v.format() for v in report.violations),
        )
        self.assertTrue(report.ok)
        # Sanity check: ensure we actually scanned a substantial number of real LIB C++ files
        # across all 12 fixed roots + dynamic shells/*/library roots.
        self.assertGreaterEqual(report.files_scanned, 200)
        for required in scanner.FIXED_LIB_TARGETS:
            self.assertIn(required, report.targets)
            self.assertGreater(report.target_counts.get(required, 0), 0, f"empty target {required}")
        shell_targets = [t for t in report.targets if t.startswith("shells/")]
        self.assertGreaterEqual(len(shell_targets), 3)
        # Confirm allowed low-level primitives are recognized without false positives.
        for hdr in ("<new>", "<utility>", "<type_traits>", "<atomic>", "<stdint.h>", "<stddef.h>"):
            self.assertGreater(report.allowed_headers_observed.get(hdr, 0), 0, f"expected {hdr} in real repo")


if __name__ == "__main__":
    unittest.main()
