"""Unit, negative, and live-repo tests for scripts/library/check_lib_readiness.py."""

from __future__ import annotations

import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from typing import Any, Sequence

sys.dont_write_bytecode = True

SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parents[1]
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import check_lib_readiness as readiness  # noqa: E402


def _make_clean_payloads(
    *,
    open_units: list[dict[str, Any]] | None = None,
    open_packages: list[dict[str, Any]] | None = None,
    all_legacy_ready: bool = False,
    legacy_blockers: list[str] | None = None,
) -> dict[str, dict[str, Any]]:
    if open_units is None:
        open_units = [
            {
                "id": "LBPORT-02",
                "parent": "TASK-010-07",
                "status": "Blocked",
                "owner": "lib26-web",
                "environment": "Web-managed",
                "category": "physical-device",
                "open_prereqs": [],
                "transitive_device_blockers": [],
                "review_verdict": "待复核",
            },
            {
                "id": "LBSHIP-05",
                "parent": "TASK-010-13",
                "status": "Planned",
                "owner": "-",
                "environment": "Web-devices",
                "category": "physical-device",
                "open_prereqs": ["LBPORT-02"],
                "transitive_device_blockers": ["LBPORT-02"],
                "review_verdict": "待实机",
            },
            {
                "id": "LBAUDIT-01",
                "parent": "TASK-010-14",
                "status": "Planned",
                "owner": "-",
                "environment": "-",
                "category": "downstream-gated",
                "open_prereqs": ["TASK-010-07", "TASK-010-13"],
                "transitive_device_blockers": ["LBPORT-02", "LBSHIP-05"],
                "review_verdict": None,
            },
        ]
    if open_packages is None:
        open_packages = [
            {
                "id": "TASK-010-07",
                "parent": "TASK-010-07",
                "status": "Active",
                "owner": "lib26-lead",
                "environment": "-",
                "category": "downstream-gated",
                "open_prereqs": ["LBPORT-02"],
                "transitive_device_blockers": ["LBPORT-02"],
                "review_verdict": "待复核",
            },
            {
                "id": "TASK-010-13",
                "parent": "TASK-010-13",
                "status": "Active",
                "owner": "lib27-coord",
                "environment": "-",
                "category": "downstream-gated",
                "open_prereqs": ["LBSHIP-05"],
                "transitive_device_blockers": ["LBPORT-02", "LBSHIP-05"],
                "review_verdict": "待复核",
            },
            {
                "id": "TASK-010-14",
                "parent": "TASK-010-14",
                "status": "Planned",
                "owner": "-",
                "environment": "-",
                "category": "downstream-gated",
                "open_prereqs": ["TASK-010-07", "TASK-010-13", "LBAUDIT-01"],
                "transitive_device_blockers": ["LBPORT-02", "LBSHIP-05"],
                "review_verdict": None,
            },
        ]
    if legacy_blockers is None:
        legacy_blockers = ["LBAUDIT-01:Planned", "LBPORT-02:Blocked", "LBSHIP-05:Planned"]

    return {
        "lib_stl": {
            "ok": True,
            "files_scanned": 250,
            "targets": ["engine/library", "shells/web/library"],
            "missing_targets": [],
            "violation_count": 0,
            "violations": [],
        },
        "lib_evidence": {
            "ok": True,
            "counts": {
                "packages_total": 14,
                "packages_done": 14 - len(open_packages),
                "packages_open": len(open_packages),
                "units_total": 39,
                "units_done": 39 - len(open_units),
                "units_open": len(open_units),
                "units_blocked": sum(1 for u in open_units if u["status"] == "Blocked"),
                "units_planned": sum(1 for u in open_units if u["status"] == "Planned"),
                "done_items_verified": 42,
                "evidence_files_parsed": 13,
                "findings": 0,
            },
            "open_packages": open_packages,
            "open_units": open_units,
            "findings": [],
        },
        "public_surface": {
            "passed": True,
            "roots_scanned": ["engine/library/public"],
            "summary": {
                "total_headers": 21,
                "shipping_headers": 15,
                "dev_only_headers": 6,
                "total_findings": 0,
            },
            "findings": [],
        },
        "abi_parity": {
            "ok": True,
            "checked_files": ["sdk/csharp/abi.json"],
            "checks_passed": 10,
            "checks_total": 10,
            "findings": [],
        },
        "legacy_callers": {
            "checklist_sha256": "deadbeef" * 8,
            "summary": {
                "scanned_text_files": 2346,
                "total_matched_files": 241,
                "lib_leak_count": 0,
                "missing_scan_roots": [],
                "all_legacy_entries_ready_to_retire": all_legacy_ready,
                "external_status_counts": {
                    "historical_baseline_retain": 18,
                    "replaced_ready_to_retire": 89,
                    "replacement_in_progress": 67,
                },
                "global_lbaudit_gate_blockers": legacy_blockers,
            },
        },
        "cmake_exports": {
            "passed": True,
            "package_count": 9,
            "target_count": 11,
            "finding_count": 0,
            "findings": [],
        },
        "symbol_visibility": {
            "passed": True,
            "summary": {
                "total_files": 29,
                "public_headers": 21,
                "shell_files": 8,
                "extern_c_records": 33,
                "total_findings": 0,
            },
            "findings": [],
        },
        "fault_coverage": {
            "ok": True,
            "checked_files": ["a", "b"],
            "checks_passed": 8,
            "checks_total": 8,
            "summary": {
                "faultCoveredCount": 28,
                "faultDeclaredCount": 28,
                "failurePointCoveredCount": 9,
                "failurePointDeclaredCount": 9,
            },
            "findings": [],
        },
        "deterministic_builds": {
            "status": "PASSED",
            "checkedFileCount": 26,
            "platforms": ["windows", "web", "android", "ios"],
            "findingCount": 0,
            "findings": [],
        },
        "doc_code_sync": {
            "report_sha256": "cafebabe" * 8,
            "summary": {
                "ok": True,
                "docs_scanned": 16,
                "relative_links_checked": 93,
                "repo_paths_checked": 44,
                "cli_flags_checked": 94,
                "finding_count": 0,
            },
            "findings": [],
        },
    }


def _dict_runner(
    payloads: dict[str, dict[str, Any]],
    *,
    overrides: dict[str, readiness.SubprocessOutcome] | None = None,
) -> readiness.RunnerFn:
    override_map = overrides or {}

    def _run(
        spec: readiness.AuditorSpec,
        _root: Path,
        _args: Sequence[str],
        _timeout: int,
    ) -> readiness.SubprocessOutcome:
        if spec.id in override_map:
            return override_map[spec.id]
        return readiness.SubprocessOutcome(
            returncode=0,
            stdout=json.dumps(payloads[spec.id], ensure_ascii=False),
            stderr="",
        )

    return _run


class SyntheticReadinessTests(unittest.TestCase):
    def test_deterministic_json_and_text_across_repeated_runs(self) -> None:
        payloads = _make_clean_payloads()
        runner = _dict_runner(payloads)

        r1 = readiness.run_readiness_dashboard(REPO_ROOT, runner=runner)
        r2 = readiness.run_readiness_dashboard(REPO_ROOT, runner=runner)

        self.assertEqual(r1.engineering_gate, "PASS")
        self.assertEqual(r1.product_release_gate, "BLOCKED")
        self.assertEqual(
            json.dumps(r1.to_dict(), sort_keys=True, ensure_ascii=False),
            json.dumps(r2.to_dict(), sort_keys=True, ensure_ascii=False),
        )
        self.assertEqual(r1.format_text(), r2.format_text())
        self.assertIn("Product Release Gate: BLOCKED", r1.format_text())
        self.assertIn("TASK-010-14", r1.open_package_ids)

    def test_each_auditor_failure_fails_engineering_and_blocks_release(self) -> None:
        failure_cases: list[tuple[str, dict[str, Any], int]] = [
            ("lib_stl", {"ok": False, "violation_count": 2, "missing_targets": [], "files_scanned": 10, "targets": []}, 1),
            ("lib_evidence", {"ok": False, "counts": {"findings": 1}, "open_packages": [], "open_units": []}, 1),
            ("public_surface", {"passed": False, "roots_scanned": [], "summary": {"total_findings": 3}}, 1),
            ("abi_parity", {"ok": False, "checked_files": [], "checks_passed": 9, "checks_total": 10, "findings": [{"code": "drift"}]}, 1),
            ("legacy_callers", {"summary": {"lib_leak_count": 1, "missing_scan_roots": [], "global_lbaudit_gate_blockers": []}}, 2),
            ("cmake_exports", {"passed": False, "package_count": 9, "target_count": 11, "finding_count": 1, "findings": [{"code": "cycle"}]}, 1),
            ("symbol_visibility", {"passed": False, "summary": {"total_findings": 2}, "findings": [{"code": "leak"}]}, 1),
            ("fault_coverage", {"ok": False, "checked_files": [], "checks_passed": 7, "checks_total": 8, "summary": {}, "findings": [{"code": "gap"}]}, 1),
            ("deterministic_builds", {"status": "FAILED", "checkedFileCount": 26, "platforms": [], "findingCount": 1, "findings": [{"code": "path"}]}, 1),
            ("doc_code_sync", {"summary": {"ok": False, "finding_count": 2}, "findings": [{"code": "broken_link"}]}, 1),
        ]
        self.assertEqual(len(failure_cases), len(readiness.AUDITOR_SPECS))
        for check_id, bad_payload, rc in failure_cases:
            with self.subTest(check_id=check_id):
                payloads = _make_clean_payloads()
                runner = _dict_runner(
                    payloads,
                    overrides={
                        check_id: readiness.SubprocessOutcome(
                            returncode=rc,
                            stdout=json.dumps(bad_payload),
                            stderr="",
                        )
                    },
                )
                report = readiness.run_readiness_dashboard(REPO_ROOT, runner=runner)
                self.assertEqual(report.engineering_gate, "FAIL")
                self.assertEqual(report.product_release_gate, "BLOCKED")
                by_id = {c.id: c for c in report.checks}
                self.assertFalse(by_id[check_id].ok)
                self.assertEqual(by_id[check_id].returncode, rc)

    def test_nonzero_returncode_with_ok_true_payload_still_fails_closed(self) -> None:
        payloads = _make_clean_payloads()
        runner = _dict_runner(
            payloads,
            overrides={
                "abi_parity": readiness.SubprocessOutcome(
                    returncode=1,
                    stdout=json.dumps(payloads["abi_parity"]),
                    stderr="",
                )
            },
        )
        report = readiness.run_readiness_dashboard(REPO_ROOT, runner=runner)
        self.assertEqual(report.engineering_gate, "FAIL")
        self.assertEqual(report.product_release_gate, "BLOCKED")
        by_id = {c.id: c for c in report.checks}
        self.assertFalse(by_id["abi_parity"].ok)

    def test_corrupt_empty_nonfinite_and_timeout_outputs_fail_closed(self) -> None:
        bad_outcomes = [
            ("empty", readiness.SubprocessOutcome(returncode=0, stdout="", stderr="")),
            ("malformed_json", readiness.SubprocessOutcome(returncode=0, stdout="{bad", stderr="traceback")),
            ("non_finite_nan", readiness.SubprocessOutcome(returncode=0, stdout='{"ok": true, "violation_count": NaN}', stderr="")),
            ("json_list", readiness.SubprocessOutcome(returncode=0, stdout="[]", stderr="")),
            ("timeout", readiness.SubprocessOutcome(returncode=124, stdout="", stderr="", error="auditor timed out after 1s")),
        ]
        for label, bad_outcome in bad_outcomes:
            with self.subTest(label=label):
                payloads = _make_clean_payloads()
                runner = _dict_runner(payloads, overrides={"lib_stl": bad_outcome})
                report = readiness.run_readiness_dashboard(REPO_ROOT, runner=runner)
                self.assertEqual(report.engineering_gate, "FAIL")
                self.assertEqual(report.product_release_gate, "BLOCKED")
                stl = next(c for c in report.checks if c.id == "lib_stl")
                self.assertFalse(stl.ok)
                self.assertIsNotNone(stl.error)

    def test_missing_auditor_scripts_fail_closed_without_writing(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            empty_root = Path(tmp)
            report = readiness.run_readiness_dashboard(empty_root)
            self.assertEqual(report.engineering_gate, "FAIL")
            self.assertEqual(report.product_release_gate, "BLOCKED")
            self.assertEqual(len(report.checks), 10)
            for check in report.checks:
                self.assertFalse(check.ok)
                self.assertEqual(check.returncode, 127)
                self.assertIn("missing auditor script", check.error or "")

            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = readiness.main(["--root", str(empty_root), "--json"])
            self.assertEqual(rc, 1)
            parsed = json.loads(buf.getvalue())
            self.assertEqual(parsed["engineering_gate"], "FAIL")
            self.assertEqual(parsed["product_release_gate"], "BLOCKED")

    def test_single_outstanding_delivery_still_blocks_after_probe_signoff(self) -> None:
        for item, environment in (("LBSHIP-04", "Android-devices"), ("LBSHIP-05", "Web-devices")):
            with self.subTest(item=item):
                payloads = _make_clean_payloads(
                    open_units=[{
                        "id": item,
                        "parent": "TASK-010-13",
                        "status": "Blocked",
                        "owner": "fixture",
                        "environment": environment,
                        "category": "physical-device",
                        "open_prereqs": [],
                        "transitive_device_blockers": [],
                        "review_verdict": "待实机",
                    }],
                    open_packages=[],
                    all_legacy_ready=True,
                    legacy_blockers=[],
                )
                result = readiness.run_readiness_dashboard(REPO_ROOT, runner=_dict_runner(payloads))
                self.assertEqual(result.engineering_gate, "PASS")
                self.assertEqual(result.product_release_gate, "BLOCKED")
                self.assertEqual(result.physical_device_blocker_ids, (item,))
                self.assertEqual(len(result.release_blocker_reasons), 1)
                self.assertIn(item, result.release_blocker_reasons[0])

    def test_release_gate_honesty_conditions(self) -> None:
        # 1. Open TASK-010-14 alone keeps product_release_gate BLOCKED.
        p1 = _make_clean_payloads(
            open_units=[],
            open_packages=[
                {
                    "id": "TASK-010-14",
                    "parent": "TASK-010-14",
                    "status": "Planned",
                    "owner": "-",
                    "environment": "-",
                    "category": "open",
                    "open_prereqs": [],
                    "transitive_device_blockers": [],
                    "review_verdict": None,
                }
            ],
            all_legacy_ready=True,
            legacy_blockers=[],
        )
        r1 = readiness.run_readiness_dashboard(REPO_ROOT, runner=_dict_runner(p1))
        self.assertEqual(r1.engineering_gate, "PASS")
        self.assertEqual(r1.product_release_gate, "BLOCKED")

        # 2. Legacy retirement incomplete alone keeps product_release_gate BLOCKED.
        p2 = _make_clean_payloads(
            open_units=[],
            open_packages=[],
            all_legacy_ready=False,
            legacy_blockers=[],
        )
        r2 = readiness.run_readiness_dashboard(REPO_ROOT, runner=_dict_runner(p2))
        self.assertEqual(r2.engineering_gate, "PASS")
        self.assertEqual(r2.product_release_gate, "BLOCKED")

        # 3. Only when every single gate & blocker clears does it advance.
        p3 = _make_clean_payloads(
            open_units=[],
            open_packages=[],
            all_legacy_ready=True,
            legacy_blockers=[],
        )
        r3 = readiness.run_readiness_dashboard(REPO_ROOT, runner=_dict_runner(p3))
        self.assertEqual(r3.engineering_gate, "PASS")
        self.assertEqual(r3.product_release_gate, "READY_FOR_FINAL_REVIEW")
        self.assertEqual(r3.release_blocker_reasons, ())


class LiveRepoReadinessTests(unittest.TestCase):
    def test_scripts_top_level_unittest_discovery_includes_library_package(self) -> None:
        self.assertTrue((SCRIPT_DIR / "__init__.py").is_file())
        suite = unittest.TestLoader().discover(str(REPO_ROOT / "scripts"), pattern="test_*.py")
        discovered_modules: set[str] = set()

        def _collect(node: unittest.TestSuite | unittest.TestCase) -> None:
            if isinstance(node, unittest.TestSuite):
                for child in node:
                    _collect(child)
            else:
                discovered_modules.add(type(node).__module__)

        _collect(suite)
        self.assertIn("library.test_lib_evidence", discovered_modules)
        self.assertIn("library.test_lib_stl", discovered_modules)
        self.assertIn("library.test_lib_readiness", discovered_modules)

    def test_live_repo_cli_engineering_and_release_modes_are_deterministic_and_honest(self) -> None:
        script = str(SCRIPT_DIR / "check_lib_readiness.py")

        proc_eng = subprocess.run(
            [sys.executable, "-B", script, "--json", "--gate-mode", "engineering"],
            cwd=str(REPO_ROOT),
            capture_output=True,
            text=True,
            encoding="utf-8",
            check=False,
        )
        self.assertEqual(proc_eng.returncode, 0, proc_eng.stderr)

        proc_rel = subprocess.run(
            [sys.executable, "-B", script, "--json", "--gate-mode", "release"],
            cwd=str(REPO_ROOT),
            capture_output=True,
            text=True,
            encoding="utf-8",
            check=False,
        )
        self.assertEqual(proc_rel.returncode, 2, proc_rel.stderr)

        # Determinism: engineering and release runs produce identical JSON payload.
        self.assertEqual(proc_eng.stdout, proc_rel.stdout)

        payload = json.loads(proc_eng.stdout)
        self.assertEqual(payload["schema"], readiness.SCHEMA_VERSION)
        self.assertEqual(payload["engineering_gate"], "PASS")
        self.assertEqual(payload["product_release_gate"], "BLOCKED")
        self.assertEqual(payload["checks_passed"], 10)
        self.assertEqual(payload["checks_total"], 10)
        self.assertEqual(
            [c["id"] for c in payload["checks"]],
            [
                "lib_stl",
                "lib_evidence",
                "public_surface",
                "abi_parity",
                "legacy_callers",
                "cmake_exports",
                "symbol_visibility",
                "fault_coverage",
                "deterministic_builds",
                "doc_code_sync",
            ],
        )
        self.assertTrue(all(c["ok"] for c in payload["checks"]))
        # Derive pending hardware rows independently from the two sign-off tables.
        # The aggregator reads work.md through the evidence checker.
        reviews = {}
        for number in ("07", "13"):
            md = REPO_ROOT / f"specs/010-library/evidence/TASK-010-{number}.md"
            for line in md.read_text(encoding="utf-8").splitlines():
                cells = [cell.strip() for cell in line.strip().strip("|").split("|")]
                if len(cells) == 7 and cells[1] == f"TEST-010-{number}":
                    reviews[cells[0]] = cells[-1]
        devices = ("LBPORT-02", "LBPORT-03", "LBPORT-04", "LBSHIP-02", "LBSHIP-04", "LBSHIP-05")
        pending = [item for item in devices if reviews[item] != "通过"]
        self.assertTrue({"LBPORT-03", "LBSHIP-02", "LBSHIP-05"} <= set(pending))
        self.assertEqual(payload["physical_device_blocker_ids"], pending)
        self.assertEqual(
            [(u["id"], u["review_verdict"]) for u in payload["physical_device_blockers"]],
            [(item, reviews[item]) for item in pending],
        )
        self.assertEqual(payload["downstream_audit_blocker_ids"], ["LBAUDIT-01", "LBAUDIT-02"])
        self.assertEqual(
            payload["open_package_ids"],
            ["TASK-010-07", "TASK-010-13", "TASK-010-14"],
        )

        # Also verify human-readable text output explicitly surfaces key blockers.
        proc_txt = subprocess.run(
            [sys.executable, "-B", script],
            cwd=str(REPO_ROOT),
            capture_output=True,
            text=True,
            encoding="utf-8",
            check=False,
        )
        self.assertEqual(proc_txt.returncode, 0, proc_txt.stderr)
        for token in (
            "Engineering Gate: PASS (10/10 checks passed)",
            "Product Release Gate: BLOCKED",
            "cmake_exports",
            "symbol_visibility",
            "fault_coverage",
            "deterministic_builds",
            "doc_code_sync",
            "TASK-010-14",
            "LBAUDIT-01",
            "LBAUDIT-02",
        ):
            self.assertIn(token, proc_txt.stdout)
        section = proc_txt.stdout.split("Physical-Device Blockers:", 1)[1].split("\n\n", 1)[0]
        self.assertEqual([line.split()[1] for line in section.splitlines() if line.strip()], pending)


if __name__ == "__main__":
    unittest.main()
