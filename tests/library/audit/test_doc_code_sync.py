"""Unit, negative, and live-repo tests for check_doc_code_sync.py (SPEC-010)."""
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

import check_doc_code_sync as sync  # noqa: E402


def _write(root: Path, rel: str, content: str) -> Path:
    path = root / rel
    path.parent.mkdir(parents=True, exist_ok=True)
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


def _build_clean_synthetic_repo(root: Path) -> None:
    """Create a minimal valid synthetic NovaEngine layout covering all audit rules."""
    # Target markdown doc with headings (ASCII + CJK + duplicate heading + fenced fake heading).
    _write(
        root,
        "docs/target_guide.md",
        "# Guide\n\n"
        "## Overview\n\n"
        "```markdown\n"
        "## Fake Fenced Heading\n"
        "```\n\n"
        "## Overview\n\n"
        "## 反例与复验\n",
    )

    # CMake packages & targets.
    _write(root, "cmake/library/CMakeLists.txt", "project(NovaRuntime)\n")
    _write(
        root,
        "cmake/library/NovaRuntimeConfig.cmake.in",
        "add_library(Nova::Runtime STATIC IMPORTED)\n",
    )
    _write(
        root,
        "engine/reflection/package/CMakeLists.txt",
        "install(FILES library_metadata.py DESTINATION share/NovaMetadata)\n",
    )
    _write(
        root,
        "engine/reflection/package/NovaMetadataConfig.cmake.in",
        'set(NovaMetadata_GENERATOR "@PACKAGE_DIR@/library_metadata.py")\n'
        "add_library(Nova::Metadata INTERFACE IMPORTED)\n",
    )
    _write(root, "tests/library/metadata/halo.json", '{"schema": "nova.metadata.halo.v1"}\n')

    # Python CLI with direct + loop subparsers and loop flags + schema declaration.
    _write(
        root,
        "scripts/sample_claims.py",
        'import argparse\n'
        'SCHEMA = "nova.sample.claims.v1"\n'
        'def main():\n'
        '    p = argparse.ArgumentParser()\n'
        '    sub = p.add_subparsers(required=True)\n'
        '    sub.add_parser("list").add_argument("--legacy", action="store_true")\n'
        '    for name in ("check", "claim"):\n'
        '        c = sub.add_parser(name)\n'
        '        for flag in ("owner", "path"):\n'
        '            c.add_argument("--" + flag)\n',
    )

    # Thin wrapper script delegating to package module.
    _write(
        root,
        "tools/project_builder/nova_platform.py",
        "from nova_builder.platform import main\n"
        'if __name__ == "__main__":\n'
        "    raise SystemExit(main())\n",
    )
    _write(
        root,
        "tools/project_builder/nova_builder/platform.py",
        "import argparse\n"
        "def main():\n"
        "    p = argparse.ArgumentParser()\n"
        "    sub = p.add_subparsers(required=True)\n"
        '    exp = sub.add_parser("export")\n'
        '    exp.add_argument("--target", required=True)\n'
        '    bld = sub.add_parser("build")\n'
        '    bld.add_argument("--profile")\n',
    )

    # Unittest script.
    _write(
        root,
        "tests/library/platform/web/test_sample.py",
        "import unittest\n"
        'if __name__ == "__main__":\n'
        "    unittest.main()\n",
    )

    # Node CJS scripts with parseArgs + ternary spread + local require.
    _write(
        root,
        "tests/library/platform/web/verify.cjs",
        "const { parseArgs } = require('node:util');\n"
        "function parse(isRun) {\n"
        "  return parseArgs({ options: {\n"
        "    case: { type: 'string', multiple: true },\n"
        "    output: { type: 'string' },\n"
        "    'variant-half': { type: 'boolean' },\n"
        "    ...isRun ? { chrome: { type: 'string' } } : { sha256: { type: 'string' } },\n"
        "  }});\n"
        "}\n"
        "module.exports = { parse };\n",
    )
    _write(
        root,
        "tests/library/platform/web/run.cjs",
        "const { parse } = require('./verify.cjs');\n"
        "parse(true);\n",
    )

    # Target docs across all 3 audited doc globs.
    _write(
        root,
        "specs/010-library/contracts/sdk.md",
        "# SDK Contract\n\n"
        "See [Guide](../../../docs/target_guide.md#反例与复验) and "
        "[Second Overview](../../../docs/target_guide.md#overview-1).\n"
        "Schema: `nova.sample.claims.v1`.\n"
        "Optional file: `tests/library/embed/CMakePresets.json`（需要时）.\n"
        "Placeholder: `specs/010-library/evidence/TASK-010-NN.md`.\n\n"
        "```cmake\n"
        "find_package(NovaRuntime 1.0.0 EXACT CONFIG REQUIRED)\n"
        "target_link_libraries(app PRIVATE Nova::Runtime)\n"
        "```\n\n"
        "```powershell\n"
        "cmake -S cmake/library -B \"$out/core\"\n"
        "$source = 'tests/library/metadata'\n"
        "python -I -B \"$out/tools/share/NovaMetadata/library_metadata.py\" --project \"$source/halo.json\"\n"
        "python -B scripts/sample_claims.py list --legacy\n"
        "python -B scripts/sample_claims.py claim --owner dev --path a.cpp\n"
        "```\n\n"
        "```json\n"
        '{"name": "sample", "count": 1}\n'
        "```\n",
    )
    _write(
        root,
        "ci/library/web/README.md",
        "# Web CI\n\n"
        "Run `tools/project_builder/nova_platform.py export --target web`.\n"
        "See [platform README](../../../tests/library/platform/web/README.md).\n",
    )
    _write(
        root,
        "tests/library/platform/web/README.md",
        "# Web Platform Verification\n\n"
        "```powershell\n"
        "$test = 'tests/library/platform/web'\n"
        "$common = @('--case', $pkg, '--output', $out)\n"
        "python -B tests/library/platform/web/test_sample.py -v\n"
        "node \"$test/run.cjs\" @common `\n"
        "  --chrome $chrome --variant-half\n"
        "node \"$test/verify.cjs\" @common --sha256 $pin\n"
        "```\n",
    )


class DocCodeSyncUnitTests(unittest.TestCase):
    def test_clean_synthetic_repo_passes_and_is_read_only(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            _build_clean_synthetic_repo(root)
            before = _snapshot_tree(root)

            report = sync.scan_doc_code_sync(root)

            self.assertEqual(before, _snapshot_tree(root))
            self.assertTrue(report["summary"]["ok"], report["findings"])
            self.assertEqual(report["summary"]["finding_count"], 0)
            self.assertEqual(report["summary"]["docs_scanned"], 3)
            self.assertGreaterEqual(report["summary"]["relative_links_checked"], 3)
            self.assertEqual(report["summary"]["anchors_checked"], 2)
            self.assertGreaterEqual(report["summary"]["cli_invocations_checked"], 6)
            self.assertGreaterEqual(report["summary"]["cli_subcommands_checked"], 3)
            self.assertGreaterEqual(report["summary"]["cli_flags_checked"], 9)
            self.assertEqual(report["summary"]["schemas_checked"], 1)
            self.assertEqual(report["summary"]["json_blocks_checked"], 1)

    def test_broken_relative_link_and_escape_detected(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            _build_clean_synthetic_repo(root)
            _write(
                root,
                "ci/library/web/README.md",
                "Broken: [missing](../../../docs/does_not_exist.md)\n"
                "Escape: [outside](../../../../../../etc/passwd)\n",
            )

            report = sync.scan_doc_code_sync(root)
            codes = {f["code"] for f in report["findings"]}
            self.assertIn("broken_relative_link", codes)
            self.assertIn("link_escapes_repo", codes)
            self.assertFalse(report["summary"]["ok"])

    def test_broken_anchor_and_fenced_heading_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            _build_clean_synthetic_repo(root)
            _write(
                root,
                "specs/010-library/contracts/sdk.md",
                "Bad anchor: [missing](../../../docs/target_guide.md#nonexistent)\n"
                "Fenced fake: [fake](../../../docs/target_guide.md#fake-fenced-heading)\n",
            )

            report = sync.scan_doc_code_sync(root)
            anchors = [f for f in report["findings"] if f["code"] == "broken_anchor"]
            self.assertEqual(len(anchors), 2)

    def test_missing_repo_paths_and_cmake_drift_detected(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            _build_clean_synthetic_repo(root)
            _write(
                root,
                "specs/010-library/contracts/sdk.md",
                "Inline missing: `engine/library/public/nova/does_not_exist.hpp`\n\n"
                "```cmake\n"
                "find_package(NovaGhost 1.0.0 REQUIRED)\n"
                "target_link_libraries(app PRIVATE Nova::GhostTarget)\n"
                "```\n\n"
                "```powershell\n"
                "cmake -S cmake/missing_dir -B \"$out/b\"\n"
                "python -I -B \"$out/tools/share/NovaMetadata/missing_tool.py\"\n"
                "$bad = 'tests/library/metadata/missing_var.json'\n"
                "```\n",
            )

            report = sync.scan_doc_code_sync(root)
            codes = {f["code"] for f in report["findings"]}
            self.assertIn("missing_referenced_path", codes)
            self.assertIn("missing_cmake_source_dir", codes)
            self.assertIn("unknown_cmake_package", codes)
            self.assertIn("unknown_cmake_target", codes)
            self.assertIn("missing_installed_tool_origin", codes)

    def test_drifted_cli_script_subcommand_and_flags_detected(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            _build_clean_synthetic_repo(root)
            _write(
                root,
                "ci/library/web/README.md",
                "Run `tools/project_builder/nova_platform.py package --target web --bogus-flag 1`.\n\n"
                "```powershell\n"
                "python -B scripts/nonexistent_runner.py --foo\n"
                "python -B scripts/sample_claims.py badsubcmd --no-such-flag\n"
                "node tests/library/platform/web/verify.cjs --case a --drifted-opt 1\n"
                "```\n",
            )

            report = sync.scan_doc_code_sync(root)
            codes = [f["code"] for f in report["findings"]]
            self.assertIn("missing_cli_script", codes)
            self.assertEqual(codes.count("unknown_cli_subcommand"), 2)
            self.assertGreaterEqual(codes.count("unknown_cli_flag"), 3)

    def test_drifted_schema_id_and_invalid_json_block_detected(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            _build_clean_synthetic_repo(root)
            _write(
                root,
                "specs/010-library/contracts/sdk.md",
                "Drifted schema `nova.sample.claims.v99`.\n\n"
                "```json\n"
                '{"a": 1, "a": 2}\n'
                "```\n",
            )

            report = sync.scan_doc_code_sync(root)
            codes = {f["code"] for f in report["findings"]}
            self.assertIn("unknown_schema_id", codes)
            self.assertIn("invalid_json_block", codes)

    def test_symlink_doc_skipped_and_path_traversal_glob_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            _build_clean_synthetic_repo(root)
            target = root / "ci/library/web/README.md"
            orig = sync._is_symlink_or_reparse

            def fake_symlink(path: Path) -> bool:
                if path.resolve() == target.resolve():
                    return True
                return orig(path)

            with mock.patch.object(sync, "_is_symlink_or_reparse", side_effect=fake_symlink):
                report = sync.scan_doc_code_sync(root)

            self.assertEqual(report["skipped_symlinks"], ["ci/library/web/README.md"])
            self.assertNotIn("ci/library/web/README.md", report["scanned_docs"])

            with self.assertRaises(sync.DocCodeSyncError):
                sync.scan_doc_code_sync(root, doc_globs=("../outside/*.md",))

    def test_determinism_and_no_local_workspace_paths_and_cli_modes(self) -> None:
        with tempfile.TemporaryDirectory() as td1, tempfile.TemporaryDirectory() as td2:
            r1, r2 = Path(td1) / "repo", Path(td2) / "repo"
            out_dir = Path(td1) / "out"
            _build_clean_synthetic_repo(r1)
            _build_clean_synthetic_repo(r2)

            rep1 = sync.scan_doc_code_sync(r1)
            rep2 = sync.scan_doc_code_sync(r2)

            j1, j2 = sync.format_json(rep1), sync.format_json(rep2)
            m1, m2 = sync.format_markdown(rep1), sync.format_markdown(rep2)

            self.assertEqual(rep1["report_sha256"], rep2["report_sha256"])
            self.assertEqual(j1, j2)
            self.assertEqual(m1, m2)
            self.assertNotIn(str(r1), j1)
            self.assertNotIn(r1.as_posix(), j1)
            self.assertNotIn(str(r1), m1)
            self.assertNotIn(r1.as_posix(), m1)

            json_out = out_dir / "sync.json"
            md_out = out_dir / "sync.md"
            stdout = io.StringIO()
            with mock.patch.object(sys, "stdout", stdout):
                rc = sync.main([
                    "--repo-root", str(r1),
                    "--json",
                    "--json-out", str(json_out),
                    "--markdown-out", str(md_out),
                ])
            self.assertEqual(rc, 0)
            self.assertEqual(stdout.getvalue(), json_out.read_text(encoding="utf-8"))
            self.assertEqual(json.loads(stdout.getvalue())["report_sha256"], rep1["report_sha256"])
            self.assertIn("status=PASS", sync.format_summary(rep1))
            self.assertIn("`PASS`", md_out.read_text(encoding="utf-8"))

            # Missing root -> exit 1
            stderr = io.StringIO()
            with mock.patch.object(sys, "stderr", stderr):
                rc_missing = sync.main(["--repo-root", str(Path(td1) / "missing_repo")])
            self.assertEqual(rc_missing, 1)

            # Mutate a link to broken -> exit 2
            _write(r1, "ci/library/web/README.md", "[broken](../../../missing.md)\n")
            stdout_fail = io.StringIO()
            with mock.patch.object(sys, "stdout", stdout_fail):
                rc_fail = sync.main(["--repo-root", str(r1), "--quiet"])
            self.assertEqual(rc_fail, 2)
            self.assertEqual(stdout_fail.getvalue(), "")


class DocCodeSyncRealRepoTests(unittest.TestCase):
    """Live read-only verification against NovaEngine."""

    def test_worktree_live_scan_zero_findings(self) -> None:
        root = sync.default_repo_root()
        report = sync.scan_doc_code_sync(root)
        s = report["summary"]
        self.assertTrue(s["ok"], report["findings"])
        self.assertEqual(s["finding_count"], 0, report["findings"])
        self.assertGreaterEqual(s["docs_scanned"], 16)
        self.assertGreaterEqual(s["relative_links_checked"], 80)
        self.assertGreaterEqual(s["anchors_checked"], 5)
        self.assertGreaterEqual(s["repo_paths_checked"], 30)
        self.assertGreaterEqual(s["cmake_refs_checked"], 5)
        self.assertGreaterEqual(s["cli_invocations_checked"], 20)
        self.assertGreaterEqual(s["cli_subcommands_checked"], 10)
        self.assertGreaterEqual(s["cli_flags_checked"], 50)
        self.assertGreaterEqual(s["json_blocks_checked"], 1)

        # Ensure no local workspace absolute path leaks in outputs.
        json_text = sync.format_json(report)
        md_text = sync.format_markdown(report)
        self.assertNotIn(str(root), json_text)
        self.assertNotIn(root.as_posix(), json_text)
        self.assertNotIn(str(root), md_text)
        self.assertNotIn(root.as_posix(), md_text)

    def test_main_repo_live_scan_if_present(self) -> None:
        main_repo = Path("F:/NovaEngine")
        if not main_repo.is_dir():
            self.skipTest("F:/NovaEngine not present in environment")
        report = sync.scan_doc_code_sync(main_repo)
        self.assertTrue(report["summary"]["ok"], report["findings"])
        self.assertEqual(report["summary"]["finding_count"], 0, report["findings"])
        self.assertGreaterEqual(report["summary"]["docs_scanned"], 16)


if __name__ == "__main__":
    unittest.main()
