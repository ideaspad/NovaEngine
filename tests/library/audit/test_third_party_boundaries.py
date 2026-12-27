"""Unit, negative, and live-repo tests for check_third_party_boundaries.py (SPEC-010)."""
from __future__ import annotations

import hashlib
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

_AUDIT_DIR = Path(__file__).resolve().parent
if str(_AUDIT_DIR) not in sys.path:
    sys.path.insert(0, str(_AUDIT_DIR))

import check_third_party_boundaries as tpb  # noqa: E402


def _write(root: Path, rel: str, content: str | bytes) -> Path:
    path = root / rel
    path.parent.mkdir(parents=True, exist_ok=True)
    if isinstance(content, bytes):
        path.write_bytes(content)
    else:
        path.write_text(content, encoding="utf-8", newline="\n")
    return path


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _snapshot_tree(root: Path) -> dict[str, tuple[int, str]]:
    snap: dict[str, tuple[int, str]] = {}
    for p in sorted(root.rglob("*")):
        if p.is_file():
            raw = p.read_bytes()
            snap[p.relative_to(root).as_posix()] = (len(raw), _sha(raw))
    return snap


def _build_clean_synthetic_repo(root: Path) -> None:
    godot_lic = b"MIT License\nCopyright Godot Contributors\n"
    pixi_lic = b"MIT License\nCopyright PixiJS Contributors\n"
    bunny_png = b"\x89PNG\r\n\x1a\nFAKEPNGDATA"

    _write(root, "engine/foundation/upstream/LICENSE-Godot.txt", godot_lic)
    _write(
        root,
        "engine/foundation/upstream/sources.json",
        json.dumps(
            {
                "godot": {
                    "ref": "4.5.1-stable",
                    "commit": "f62fdbde15035c5576dad93e586201f4d41ef0cb",
                    "sha256": {"LICENSE.txt": _sha(godot_lic)},
                }
            },
            indent=2,
        )
        + "\n",
    )
    _write(root, "tests/fixtures/pixijs/LICENSE", pixi_lic)
    _write(root, "tests/fixtures/pixijs/bunny.png", bunny_png)
    _write(
        root,
        "tests/fixtures/pixijs/UPSTREAM.json",
        json.dumps(
            {
                "upstreams": [
                    {
                        "id": "pixijs",
                        "repo": "https://github.com/pixijs/pixijs",
                        "commit": "279e1bbe570ed75f24371425715f4ec175f4f69f",
                        "license": "MIT",
                        "licenseFile": "tests/fixtures/pixijs/LICENSE",
                        "licenseSha256": _sha(pixi_lic),
                    }
                ],
                "files": [
                    {
                        "path": "bunny.png",
                        "repoPath": "tests/fixtures/pixijs/bunny.png",
                        "bytes": len(bunny_png),
                        "sha256": _sha(bunny_png),
                    }
                ],
            },
            indent=2,
        )
        + "\n",
    )
    _write(
        root,
        "THIRD_PARTY_NOTICES.md",
        "# Third-Party Notices\n\n"
        "- [LICENSE-Godot.txt](engine/foundation/upstream/LICENSE-Godot.txt)\n"
        "- [sources.json](engine/foundation/upstream/sources.json)\n"
        "- [UPSTREAM.json](tests/fixtures/pixijs/UPSTREAM.json)\n"
        "- [LICENSE](tests/fixtures/pixijs/LICENSE)\n"
        "- demo_vendor (MIT)\n",
    )

    # Legitimate LIB CMake with PRIVATE vendor includes & offline registry disabled.
    _write(
        root,
        "engine/rendering/library/CMakeLists.txt",
        "cmake_minimum_required(VERSION 3.23)\n"
        "project(NovaGraphics VERSION 1.0.0 LANGUAGES CXX)\n"
        "# Comments mentioning FetchContent_Declare or https://example.com are ignored\n"
        "set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)\n"
        "set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF)\n"
        "add_library(nova_graphics STATIC src/graphics.cpp)\n"
        "target_sources(nova_graphics PUBLIC FILE_SET HEADERS BASE_DIRS public FILES public/nova/graphics.hpp)\n"
        'target_include_directories(nova_graphics SYSTEM PRIVATE "${NOVA_VMA_INCLUDE}")\n'
        "target_link_libraries(nova_graphics PUBLIC Nova::WorldResources)\n",
    )
    _write(
        root,
        "engine/modules/coreclr/CMakeLists.txt",
        "cmake_minimum_required(VERSION 3.23)\n"
        "project(NovaCoreClr VERSION 1.0.0 LANGUAGES CXX)\n"
        "set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)\n"
        "add_library(nova_coreclr STATIC src/coreclr.cpp)\n"
        'target_include_directories(nova_coreclr SYSTEM PRIVATE "${HOSTFXR_INCLUDE}")\n'
        "target_link_libraries(nova_coreclr PUBLIC Nova::Language)\n",
    )

    # Clean public LIB header using ONLY allowed ADR-0012 primitives.
    _write(
        root,
        "engine/rendering/library/public/nova/graphics.hpp",
        "#pragma once\n"
        "#include <atomic>\n"
        "#include <cstdint>\n"
        "#include <type_traits>\n"
        "#include <utility>\n"
        "// Note: never use std::vector or throw here!\n"
        'inline constexpr const char* kDoc = "std::string is forbidden";\n'
        "namespace nova::graphics {\n"
        "struct Token {\n"
        "    uint32_t value = 0;\n"
        "    std::atomic<uint32_t>* counter = nullptr;\n"
        "};\n"
        "static_assert(std::is_trivially_copyable_v<Token>);\n"
        "inline Token MoveToken(Token&& t) noexcept { return std::move(t); }\n"
        "} // namespace nova::graphics\n",
    )

    # Legitimate private adapter: allowed to include vendor hostfxr.h, zero STL.
    _write(
        root,
        "engine/modules/coreclr/src/coreclr.cpp",
        '#include "nova/coreclr.hpp"\n'
        "#include <hostfxr.h>\n"
        "#include <coreclr_delegates.h>\n"
        "#include <cstdint>\n"
        "namespace nova::coreclr { int Init() noexcept { return 0; } }\n",
    )
    _write(
        root,
        "engine/modules/coreclr/public/nova/coreclr.hpp",
        "#pragma once\n#include <cstdint>\nnamespace nova::coreclr { int Init() noexcept; }\n",
    )

    # Clean bridge file.
    _write(
        root,
        "engine/bridges/trace/src/trace.cpp",
        "#include <cstddef>\n#include <cstdint>\nnamespace nova::trace { uint32_t Ping() noexcept { return 1; } }\n",
    )

    # Properly isolated vendored third_party/<pkg>/ using STL internally (ALLOWED by ADR-0012).
    _write(root, "third_party/demo_vendor/LICENSE.txt", "MIT License\n")
    _write(
        root,
        "third_party/demo_vendor/UPSTREAM.json",
        '{"repo": "https://example.invalid/demo", "commit": "deadbeef", "license": "MIT"}\n',
    )
    _write(
        root,
        "third_party/demo_vendor/vendor.hpp",
        "#pragma once\n#include <vector>\nnamespace demo_vendor { inline std::vector<int> Items() { return {}; } }\n",
    )


class ThirdPartyBoundaryUnitTests(unittest.TestCase):
    def test_clean_synthetic_repo_passes_and_is_read_only(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            _build_clean_synthetic_repo(root)
            before = _snapshot_tree(root)

            report = tpb.scan_third_party_boundaries(root)

            self.assertEqual(before, _snapshot_tree(root))
            self.assertTrue(report["summary"]["ok"], report["findings"])
            self.assertEqual(report["summary"]["finding_count"], 0)
            self.assertEqual(report["summary"]["lib_cmake_files_scanned"], 2)
            self.assertGreaterEqual(report["summary"]["cmake_scope_directives_checked"], 4)
            self.assertEqual(report["summary"]["public_headers_scanned"], 2)
            self.assertEqual(report["summary"]["bridge_files_scanned"], 2)
            self.assertEqual(report["summary"]["third_party_packages_scanned"], 1)
            self.assertEqual(report["summary"]["notices_links_checked"], 4)
            self.assertEqual(report["summary"]["license_digests_checked"], 3)

    def test_pillar1_offline_cmake_fetches_and_registry_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            _build_clean_synthetic_repo(root)
            _write(
                root,
                "cmake/library/CMakeLists.txt",
                "include(FetchContent)\n"
                "FetchContent_Declare(foo GIT_REPOSITORY https://example.com/foo.git)\n"
                "ExternalProject_Add(bar URL https://example.com/bar.tar.gz)\n"
                'file(DOWNLOAD "https://example.com/baz.zip" "${CMAKE_BINARY_DIR}/baz.zip")\n'
                "set(CMAKE_FIND_USE_PACKAGE_REGISTRY ON)\n",
            )

            report = tpb.scan_third_party_boundaries(root)
            codes = {f["code"] for f in report["findings"]}
            self.assertIn("forbidden_fetch_content", codes)
            self.assertIn("forbidden_external_project", codes)
            self.assertIn("forbidden_network_download", codes)
            self.assertIn("forbidden_package_registry", codes)

    def test_pillar2_cmake_scope_isolation_violations_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            _build_clean_synthetic_repo(root)
            _write(
                root,
                "engine/rendering/library/CMakeLists.txt",
                "add_library(nova_graphics STATIC src/graphics.cpp)\n"
                'target_include_directories(nova_graphics PUBLIC "${NOVA_VMA_INCLUDE}")\n'
                "target_link_libraries(nova_graphics INTERFACE RmlUi::Core PRIVATE spirv-cross)\n"
                "target_sources(nova_graphics PUBLIC FILE_SET HEADERS FILES third_party/vma/vk_mem_alloc.h)\n",
            )

            report = tpb.scan_third_party_boundaries(root)
            codes = {f["code"] for f in report["findings"]}
            self.assertIn("public_third_party_include", codes)
            self.assertIn("public_third_party_link", codes)
            self.assertIn("forbidden_offline_tool_link", codes)
            self.assertIn("public_installed_third_party_header", codes)

    def test_pillar3_adr0012_stl_vendor_and_exception_leaks_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            _build_clean_synthetic_repo(root)
            _write(
                root,
                "engine/rendering/library/public/nova/graphics.hpp",
                "#pragma once\n"
                "#include <vector>\n"
                '#include "vk_mem_alloc.h"\n'
                "namespace nova::graphics {\n"
                "inline std::string Bad() { throw 1; }\n"
                "}\n",
            )
            _write(
                root,
                "engine/bridges/trace/src/trace.cpp",
                "#include <unordered_map>\n"
                "namespace nova::trace { std::unique_ptr<int> p; }\n",
            )

            report = tpb.scan_third_party_boundaries(root)
            codes = [f["code"] for f in report["findings"]]
            self.assertEqual(codes.count("forbidden_stl_header"), 2)
            self.assertGreaterEqual(codes.count("forbidden_stl_symbol"), 2)
            self.assertIn("public_vendor_header_leak", codes)
            self.assertIn("public_exception_leak", codes)

    def test_pillar4_third_party_dir_governance_violations_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            _build_clean_synthetic_repo(root)
            _write(root, "third_party/stray.cpp", "int x = 1;\n")
            _write(root, "third_party/unlicensed_pkg/lib.hpp", "struct S {};\n")
            _write(
                root,
                "third_party/demo_vendor/sneaky.hpp",
                "namespace nova { struct Smuggled {}; }\n",
            )

            report = tpb.scan_third_party_boundaries(root)
            codes = {f["code"] for f in report["findings"]}
            self.assertIn("third_party_loose_source_file", codes)
            self.assertIn("third_party_missing_license", codes)
            self.assertIn("third_party_missing_origin", codes)
            self.assertIn("third_party_nova_file_smuggling", codes)

    def test_pillar5_license_and_origin_metadata_integrity(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            _build_clean_synthetic_repo(root)

            # CRLF checkout of exact license text must still pass.
            lf_lic = (root / "engine/foundation/upstream/LICENSE-Godot.txt").read_bytes()
            (root / "engine/foundation/upstream/LICENSE-Godot.txt").write_bytes(
                lf_lic.replace(b"\n", b"\r\n")
            )
            self.assertTrue(tpb.scan_third_party_boundaries(root)["summary"]["ok"])

            # Now tamper license, fixture, and notices link.
            _write(root, "engine/foundation/upstream/LICENSE-Godot.txt", b"TAMPERED LICENSE\n")
            _write(root, "tests/fixtures/pixijs/bunny.png", b"TAMPERED PNG")
            _write(
                root,
                "THIRD_PARTY_NOTICES.md",
                "# Notices\n- [missing](docs/does_not_exist.txt)\n",
            )

            report = tpb.scan_third_party_boundaries(root)
            codes = {f["code"] for f in report["findings"]}
            self.assertIn("license_sha256_mismatch", codes)
            self.assertIn("fixture_sha256_mismatch", codes)
            self.assertIn("notices_broken_local_link", codes)

            # Duplicate JSON key in sources.json & missing THIRD_PARTY_NOTICES.md
            (root / "THIRD_PARTY_NOTICES.md").unlink()
            _write(root, "engine/foundation/upstream/sources.json", '{"godot": {}, "godot": {}}\n')
            report2 = tpb.scan_third_party_boundaries(root)
            codes2 = {f["code"] for f in report2["findings"]}
            self.assertIn("missing_third_party_notices", codes2)
            self.assertIn("invalid_origin_metadata_json", codes2)

    def test_determinism_symlinks_no_local_paths_and_cli_exit_codes(self) -> None:
        with tempfile.TemporaryDirectory() as td1, tempfile.TemporaryDirectory() as td2:
            r1, r2 = Path(td1) / "repo", Path(td2) / "repo"
            out_dir = Path(td1) / "out"
            _build_clean_synthetic_repo(r1)
            _build_clean_synthetic_repo(r2)

            rep1 = tpb.scan_third_party_boundaries(r1)
            rep2 = tpb.scan_third_party_boundaries(r2)
            j1, j2 = tpb.format_json(rep1), tpb.format_json(rep2)
            m1, m2 = tpb.format_markdown(rep1), tpb.format_markdown(rep2)

            self.assertEqual(rep1["report_sha256"], rep2["report_sha256"])
            self.assertEqual(j1, j2)
            self.assertEqual(m1, m2)
            self.assertNotIn(str(r1), j1)
            self.assertNotIn(r1.as_posix(), j1)
            self.assertNotIn(str(r1), m1)
            self.assertNotIn(r1.as_posix(), m1)

            # Symlink skipping
            target_file = r1 / "engine/bridges/trace/src/trace.cpp"
            orig = tpb._is_symlink_or_reparse

            def fake_symlink(path: Path) -> bool:
                if path.resolve() == target_file.resolve():
                    return True
                return orig(path)

            with mock.patch.object(tpb, "_is_symlink_or_reparse", side_effect=fake_symlink):
                rep_sym = tpb.scan_third_party_boundaries(r1)
            self.assertIn("engine/bridges/trace/src/trace.cpp", rep_sym["skipped_symlinks"])

            # CLI exit 0 + --json-out + --markdown-out
            json_out = out_dir / "tp.json"
            md_out = out_dir / "tp.md"
            stdout = io.StringIO()
            with mock.patch.object(sys, "stdout", stdout):
                rc = tpb.main([
                    "--repo-root", str(r1),
                    "--json",
                    "--json-out", str(json_out),
                    "--markdown-out", str(md_out),
                ])
            self.assertEqual(rc, 0)
            self.assertEqual(stdout.getvalue(), json_out.read_text(encoding="utf-8"))
            self.assertIn("`PASS`", md_out.read_text(encoding="utf-8"))

            # CLI exit 1 on missing repo root
            stderr = io.StringIO()
            with mock.patch.object(sys, "stderr", stderr):
                rc_err = tpb.main(["--repo-root", str(Path(td1) / "no_such_repo")])
            self.assertEqual(rc_err, 1)

            # CLI exit 2 on finding + --quiet suppresses stdout
            _write(r1, "cmake/library/CMakeLists.txt", "include(FetchContent)\n")
            stdout_q = io.StringIO()
            with mock.patch.object(sys, "stdout", stdout_q):
                rc_fail = tpb.main(["--repo-root", str(r1), "--quiet"])
            self.assertEqual(rc_fail, 2)
            self.assertEqual(stdout_q.getvalue(), "")


class ThirdPartyBoundaryRealRepoTests(unittest.TestCase):
    """Read-only live integration checks against NovaEngine."""

    def test_worktree_live_scan_zero_findings(self) -> None:
        root = tpb.default_repo_root()
        report = tpb.scan_third_party_boundaries(root)
        s = report["summary"]
        self.assertTrue(s["ok"], report["findings"])
        self.assertEqual(s["finding_count"], 0, report["findings"])
        self.assertGreaterEqual(s["lib_cmake_files_scanned"], 20)
        self.assertGreaterEqual(s["cmake_scope_directives_checked"], 50)
        self.assertGreaterEqual(s["public_headers_scanned"], 20)
        self.assertGreaterEqual(s["bridge_files_scanned"], 10)
        self.assertGreaterEqual(s["notices_links_checked"], 30)
        self.assertGreaterEqual(s["license_digests_checked"], 6)

        json_text = tpb.format_json(report)
        md_text = tpb.format_markdown(report)
        self.assertNotIn(str(root), json_text)
        self.assertNotIn(root.as_posix(), json_text)
        self.assertNotIn(str(root), md_text)
        self.assertNotIn(root.as_posix(), md_text)

    def test_main_repo_live_scan_if_present(self) -> None:
        main_repo = Path("F:/NovaEngine")
        if not main_repo.is_dir():
            self.skipTest("F:/NovaEngine not present in environment")
        report = tpb.scan_third_party_boundaries(main_repo)
        self.assertTrue(report["summary"]["ok"], report["findings"])
        self.assertEqual(report["summary"]["finding_count"], 0, report["findings"])


if __name__ == "__main__":
    unittest.main()
