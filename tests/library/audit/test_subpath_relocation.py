"""Unit, negative-case, and live-repo tests for LBAUDIT-02 subpath relocation pre-audit tool."""
from __future__ import annotations

from contextlib import redirect_stderr, redirect_stdout
import hashlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True

AUDIT_DIR = Path(__file__).resolve().parent
if str(AUDIT_DIR) not in sys.path:
    sys.path.insert(0, str(AUDIT_DIR))

import check_subpath_relocation as reloc
import inventory_legacy_callers as inventory_mod

REAL_REPO_ROOT = reloc.default_repo_root()


def _seal_inventory(payload: dict) -> dict:
    copy = {k: v for k, v in payload.items() if k != "checklist_sha256"}
    canonical = json.dumps(
        copy, sort_keys=True, separators=(",", ":"), ensure_ascii=False
    ).encode("utf-8")
    copy["checklist_sha256"] = hashlib.sha256(canonical).hexdigest()
    return copy


def _create_reparse_dir(link_path: Path, target_dir: Path) -> bool:
    """Create a real directory symlink (POSIX) or NTFS junction (Windows, no admin required)."""
    if sys.platform == "win32":
        res = subprocess.run(
            ["cmd", "/c", "mklink", "/J", str(link_path), str(target_dir)],
            capture_output=True,
            text=True,
        )
        return res.returncode == 0
    try:
        os.symlink(target_dir, link_path, target_is_directory=True)
        return True
    except OSError:
        return False


def _remove_reparse_dir(link_path: Path) -> None:
    if not (link_path.exists() or reloc._is_symlink_or_reparse(link_path)):
        return
    try:
        if sys.platform == "win32":
            os.rmdir(link_path)
        else:
            link_path.unlink()
    except OSError:
        pass


class SyntheticSubpathRelocationTests(unittest.TestCase):
    def setUp(self) -> None:
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self._seed_clean_synthetic_repo()

    def _write(self, rel: str, content: str) -> Path:
        p = self.root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(content, encoding="utf-8", newline="\n")
        return p

    def _seed_clean_synthetic_repo(self) -> None:
        # Legacy runtime_2d core headers outside presentation/ and shaders/.
        self._write("engine/runtime_2d/runtime_app.hpp", "#pragma once\nclass Runtime2DApp {};\n")
        self._write("engine/runtime_2d/renderer_2d.hpp", "#pragma once\nclass Renderer2D {};\n")
        self._write("engine/runtime_2d/script_world_api.hpp", "#pragma once\n")

        # Clean self-contained presentation submodules.
        self._write(
            "engine/runtime_2d/presentation/contract/contract.hpp",
            "#pragma once\n"
            "// Commented legacy include must be ignored:\n"
            '// #include "runtime_app.hpp"\n'
            "/* #include \"renderer_2d.hpp\" */\n"
            "#include <stdint.h>\n"
            "namespace nova::presentation { struct Handle { uint64_t id; }; }\n",
        )
        self._write(
            "engine/runtime_2d/presentation/time/clock.hpp",
            '#pragma once\n#include "../contract/contract.hpp"\n',
        )

        # Clean self-contained shaders subtree.
        self._write(
            "engine/runtime_2d/shaders/quad2d_inst.slang",
            "// Self-contained 2D quad shader\nfloat4 vertexMain() : SV_Position { return float4(0); }\n",
        )
        self._write(
            "engine/runtime_2d/shaders/builtin_shader_passes.json",
            '{\n  "shaderPasses": [{"vertex": ["v", "quad2d_inst.slang", "vertexMain"]}]\n}\n',
        )

        # Clean external relocation callers mapped exclusively to presentation/ and shaders/.
        self._write(
            "CMakeLists.txt",
            "add_subdirectory(engine/runtime_2d/presentation/contract)\n"
            "add_subdirectory(engine/runtime_2d/presentation/time)\n",
        )
        self._write(
            "tests/presentation/P01/CMakeLists.txt",
            "add_subdirectory(${CMAKE_SOURCE_DIR}/engine/runtime_2d/presentation/contract)\n",
        )
        self._write(
            "tools/shader_compiler/nova_shader/fragments.py",
            'BUILTIN_PATH = "engine/runtime_2d/shaders/builtin_shader_passes.json"\n',
        )
        self._write(
            "tools/binding_generator/presentation_ops.py",
            'CONTRACT = "engine/runtime_2d/presentation/contract/contract.hpp"\n',
        )
        self._write(
            "tools/project_builder/nova_builder/pipeline.py",
            'SHADERS = "engine/runtime_2d/shaders"\n',
        )

    def test_clean_self_contained_headers_and_commented_legacy_include_ignored(self) -> None:
        report = reloc.analyze_subpath_relocation(self.root)
        self.assertTrue(report["auditPassed"], report["integrityFindings"])
        self.assertEqual(report["verdict"], "AUDIT_PASSED")
        self.assertEqual(report["summary"]["totalRelocatableSubmodules"], 3)
        self.assertEqual(report["summary"]["selfContainedSubmoduleCount"], 3)
        self.assertEqual(report["summary"]["adapterCoupledSubmoduleCount"], 0)
        self.assertEqual(report["summary"]["totalRelocatableFiles"], 4)
        self.assertEqual(report["summary"]["selfContainedFileCount"], 4)
        self.assertEqual(report["summary"]["adapterCoupledFileCount"], 0)
        self.assertEqual(report["summary"]["externalRelocationCallerCount"], 5)
        self.assertEqual(report["summary"]["mappedExternalRelocationCallerCount"], 5)
        self.assertEqual(report["summary"]["unmappedRelocationCallerCount"], 0)

        files = {f["sourcePath"]: f for f in report["files"]}
        self.assertEqual(
            files["engine/runtime_2d/presentation/contract/contract.hpp"]["proposedTargetPath"],
            "engine/presentation/runtime/contract/contract.hpp",
        )
        self.assertEqual(
            files["engine/runtime_2d/shaders/quad2d_inst.slang"]["proposedTargetPath"],
            "engine/rendering/shaders/2d/quad2d_inst.slang",
        )
        # Leaf-first topological ordering puts presentation/contract before presentation/time.
        w1_order = report["waves"]["wave1"]["recommendedOrder"]
        self.assertLess(w1_order.index("presentation/contract"), w1_order.index("presentation/time"))

    def test_header_coupling_to_runtime_app_and_cmake_detected_with_line_numbers(self) -> None:
        self._write(
            "engine/runtime_2d/presentation/bridge/runtime_bridge.hpp",
            "#pragma once\n"
            "#include <stdint.h>\n"
            '// #include "renderer_2d.hpp"\n'
            "\n"
            '#include "runtime_app.hpp"\n'
            "namespace nova::presentation { void Sync(Runtime2DApp& app); }\n",
        )
        self._write(
            "engine/runtime_2d/presentation/bridge/host_adapter.hpp",
            "#pragma once\n"
            "\n"
            "/* block comment */\n"
            '#include "../../renderer_2d.hpp"\n',
        )
        self._write(
            "engine/runtime_2d/presentation/bridge/CMakeLists.txt",
            "# engine/runtime_2d comment ignored\n"
            "add_library(nova_bridge INTERFACE)\n"
            'target_include_directories(nova_bridge INTERFACE "${ROOT}/engine/runtime_2d")\n',
        )
        self._write(
            "engine/runtime_2d/presentation/bridge/clean_helper.hpp",
            "#pragma once\n#include <stddef.h>\n",
        )

        report = reloc.analyze_subpath_relocation(self.root)
        self.assertTrue(report["auditPassed"], report["integrityFindings"])

        sub_map = {s["id"]: s for s in report["submodules"]}
        bridge = sub_map["presentation/bridge"]
        self.assertEqual(bridge["classification"], "requires_adapter_decoupling")
        self.assertEqual(bridge["wave"], 2)
        self.assertEqual(bridge["fileCount"], 4)
        self.assertEqual(bridge["selfContainedFileCount"], 1)
        self.assertEqual(bridge["adapterCoupledFileCount"], 3)
        self.assertEqual(bridge["proposedTargetDir"], "engine/presentation/runtime/bridge/")

        files = {f["sourcePath"]: f for f in report["files"]}
        rb = files["engine/runtime_2d/presentation/bridge/runtime_bridge.hpp"]
        self.assertEqual(rb["classification"], "requires_adapter_decoupling")
        inc_hits = [c for c in rb["legacyCouplings"] if c["kind"] == "cpp_include"]
        self.assertEqual(len(inc_hits), 1)
        self.assertEqual(inc_hits[0]["line"], 5)
        self.assertEqual(inc_hits[0]["target"], "runtime_app.hpp")
        self.assertEqual(inc_hits[0]["resolvedTarget"], "engine/runtime_2d/runtime_app.hpp")

        ha = files["engine/runtime_2d/presentation/bridge/host_adapter.hpp"]
        self.assertEqual(ha["classification"], "requires_adapter_decoupling")
        self.assertEqual(ha["legacyCouplings"][0]["line"], 4)
        self.assertEqual(ha["legacyCouplings"][0]["resolvedTarget"], "engine/runtime_2d/renderer_2d.hpp")

        cm = files["engine/runtime_2d/presentation/bridge/CMakeLists.txt"]
        self.assertEqual(cm["classification"], "requires_adapter_decoupling")
        self.assertEqual(cm["legacyCouplings"][0]["kind"], "cmake_path_ref")
        self.assertEqual(cm["legacyCouplings"][0]["line"], 3)

        clean = files["engine/runtime_2d/presentation/bridge/clean_helper.hpp"]
        self.assertEqual(clean["classification"], "self_contained_relocatable")
        self.assertEqual(clean["legacyCouplings"], [])

    def test_python_and_json_legacy_path_coupling_detected_ignoring_comments(self) -> None:
        self._write(
            "engine/runtime_2d/shaders/bad_helper.py",
            '"""Docstring mentioning engine/runtime_2d/runtime_app.hpp is ignored."""\n'
            '# Comment mentioning engine/runtime_2d/renderer_2d.hpp is ignored.\n'
            'SAFE = "engine/runtime_2d/shaders/quad2d_inst.slang"\n'
            'BAD = "engine/runtime_2d/script_world_api.hpp"\n',
        )
        self._write(
            "engine/runtime_2d/shaders/bad_manifest.json",
            '{\n  "legacyHeader": "../runtime_app.hpp"\n}\n',
        )

        report = reloc.analyze_subpath_relocation(self.root)
        files = {f["sourcePath"]: f for f in report["files"]}

        py_row = files["engine/runtime_2d/shaders/bad_helper.py"]
        self.assertEqual(py_row["classification"], "requires_adapter_decoupling")
        self.assertEqual(len(py_row["legacyCouplings"]), 1)
        self.assertEqual(py_row["legacyCouplings"][0]["line"], 4)
        self.assertEqual(
            py_row["legacyCouplings"][0]["resolvedTarget"],
            "engine/runtime_2d/script_world_api.hpp",
        )

        json_row = files["engine/runtime_2d/shaders/bad_manifest.json"]
        self.assertEqual(json_row["classification"], "requires_adapter_decoupling")
        self.assertEqual(len(json_row["legacyCouplings"]), 1)
        self.assertEqual(json_row["legacyCouplings"][0]["line"], 2)
        self.assertEqual(
            json_row["legacyCouplings"][0]["resolvedTarget"],
            "engine/runtime_2d/runtime_app.hpp",
        )

    def test_unmapped_relocation_subpath_caught_as_integrity_finding_exit_1(self) -> None:
        # tools/shader_compiler/ sets needs_subpath_relocation=True in inventory_legacy_callers;
        # referencing a non-presentation/non-shaders subpath leaves sub_targets empty -> fail closed!
        self._write(
            "tools/shader_compiler/bad_legacy_ref.py",
            'BAD_SUBPATH = "engine/runtime_2d/scene_extract/scene_extract.hpp"\n',
        )
        stdout = io.StringIO()
        stderr = io.StringIO()
        with redirect_stdout(stdout), redirect_stderr(stderr):
            rc = reloc.main(["--repo-root", str(self.root), "--json"])
        self.assertEqual(rc, 1)
        payload = json.loads(stdout.getvalue())
        self.assertFalse(payload["auditPassed"])
        self.assertEqual(payload["verdict"], "AUDIT_FAILED")
        self.assertEqual(payload["summary"]["unmappedRelocationCallerCount"], 1)
        rules = {f["rule"] for f in payload["integrityFindings"]}
        self.assertIn("unmapped_relocation_subpath", rules)

    def test_unknown_presentation_submodule_reference_caught_as_integrity_finding_exit_1(self) -> None:
        self._write(
            "tests/presentation/P99/CMakeLists.txt",
            "add_subdirectory(${CMAKE_SOURCE_DIR}/engine/runtime_2d/presentation/phantom_submod)\n",
        )
        stdout = io.StringIO()
        with redirect_stdout(stdout):
            rc = reloc.main(["--repo-root", str(self.root), "--json"])
        self.assertEqual(rc, 1)
        payload = json.loads(stdout.getvalue())
        self.assertFalse(payload["auditPassed"])
        self.assertEqual(payload["summary"]["unmappedRelocationCallerCount"], 1)
        self.assertTrue(
            any(
                f["rule"] == "unmapped_relocation_subpath"
                and "phantom_submod" in f["message"]
                for f in payload["integrityFindings"]
            )
        )

    def test_injected_inventory_with_unsupported_subtarget_caught_exit_1(self) -> None:
        inv = inventory_mod.scan_repository(self.root, include_self_internal=True)
        for c in inv["callers"]:
            if c["path"] == "CMakeLists.txt":
                c["sub_targets"] = ["engine/runtime_2d/scene_extract/"]
        sealed = _seal_inventory(inv)
        inv_path = self.root / "inv.json"
        inv_path.write_text(json.dumps(sealed), encoding="utf-8", newline="\n")

        stdout = io.StringIO()
        with redirect_stdout(stdout):
            rc = reloc.main([
                "--repo-root",
                str(self.root),
                "--inventory-json",
                str(inv_path),
                "--json",
            ])
        self.assertEqual(rc, 1)
        payload = json.loads(stdout.getvalue())
        self.assertFalse(payload["auditPassed"])
        self.assertEqual(payload["summary"]["unmappedRelocationCallerCount"], 1)

    def test_symlink_or_reparse_out_and_subtree_rejected_with_exit_2(self) -> None:
        # 1. Real OS junction/symlink as --out ancestor directory.
        real_out_dir = self.root / "real_out"
        real_out_dir.mkdir()
        link_out_dir = self.root / "link_out"
        created_out_link = _create_reparse_dir(link_out_dir, real_out_dir)
        self.addCleanup(_remove_reparse_dir, link_out_dir)
        self.assertTrue(created_out_link, "failed to create test reparse/symlink directory")

        err = io.StringIO()
        with redirect_stderr(err):
            rc = reloc.main([
                "--repo-root",
                str(self.root),
                "--json",
                "--out",
                str(link_out_dir / "blueprint.json"),
            ])
        self.assertEqual(rc, 2)
        self.assertIn("symlink/reparse", err.getvalue())
        self.assertFalse((real_out_dir / "blueprint.json").exists())

        # 2. Mocked file-level symlink directly on --out target path.
        direct_out = self.root / "direct_out.json"
        orig_check = reloc._is_symlink_or_reparse

        def _fake_link(p: Path) -> bool:
            if Path(os.path.abspath(os.fspath(p))) == Path(os.path.abspath(os.fspath(direct_out))):
                return True
            return orig_check(p)

        err2 = io.StringIO()
        with mock.patch.object(reloc, "_is_symlink_or_reparse", side_effect=_fake_link):
            with redirect_stderr(err2):
                rc2 = reloc.main([
                    "--repo-root",
                    str(self.root),
                    "--json",
                    "--out",
                    str(direct_out),
                ])
        self.assertEqual(rc2, 2)
        self.assertIn("symlink/reparse", err2.getvalue())

        # 3. Real OS junction/symlink placed inside engine/runtime_2d/presentation/.
        outside_dir = self.root / "outside_headers"
        outside_dir.mkdir()
        (outside_dir / "escape.hpp").write_text("#pragma once\n", encoding="utf-8")
        bad_sub = self.root / "engine/runtime_2d/presentation/linked_sub"
        created_sub_link = _create_reparse_dir(bad_sub, outside_dir)
        self.addCleanup(_remove_reparse_dir, bad_sub)
        self.assertTrue(created_sub_link, "failed to create test reparse/symlink inside presentation/")

        err3 = io.StringIO()
        with redirect_stderr(err3):
            rc3 = reloc.main(["--repo-root", str(self.root), "--json"])
        self.assertEqual(rc3, 2)
        self.assertIn("symlink or reparse", err3.getvalue())

    def test_missing_repo_root_and_tampered_inventory_json_return_exit_2(self) -> None:
        err = io.StringIO()
        with redirect_stderr(err):
            rc = reloc.main(["--repo-root", str(self.root / "does_not_exist")])
        self.assertEqual(rc, 2)

        bad_inv = self.root / "bad_inv.json"
        bad_inv.write_text('{"schema": "nova.library.audit.legacy_callers.v1", "x": NaN}', encoding="utf-8")
        err2 = io.StringIO()
        with redirect_stderr(err2):
            rc2 = reloc.main(["--repo-root", str(self.root), "--inventory-json", str(bad_inv)])
        self.assertEqual(rc2, 2)
        self.assertIn("non-finite", err2.getvalue())

        dup_inv = self.root / "dup_inv.json"
        dup_inv.write_text('{"schema": "a", "schema": "b"}', encoding="utf-8")
        err3 = io.StringIO()
        with redirect_stderr(err3):
            rc3 = reloc.main(["--repo-root", str(self.root), "--inventory-json", str(dup_inv)])
        self.assertEqual(rc3, 2)
        self.assertIn("duplicate JSON key", err3.getvalue())

    def test_cli_json_markdown_text_and_out_file_consistency(self) -> None:
        json_out = self.root / "out" / "plan.json"
        md_out = self.root / "out" / "plan.md"

        s_json = io.StringIO()
        with redirect_stdout(s_json):
            rc1 = reloc.main(["--repo-root", str(self.root), "--json", "--out", str(json_out)])
        self.assertEqual(rc1, 0)
        self.assertEqual(json_out.read_text(encoding="utf-8"), s_json.getvalue())

        s_md = io.StringIO()
        with redirect_stdout(s_md):
            rc2 = reloc.main(["--repo-root", str(self.root), "--markdown", "--out", str(md_out)])
        self.assertEqual(rc2, 0)
        self.assertEqual(md_out.read_text(encoding="utf-8"), s_md.getvalue())
        self.assertIn("# SPEC-010 LBAUDIT-02 Subpath Relocation Pre-Audit Blueprint", s_md.getvalue())

        s_txt = io.StringIO()
        with redirect_stdout(s_txt):
            rc3 = reloc.main(["--repo-root", str(self.root), "--verbose"])
        self.assertEqual(rc3, 0)
        self.assertIn("AUDIT_PASSED", s_txt.getvalue())


class LiveRepoSubpathRelocationTests(unittest.TestCase):
    """Verify the LBAUDIT-02 subpath relocation pre-audit directly against the live NovaEngine repo."""

    def test_live_repo_zero_findings_all_35_callers_mapped_and_exact_counts(self) -> None:
        inv = inventory_mod.scan_repository(REAL_REPO_ROOT, include_self_internal=True)
        expected_ext_reloc = sorted(
            c["path"]
            for c in inv["callers"]
            if c["caller_scope"] == "external_caller" and c["needs_subpath_relocation"]
        )
        self.assertEqual(len(expected_ext_reloc), 35)

        report = reloc.analyze_subpath_relocation(REAL_REPO_ROOT, inventory_data=inv)
        self.assertTrue(report["auditPassed"], report["integrityFindings"])
        self.assertEqual(report["verdict"], "AUDIT_PASSED")
        self.assertEqual(report["schema"], reloc.SCHEMA_VERSION)
        self.assertEqual(report["inventoryChecklistSha256"], inv["checklist_sha256"])

        s = report["summary"]
        self.assertEqual(s["integrityFindingCount"], 0)
        self.assertEqual(s["externalRelocationCallerCount"], 35)
        self.assertEqual(s["mappedExternalRelocationCallerCount"], 35)
        self.assertEqual(s["unmappedRelocationCallerCount"], 0)
        self.assertEqual(s["internalRelocationFileCount"], 6)
        self.assertEqual(s["totalInventoryRelocationRows"], 41)

        actual_caller_paths = [c["path"] for c in report["relocationCallers"]]
        self.assertEqual(actual_caller_paths, expected_ext_reloc)
        for crow in report["relocationCallers"]:
            self.assertTrue(crow["mappedExclusivelyToRelocatableSubtrees"])
            self.assertTrue(set(crow["subTargets"]).issubset(reloc.VALID_RELOCATABLE_SUBTARGETS))

        # Verify exact submodule breakdown (8 self-contained, 4 adapter-coupled).
        self.assertEqual(s["totalRelocatableSubmodules"], 12)
        self.assertEqual(s["selfContainedSubmoduleCount"], 8)
        self.assertEqual(s["adapterCoupledSubmoduleCount"], 4)
        self.assertEqual(s["totalRelocatableFiles"], 76)
        self.assertEqual(s["presentationFileCount"], 67)
        self.assertEqual(s["shadersFileCount"], 9)
        self.assertEqual(s["selfContainedFileCount"], 65)
        self.assertEqual(s["adapterCoupledFileCount"], 11)

        sub_map = {sub["id"]: sub for sub in report["submodules"]}
        expected_wave1 = {
            "presentation/contract",
            "presentation/material_override",
            "presentation/property",
            "presentation/quality",
            "presentation/sprites",
            "presentation/targets",
            "presentation/time",
            "shaders",
        }
        expected_wave2 = {
            "presentation/assembly",
            "presentation/spine",
            "presentation/ui_slot",
            "presentation/vfx",
        }
        self.assertEqual(
            {sid for sid, sub in sub_map.items() if sub["classification"] == "self_contained_relocatable"},
            expected_wave1,
        )
        self.assertEqual(
            {sid for sid, sub in sub_map.items() if sub["classification"] == "requires_adapter_decoupling"},
            expected_wave2,
        )

        # Spot-check exact offending include/path line numbers in live repo.
        files = {f["sourcePath"]: f for f in report["files"]}
        expected_couplings = {
            "engine/runtime_2d/presentation/assembly/CMakeLists.txt": (18, "cmake_path_ref", "engine/runtime_2d"),
            "engine/runtime_2d/presentation/assembly/presentation_assembly.cpp": (
                7,
                "cpp_include",
                "engine/runtime_2d/script_world_api.hpp",
            ),
            "engine/runtime_2d/presentation/assembly/runtime_presentation_bridge.hpp": (
                16,
                "cpp_include",
                "engine/runtime_2d/runtime_app.hpp",
            ),
            "engine/runtime_2d/presentation/spine/runtime_spine_host.hpp": (
                5,
                "cpp_include",
                "engine/runtime_2d/renderer_2d.hpp",
            ),
            "engine/runtime_2d/presentation/ui_slot/live_ui_slot.hpp": (
                3,
                "cpp_include",
                "engine/runtime_2d/runtime_app_internal.hpp",
            ),
            "engine/runtime_2d/presentation/ui_slot/live_visual_slot.hpp": (
                3,
                "cpp_include",
                "engine/runtime_2d/runtime_app_internal.hpp",
            ),
            "engine/runtime_2d/presentation/vfx/live_vfx_multi_node.hpp": (
                14,
                "cpp_include",
                "engine/runtime_2d/vfx_canvas_output.hpp",
            ),
            "engine/runtime_2d/presentation/vfx/live_vfx_playback.hpp": (
                6,
                "cpp_include",
                "engine/runtime_2d/renderer_2d.hpp",
            ),
            "engine/runtime_2d/presentation/vfx/live_vfx_trail.hpp": (
                5,
                "cpp_include",
                "engine/runtime_2d/renderer_2d.hpp",
            ),
        }
        for path, (exp_line, exp_kind, exp_target) in expected_couplings.items():
            row = files[path]
            self.assertEqual(row["classification"], "requires_adapter_decoupling", path)
            self.assertTrue(
                any(
                    c["line"] == exp_line
                    and c["kind"] == exp_kind
                    and c["resolvedTarget"] == exp_target
                    for c in row["legacyCouplings"]
                ),
                f"missing expected coupling {(exp_line, exp_kind, exp_target)} on {path}: {row['legacyCouplings']}",
            )

        # Verify every file has a valid proposed target path under the two new prefixes.
        for frow in report["files"]:
            if frow["subtree"] == "presentation":
                self.assertTrue(frow["proposedTargetPath"].startswith("engine/presentation/runtime/"))
            else:
                self.assertTrue(frow["proposedTargetPath"].startswith("engine/rendering/shaders/2d/"))

    def test_live_repo_deterministic_sha256_and_valid_json_markdown_cli(self) -> None:
        r1 = reloc.analyze_subpath_relocation(REAL_REPO_ROOT)
        r2 = reloc.analyze_subpath_relocation(REAL_REPO_ROOT)
        self.assertEqual(r1["planSha256"], r2["planSha256"])
        self.assertEqual(reloc.format_json(r1), reloc.format_json(r2))
        self.assertEqual(reloc.format_markdown(r1), reloc.format_markdown(r2))

        # Independently verify canonical SHA-256 of JSON payload.
        out_json = io.StringIO()
        with redirect_stdout(out_json):
            rc_json = reloc.main(["--repo-root", str(REAL_REPO_ROOT), "--json"])
        self.assertEqual(rc_json, 0)
        parsed = json.loads(out_json.getvalue())
        self.assertEqual(parsed["planSha256"], r1["planSha256"])
        verify_copy = {k: v for k, v in parsed.items() if k != "planSha256"}
        canonical = json.dumps(
            verify_copy, sort_keys=True, separators=(",", ":"), ensure_ascii=False
        ).encode("utf-8")
        self.assertEqual(hashlib.sha256(canonical).hexdigest(), parsed["planSha256"])

        # Verify Markdown CLI output.
        out_md = io.StringIO()
        with redirect_stdout(out_md):
            rc_md = reloc.main(["--repo-root", str(REAL_REPO_ROOT), "--markdown"])
        self.assertEqual(rc_md, 0)
        md_text = out_md.getvalue()
        self.assertIn(r1["planSha256"], md_text)
        self.assertIn("## 1. Submodule Classification & Destination Matrix", md_text)
        self.assertIn("## 2. Wave 1 — Leaf Self-Contained Submodules & Shaders", md_text)
        self.assertIn("## 3. Wave 2 — Adapter-Coupled Submodules & Exact Legacy Coupling Sites", md_text)
        self.assertIn("## 4. Wave 3 — External Caller Path Updates (35 callers)", md_text)
        self.assertIn("`engine/presentation/runtime/contract/`", md_text)
        self.assertIn("`engine/rendering/shaders/2d/`", md_text)


if __name__ == "__main__":
    unittest.main()
