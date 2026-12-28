"""Unit and repo-integration tests for inventory_legacy_callers.py (SPEC-010 LBAUDIT-02)."""
from __future__ import annotations

import hashlib
import io
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

_AUDIT_DIR = Path(__file__).resolve().parent
if str(_AUDIT_DIR) not in sys.path:
    sys.path.insert(0, str(_AUDIT_DIR))

import inventory_legacy_callers as inv  # noqa: E402


def _write(root: Path, rel: str, content: str | bytes) -> Path:
    path = root / rel
    path.parent.mkdir(parents=True, exist_ok=True)
    if isinstance(content, bytes):
        path.write_bytes(content)
    else:
        path.write_text(content, encoding="utf-8", newline="\n")
    return path


def _snapshot_tree(root: Path) -> dict[str, tuple[int, str]]:
    snap: dict[str, tuple[int, str]] = {}
    for p in sorted(root.rglob("*")):
        if p.is_file():
            raw = p.read_bytes()
            snap[p.relative_to(root).as_posix()] = (
                len(raw),
                hashlib.sha256(raw).hexdigest(),
            )
    return snap


def _make_work_md(overrides: dict[str, str] | None = None) -> str:
    statuses = dict(inv.DEFAULT_SPEC010_WORK_STATUSES)
    if overrides:
        statuses.update(overrides)
    rows = [
        "# SPEC-010 work.md fixture",
        "",
        "| 子项 | 交付 | 附加前置 | 正常用例 | 反例与恢复要求 | 规模 | 环境 | 状态 | 负责人 | 证据 |",
        "| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |",
    ]
    for item_id, status in statuses.items():
        rows.append(f"| {item_id} | d | - | ok | neg | 2 | - | {status} | lead | - |")
    return "\n".join(rows) + "\n"


def _build_synthetic_repo(root: Path, work_overrides: dict[str, str] | None = None) -> None:
    _write(root, "specs/010-library/work.md", _make_work_md(work_overrides))

    # Legacy entry-point directories on disk.
    _write(
        root,
        "engine/runtime_2d/runtime_app.cpp",
        '// internal ref to engine/runtime_2d/runtime_app.hpp\n#include "runtime_app.hpp"\n',
    )
    _write(
        root,
        "engine/runtime_2d/script_bridge_das.cpp",
        '#include "runtime_app.hpp"\n#include "dascript_language.hpp"\n',
    )
    _write(
        root,
        "engine/modules/dascript/dascript_language.cpp",
        '#include "dascript_language.hpp"\n',
    )
    _write(
        root,
        "templates/web/runtime2d_main.cpp.tmpl",
        '#include "engine/runtime_2d/runtime_app.hpp"\n',
    )
    _write(
        root,
        "templates/native/CMakeLists.txt",
        "add_library(nova_native_package STATIC native_package.cpp)\n"
        "target_link_libraries(nova_native_package PRIVATE nova_runtime_2d nova_das_nano)\n",
    )

    # Replacement paths present for Windows and Android; iOS intentionally absent.
    _write(root, "cmake/library/CMakeLists.txt", "# lib cmake\n")
    _write(root, "engine/library/public/nova/runtime.hpp", "#pragma once\n")
    _write(root, "engine/scene/library/public/nova/scene.hpp", "#pragma once\n")
    _write(root, "engine/rendering/library/public/nova/render.hpp", "#pragma once\n")
    _write(root, "engine/bridges/dev_session/session.cpp", "// clean\n")
    _write(root, "engine/bridges/trace/trace.cpp", "// clean\n")
    _write(root, "tools/qa_cli/main.py", "print('clean')\n")
    _write(root, "shells/windows_dx12/library/main.cpp", "// win lib\n")
    _write(root, "templates/library/windows/CMakeLists.txt", "# win lib tmpl\n")
    _write(root, "tools/project_builder/nova_builder/platform_windows.py", "# win builder\n")
    _write(root, "shells/android/library/host.cpp", "// android lib\n")
    _write(root, "templates/library/android/CMakeLists.txt", "# android lib tmpl\n")
    _write(root, "engine/modules/managed/android/MainActivity.cs", "// android managed\n")
    _write(root, "tools/project_builder/nova_builder/platform_android.py", "# android builder\n")
    _write(root, "shells/web/library/host.cpp", "// web lib\n")
    _write(root, "templates/library/web/CMakeLists.txt", "# web lib tmpl\n")
    _write(root, "engine/modules/managed/web/Browser.cs", "// web managed\n")
    _write(root, "tools/project_builder/nova_builder/platform_web.py", "# web builder\n")
    _write(root, "tools/project_builder/nova_builder/library_export.py", "# export\n")
    _write(root, "tests/library/language/run.py", "# clean lib test\n")
    _write(root, "tests/library/session/run.py", "# clean lib test\n")
    _write(root, "tests/library/metadata/run.py", "# clean lib test\n")

    # External callers across all 6 scan roots.
    _write(
        root,
        "CMakeLists.txt",
        "option(NOVA_BUILD_RUNTIME_2D \"legacy\" OFF)\n"
        "option(NOVA_BUILD_DASCRIPT \"legacy\" OFF)\n"
        "add_subdirectory(engine/runtime_2d/presentation/contract)\n"
        "if(NOVA_NATIVE_PACKAGE_DIR)\n"
        "    add_subdirectory(templates/native)\n"
        "endif()\n",
    )
    _write(
        root,
        "shells/windows_dx12/windows_host.cpp",
        '#include "runtime_app.hpp"\n',
    )
    _write(
        root,
        "shells/android/game/CMakeLists.txt",
        "target_link_libraries(game PRIVATE nova_runtime_2d nova_native_package)\n",
    )
    _write(
        root,
        "shells/ios/ios_host.mm",
        '#include "runtime_app.hpp"\n',
    )
    _write(
        root,
        "templates/windows/CMakeLists.txt.tmpl",
        'if(NOT IS_DIRECTORY "${NOVA_NATIVE_PACKAGE_DIR}")\nendif()\n',
    )
    _write(
        root,
        "tools/project_builder/nova_builder/web_runtime.py",
        'tpl = root / "templates" / "web" / "runtime2d_main.cpp.tmpl"\n'
        'sel = root / "engine" / "modules" / "dascript" / "standalone_cpp.py"\n'
        'lib = "libnova_runtime_2d.a"\n',
    )
    _write(
        root,
        "tools/project_builder/nova_builder/native_runtime.py",
        'names = ("runtime2d_nano_aot_host.hpp", "native_package.cpp")\n',
    )
    _write(
        root,
        "tools/shader_compiler/nova_shader/package_v2.py",
        'builtin = repo / "engine/runtime_2d/shaders/builtin.json"\n',
    )
    _write(
        root,
        "engine/ai_probe/CMakeLists.txt",
        "target_include_directories(nova_vm_probe PRIVATE ../modules/dascript)\n",
    )
    _write(
        root,
        "tests/reload_dascript/evidence.md",
        "Historical evidence referencing engine/modules/dascript/ and templates/web/.\n",
    )
    _write(
        root,
        "tests/reload_dascript/test_reload_dascript.cpp",
        '#include "dascript_reload.hpp"\n',
    )
    _write(
        root,
        "tests/final-review/verify.py",
        'SUITES = {"runtime_2d": "engine/runtime_2d/verify.py"}\n',
    )
    # Audit self-reference inside excluded prefix must be ignored by default.
    _write(
        root,
        "tests/library/audit/inventory_legacy_callers.py",
        'MONITORED = ("engine/runtime_2d/", "engine/modules/dascript/", "templates/web/", "templates/native/")\n',
    )


class LegacyCallerInventoryUnitTests(unittest.TestCase):
    def test_synthetic_repo_classification_and_scopes(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            _build_synthetic_repo(root)
            before = _snapshot_tree(root)

            report = inv.scan_repository(root)

            # Strictly read-only check.
            self.assertEqual(before, _snapshot_tree(root))
            self.assertEqual(report["schema"], inv.SCHEMA_VERSION)
            self.assertEqual(report["work_status_source"], "specs/010-library/work.md")
            self.assertEqual(report["summary"]["lib_leak_count"], 0)
            self.assertEqual(report["summary"]["missing_scan_roots"], [])
            self.assertFalse(report["summary"]["all_legacy_entries_ready_to_retire"])

            by_path = {c["path"]: c for c in report["callers"]}
            # Audit tool under excluded prefix is not reported.
            self.assertNotIn("tests/library/audit/inventory_legacy_callers.py", by_path)

            # Root CMakeLists.txt
            cmake = by_path["CMakeLists.txt"]
            self.assertEqual(cmake["caller_scope"], "external_caller")
            self.assertEqual(cmake["caller_domain"], "build_root")
            self.assertEqual(
                cmake["legacy_entries"],
                ["engine/modules/dascript/", "engine/runtime_2d/", "templates/native/"],
            )
            self.assertTrue(cmake["needs_subpath_relocation"])
            self.assertEqual(cmake["sub_targets"], ["engine/runtime_2d/presentation/"])
            self.assertEqual(cmake["replacement_status"], "replacement_in_progress")

            # Windows shell: LBPORT-01 & LBSHIP-01 Done + paths present -> ready to retire.
            win = by_path["shells/windows_dx12/windows_host.cpp"]
            self.assertEqual(win["caller_scope"], "external_caller")
            self.assertEqual(win["replacement_status"], "replaced_ready_to_retire")
            self.assertEqual(win["blocking_spec010_items"], [])

            # Android shell: paths present, LBPORT-04 Blocked / LBSHIP-04 Planned -> in progress.
            android = by_path["shells/android/game/CMakeLists.txt"]
            self.assertEqual(android["replacement_status"], "replacement_in_progress")
            self.assertEqual(
                android["blocking_spec010_items"],
                ["LBPORT-04:Blocked", "LBSHIP-04:Planned"],
            )

            # iOS shell: LBPORT-03/LBSHIP-02 Planned + no library paths -> replacement_missing.
            ios = by_path["shells/ios/ios_host.mm"]
            self.assertEqual(ios["replacement_status"], "replacement_missing")
            self.assertIn("shells/ios/library/", ios["replacement_paths_missing"])

            # Python join & artifact rules in project_builder.
            web_rt = by_path["tools/project_builder/nova_builder/web_runtime.py"]
            self.assertEqual(
                web_rt["legacy_entries"],
                ["engine/modules/dascript/", "engine/runtime_2d/", "templates/web/"],
            )
            nat_rt = by_path["tools/project_builder/nova_builder/native_runtime.py"]
            self.assertEqual(
                nat_rt["legacy_entries"],
                ["templates/native/", "templates/web/"],
            )

            # Shader compiler subpath relocation.
            shader = by_path["tools/shader_compiler/nova_shader/package_v2.py"]
            self.assertTrue(shader["needs_subpath_relocation"])
            self.assertEqual(shader["sub_targets"], ["engine/runtime_2d/shaders/"])
            self.assertEqual(shader["retirement_action"], "decouple_or_relocate_before_retirement")

            # Engine ai_probe relative ../modules/dascript path.
            probe = by_path["engine/ai_probe/CMakeLists.txt"]
            self.assertEqual(probe["legacy_entries"], ["engine/modules/dascript/"])
            self.assertEqual(probe["replacement_status"], "replaced_ready_to_retire")

            # Historical docs & final-review ledger.
            self.assertEqual(
                by_path["tests/reload_dascript/evidence.md"]["replacement_status"],
                "historical_baseline_retain",
            )
            self.assertEqual(
                by_path["tests/final-review/verify.py"]["replacement_status"],
                "historical_baseline_retain",
            )

            # Cross-legacy and self-internal scopes.
            self.assertEqual(
                by_path["engine/runtime_2d/runtime_app.cpp"]["caller_scope"],
                "self_internal",
            )
            self.assertEqual(
                by_path["engine/runtime_2d/script_bridge_das.cpp"]["caller_scope"],
                "cross_legacy",
            )
            self.assertEqual(
                by_path["templates/web/runtime2d_main.cpp.tmpl"]["caller_scope"],
                "cross_legacy",
            )
            self.assertEqual(
                by_path["templates/native/CMakeLists.txt"]["caller_scope"],
                "cross_legacy",
            )

    def test_probe_signoff_does_not_retire_android_or_mobile_web(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _build_synthetic_repo(root, {
                "LBPORT-02": "Done", "LBPORT-04": "Done",
                "LBSHIP-04": "Blocked", "LBSHIP-05": "Active",
            })
            _write(root, "tests/web_host/fixture.cpp", '#include "runtime_app.hpp"\n')
            _write(root, "tests/library/platform/web/check.py", "# desktop\n")
            _write(root, "tests/library/platform/mobile_web/check.py", "# mobile\n")
            report = inv.scan_repository(root)
            callers = {row["path"]: row for row in report["callers"]}
            android = callers["shells/android/game/CMakeLists.txt"]
            web = callers["tests/web_host/fixture.cpp"]
            self.assertEqual(android["blocking_spec010_items"], ["LBSHIP-04:Blocked"])
            self.assertEqual(web["blocking_spec010_items"], ["LBSHIP-05:Active"])
            self.assertNotIn("LBPORT-04 is Blocked", android["rationale"])
            self.assertNotIn("LBSHIP-05 Planned", web["rationale"])
            for caller in (android, web):
                self.assertEqual(caller["replacement_paths_missing"], [])
                self.assertEqual(caller["replacement_status"], "replacement_in_progress")
            self.assertFalse(report["summary"]["all_legacy_entries_ready_to_retire"])

    def test_determinism_across_independent_directories_and_no_workspace_path_leak(self) -> None:
        with tempfile.TemporaryDirectory() as td1, tempfile.TemporaryDirectory() as td2:
            r1, r2 = Path(td1), Path(td2)
            _build_synthetic_repo(r1)
            _build_synthetic_repo(r2)

            rep1 = inv.scan_repository(r1)
            rep2 = inv.scan_repository(r2)

            json1 = inv.format_json(rep1)
            json2 = inv.format_json(rep2)
            md1 = inv.format_markdown(rep1)
            md2 = inv.format_markdown(rep2)

            self.assertEqual(rep1["checklist_sha256"], rep2["checklist_sha256"])
            self.assertEqual(json1, json2)
            self.assertEqual(md1, md2)

            # Must not leak local temporary directory paths in emitted reports.
            self.assertNotIn(str(r1), json1)
            self.assertNotIn(r1.as_posix(), json1)
            self.assertNotIn(str(r1), md1)
            self.assertNotIn(r1.as_posix(), md1)

    def test_external_only_omits_self_internal_but_preserves_counts(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            _build_synthetic_repo(root)

            full = inv.scan_repository(root, include_self_internal=True)
            ext_only = inv.scan_repository(root, include_self_internal=False)

            self.assertEqual(
                full["summary"]["scope_counts"],
                ext_only["summary"]["scope_counts"],
            )
            self.assertEqual(full["legacy_entry_points"], ext_only["legacy_entry_points"])
            self.assertTrue(
                all(c["caller_scope"] != "self_internal" for c in ext_only["callers"])
            )
            self.assertLess(len(ext_only["callers"]), len(full["callers"]))
            md = inv.format_markdown(ext_only)
            self.assertIn("Omitted by `--external-only`", md)

    def test_lib_surface_leak_detected_and_fails_cli(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            _build_synthetic_repo(root)
            _write(
                root,
                "engine/library/src/leaked.cpp",
                '#include "runtime_app.hpp"\n',
            )

            report = inv.scan_repository(root)
            self.assertEqual(report["summary"]["lib_leak_count"], 1)
            self.assertEqual(
                report["summary"]["lib_leak_paths"],
                ["engine/library/src/leaked.cpp"],
            )
            leaked = next(c for c in report["callers"] if c["path"] == "engine/library/src/leaked.cpp")
            self.assertEqual(leaked["replacement_status"], "violation_lib_leak")
            self.assertEqual(leaked["retirement_action"], "fix_lib_leak_immediately")

            stdout = io.StringIO()
            with mock.patch.object(sys, "stdout", stdout):
                rc = inv.main(["--repo-root", str(root), "--format", "summary"])
            self.assertEqual(rc, 2)
            self.assertIn("lib_leaks=1", stdout.getvalue())

            stdout2 = io.StringIO()
            with mock.patch.object(sys, "stdout", stdout2):
                rc2 = inv.main(
                    ["--repo-root", str(root), "--format", "summary", "--no-fail-on-lib-leak"]
                )
            self.assertEqual(rc2, 0)

    def test_binary_files_skipped_without_false_positives(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            _write(root, "tools/blob.bin", b"\x00\x01engine/runtime_2d/runtime_app.hpp\x00")
            _write(root, "tools/icon.png", b"\x89PNG\r\n\x1a\nengine/modules/dascript/")
            _write(root, "tools/clean.py", "print('hello')\n")

            report = inv.scan_repository(root)
            self.assertEqual(report["summary"]["skipped_binary_files"], 2)
            self.assertEqual(report["summary"]["total_matched_files"], 0)
            self.assertEqual(report["work_status_source"], "builtin_defaults")

    def test_symlink_or_reparse_entries_are_skipped(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            secret = _write(root, "tools/fake_link.py", 'p = "engine/runtime_2d/x"\n')
            _write(root, "tools/normal.py", "x = 1\n")

            orig_check = inv._is_symlink_or_reparse

            def fake_check(path: Path) -> bool:
                if path.resolve() == secret.resolve():
                    return True
                return orig_check(path)

            with mock.patch.object(inv, "_is_symlink_or_reparse", side_effect=fake_check):
                report = inv.scan_repository(root)

            self.assertEqual(report["summary"]["skipped_symlinks"], ["tools/fake_link.py"])
            self.assertEqual(report["summary"]["total_matched_files"], 0)

    def test_can_retire_now_when_all_prerequisites_done_and_clean(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            all_done = {k: "Done" for k in inv.DEFAULT_SPEC010_WORK_STATUSES}
            _write(root, "specs/010-library/work.md", _make_work_md(all_done))
            _write(root, "shells/windows_dx12/library/main.cpp", "// ok\n")
            _write(root, "templates/library/windows/CMakeLists.txt", "# ok\n")
            _write(root, "tools/project_builder/nova_builder/platform_windows.py", "# ok\n")
            _write(root, "shells/windows_dx12/windows_host.cpp", '#include "runtime_app.hpp"\n')
            _write(root, "tests/reload_dascript/evidence.md", "engine/modules/dascript/\n")
            _write(root, "engine/runtime_2d/runtime_app.cpp", "// legacy\n")

            report = inv.scan_repository(root)
            self.assertTrue(report["summary"]["all_legacy_entries_ready_to_retire"])
            for row in report["legacy_entry_points"]:
                self.assertTrue(row["can_retire_now"], row)

    def test_cli_outputs_and_error_exit_codes(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td) / "repo"
            out_dir = Path(td) / "out"
            _build_synthetic_repo(root)

            json_out = out_dir / "checklist.json"
            md_out = out_dir / "checklist.md"
            stdout = io.StringIO()
            with mock.patch.object(sys, "stdout", stdout):
                rc = inv.main([
                    "--repo-root", str(root),
                    "--format", "json",
                    "--json-out", str(json_out),
                    "--markdown-out", str(md_out),
                ])
            self.assertEqual(rc, 0)
            self.assertEqual(stdout.getvalue(), json_out.read_text(encoding="utf-8"))
            parsed = json.loads(json_out.read_text(encoding="utf-8"))
            self.assertEqual(parsed["schema"], inv.SCHEMA_VERSION)
            md_text = md_out.read_text(encoding="utf-8")
            self.assertIn("# SPEC-010 LBAUDIT-02 Legacy Caller Retirement Checklist", md_text)
            self.assertIn(parsed["checklist_sha256"], md_text)

            # --fail-if-unretired returns 3 when active external callers exist.
            stdout_unret = io.StringIO()
            with mock.patch.object(sys, "stdout", stdout_unret):
                rc_unret = inv.main([
                    "--repo-root", str(root),
                    "--format", "summary",
                    "--fail-if-unretired",
                ])
            self.assertEqual(rc_unret, 3)

            # Missing repo root returns 1.
            stderr = io.StringIO()
            with mock.patch.object(sys, "stderr", stderr):
                rc_err = inv.main(["--repo-root", str(Path(td) / "does_not_exist")])
            self.assertEqual(rc_err, 1)
            self.assertIn("error:", stderr.getvalue())

            # Path traversal scan root raises InventoryError.
            with self.assertRaises(inv.InventoryError):
                inv.scan_repository(root, scan_roots=("../outside",))


class LegacyCallerInventoryRealRepoTests(unittest.TestCase):
    """Read-only integration tests against the real NovaEngine repository."""

    @classmethod
    def setUpClass(cls) -> None:
        cls.repo_root = inv.default_repo_root()
        cls.report = inv.scan_repository(cls.repo_root)
        cls.by_path = {c["path"]: c for c in cls.report["callers"]}

    def test_real_repo_invariants_and_zero_lib_leaks(self) -> None:
        summary = self.report["summary"]
        self.assertEqual(self.report["work_status_source"], "specs/010-library/work.md")
        self.assertEqual(summary["missing_scan_roots"], [])
        self.assertEqual(summary["lib_leak_count"], 0, summary["lib_leak_paths"])
        self.assertGreater(summary["scanned_text_files"], 500)
        self.assertGreater(summary["scope_counts"].get("external_caller", 0), 100)

        # Excluded audit scripts must not appear as legacy callers.
        for path in self.by_path:
            self.assertFalse(path.startswith("tests/library/audit/"), path)

        # All four monitored legacy entry points currently exist and are gated by open SPEC-010 items.
        by_entry = {row["entry_point"]: row for row in self.report["legacy_entry_points"]}
        self.assertEqual(set(by_entry.keys()), set(inv.LEGACY_ENTRY_POINTS))
        for entry, row in by_entry.items():
            self.assertTrue(row["exists_on_disk"], entry)
            self.assertGreater(row["external_caller_count"], 0, entry)
            self.assertFalse(row["can_retire_now"], entry)

    def test_real_repo_expected_key_callers_and_statuses(self) -> None:
        self.assertIn("CMakeLists.txt", self.by_path)
        cmake = self.by_path["CMakeLists.txt"]
        self.assertEqual(cmake["caller_domain"], "build_root")
        self.assertTrue(cmake["needs_subpath_relocation"])
        self.assertIn("engine/runtime_2d/", cmake["legacy_entries"])
        self.assertIn("engine/modules/dascript/", cmake["legacy_entries"])
        self.assertIn("templates/native/", cmake["legacy_entries"])

        self.assertEqual(
            self.by_path["shells/windows_dx12/CMakeLists.txt"]["replacement_status"],
            "replaced_ready_to_retire",
        )
        android = self.by_path["shells/android/game/CMakeLists.txt"]
        statuses, source = inv.load_spec010_work_statuses(self.repo_root)
        self.assertEqual(source, "specs/010-library/work.md")
        open_items = [
            f"{item}:{statuses[item]}" for item in ("LBPORT-04", "LBSHIP-04")
            if statuses[item] != "Done"
        ]
        self.assertEqual(android["blocking_spec010_items"], open_items)
        self.assertEqual(android["replacement_paths_missing"], [])
        self.assertEqual(
            android["replacement_status"],
            "replacement_in_progress" if open_items else "replaced_ready_to_retire",
        )
        ios_paths_exist = any(
            (self.repo_root / p.rstrip("/")).exists()
            for p in (
                "shells/ios/library/",
                "templates/library/ios/",
                "engine/modules/managed/ios/",
            )
        )
        expected_ios_status = (
            "replacement_in_progress" if ios_paths_exist else "replacement_missing"
        )
        self.assertEqual(
            self.by_path["shells/ios/CMakeLists.txt"]["replacement_status"],
            expected_ios_status,
        )
        self.assertEqual(
            self.by_path["engine/ai_probe/CMakeLists.txt"]["replacement_status"],
            "replaced_ready_to_retire",
        )
        self.assertEqual(
            self.by_path["tests/final-review/verify.py"]["replacement_status"],
            "historical_baseline_retain",
        )

        # Both web_runtime.py and native_runtime.py are tracked accurately.
        self.assertIn("tools/project_builder/nova_builder/web_runtime.py", self.by_path)
        self.assertIn("tools/project_builder/nova_builder/native_runtime.py", self.by_path)
        self.assertIn(
            "templates/native/",
            self.by_path["tools/project_builder/nova_builder/native_runtime.py"]["legacy_entries"],
        )

    def test_real_repo_markdown_and_json_clean_of_local_paths(self) -> None:
        json_text = inv.format_json(self.report)
        md_text = inv.format_markdown(self.report)
        self.assertNotIn(str(self.repo_root), json_text)
        self.assertNotIn(self.repo_root.as_posix(), json_text)
        self.assertNotIn(str(self.repo_root), md_text)
        self.assertNotIn(self.repo_root.as_posix(), md_text)
        self.assertIn("## 1. Legacy Entry-Point Retirement Gate Summary", md_text)
        self.assertIn("## 3. External Callers Retirement Checklist", md_text)


if __name__ == "__main__":
    unittest.main()
