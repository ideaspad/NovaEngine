"""Unit, negative, and live-MSVC tests for check_include_hygiene.py (Wave 3)."""
from __future__ import annotations

from contextlib import redirect_stdout
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

AUDIT_DIR = Path(__file__).resolve().parent
if str(AUDIT_DIR) not in sys.path:
    sys.path.insert(0, str(AUDIT_DIR))

import check_include_hygiene as ih


def _write(root: Path, rel: str, content: str) -> Path:
    path = root / rel
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8", newline="\n")
    return path


class TestLiveRepoIncludeHygiene(unittest.TestCase):
    def test_real_repo_static_and_msvc_self_containment_pass(self) -> None:
        report = ih.audit_include_hygiene(ih.default_repo_root(), run_msvc=True)
        self.assertTrue(report.passed, msg=report.to_text())
        self.assertEqual(len(report.findings), 0)
        self.assertEqual(len(report.roots_scanned), 9)
        self.assertEqual(report.extra_headers, ("shells/ios/library/host.hpp",))
        self.assertEqual(report.compile_mode, "msvc")
        self.assertGreaterEqual(len(report.headers), 22)
        # 21 LIB public headers + 2 modes (shipping & development) for shells/ios/library/host.hpp
        self.assertGreaterEqual(len(report.compile_results), 23)
        self.assertTrue(all(r.passed for r in report.compile_results))

        by_rel = {h.rel_path: h for h in report.headers}
        self.assertIn("shells/ios/library/host.hpp", by_rel)
        self.assertEqual(by_rel["shells/ios/library/host.hpp"].guard_kind, "both")
        self.assertIn("engine/library/public/nova/runtime.hpp", by_rel)
        self.assertIn("engine/scripting/language/public/nova/language_host.hpp", by_rel)
        self.assertIn("engine/modules/coreclr/public/nova/coreclr.hpp", by_rel)

    def test_cli_json_is_deterministic_and_static_only_reports_skipped(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            out_a = Path(tmp) / "a.json"
            buf_a = io.StringIO()
            with redirect_stdout(buf_a):
                rc_a = ih.main(["--json", "--out", str(out_a)])
            buf_b = io.StringIO()
            with redirect_stdout(buf_b):
                rc_b = ih.main(["--json"])
            self.assertEqual(rc_a, 0)
            self.assertEqual(rc_b, 0)
            self.assertEqual(buf_a.getvalue(), buf_b.getvalue())
            self.assertEqual(buf_a.getvalue(), out_a.read_text(encoding="utf-8"))
            payload = json.loads(buf_a.getvalue())
            self.assertEqual(payload["schema"], ih.SCHEMA_VERSION)
            self.assertTrue(payload["passed"])
            self.assertEqual(payload["msvc_check"]["mode"], "msvc")
            self.assertGreaterEqual(payload["msvc_check"]["passed_units"], 23)

            buf_static = io.StringIO()
            with redirect_stdout(buf_static):
                rc_s = ih.main(["--static-only", "--json"])
            self.assertEqual(rc_s, 0)
            static_payload = json.loads(buf_static.getvalue())
            self.assertEqual(static_payload["msvc_check"]["mode"], "skipped")
            self.assertEqual(static_payload["msvc_check"]["total_units"], 0)


class TestLiveMsvcNegativeSelfContainment(unittest.TestCase):
    def test_clean_adr0012_primitives_header_compiles_standalone(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            _write(
                base,
                "engine/library/public/nova/clean.hpp",
                "#ifndef NOVA_CLEAN_HPP\n"
                "#define NOVA_CLEAN_HPP\n"
                "#include <cstdint>\n"
                "#include <cstddef>\n"
                "#include <type_traits>\n"
                "#include <utility>\n"
                "#include <limits>\n"
                "#include <new>\n"
                "#include <atomic>\n"
                "namespace nova {\n"
                "inline constexpr std::uint64_t kBudget = 1'000'000;\n"
                "static_assert(std::is_trivially_copyable_v<std::uint32_t>);\n"
                "template<class T>\n"
                "constexpr T&& ForwardVal(std::remove_reference_t<T>& v) noexcept {\n"
                "    return std::forward<T>(v);\n"
                "}\n"
                "} // namespace nova\n"
                "#endif\n",
            )
            report = ih.audit_include_hygiene(base, ("engine/library/public",), (), run_msvc=True)
            self.assertTrue(report.passed, msg=report.to_text())
            self.assertEqual(len(report.compile_results), 1)
            self.assertTrue(report.compile_results[0].passed)

    def test_missing_transitive_stdint_fails_live_msvc_standalone(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            # Missing #include <stdint.h> — static checks pass, live MSVC /Zs must catch it!
            _write(
                base,
                "engine/library/public/nova/non_self_contained.hpp",
                "#pragma once\n"
                "namespace nova {\n"
                "struct MissingStdint { uint32_t id = 0; };\n"
                "} // namespace nova\n",
            )
            report = ih.audit_include_hygiene(base, ("engine/library/public",), (), run_msvc=True)
            self.assertFalse(report.passed)
            rules = {(f.category, f.rule) for f in report.findings}
            self.assertIn(("msvc_self_containment", "msvc_standalone_compile_failed"), rules)

    def test_w4_wx_warning_fails_live_msvc_standalone(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            _write(
                base,
                "engine/library/public/nova/warn.hpp",
                "#pragma once\n"
                "#include <stdint.h>\n"
                "namespace nova {\n"
                "inline uint32_t WarnUnused(uint32_t unusedParam) noexcept {\n"
                "    return 42u;\n"
                "}\n"
                "} // namespace nova\n",
            )
            report = ih.audit_include_hygiene(base, ("engine/library/public",), (), run_msvc=True)
            self.assertFalse(report.passed)
            rules = {(f.category, f.rule) for f in report.findings}
            self.assertIn(("msvc_self_containment", "msvc_standalone_compile_failed"), rules)

    def test_exceptions_and_rtti_fail_no_exceptions_no_rtti_msvc(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            _write(
                base,
                "engine/library/public/nova/exc.hpp",
                "#pragma once\n"
                "namespace nova {\n"
                "inline void ThrowIt() {\n"
                "    try { throw 1; } catch (...) {}\n"
                "}\n"
                "} // namespace nova\n",
            )
            report = ih.audit_include_hygiene(base, ("engine/library/public",), (), run_msvc=True)
            self.assertFalse(report.passed)
            rules = {(f.category, f.rule) for f in report.findings}
            self.assertIn(("msvc_self_containment", "msvc_standalone_compile_failed"), rules)

    def test_broken_include_guard_fails_both_static_and_msvc_double_include(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            # Mismatched guard macro: #ifndef FOO / #define BAR -> fails static AND MSVC double-include!
            _write(
                base,
                "engine/library/public/nova/bad_guard.hpp",
                "#ifndef NOVA_BAD_GUARD_A\n"
                "#define NOVA_BAD_GUARD_B\n"
                "#include <stdint.h>\n"
                "namespace nova { struct DupStruct { uint32_t x = 0; }; }\n"
                "#endif\n",
            )
            report = ih.audit_include_hygiene(base, ("engine/library/public",), (), run_msvc=True)
            self.assertFalse(report.passed)
            rules = {(f.category, f.rule) for f in report.findings}
            self.assertIn(("include_guard", "missing_include_guard"), rules)
            self.assertIn(("msvc_self_containment", "msvc_standalone_compile_failed"), rules)

    def test_msvc_toolchain_unavailable_fails_closed(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            _write(
                base,
                "engine/library/public/nova/ok.hpp",
                "#pragma once\n#include <stdint.h>\nnamespace nova { struct Ok { uint32_t v = 0; }; }\n",
            )
            with mock.patch.object(ih, "discover_msvc_env", side_effect=RuntimeError("no cl.exe")):
                report = ih.audit_include_hygiene(base, ("engine/library/public",), (), run_msvc=True)
            self.assertFalse(report.passed)
            rules = {(f.category, f.rule) for f in report.findings}
            self.assertIn(("msvc_self_containment", "msvc_toolchain_unavailable"), rules)


class TestStaticIncludeHygieneRules(unittest.TestCase):
    def test_comments_raw_strings_and_digit_separators_ignored(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            _write(
                base,
                "engine/library/public/nova/doc.hpp",
                "#pragma once\n"
                "#include <stdint.h>\n"
                "// #include <windows.h> #include <vector> runtime_2d dascript rmlui spine\n"
                "// continued comment \\\n"
                "#include <vulkan/vulkan.h>\n"
                "/* #include <Metal/Metal.h> std::string */\n"
                "namespace nova {\n"
                "inline constexpr uint64_t kVal = 1'000'000;\n"
                'inline constexpr const char* kRaw = R"r(\n'
                "#include <GLES3/gl3.h>\n"
                "std::vector<int> x;\n"
                ')r";\n'
                "} // namespace nova\n",
            )
            report = ih.audit_include_hygiene(base, ("engine/library/public",), (), run_msvc=False)
            self.assertTrue(report.passed, msg=report.to_text())

    def test_forbidden_stl_platform_legacy_and_private_includes_rejected(self) -> None:
        cases = [
            ("#include <vector>", ("stl_leak", "forbidden_stl_header")),
            ("#include <string>", ("stl_leak", "forbidden_stl_header")),
            ("#include <bits/stdc++.h>", ("stl_leak", "forbidden_stl_header")),
            ("#include <windows.h>", ("platform_include", "forbidden_platform_header")),
            ("#include <vulkan/vulkan.h>", ("platform_include", "forbidden_platform_header")),
            ("#include <emscripten/html5.h>", ("platform_include", "forbidden_platform_header")),
            ("#include <GLES3/gl3.h>", ("platform_include", "forbidden_platform_header")),
            ("#import <Metal/Metal.h>", ("platform_include", "objc_import_directive")),
            ("#include <Foundation/Foundation.h>", ("platform_include", "forbidden_platform_header")),
            ("#include <hostfxr.h>", ("platform_include", "forbidden_platform_header")),
            ('#include "runtime_2d/runtime_app.hpp"', ("legacy_include", "legacy_runtime_2d")),
            ("#include <dascript/daScript.h>", ("legacy_include", "legacy_dascript")),
            ("#include <RmlUi/Core.h>", ("legacy_include", "legacy_rmlui")),
            ("#include <spine/spine.h>", ("legacy_include", "legacy_spine")),
            ('#include "../src/internal.hpp"', ("private_include", "relative_parent_include")),
            ("#include <foundation/sequence/array.hpp>", ("private_include", "forbidden_private_header")),
            ('#include "C:/Users/dev/local.h"', ("private_include", "absolute_include_path")),
            ("#include <nova\\runtime.hpp>", ("private_include", "backslash_include")),
            ("#include COMPUTED_HDR", ("private_include", "computed_include")),
        ]
        for directive, expected in cases:
            with self.subTest(directive=directive):
                with tempfile.TemporaryDirectory() as tmp:
                    base = Path(tmp)
                    _write(base, "engine/library/public/nova/bad.hpp", f"#pragma once\n{directive}\n")
                    report = ih.audit_include_hygiene(base, ("engine/library/public",), (), run_msvc=False)
                    self.assertFalse(report.passed)
                    rules = {(f.category, f.rule) for f in report.findings}
                    self.assertIn(expected, rules)

    def test_stl_symbols_using_and_alias_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            _write(
                base,
                "engine/library/public/nova/stl.hpp",
                "#pragma once\n"
                "using namespace std;\n"
                "namespace s = std;\n"
                "namespace nova { std::vector<int> v; std::string name; }\n",
            )
            report = ih.audit_include_hygiene(base, ("engine/library/public",), (), run_msvc=False)
            self.assertFalse(report.passed)
            rules = {(f.category, f.rule) for f in report.findings}
            self.assertIn(("stl_leak", "using_namespace_std"), rules)
            self.assertIn(("stl_leak", "namespace_alias_std"), rules)
            self.assertIn(("stl_leak", "forbidden_stl_symbol"), rules)

    def test_duplicate_self_cycle_unresolved_and_missing_roots_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            _write(
                base,
                "engine/library/public/nova/a.hpp",
                "#pragma once\n"
                "#include <stdint.h>\n"
                "#include <stdint.h>\n"
                "#include <nova/a.hpp>\n"
                "#include <nova/b.hpp>\n"
                "#include <nova/missing.hpp>\n",
            )
            _write(
                base,
                "engine/library/public/nova/b.hpp",
                "#pragma once\n#include <nova/a.hpp>\n",
            )
            _write(
                base,
                "engine/extension/public/nova/b.hpp",
                "#pragma once\n",
            )
            report = ih.audit_include_hygiene(
                base,
                ("engine/library/public", "engine/extension/public", "engine/absent/public"),
                ("shells/ios/library/absent.hpp",),
                run_msvc=False,
            )
            self.assertFalse(report.passed)
            rules = {(f.category, f.rule) for f in report.findings}
            self.assertIn(("include_hygiene", "duplicate_include"), rules)
            self.assertIn(("include_hygiene", "self_include"), rules)
            self.assertIn(("include_hygiene", "public_include_cycle"), rules)
            self.assertIn(("include_hygiene", "duplicate_public_header_path"), rules)
            self.assertIn(("include_hygiene", "missing_public_root"), rules)
            self.assertIn(("include_hygiene", "missing_standalone_header"), rules)
            self.assertIn(("private_include", "unresolved_public_include"), rules)

    def test_cli_returns_nonzero_on_violation(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            _write(base, "engine/library/public/nova/bad.hpp", "#pragma once\n#include <vector>\n")
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = ih.main(
                    [
                        "--repo-root",
                        str(base),
                        "--root",
                        "engine/library/public",
                        "--no-extra-headers",
                        "--static-only",
                        "--json",
                    ]
                )
            self.assertEqual(rc, 1)
            payload = json.loads(buf.getvalue())
            self.assertFalse(payload["passed"])
            self.assertEqual(payload["summary"]["findings_by_category"]["stl_leak"], 1)


if __name__ == "__main__":
    unittest.main()
