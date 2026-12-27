"""Unit, negative, and live-repo tests for check_symbol_visibility.py (Wave 2)."""
from __future__ import annotations

from contextlib import redirect_stdout
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest

AUDIT_DIR = Path(__file__).resolve().parent
if str(AUDIT_DIR) not in sys.path:
    sys.path.insert(0, str(AUDIT_DIR))

import check_symbol_visibility as vis


def _write(root: Path, rel: str, content: str) -> Path:
    path = root / rel
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8", newline="\n")
    return path


def _make_clean_fixture(base: Path) -> Path:
    """Create a clean synthetic repo with public headers + iOS/Web/Android/Win shells."""
    _write(
        base,
        "engine/library/public/nova/runtime.hpp",
        "#pragma once\n"
        "#include <stdint.h>\n"
        "namespace nova {\n"
        "inline constexpr uint32_t kRuntimeVersion = 1;\n"
        "enum class Status : uint32_t { Ok, Invalid };\n"
        "[[nodiscard]] Status Start(uint32_t id) noexcept;\n"
        "namespace detail {\n"
        "struct Row { uint32_t id = 0; };\n"
        "class Exchange final {\n"
        "    friend struct Publisher;\n"
        "    static Status Rebind(uint32_t id) noexcept;\n"
        "};\n"
        "} // namespace detail\n"
        "} // namespace nova\n",
    )
    _write(
        base,
        "engine/rendering/library/public/nova/graphics.hpp",
        "#pragma once\n"
        "#include <nova/runtime.hpp>\n"
        "namespace nova::graphics {\n"
        "struct Display;\n"
        "[[nodiscard]] Status Open(Display&) noexcept;\n"
        "} // namespace nova::graphics\n",
    )
    _write(
        base,
        "engine/rendering/library/public/nova/graphics_trace.hpp",
        "#pragma once\n"
        "#include <nova/graphics.hpp>\n"
        "namespace nova::graphics {\n"
        "struct Observer { void* ctx = nullptr; };\n"
        "[[nodiscard]] Status DrawObserved(Display&, Observer) noexcept;\n"
        "} // namespace nova::graphics\n",
    )
    _write(
        base,
        "engine/rendering/library/CMakeLists.txt",
        'option(NOVA_SHIPPING "Exclude dev" ON)\n'
        'option(NOVA_GRAPHICS_TRACE "Enable trace" OFF)\n'
        "if(NOVA_GRAPHICS_TRACE AND NOVA_SHIPPING)\n"
        '    message(FATAL_ERROR "Graphics trace unavailable in shipping")\n'
        "endif()\n"
        "target_sources(nova_graphics PUBLIC FILE_SET HEADERS BASE_DIRS public FILES public/nova/graphics.hpp)\n"
        "if(NOVA_GRAPHICS_TRACE)\n"
        "    target_sources(nova_graphics PUBLIC FILE_SET HEADERS FILES public/nova/graphics_trace.hpp)\n"
        "endif()\n",
    )
    _write(
        base,
        "shells/ios/library/host.hpp",
        "#pragma once\n"
        "#include <stdint.h>\n"
        "#ifdef __cplusplus\n"
        "#define NOVA_IOS_NOEXCEPT noexcept\n"
        'extern "C" {\n'
        "#else\n"
        "#define NOVA_IOS_NOEXCEPT\n"
        "#endif\n"
        "const char* NovaIosBackendName(void) NOVA_IOS_NOEXCEPT;\n"
        "int NovaIosStart(void* entry, void* layer, const char* root, int w, int h) NOVA_IOS_NOEXCEPT;\n"
        "#if defined(NOVA_LIBRARY_DEVELOPMENT) && NOVA_LIBRARY_DEVELOPMENT != 0\n"
        "typedef struct NovaIosDevSnapshot { uint32_t runtime; } NovaIosDevSnapshot;\n"
        "int NovaIosQueryObservation(NovaIosDevSnapshot* out) NOVA_IOS_NOEXCEPT;\n"
        "#endif\n"
        "#ifdef __cplusplus\n"
        "} // extern \"C\"\n"
        "namespace nova::ios_lib {\n"
        "namespace detail {\n"
        "constexpr int Clamp(int x) noexcept { return x < 0 ? 0 : x; }\n"
        "} // namespace detail\n"
        "} // namespace nova::ios_lib\n"
        "#endif\n",
    )
    _write(
        base,
        "shells/ios/library/host.mm",
        '#include "host.hpp"\n'
        "namespace {\n"
        "int g_state = 0;\n"
        "int Helper() noexcept { return g_state; }\n"
        "} // namespace\n"
        'extern "C" {\n'
        'const char* NovaIosBackendName(void) noexcept { return "metal"; }\n'
        "int NovaIosStart(void*, void*, const char*, int, int) noexcept { return Helper(); }\n"
        "#if NOVA_LIBRARY_DEVELOPMENT\n"
        "int NovaIosQueryObservation(NovaIosDevSnapshot* out) noexcept { return out ? 0 : 1; }\n"
        "#endif\n"
        "} // extern \"C\"\n",
    )
    _write(
        base,
        "shells/web/library/host.cpp",
        "#include <stdint.h>\n"
        "#if NOVA_LIBRARY_DEVELOPMENT\n"
        "EM_JS(int, NovaWebObserve, (uint32_t r), { globalThis.novaInspect = () => r; return 1; });\n"
        "#endif\n"
        "namespace {\n"
        "int g_web = 0;\n"
        "} // namespace\n"
        'extern "C" int NovaWebStart(void*, int, int) noexcept { return g_web; }\n',
    )
    _write(
        base,
        "shells/android/library/host.cpp",
        "namespace {\n"
        "int g_android = 0;\n"
        "} // namespace\n"
        'extern "C" {\n'
        "int NovaAndroidStart(void*, void*, const char*, int, int) noexcept { return g_android; }\n"
        "} // extern \"C\"\n",
    )
    _write(
        base,
        "shells/android/library/native_activity.cpp",
        'extern "C" {\n'
        "int NovaAndroidStart(void*, void*, const char*, int, int) noexcept;\n"
        "}\n"
        "namespace {\n"
        "void OnStart(void*) {}\n"
        "} // namespace\n"
        'extern "C" __attribute__((visibility("default"))) void ANativeActivity_onCreate(void*, void*, unsigned long) {}\n',
    )
    _write(
        base,
        "shells/windows_dx12/library/window.hpp",
        "#pragma once\n"
        "#include <stdint.h>\n"
        "namespace nova::win32 {\n"
        "inline constexpr uint32_t kWidth = 640;\n"
        "class Window {\n"
        "public:\n"
        "    bool Open() noexcept;\n"
        "};\n"
        "} // namespace nova::win32\n",
    )
    _write(
        base,
        "shells/windows_dx12/library/window.cpp",
        '#include "window.hpp"\n'
        "namespace nova::win32 {\n"
        "namespace {\n"
        "int LocalHelper() noexcept { return 1; }\n"
        "} // namespace\n"
        "bool Window::Open() noexcept {\n"
        "#if NOVA_LIBRARY_DEVELOPMENT\n"
        "    int msg = WM_APP + 0x113;\n"
        "    (void)msg;\n"
        "#endif\n"
        "    return LocalHelper() != 0;\n"
        "}\n"
        "} // namespace nova::win32\n",
    )
    _write(
        base,
        "shells/windows_dx12/library/main.cpp",
        "namespace {\n"
        "int Run() noexcept { return 0; }\n"
        "} // namespace\n"
        "int wmain(int, wchar_t**) { return Run(); }\n",
    )
    return base


FIXTURE_PUBLIC_ROOTS = (
    "engine/library/public",
    "engine/rendering/library/public",
)
FIXTURE_SHELL_ROOTS = (
    "shells/android/library",
    "shells/ios/library",
    "shells/web/library",
    "shells/windows_dx12/library",
)


class TestLiveRepoVisibilityAudit(unittest.TestCase):
    def test_real_repo_passes_with_zero_findings(self) -> None:
        report = vis.audit_symbol_visibility(vis.default_repo_root())
        self.assertTrue(report.passed, msg=report.to_text())
        self.assertEqual(len(report.findings), 0)
        self.assertEqual(len(report.public_roots), 9)
        self.assertEqual(len(report.shell_roots), 4)
        by_path = {f.rel_path: f for f in report.files}

        # Verify key C ABI exports were discovered with exact dev_gated state.
        ios_hdr = {e.name: e for e in by_path["shells/ios/library/host.hpp"].exports}
        ios_impl = {e.name: e for e in by_path["shells/ios/library/host.mm"].exports}
        self.assertEqual(set(ios_hdr), set(ios_impl))
        self.assertTrue(ios_hdr["NovaIosQueryObservation"].dev_gated)
        self.assertTrue(ios_impl["NovaIosQueryObservation"].dev_gated)
        self.assertFalse(ios_hdr["NovaIosStart"].dev_gated)
        self.assertFalse(ios_impl["NovaIosStart"].dev_gated)

        web_impl = {e.name: e for e in by_path["shells/web/library/host.cpp"].exports}
        self.assertTrue(web_impl["NovaWebObserve"].dev_gated)
        self.assertTrue(web_impl["NovaWebEndObservation"].dev_gated)
        self.assertFalse(web_impl["NovaWebStart"].dev_gated)

        android_impl = {e.name: e for e in by_path["shells/android/library/host.cpp"].exports}
        self.assertIn("NovaAndroidBackendName", android_impl)
        self.assertIn("NovaAndroidStart", android_impl)

    def test_cli_json_and_out_file_on_real_repo(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            out_file = Path(tmp) / "visibility.json"
            buf = io.StringIO()
            with redirect_stdout(buf):
                code = vis.main(["--json", "--out", str(out_file)])
            self.assertEqual(code, 0)
            payload = json.loads(buf.getvalue())
            written = json.loads(out_file.read_text(encoding="utf-8"))
            self.assertEqual(payload, written)
            self.assertEqual(payload["schema"], vis.SCHEMA_VERSION)
            self.assertTrue(payload["passed"])
            self.assertEqual(payload["summary"]["total_findings"], 0)
            self.assertGreaterEqual(payload["summary"]["public_headers"], 21)
            self.assertGreaterEqual(payload["summary"]["shell_files"], 8)


class TestCleanFixtureAndLexer(unittest.TestCase):
    def test_clean_fixture_passes(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = _make_clean_fixture(Path(tmp))
            report = vis.audit_symbol_visibility(base, FIXTURE_PUBLIC_ROOTS, FIXTURE_SHELL_ROOTS)
            self.assertTrue(report.passed, msg=report.to_text())

    def test_comments_strings_and_digit_separators_ignored(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            _write(
                base,
                "engine/library/public/nova/clean.hpp",
                "#pragma once\n"
                "#include <stdint.h>\n"
                '// Never use __declspec(dllexport) or using namespace std; or extern "C" bool Bad(int&);\n'
                "/* Multi-line comment:\n"
                "   namespace { int x; }\n"
                "   #if NOVA_LIBRARY_DEVELOPMENT\n"
                "*/\n"
                "namespace nova {\n"
                "inline constexpr uint64_t kLimit = 1'000'000;\n"
                'inline constexpr const char* kRaw = R"raw(using namespace foo; __declspec(dllexport))raw";\n'
                "} // namespace nova\n",
            )
            report = vis.audit_symbol_visibility(base, ("engine/library/public",), ())
            self.assertTrue(report.passed, msg=report.to_text())


class TestExternCAndExportMacroHygiene(unittest.TestCase):
    def test_unguarded_extern_c_in_c_header_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            _write(
                base,
                "engine/library/public/nova/abi.h",
                "#ifndef NOVA_ABI_H\n"
                "#define NOVA_ABI_H\n"
                'extern "C" {\n'
                "int NovaAbiInit(void);\n"
                "}\n"
                "#endif\n",
            )
            report = vis.audit_symbol_visibility(base, ("engine/library/public",), ())
            self.assertFalse(report.passed)
            rules = {(f.category, f.rule) for f in report.findings}
            self.assertIn(("extern_c_export_hygiene", "unguarded_extern_c_in_c_header"), rules)

    def test_unbalanced_extern_c_block_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            _write(
                base,
                "shells/web/library/host.cpp",
                'extern "C" {\n'
                "int NovaWebStart(void*, int, int) noexcept { return 0; }\n",
            )
            report = vis.audit_symbol_visibility(base, (), ("shells/web/library",))
            self.assertFalse(report.passed)
            rules = {(f.category, f.rule) for f in report.findings}
            self.assertIn(("extern_c_export_hygiene", "unbalanced_extern_c_block"), rules)

    def test_extern_c_non_c_abi_types_and_missing_noexcept_rejected(self) -> None:
        cases = [
            ("int NovaWebStart(int& out) noexcept { return out; }", "extern_c_cpp_reference"),
            ("int NovaWebStart(nova::Status s) noexcept { return 0; }", "extern_c_cpp_namespace_type"),
            ("bool NovaWebStart(int x) noexcept { return x != 0; }", "extern_c_cpp_bool"),
            ("int NovaWebStart(int x) { return x; }", "extern_c_missing_noexcept"),
            ("int BadExportName(int x) noexcept { return x; }", "extern_c_unexpected_shell_symbol"),
        ]
        for code, expected_rule in cases:
            with self.subTest(expected_rule=expected_rule):
                with tempfile.TemporaryDirectory() as tmp:
                    base = Path(tmp)
                    _write(base, "shells/web/library/host.cpp", f'extern "C" {code}\n')
                    report = vis.audit_symbol_visibility(base, (), ("shells/web/library",))
                    self.assertFalse(report.passed)
                    rules = {(f.category, f.rule) for f in report.findings}
                    self.assertIn(("extern_c_export_hygiene", expected_rule), rules)

    def test_extern_c_cpp_class_and_template_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            _write(
                base,
                "shells/web/library/host.cpp",
                'extern "C" {\n'
                "class BadClass { int x; };\n"
                "template<typename T> int NovaWebStart(T x) noexcept { return 0; }\n"
                "}\n",
            )
            report = vis.audit_symbol_visibility(base, (), ("shells/web/library",))
            self.assertFalse(report.passed)
            rules = {(f.category, f.rule) for f in report.findings}
            self.assertIn(("extern_c_export_hygiene", "extern_c_cpp_class"), rules)
            self.assertIn(("extern_c_export_hygiene", "extern_c_template"), rules)

    def test_raw_export_attributes_and_cpp_mangled_export_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            _write(
                base,
                "engine/library/public/nova/raw.hpp",
                "#pragma once\n"
                "namespace nova {\n"
                "__declspec(dllexport) int Exported() noexcept;\n"
                '__attribute__((visibility("default"))) int Exported2() noexcept;\n'
                "} // namespace nova\n",
            )
            _write(
                base,
                "shells/android/library/host.cpp",
                '__attribute__((visibility("default"))) int MangledLeak() noexcept { return 0; }\n',
            )
            report = vis.audit_symbol_visibility(
                base,
                ("engine/library/public",),
                ("shells/android/library",),
            )
            self.assertFalse(report.passed)
            rules = {(f.file, f.category, f.rule) for f in report.findings}
            self.assertIn(
                (
                    "engine/library/public/nova/raw.hpp",
                    "extern_c_export_hygiene",
                    "raw_export_attribute_in_public_header",
                ),
                rules,
            )
            self.assertIn(
                (
                    "shells/android/library/host.cpp",
                    "extern_c_export_hygiene",
                    "cpp_mangled_export",
                ),
                rules,
            )

    def test_shell_header_impl_parity_and_duplicate_defs_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = _make_clean_fixture(Path(tmp))
            # Declare NovaIosExtra in header without defining it; define NovaIosUndeclared in host.mm
            # without declaring it; duplicate NovaIosBackendName.
            _write(
                base,
                "shells/ios/library/host.hpp",
                "#pragma once\n"
                "#ifdef __cplusplus\n"
                'extern "C" {\n'
                "#endif\n"
                "const char* NovaIosBackendName(void) noexcept;\n"
                "int NovaIosExtra(void) noexcept;\n"
                "#ifdef __cplusplus\n"
                "}\n"
                "#endif\n",
            )
            _write(
                base,
                "shells/ios/library/host.mm",
                'extern "C" {\n'
                'const char* NovaIosBackendName(void) noexcept { return "metal"; }\n'
                'const char* NovaIosBackendName(void) noexcept { return "metal"; }\n'
                "int NovaIosUndeclared(void) noexcept { return 0; }\n"
                "}\n",
            )
            report = vis.audit_symbol_visibility(base, (), ("shells/ios/library",))
            self.assertFalse(report.passed)
            rules = {(f.category, f.rule, f.evidence) for f in report.findings}
            self.assertIn(("extern_c_export_hygiene", "shell_extern_c_missing_definition", "NovaIosExtra"), rules)
            self.assertIn(
                ("extern_c_export_hygiene", "shell_extern_c_missing_declaration", "NovaIosUndeclared"),
                rules,
            )
            self.assertIn(("extern_c_export_hygiene", "duplicate_extern_c_definition", "NovaIosBackendName"), rules)


class TestShippingVsDevelopmentGating(unittest.TestCase):
    def test_unguarded_dev_extern_c_and_else_branch_bypass_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = _make_clean_fixture(Path(tmp))
            # Put NovaIosQueryObservation in the #else (shipping!) branch AND an OR-bypass guard!
            _write(
                base,
                "shells/ios/library/host.hpp",
                "#pragma once\n"
                "#ifdef __cplusplus\n"
                'extern "C" {\n'
                "#endif\n"
                "const char* NovaIosBackendName(void) noexcept;\n"
                "#if NOVA_LIBRARY_DEVELOPMENT\n"
                "#else\n"
                "int NovaIosQueryObservation(void* out) noexcept;\n"
                "#endif\n"
                "#if NOVA_LIBRARY_DEVELOPMENT || 1\n"
                "int NovaIosDebugDump(void) noexcept;\n"
                "#endif\n"
                "#ifdef __cplusplus\n"
                "}\n"
                "#endif\n",
            )
            _write(
                base,
                "shells/ios/library/host.mm",
                'extern "C" {\n'
                'const char* NovaIosBackendName(void) noexcept { return "metal"; }\n'
                "int NovaIosQueryObservation(void*) noexcept { return 0; }\n"
                "int NovaIosDebugDump(void) noexcept { return 0; }\n"
                "}\n",
            )
            report = vis.audit_symbol_visibility(base, (), ("shells/ios/library",))
            self.assertFalse(report.passed)
            evidences = {(f.category, f.rule, f.evidence) for f in report.findings}
            self.assertIn(("dev_symbol_gating", "unguarded_dev_extern_c_symbol", "NovaIosQueryObservation"), evidences)
            self.assertIn(("dev_symbol_gating", "unguarded_dev_extern_c_symbol", "NovaIosDebugDump"), evidences)

    def test_shell_dev_gating_mismatch_between_header_and_impl_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = _make_clean_fixture(Path(tmp))
            # Header gates NovaIosQueryObservation under NOVA_LIBRARY_DEVELOPMENT,
            # but host.mm forgot the #if guard!
            _write(
                base,
                "shells/ios/library/host.mm",
                'extern "C" {\n'
                'const char* NovaIosBackendName(void) noexcept { return "metal"; }\n'
                "int NovaIosStart(void*, void*, const char*, int, int) noexcept { return 0; }\n"
                "int NovaIosQueryObservation(NovaIosDevSnapshot*) noexcept { return 0; }\n"
                "}\n",
            )
            report = vis.audit_symbol_visibility(base, (), ("shells/ios/library",))
            self.assertFalse(report.passed)
            rules = {(f.category, f.rule) for f in report.findings}
            self.assertIn(("dev_symbol_gating", "unguarded_dev_extern_c_symbol"), rules)
            self.assertIn(("dev_symbol_gating", "shell_dev_gating_mismatch"), rules)

    def test_unguarded_em_js_and_wm_app_hooks_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            _write(
                base,
                "shells/web/library/host.cpp",
                "EM_JS(int, NovaWebObserve, (int x), { globalThis.novaInspect = () => x; return 1; });\n"
                'extern "C" int NovaWebStart(void*, int, int) noexcept { return 0; }\n',
            )
            _write(
                base,
                "shells/windows_dx12/library/window.cpp",
                "namespace nova::win32 {\n"
                "bool Window::Open() noexcept {\n"
                "    int m = WM_APP + 0x113;\n"
                "    return m != 0;\n"
                "}\n"
                "} // namespace nova::win32\n",
            )
            report = vis.audit_symbol_visibility(
                base,
                (),
                ("shells/web/library", "shells/windows_dx12/library"),
            )
            self.assertFalse(report.passed)
            rules = {(f.category, f.rule) for f in report.findings}
            self.assertIn(("dev_symbol_gating", "unguarded_dev_em_js_hook"), rules)
            self.assertIn(("dev_symbol_gating", "unguarded_dev_wm_app_hook"), rules)

    def test_shipping_header_conditional_dev_abi_and_cmake_unconditional_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = _make_clean_fixture(Path(tmp))
            _write(
                base,
                "engine/rendering/library/public/nova/graphics.hpp",
                "#pragma once\n"
                "#include <nova/runtime.hpp>\n"
                "namespace nova::graphics {\n"
                "#if NOVA_GRAPHICS_TRACE\n"
                "void DrawObserved() noexcept;\n"
                "#endif\n"
                "} // namespace nova::graphics\n",
            )
            _write(
                base,
                "engine/rendering/library/CMakeLists.txt",
                "target_sources(nova_graphics PUBLIC FILE_SET HEADERS BASE_DIRS public FILES\n"
                "    public/nova/graphics.hpp public/nova/graphics_trace.hpp)\n",
            )
            report = vis.audit_symbol_visibility(base, FIXTURE_PUBLIC_ROOTS, ())
            self.assertFalse(report.passed)
            rules = {(f.category, f.rule) for f in report.findings}
            self.assertIn(("dev_symbol_gating", "shipping_header_conditional_dev_abi"), rules)
            self.assertIn(("dev_symbol_gating", "shipping_dev_symbol"), rules)
            self.assertIn(("dev_symbol_gating", "dev_cmake_missing_shipping_guard"), rules)
            self.assertIn(("dev_symbol_gating", "dev_header_unconditional_in_cmake"), rules)


class TestUnguardedInternalSymbols(unittest.TestCase):
    def test_public_header_internal_leaks_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            _write(
                base,
                "engine/library/public/nova/leaks.hpp",
                "#pragma once\n"
                "using namespace nova;\n"
                "namespace { int kAnon = 1; }\n"
                "int GlobalVar = 0;\n"
                "void GlobalFunc() noexcept;\n"
                "namespace nova {\n"
                "int NonInlineFunc() noexcept { return 1; }\n"
                "static int StaticNonInlineFunc() noexcept { return 2; }\n"
                "int NonInlineVar = 3;\n"
                "namespace detail {\n"
                "void ExposedDetailFree() noexcept;\n"
                "struct ExposedDetailStruct {\n"
                "    static void ExposedDetailMethod() noexcept;\n"
                "};\n"
                "} // namespace detail\n"
                "namespace internal {\n"
                "struct BadInternal {};\n"
                "} // namespace internal\n"
                "} // namespace nova\n"
                "#define NOVA_INTERNAL_HOOK 1\n",
            )
            report = vis.audit_symbol_visibility(base, ("engine/library/public",), ())
            self.assertFalse(report.passed)
            rules = {(f.category, f.rule) for f in report.findings}
            self.assertIn(("internal_symbol_leak", "using_namespace_in_header"), rules)
            self.assertIn(("internal_symbol_leak", "anonymous_namespace_in_header"), rules)
            self.assertIn(("internal_symbol_leak", "global_scope_symbol_in_public_header"), rules)
            self.assertIn(("internal_symbol_leak", "non_inline_function_def_in_header"), rules)
            self.assertIn(("internal_symbol_leak", "non_inline_global_var_in_header"), rules)
            self.assertIn(("internal_symbol_leak", "unguarded_detail_external_symbol"), rules)
            self.assertIn(("internal_symbol_leak", "internal_namespace_in_public_header"), rules)
            self.assertIn(("internal_symbol_leak", "internal_macro_in_public_header"), rules)

    def test_unguarded_shell_internal_symbols_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            _write(
                base,
                "shells/android/library/host.cpp",
                "int g_leakedGlobal = 0;\n"
                "int LeakedHelper() noexcept { return g_leakedGlobal; }\n"
                'extern "C" int NovaAndroidStart(void*, void*, const char*, int, int) noexcept {\n'
                "    return LeakedHelper();\n"
                "}\n",
            )
            report = vis.audit_symbol_visibility(base, (), ("shells/android/library",))
            self.assertFalse(report.passed)
            evidences = {(f.category, f.rule, f.evidence) for f in report.findings}
            self.assertIn(("internal_symbol_leak", "unguarded_shell_internal_symbol", "g_leakedGlobal"), evidences)
            self.assertIn(("internal_symbol_leak", "unguarded_shell_internal_symbol", "LeakedHelper"), evidences)

    def test_cli_returns_nonzero_on_violation(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            _write(
                base,
                "shells/web/library/host.cpp",
                'extern "C" bool NovaWebStart(int x) { return x != 0; }\n',
            )
            buf = io.StringIO()
            with redirect_stdout(buf):
                code = vis.main(
                    [
                        "--repo-root",
                        str(base),
                        "--shell-root",
                        "shells/web/library",
                        "--allow-missing-roots",
                        "--json",
                    ]
                )
            self.assertEqual(code, 1)
            payload = json.loads(buf.getvalue())
            self.assertFalse(payload["passed"])
            self.assertGreaterEqual(payload["summary"]["findings_by_category"]["extern_c_export_hygiene"], 2)


if __name__ == "__main__":
    unittest.main()
