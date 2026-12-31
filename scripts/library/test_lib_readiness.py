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
    retirement_ready: bool | None = None,
    bundle_ready: bool | None = None,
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
    if retirement_ready is None:
        retirement_ready = all_legacy_ready and not legacy_blockers
    if bundle_ready is None:
        bundle_ready = all_legacy_ready and not legacy_blockers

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
        "third_party_boundaries": {
            "report_sha256": "01234567" * 8,
            "summary": {
                "ok": True,
                "lib_cmake_files_scanned": 24,
                "cmake_scope_directives_checked": 68,
                "public_headers_scanned": 23,
                "bridge_files_scanned": 17,
                "third_party_packages_scanned": 0,
                "notices_links_checked": 42,
                "license_digests_checked": 6,
                "finding_count": 0,
            },
            "findings": [],
        },
        "include_hygiene": {
            "passed": True,
            "msvc_check": {
                "mode": "msvc",
                "total_units": 23,
                "passed_units": 23,
            },
            "summary": {
                "total_headers": 22,
                "compiled_units": 23,
                "compiled_passed": 23,
                "total_findings": 0,
            },
            "findings": [],
        },
        "legacy_retirement_plan": {
            "auditPassed": True,
            "retirementReady": retirement_ready,
            "verdict": "READY_FOR_RETIREMENT" if retirement_ready else "BLOCKED_PRE_RETIREMENT",
            "planSha256": "89abcdef" * 8,
            "summary": {
                "externalCallerCount": 160,
                "consumerMigrationCallerCount": 0 if retirement_ready else 60,
                "subpathRelocationCallerCount": 0 if retirement_ready else 8,
                "affectedAcceptanceBaselineDone": 13 if retirement_ready else 11,
                "affectedAcceptanceCaseTotal": 13,
                "hardwareBlockerCount": 0 if retirement_ready else 4,
                "libLeakCount": 0,
                "integrityFindingCount": 0,
            },
            "integrityFindings": [],
        },
        "release_bundle_manifest": {
            "mode": "repo_readiness",
            "verdict": "PASSED" if bundle_ready else "BLOCKED",
            "lbaudit01Ready": bundle_ready,
            "preAuditScriptsPresent": 4,
            "preAuditScriptsTotal": 4,
            "requiredPlatforms": ["windows", "web", "android", "ios"],
            "passedPlatforms": ["windows", "web", "android", "ios"] if bundle_ready else [],
            "blockedPlatforms": [] if bundle_ready else ["windows", "web", "android", "ios"],
            "failedPlatforms": [],
            "findingCount": 0,
            "blockerCount": 0 if bundle_ready else 8,
            "findings": [],
            "blockers": [] if bundle_ready else [{"code": "RELEASE_BUNDLE_NOT_PINNED", "platform": "windows", "reason": "pending"}],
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
            ("third_party_boundaries", {"summary": {"ok": False, "finding_count": 1}, "findings": [{"code": "forbidden_fetch_content"}]}, 2),
            ("include_hygiene", {"passed": False, "msvc_check": {"mode": "msvc", "total_units": 23, "passed_units": 22}, "summary": {"total_headers": 22, "compiled_units": 23, "compiled_passed": 22, "total_findings": 1}, "findings": [{"rule": "msvc_standalone_compile_failed"}]}, 1),
            ("legacy_retirement_plan", {"auditPassed": False, "retirementReady": False, "verdict": "AUDIT_FAILED", "summary": {"libLeakCount": 1, "integrityFindingCount": 1}, "integrityFindings": [{"rule": "lib_surface_legacy_leak"}]}, 1),
            ("release_bundle_manifest", {"mode": "repo_readiness", "verdict": "FAILED", "lbaudit01Ready": False, "preAuditScriptsPresent": 3, "preAuditScriptsTotal": 4, "requiredPlatforms": ["windows", "web", "android", "ios"], "passedPlatforms": [], "blockedPlatforms": [], "failedPlatforms": ["ios"], "findingCount": 1, "blockerCount": 0, "findings": [{"ruleId": "MISSING_PREAUDIT_SCRIPT"}]}, 1),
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
            ("duplicate_key", readiness.SubprocessOutcome(0, '{"ok":false,"ok":true,"violation_count":0}', "")),
            ("non_finite_nan", readiness.SubprocessOutcome(returncode=0, stdout='{"ok": true, "violation_count": NaN}', stderr="")),
            ("json_list", readiness.SubprocessOutcome(returncode=0, stdout="[]", stderr="")),
            ("timeout", readiness.SubprocessOutcome(returncode=124, stdout="", stderr="", error="auditor timed out after 1s")),
        ]
        for target_id in (
            "lib_stl",
            "third_party_boundaries",
            "include_hygiene",
            "legacy_retirement_plan",
            "release_bundle_manifest",
        ):
            for label, bad_outcome in bad_outcomes:
                with self.subTest(target_id=target_id, label=label):
                    payloads = _make_clean_payloads()
                    runner = _dict_runner(payloads, overrides={target_id: bad_outcome})
                    report = readiness.run_readiness_dashboard(REPO_ROOT, runner=runner)
                    self.assertEqual(report.engineering_gate, "FAIL")
                    self.assertEqual(report.product_release_gate, "BLOCKED")
                    chk = next(c for c in report.checks if c.id == target_id)
                    self.assertFalse(chk.ok)
                    self.assertIsNotNone(chk.error)

    def test_new_auditors_fail_closed_on_missing_or_inconsistent_keys(self) -> None:
        inconsistent_cases: list[tuple[str, dict[str, Any]]] = [
            # third_party_boundaries missing summary.ok / findings mismatch
            ("third_party_boundaries", {"summary": {"finding_count": 0}, "findings": []}),
            # include_hygiene skipped MSVC or missing compiled units
            ("include_hygiene", {"passed": True, "msvc_check": {"mode": "skipped"}, "summary": {"total_headers": 22, "compiled_units": 0, "compiled_passed": 0, "total_findings": 0}, "findings": []}),
            # legacy_retirement_plan verdict contradicts retirementReady
            ("legacy_retirement_plan", {"auditPassed": True, "retirementReady": True, "verdict": "BLOCKED_PRE_RETIREMENT", "summary": {"libLeakCount": 0, "integrityFindingCount": 0}, "integrityFindings": []}),
            # release_bundle_manifest verdict contradicts lbaudit01Ready
            ("release_bundle_manifest", {"mode": "repo_readiness", "verdict": "BLOCKED", "lbaudit01Ready": True, "preAuditScriptsPresent": 4, "preAuditScriptsTotal": 4, "requiredPlatforms": ["windows"], "failedPlatforms": [], "findingCount": 0, "blockerCount": 1, "findings": []}),
        ]
        for check_id, bad_payload in inconsistent_cases:
            with self.subTest(check_id=check_id):
                payloads = _make_clean_payloads()
                runner = _dict_runner(
                    payloads,
                    overrides={
                        check_id: readiness.SubprocessOutcome(
                            returncode=0,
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

    def test_missing_auditor_scripts_fail_closed_without_writing(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            empty_root = Path(tmp)
            report = readiness.run_readiness_dashboard(empty_root)
            self.assertEqual(report.engineering_gate, "FAIL")
            self.assertEqual(report.product_release_gate, "BLOCKED")
            self.assertEqual(len(report.checks), 14)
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
                self.assertEqual(len(result.release_blocker_reasons), 3)
                self.assertIn(item, result.release_blocker_reasons[0])
                self.assertIn("--reruns-pin", result.release_blocker_reasons[1])
                self.assertIn("--manifest-pin", result.release_blocker_reasons[2])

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

        # 3. Legacy retirement plan not ready alone keeps product_release_gate BLOCKED.
        p_ret = _make_clean_payloads(
            open_units=[],
            open_packages=[],
            all_legacy_ready=True,
            legacy_blockers=[],
            retirement_ready=False,
            bundle_ready=True,
        )
        r_ret = readiness.run_readiness_dashboard(REPO_ROOT, runner=_dict_runner(p_ret))
        self.assertEqual(r_ret.engineering_gate, "PASS")
        self.assertEqual(r_ret.product_release_gate, "BLOCKED")
        self.assertTrue(any("Legacy retirement plan not ready" in s for s in r_ret.release_blocker_reasons))

        # 4. Multi-platform release bundle gate BLOCKED alone keeps product_release_gate BLOCKED.
        p_bun = _make_clean_payloads(
            open_units=[],
            open_packages=[],
            all_legacy_ready=True,
            legacy_blockers=[],
            retirement_ready=True,
            bundle_ready=False,
        )
        r_bun = readiness.run_readiness_dashboard(REPO_ROOT, runner=_dict_runner(p_bun))
        self.assertEqual(r_bun.engineering_gate, "PASS")
        self.assertEqual(r_bun.product_release_gate, "BLOCKED")
        self.assertTrue(any("Multi-platform release bundle gate not ready" in s for s in r_bun.release_blocker_reasons))

        # 5. Even unanimous repository readiness cannot prove a release.
        p3 = _make_clean_payloads(
            open_units=[],
            open_packages=[],
            all_legacy_ready=True,
            legacy_blockers=[],
            retirement_ready=True,
            bundle_ready=True,
        )
        r3 = readiness.run_readiness_dashboard(REPO_ROOT, runner=_dict_runner(p3))
        self.assertEqual(r3.engineering_gate, "PASS")
        self.assertEqual(r3.product_release_gate, "BLOCKED")
        self.assertFalse(r3.release_evidence["bundle_verified"])

    def test_release_requires_both_independent_auditors_and_matching_pins(self):
        payloads = _make_clean_payloads(
            open_units=[], open_packages=[], all_legacy_ready=True, legacy_blockers=[],
            retirement_ready=True, bundle_ready=False,
        )
        manifest = Path("release.json").absolute()
        payloads["release_bundle_manifest"]["blockerCount"] = 1
        reruns = Path("reruns.json").absolute()
        inputs = dict(manifest=manifest, manifest_pin="a" * 64, reruns=reruns, reruns_pin="b" * 64)
        preflight = payloads["legacy_retirement_plan"]
        preflight["inventoryChecklistSha256"] = "c" * 64
        verified = dict(preflight, postRetirementVerified=True, manifestSha256=inputs["manifest_pin"],
                        rerunsSha256=inputs["reruns_pin"],
                        summary=dict(preflight["summary"], affectedAcceptancePostRetirementVerified=13),
                        affectedAcceptanceCases=[
                            dict(testId=f"TEST-010-{i:02d}", postRetirementRerunStatus="verified_post_retirement")
                            for i in range(1, 14)])
        targets = ["windows", "web", "android", "ios"]
        mobile = dict(verdict="PASSED", physicalExecution="complete", passedCells=8, totalCells=8,
                      requiredTargets=["android-chrome", "ios-safari"], missing={})
        bundle = dict(mode="bundle", manifestSha256=inputs["manifest_pin"], lbaudit01Ready=True,
                      platforms={"web": {"mobileWeb": mobile}},
                      verdict="PASSED", requiredPlatforms=targets, passedPlatforms=targets,
                      failedPlatforms=[], blockedPlatforms=[], missingVariants=[], findings=[],
                      blockers=[], findingCount=0, blockerCount=0)

        def run(bundle_report=bundle, plan=verified, rc=0, params=inputs):
            def runner(spec, root, args, timeout):
                if "--manifest" in args:
                    self.assertEqual(spec.id, "release_bundle_manifest")
                    self.assertEqual(args, ("--manifest", str(manifest), "--manifest-pin", "a"*64, "--json"))
                    return readiness.SubprocessOutcome(rc, json.dumps(bundle_report), "")
                if "--reruns" in args:
                    self.assertEqual(spec.id, "legacy_retirement_plan")
                    self.assertEqual(args[-6:], ("--reruns", str(reruns), "--reruns-pin", "b"*64,
                                                "--manifest-pin", "a"*64))
                    return readiness.SubprocessOutcome(0, json.dumps(plan), "")
                return _dict_runner(payloads)(spec, root, args, timeout)
            return readiness.run_readiness_dashboard(REPO_ROOT, runner=runner, **params)

        ready = run()
        self.assertEqual(ready.product_release_gate, "READY_FOR_FINAL_REVIEW")
        self.assertEqual(ready.release_blocker_reasons, ())
        for report in (run(rc=2), run(bundle_report=dict(bundle, mode="repo_readiness")),
                       run(bundle_report=dict(bundle, platforms={})),
                       run(bundle_report=dict(bundle, platforms={"web": {"mobileWeb": dict(mobile, passedCells=7)}})),
                       run(bundle_report=dict(bundle, passedPlatforms=targets[:-1])),
                       run(bundle_report=dict(bundle, manifestSha256="d"*64)),
                       run(plan=preflight), run(plan=dict(verified, inventoryChecklistSha256="d"*64)),
                       run(plan=dict(verified, rerunsSha256="d"*64)),
                       run(plan=dict(verified, manifestSha256="d"*64)),
                       run(plan=dict(verified, affectedAcceptanceCases=verified["affectedAcceptanceCases"][:-1])),
                       run(params=dict(inputs, manifest_pin=None)), run(params=dict(inputs, reruns=None))):
            self.assertEqual(report.engineering_gate, "PASS")
            self.assertEqual(report.product_release_gate, "BLOCKED")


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
        self.assertEqual(payload["checks_passed"], 14)
        self.assertEqual(payload["checks_total"], 14)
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
                "third_party_boundaries",
                "include_hygiene",
                "legacy_retirement_plan",
                "release_bundle_manifest",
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
            "Engineering Gate: PASS (14/14 checks passed)",
            "Product Release Gate: BLOCKED",
            "cmake_exports",
            "symbol_visibility",
            "fault_coverage",
            "deterministic_builds",
            "doc_code_sync",
            "third_party_boundaries",
            "include_hygiene",
            "legacy_retirement_plan",
            "release_bundle_manifest",
            "TASK-010-14",
            "LBAUDIT-01",
            "LBAUDIT-02",
        ):
            self.assertIn(token, proc_txt.stdout)
        section = proc_txt.stdout.split("Physical-Device Blockers:", 1)[1].split("\n\n", 1)[0]
        self.assertEqual([line.split()[1] for line in section.splitlines() if line.strip()], pending)


if __name__ == "__main__":
    unittest.main()
