"""Static SDK audits for the LIB packages and the native REF extensions."""

from pathlib import Path
import sys
import unittest


ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tests/library/audit"))
try:
    import check_cmake_exports as exports
    import check_include_hygiene as hygiene
    import check_public_surface as surface
finally:
    sys.path.pop(0)


# These packages have both a producer and a public root outside the LIB lists.
REF_PACKAGES = {
    "engine/library/direct": ("NovaDirect", {"Nova::Direct"}),
    "engine/library/direct_preview": ("NovaDirectPreview", {"Nova::DirectPreview"}),
    "engine/rendering/glyphs": ("NovaGlyphs", {"Nova::Glyphs"}),
    "engine/ui/library": ("NovaUiLayout", {
        "Nova::UiLayout", "Nova::UiControls", "Nova::UiBinding", "Nova::UiTextWin32", "Nova::UiImeWin32",
    }),
    "engine/vfx/library": ("NovaEffects", {"Nova::Effects"}),
}


def extended(paths, leaf):
    # An extension can later join the default audit without being scanned twice.
    additions = (f"{folder}/{leaf}" for folder in REF_PACKAGES)
    return tuple(dict.fromkeys((*paths, *additions)))


PACKAGES = extended(exports.CANONICAL_LIB_PACKAGES, "CMakeLists.txt")
PUBLIC_ROOTS = extended(surface.PUBLIC_HEADER_ROOTS + hygiene.PUBLIC_HEADER_ROOTS, "public")


class SdkSurface(unittest.TestCase):
    def test_cmake_exports(self):
        report = exports.audit_cmake_exports(ROOT, package_files=PACKAGES)
        self.assertFalse(report.findings, report.to_text())
        self.assertCountEqual((p.cmake_file for p in report.packages), PACKAGES)
        self.assertLessEqual(set(exports.TARGET_LAYERS), set(report.target_dag))
        by_file = {p.cmake_file: p for p in report.packages}
        for folder, (name, targets) in REF_PACKAGES.items():
            with self.subTest(package=name):
                package = by_file[f"{folder}/CMakeLists.txt"]
                self.assertEqual(package.name, name)
                self.assertLessEqual(targets, {t.qualified_name for t in package.targets})
                self.assertLessEqual(targets, set(report.target_dag))

    def check_headers(self, report, extensions, standalone=()):
        self.assertFalse(report.findings, report.to_text())
        self.assertCountEqual(report.roots_scanned, PUBLIC_ROOTS)
        self.assertLessEqual(set(PUBLIC_ROOTS), {header.root for header in report.headers})
        # Check discovered files, not just the requested roots echoed in the report.
        expected = [
            path.relative_to(ROOT).as_posix()
            for folder in PUBLIC_ROOTS
            for path in (ROOT / folder).rglob("*")
            if path.is_file() and path.suffix.lower() in extensions
        ]
        self.assertCountEqual((h.rel_path for h in report.headers), [*expected, *standalone])

    def test_public_surface(self):
        report = surface.audit_public_surface(ROOT, roots=PUBLIC_ROOTS)
        self.check_headers(report, surface.HEADER_EXTENSIONS)

    def test_static_include_hygiene(self):
        report = hygiene.audit_include_hygiene(ROOT, roots=PUBLIC_ROOTS, run_msvc=False)
        self.assertEqual(report.compile_mode, "skipped")
        self.check_headers(report, hygiene.HEADER_EXTENSIONS, hygiene.EXTRA_STANDALONE_HEADERS)


if __name__ == "__main__":
    unittest.main()
