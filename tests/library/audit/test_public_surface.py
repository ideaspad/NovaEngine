"""Unit, negative, and live-repo tests for check_public_surface.py (LBAUDIT-01)."""
from __future__ import annotations

import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from contextlib import redirect_stdout

AUDIT_DIR = Path(__file__).resolve().parent
if str(AUDIT_DIR) not in sys.path:
    sys.path.insert(0, str(AUDIT_DIR))

import check_public_surface as audit


def _write(root: Path, rel: str, content: str) -> Path:
    path = root / rel
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8", newline="\n")
    return path


def _make_minimal_fixture(base: Path) -> Path:
    """Create a clean synthetic repo fixture with shipping + dev-only headers."""
    _write(
        base,
        "engine/library/public/nova/runtime.hpp",
        "#pragma once\n"
        "#include <stdint.h>\n"
        "#include <stddef.h>\n"
        "namespace nova {\n"
        "struct RuntimeToken { uint32_t id = 0; uint32_t generation = 0; };\n"
        "} // namespace nova\n",
    )
    _write(
        base,
        "engine/rendering/library/public/nova/graphics.hpp",
        "#pragma once\n"
        "#include <nova/runtime.hpp>\n"
        "namespace nova::graphics {\n"
        "struct Display;\n"
        "} // namespace nova::graphics\n",
    )
    _write(
        base,
        "engine/rendering/library/public/nova/graphics_trace.hpp",
        "#pragma once\n"
        "#include <nova/graphics.hpp>\n"
        "namespace nova::graphics {\n"
        "struct Observer { void* context = nullptr; };\n"
        "void DrawObserved(Display&, Observer) noexcept;\n"
        "} // namespace nova::graphics\n",
    )
    _write(
        base,
        "engine/rendering/library/CMakeLists.txt",
        "option(NOVA_SHIPPING \"Exclude dev\" ON)\n"
        "option(NOVA_GRAPHICS_TRACE \"Enable trace\" OFF)\n"
        "if(NOVA_GRAPHICS_TRACE AND NOVA_SHIPPING)\n"
        "    message(FATAL_ERROR \"Graphics trace is unavailable in shipping builds\")\n"
        "endif()\n"
        "target_sources(nova_graphics PUBLIC FILE_SET HEADERS BASE_DIRS public FILES public/nova/graphics.hpp)\n"
        "if(NOVA_GRAPHICS_TRACE)\n"
        "    target_sources(nova_graphics PUBLIC FILE_SET HEADERS FILES public/nova/graphics_trace.hpp)\n"
        "endif()\n"
        "string(CONFIGURE [=[\n"
        "    \"@CMAKE_INSTALL_INCLUDEDIR@/nova/graphics_trace.hpp\"\n"
        "]=] _preflight @ONLY)\n",
    )
    _write(
        base,
        "engine/bridges/trace/public/nova/trace.hpp",
        "#pragma once\n"
        "#include <nova/graphics_trace.hpp>\n"
        "namespace nova::trace {\n"
        "struct Frame { uint32_t width = 0; };\n"
        "} // namespace nova::trace\n",
    )
    _write(
        base,
        "engine/bridges/trace/CMakeLists.txt",
        "option(NOVA_SHIPPING \"Exclude dev\" ON)\n"
        "option(NOVA_GRAPHICS_TRACE \"Enable trace\" OFF)\n"
        "if(NOVA_SHIPPING OR NOT NOVA_GRAPHICS_TRACE)\n"
        "    message(FATAL_ERROR \"NovaTrace requires explicit development graphics\")\n"
        "endif()\n"
        "target_sources(nova_trace PUBLIC FILE_SET HEADERS BASE_DIRS public FILES public/nova/trace.hpp)\n",
    )
    return base


FIXTURE_ROOTS: tuple[str, ...] = (
    "engine/library/public",
    "engine/rendering/library/public",
    "engine/bridges/trace/public",
)


class TestLiveRepoAudit(unittest.TestCase):
    def test_real_repo_passes_with_zero_violations(self) -> None:
        repo_root = audit.default_repo_root()
        report = audit.audit_public_surface(repo_root)
        self.assertTrue(report.passed, msg=report.to_text())
        self.assertEqual(len(report.roots_scanned), 9)
        self.assertEqual(len(report.findings), 0)
        self.assertGreaterEqual(len(report.headers), 21)

        by_inc = {h.include_name: h for h in report.headers}
        expected_dev = {
            "nova/trace.hpp",
            "nova/trace_session.hpp",
            "nova/graphics_trace.hpp",
            "nova/graphics_test.hpp",
            "nova/world_update.hpp",
            "nova/world_update_bridge.hpp",
        }
        actual_dev = {inc for inc, rec in by_inc.items() if rec.classification == "dev_only"}
        self.assertEqual(actual_dev, expected_dev)

        for ship_inc in (
            "nova/runtime.hpp",
            "nova/frame.hpp",
            "nova/resources.hpp",
            "nova/resources_change.hpp",
            "nova/world_resources_bridge.hpp",
            "nova/world.hpp",
            "nova/world_draw.hpp",
            "nova/world_prefab.hpp",
            "nova/world_resources.hpp",
            "nova/graphics.hpp",
            "nova/language_host.hpp",
            "nova/modules.hpp",
            "nova/services.hpp",
            "nova/metadata.hpp",
            "nova/coreclr.hpp",
        ):
            self.assertIn(ship_inc, by_inc)
            self.assertEqual(by_inc[ship_inc].classification, "shipping")

    def test_cli_json_and_out_file_on_real_repo(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            out_file = Path(tmp) / "report.json"
            buf = io.StringIO()
            with redirect_stdout(buf):
                code = audit.main(["--json", "--out", str(out_file)])
            self.assertEqual(code, 0)
            payload = json.loads(buf.getvalue())
            written = json.loads(out_file.read_text(encoding="utf-8"))
            self.assertEqual(payload, written)
            self.assertEqual(payload["schema"], audit.SCHEMA_VERSION)
            self.assertTrue(payload["passed"])
            self.assertEqual(payload["summary"]["total_findings"], 0)
            self.assertEqual(payload["summary"]["shipping_headers"], 15)
            self.assertEqual(payload["summary"]["dev_only_headers"], 6)


class TestPositiveAndLexerEdgeCases(unittest.TestCase):
    def test_minimal_fixture_passes(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = _make_minimal_fixture(Path(tmp))
            report = audit.audit_public_surface(base, FIXTURE_ROOTS)
            self.assertTrue(report.passed, msg=report.to_text())
            self.assertEqual(len(report.headers), 4)

    def test_comments_strings_and_digit_separators_do_not_false_positive(self) -> None:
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
                "#include <initializer_list>\n"
                "#include <limits>\n"
                "#include <new>\n"
                "#include <atomic>\n"
                "// Never include <windows.h>, <vulkan/vulkan.h>, <vector>, or runtime_2d here.\n"
                "// Continued line comment \\\n"
                "#include <emscripten.h>\n"
                "/* Block comment mentioning:\n"
                "   std::vector<std::string> foo; HWND bar; daScript; RmlUi; spine::Skeleton; nova::trace::Frame;\n"
                "   #include <Metal/Metal.h>\n"
                "*/\n"
                "namespace nova {\n"
                "inline constexpr std::uint64_t kBudget = 1'000'000;\n"
                "inline constexpr std::uint32_t kMask = 0xFF'FFu;\n"
                "inline constexpr char kQuote = '\\'';\n"
                "inline constexpr const char* kDoc = \"std::vector <windows.h> runtime_2d dascript rmlui spine\";\n"
                "inline constexpr const char* kRaw = R\"doc(\n"
                "    #include <GLES3/gl3.h>\n"
                "    std::unordered_map<int, int> m;\n"
                "    VkDevice dev;\n"
                ")doc\";\n"
                "template<class T>\n"
                "constexpr T&& ForwardValue(std::remove_reference_t<T>& v) noexcept {\n"
                "    static_assert(std::is_trivially_copyable_v<std::uint32_t>);\n"
                "    return std::forward<T>(v);\n"
                "}\n"
                "} // namespace nova\n"
                "#endif\n",
            )
            report = audit.audit_public_surface(base, ("engine/library/public",))
            self.assertTrue(report.passed, msg=report.to_text())

    def test_generated_c99_language_header_style_passes(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            _write(
                base,
                "engine/scripting/language/public/nova/language.h",
                "/* Generated C99 ABI */\n"
                "#ifndef NOVA_LANGUAGE_H\n"
                "#define NOVA_LANGUAGE_H\n"
                "#include <stddef.h>\n"
                "#include <stdint.h>\n"
                "#ifdef _WIN32\n"
                "#define NOVA_LANG_CALL __cdecl\n"
                "#else\n"
                "#define NOVA_LANG_CALL\n"
                "#endif\n"
                "#ifdef __cplusplus\n"
                "extern \"C\" {\n"
                "#endif\n"
                "typedef struct NovaLangScope { uint32_t id; } NovaLangScope;\n"
                "#ifdef __cplusplus\n"
                "}\n"
                "#endif\n"
                "#endif\n",
            )
            report = audit.audit_public_surface(base, ("engine/scripting/language/public",))
            self.assertTrue(report.passed, msg=report.to_text())

    def test_exact_line_numbers_preserved_after_multiline_comments_and_raw_strings(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            _write(
                base,
                "engine/library/public/nova/lines.hpp",
                "#pragma once\n"                     # 1
                "/* line 2\n"                        # 2
                "   line 3\n"                        # 3
                "*/\n"                               # 4
                "inline constexpr const char* s = R\"(\n"  # 5
                "line 6\n"                           # 6
                ")\";\n"                             # 7
                "#include <vector>\n"                # 8
                "namespace nova { std::string x; }\n",  # 9
            )
            report = audit.audit_public_surface(base, ("engine/library/public",))
            self.assertFalse(report.passed)
            by_rule = {f.rule: f.line for f in report.findings}
            self.assertEqual(by_rule["forbidden_stl_header"], 8)
            self.assertEqual(by_rule["forbidden_stl_symbol"], 9)


class TestStlLeakDetection(unittest.TestCase):
    def test_forbidden_stl_headers_and_obfuscated_includes(self) -> None:
        bad_includes = [
            "#include <vector>",
            "#include <string>",
            "#include <string_view>",
            "#include <unordered_map>",
            "#include <memory>",
            "#include <functional>",
            "#include <optional>",
            "#include <variant>",
            "#include <iostream>",
            "#include <mutex>",
            "#include <thread>",
            "#include <filesystem>",
            "#include <bits/stdc++.h>",
            '#include "vector"',
            "# /*comment*/ include <deque>",
            "#include \\\n <list>",
        ]
        for snippet in bad_includes:
            with self.subTest(snippet=snippet):
                with tempfile.TemporaryDirectory() as tmp:
                    base = Path(tmp)
                    _write(base, "engine/library/public/nova/bad.hpp", f"#pragma once\n{snippet}\n")
                    report = audit.audit_public_surface(base, ("engine/library/public",))
                    self.assertFalse(report.passed)
                    rules = {(f.category, f.rule) for f in report.findings}
                    self.assertIn(("stl_leak", "forbidden_stl_header"), rules)

    def test_forbidden_stl_symbols_using_and_alias(self) -> None:
        cases = [
            ("std::vector<int> items;", "forbidden_stl_symbol"),
            ("::std::string name;", "forbidden_stl_symbol"),
            ("std::unique_ptr<int> ptr;", "forbidden_stl_symbol"),
            ("std::shared_ptr<int> ptr;", "forbidden_stl_symbol"),
            ("std::function<void()> cb;", "forbidden_stl_symbol"),
            ("std::optional<int> opt;", "forbidden_stl_symbol"),
            ("std::pair<int, int> p;", "forbidden_stl_symbol"),
            ("std::mutex lock;", "forbidden_stl_symbol"),
            ("std::ostream& Out();", "forbidden_stl_symbol"),
            ("using std::unordered_map;", "forbidden_stl_symbol"),
            ("using namespace std;", "using_namespace_std"),
            ("namespace s = std;", "namespace_alias_std"),
        ]
        for code, expected_rule in cases:
            with self.subTest(code=code):
                with tempfile.TemporaryDirectory() as tmp:
                    base = Path(tmp)
                    _write(
                        base,
                        "engine/library/public/nova/bad.hpp",
                        f"#pragma once\nnamespace nova {{ {code} }}\n",
                    )
                    report = audit.audit_public_surface(base, ("engine/library/public",))
                    self.assertFalse(report.passed)
                    rules = {(f.category, f.rule) for f in report.findings}
                    self.assertIn(("stl_leak", expected_rule), rules)


class TestPlatformLeakDetection(unittest.TestCase):
    def test_forbidden_platform_headers(self) -> None:
        headers = [
            "#include <windows.h>",
            "#include <Windows.h>",
            '#include "d3d12.h"',
            "#include <dxgi1_6.h>",
            "#include <wrl/client.h>",
            "#include <vulkan.h>",
            "#include <vulkan/vulkan.h>",
            "#include <vk_mem_alloc.h>",
            "#include <emscripten.h>",
            "#include <emscripten/html5.h>",
            "#include <GLES3/gl3.h>",
            "#include <EGL/egl.h>",
            "#include <Metal/Metal.h>",
            "#import <Metal/Metal.h>",
            "#include <QuartzCore/CAMetalLayer.h>",
            "#include <UIKit/UIKit.h>",
            "#include <android/native_window.h>",
            "#include <jni.h>",
            "#include <unistd.h>",
            "#include <pthread.h>",
            "#include <sys/mman.h>",
            "#include <hostfxr.h>",
            "#include <coreclr_delegates.h>",
        ]
        for directive in headers:
            with self.subTest(directive=directive):
                with tempfile.TemporaryDirectory() as tmp:
                    base = Path(tmp)
                    _write(base, "engine/library/public/nova/plat.hpp", f"#pragma once\n{directive}\n")
                    report = audit.audit_public_surface(base, ("engine/library/public",))
                    self.assertFalse(report.passed)
                    categories = {f.category for f in report.findings}
                    self.assertIn("platform_leak", categories)

    def test_forbidden_platform_symbols_in_code(self) -> None:
        cases = [
            ("struct S { HWND wnd; };", "win32_d3d_symbol"),
            ("struct S { ID3D12Device* dev; };", "win32_d3d_symbol"),
            ("struct S { VkDevice dev; };", "vulkan_symbol"),
            ("struct S { GLuint tex; };", "gles_egl_symbol"),
            ("EMSCRIPTEN_KEEPALIVE void Tick();", "emscripten_symbol"),
            ("struct S { MTLDevice* dev; };", "metal_objc_symbol"),
            ("@import Metal;", "metal_objc_symbol"),
            ("struct S { ANativeWindow* win; };", "android_jni_symbol"),
            ("struct S { pthread_t tid; };", "posix_symbol"),
            ("struct S { hostfxr_handle h; };", "hostfxr_symbol"),
        ]
        for code, expected_rule in cases:
            with self.subTest(code=code):
                with tempfile.TemporaryDirectory() as tmp:
                    base = Path(tmp)
                    _write(base, "engine/library/public/nova/plat.hpp", f"#pragma once\n{code}\n")
                    report = audit.audit_public_surface(base, ("engine/library/public",))
                    self.assertFalse(report.passed)
                    rules = {(f.category, f.rule) for f in report.findings}
                    self.assertIn(("platform_leak", expected_rule), rules)


class TestLegacyLeakDetection(unittest.TestCase):
    def test_forbidden_legacy_includes(self) -> None:
        cases = [
            ('#include "runtime_2d/runtime_app.hpp"', "legacy_runtime_2d"),
            ("#include <dascript/daScript.h>", "legacy_dascript"),
            ("#include <RmlUi/Core.h>", "legacy_rmlui"),
            ('#include "ui_presentation/ui_presentation_rmlui_host.hpp"', "legacy_rmlui"),
            ("#include <spine/spine.h>", "legacy_spine"),
            ('#include "spine_2d/spine_2d.hpp"', "legacy_spine"),
        ]
        for directive, expected_rule in cases:
            with self.subTest(directive=directive):
                with tempfile.TemporaryDirectory() as tmp:
                    base = Path(tmp)
                    _write(base, "engine/library/public/nova/leg.hpp", f"#pragma once\n{directive}\n")
                    report = audit.audit_public_surface(base, ("engine/library/public",))
                    self.assertFalse(report.passed)
                    rules = {(f.category, f.rule) for f in report.findings}
                    self.assertIn(("legacy_leak", expected_rule), rules)

    def test_forbidden_legacy_symbols(self) -> None:
        cases = [
            ("struct RuntimeApp; void Attach(Runtime2D&);", "legacy_runtime_2d"),
            ("struct das_context; void Eval(daScript&);", "legacy_dascript"),
            ("namespace Rml { struct Context; } Rml::Context* GetRmlUi();", "legacy_rmlui"),
            ("struct spSkeleton; void Draw(spine::Skeleton&);", "legacy_spine"),
        ]
        for code, expected_rule in cases:
            with self.subTest(code=code):
                with tempfile.TemporaryDirectory() as tmp:
                    base = Path(tmp)
                    _write(base, "engine/library/public/nova/leg.hpp", f"#pragma once\n{code}\n")
                    report = audit.audit_public_surface(base, ("engine/library/public",))
                    self.assertFalse(report.passed)
                    rules = {(f.category, f.rule) for f in report.findings}
                    self.assertIn(("legacy_leak", expected_rule), rules)


class TestDevOnlySeparation(unittest.TestCase):
    def test_shipping_direct_include_of_dev_header_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = _make_minimal_fixture(Path(tmp))
            _write(
                base,
                "engine/library/public/nova/runtime.hpp",
                "#pragma once\n"
                "#include <stdint.h>\n"
                "#include <nova/trace.hpp>\n"
                "namespace nova { struct RuntimeToken { uint32_t id = 0; }; }\n",
            )
            report = audit.audit_public_surface(base, FIXTURE_ROOTS)
            self.assertFalse(report.passed)
            rules = {(f.category, f.rule) for f in report.findings}
            self.assertIn(("dev_separation", "shipping_includes_dev_header"), rules)

    def test_shipping_direct_include_of_unnamed_header_in_dev_root_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = _make_minimal_fixture(Path(tmp))
            # A header under engine/bridges/trace/public with an ordinary filename is still dev_only.
            _write(
                base,
                "engine/bridges/trace/public/nova/session_wire.hpp",
                "#pragma once\n#include <stdint.h>\nnamespace nova::trace { struct Wire {}; }\n",
            )
            _write(
                base,
                "engine/library/public/nova/runtime.hpp",
                "#pragma once\n"
                "#include <stdint.h>\n"
                "#include <nova/session_wire.hpp>\n"
                "namespace nova { struct RuntimeToken { uint32_t id = 0; }; }\n",
            )
            report = audit.audit_public_surface(base, FIXTURE_ROOTS)
            self.assertFalse(report.passed)
            rules = {(f.category, f.rule) for f in report.findings}
            self.assertIn(("dev_separation", "shipping_includes_dev_header"), rules)

    def test_shipping_transitive_include_of_dev_header_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = _make_minimal_fixture(Path(tmp))
            _write(
                base,
                "engine/library/public/nova/frame.hpp",
                "#pragma once\n#include <nova/graphics.hpp>\nnamespace nova { struct FrameToken {}; }\n",
            )
            # Corrupt shipping graphics.hpp to pull in dev-only graphics_trace.hpp.
            _write(
                base,
                "engine/rendering/library/public/nova/graphics.hpp",
                "#pragma once\n"
                "#include <nova/runtime.hpp>\n"
                "#include <nova/graphics_trace.hpp>\n"
                "namespace nova::graphics { struct Display; }\n",
            )
            report = audit.audit_public_surface(base, FIXTURE_ROOTS)
            self.assertFalse(report.passed)
            rules = {(f.file, f.category, f.rule) for f in report.findings}
            self.assertIn(
                (
                    "engine/rendering/library/public/nova/graphics.hpp",
                    "dev_separation",
                    "shipping_includes_dev_header",
                ),
                rules,
            )
            self.assertIn(
                (
                    "engine/library/public/nova/frame.hpp",
                    "dev_separation",
                    "shipping_transitive_dev_include",
                ),
                rules,
            )

    def test_dev_symbols_macros_and_namespaces_in_shipping_header_rejected(self) -> None:
        cases = [
            ("namespace nova::trace { struct X {}; }", "shipping_dev_namespace"),
            ("namespace nova::graphics::test { void Foo(); }", "shipping_dev_namespace"),
            ("#ifdef NOVA_GRAPHICS_TRACE\nvoid F();\n#endif", "shipping_dev_macro"),
            ("#define NOVA_WORLD_UPDATES 1", "shipping_dev_macro"),
            ("void DrawObserved() noexcept;", "shipping_dev_symbol"),
            ("void QueueUpdate() noexcept;", "shipping_dev_symbol"),
            ("void RejectUpload() noexcept;", "shipping_dev_symbol"),
            ("void novaInspect() noexcept;", "shipping_dev_symbol"),
        ]
        for code, expected_rule in cases:
            with self.subTest(code=code):
                with tempfile.TemporaryDirectory() as tmp:
                    base = Path(tmp)
                    _write(base, "engine/library/public/nova/ship.hpp", f"#pragma once\n{code}\n")
                    report = audit.audit_public_surface(base, ("engine/library/public",))
                    self.assertFalse(report.passed)
                    rules = {(f.category, f.rule) for f in report.findings}
                    self.assertIn(("dev_separation", expected_rule), rules)

    def test_cmake_unconditional_dev_header_exposure_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = _make_minimal_fixture(Path(tmp))
            # Expose graphics_trace.hpp unconditionally outside any if(...) block.
            _write(
                base,
                "engine/rendering/library/CMakeLists.txt",
                "option(NOVA_SHIPPING \"Exclude dev\" ON)\n"
                "if(NOVA_GRAPHICS_TRACE AND NOVA_SHIPPING)\n"
                "    message(FATAL_ERROR \"no trace in shipping\")\n"
                "endif()\n"
                "target_sources(nova_graphics PUBLIC FILE_SET HEADERS BASE_DIRS public FILES\n"
                "    public/nova/graphics.hpp public/nova/graphics_trace.hpp)\n",
            )
            report = audit.audit_public_surface(base, FIXTURE_ROOTS)
            self.assertFalse(report.passed)
            rules = {(f.category, f.rule) for f in report.findings}
            self.assertIn(("dev_separation", "dev_header_unconditional_in_cmake"), rules)

    def test_cmake_missing_shipping_guard_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = _make_minimal_fixture(Path(tmp))
            _write(
                base,
                "engine/bridges/trace/CMakeLists.txt",
                "target_sources(nova_trace PUBLIC FILE_SET HEADERS BASE_DIRS public FILES public/nova/trace.hpp)\n",
            )
            report = audit.audit_public_surface(base, FIXTURE_ROOTS)
            self.assertFalse(report.passed)
            rules = {(f.category, f.rule) for f in report.findings}
            self.assertIn(("dev_separation", "dev_root_missing_shipping_guard"), rules)


class TestSurfaceHygieneAndPrivateLeaks(unittest.TestCase):
    def test_private_relative_absolute_and_backslash_includes_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            _write(
                base,
                "engine/library/public/nova/bad.hpp",
                "#pragma once\n"
                '#include "../src/internal.hpp"\n'
                "#include <foundation/sequence/array.hpp>\n"
                '#include "C:/Users/dev/secret.h"\n'
                "#include <nova\\runtime.hpp>\n"
                "#include COMPUTED_MACRO\n",
            )
            report = audit.audit_public_surface(base, ("engine/library/public",))
            self.assertFalse(report.passed)
            rules = {(f.category, f.rule) for f in report.findings}
            self.assertIn(("private_leak", "relative_parent_include"), rules)
            self.assertIn(("private_leak", "forbidden_private_header"), rules)
            self.assertIn(("private_leak", "absolute_include_path"), rules)
            self.assertIn(("surface_hygiene", "backslash_include"), rules)
            self.assertIn(("surface_hygiene", "computed_include"), rules)

    def test_missing_guard_unresolved_duplicate_and_cycle_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            _write(
                base,
                "engine/library/public/nova/a.hpp",
                "#include <nova/b.hpp>\n"
                "#include <nova/does_not_exist.hpp>\n"
                "namespace nova { struct A {}; }\n",
            )
            _write(
                base,
                "engine/library/public/nova/b.hpp",
                "#pragma once\n"
                "#include <nova/a.hpp>\n"
                "namespace nova { struct B {}; }\n",
            )
            _write(
                base,
                "engine/extension/public/nova/b.hpp",
                "#pragma once\nnamespace nova { struct DupB {}; }\n",
            )
            report = audit.audit_public_surface(
                base,
                ("engine/library/public", "engine/extension/public", "engine/missing/public"),
            )
            self.assertFalse(report.passed)
            rules = {(f.category, f.rule) for f in report.findings}
            self.assertIn(("surface_hygiene", "missing_header_guard"), rules)
            self.assertIn(("surface_hygiene", "unresolved_public_include"), rules)
            self.assertIn(("surface_hygiene", "duplicate_public_header_path"), rules)
            self.assertIn(("surface_hygiene", "public_include_cycle"), rules)
            self.assertIn(("surface_hygiene", "missing_public_root"), rules)

    def test_cli_returns_nonzero_on_violation(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            _write(base, "engine/library/public/nova/bad.hpp", "#pragma once\n#include <windows.h>\n")
            buf = io.StringIO()
            with redirect_stdout(buf):
                code = audit.main(
                    ["--repo-root", str(base), "--root", "engine/library/public", "--json"]
                )
            self.assertEqual(code, 1)
            data = json.loads(buf.getvalue())
            self.assertFalse(data["passed"])
            self.assertEqual(data["summary"]["findings_by_category"]["platform_leak"], 1)


if __name__ == "__main__":
    unittest.main()
