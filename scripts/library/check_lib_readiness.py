"""Single-command SPEC-010 LIB readiness dashboard runner.

Invokes all fourteen read-only SPEC-010 LIB auditors:
  1. scripts/library/check_lib_stl.py                      (ADR-0012 zero-STL scan)
  2. scripts/library/check_lib_evidence.py                 (SPEC-010 independent-review audit)
  3. tests/library/audit/check_public_surface.py           (LBAUDIT-01 public header surface)
  4. tests/library/audit/check_abi_parity.py               (LBAUDIT-01 C++/C#/Python ABI parity)
  5. tests/library/audit/inventory_legacy_callers.py       (LBAUDIT-02 legacy caller inventory)
  6. tests/library/audit/check_cmake_exports.py            (LBAUDIT-01 CMake export & DAG audit)
  7. tests/library/audit/check_symbol_visibility.py        (LBAUDIT-01 C ABI symbol visibility)
  8. tests/library/audit/check_fault_coverage.py           (LBAUDIT-01 fault/status enum coverage)
  9. tests/library/audit/check_deterministic_builds.py     (LBAUDIT-01 deterministic & shipping hygiene)
 10. tests/library/audit/check_doc_code_sync.py            (SPEC-010 doc-to-code sync audit)
 11. tests/library/audit/check_third_party_boundaries.py   (LBAUDIT-01 third-party boundary & license hygiene)
 12. tests/library/audit/check_include_hygiene.py          (LBAUDIT-01 include hygiene & MSVC /Zs self-containment)
 13. tests/library/audit/check_legacy_retirement_plan.py   (LBAUDIT-02 legacy retirement readiness & 13-case cross-check)
 14. tests/library/audit/check_release_bundle_manifest.py  (LBAUDIT-01 multi-platform release isolation gate)

Emits deterministic text or --json output and honestly separates the automated
engineering_gate from product_release_gate ("BLOCKED" whenever physical-device
items such as LBPORT-02/03/04, LBSHIP-02/04/05, or TASK-010-14 / LBAUDIT-01/02
remain open or legacy retirement is incomplete). Strictly read-only.
The product gate also requires a pinned four-platform manifest and 13 pinned
post-retirement receipts, checked independently of the engineering results.
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
from pathlib import Path
import re
import subprocess
import sys
from typing import Any, Callable, Iterable, Sequence

sys.dont_write_bytecode = True

SCHEMA_VERSION = "nova.library.readiness.dashboard.v1"
REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_TIMEOUT_SECONDS = 120


@dataclass(frozen=True)
class AuditorSpec:
    id: str
    title: str
    script_relpath: str
    args_factory: Callable[[Path], tuple[str, ...]]


@dataclass(frozen=True)
class SubprocessOutcome:
    returncode: int
    stdout: str
    stderr: str
    error: str | None = None


@dataclass(frozen=True)
class CheckResult:
    id: str
    title: str
    script: str
    ok: bool
    returncode: int
    summary: dict[str, Any]
    error: str | None = None

    def to_dict(self) -> dict[str, Any]:
        return {
            "id": self.id,
            "title": self.title,
            "script": self.script,
            "status": "PASS" if self.ok else "FAIL",
            "ok": self.ok,
            "returncode": self.returncode,
            "summary": self.summary,
            "error": self.error,
        }


@dataclass(frozen=True)
class ReadinessReport:
    schema: str
    engineering_gate: str  # "PASS" | "FAIL"
    product_release_gate: str  # "BLOCKED" | "READY_FOR_FINAL_REVIEW"
    checks: tuple[CheckResult, ...]
    physical_device_blockers: tuple[dict[str, Any], ...]
    downstream_audit_blockers: tuple[dict[str, Any], ...]
    open_packages: tuple[dict[str, Any], ...]
    legacy_gate_blockers: tuple[str, ...]
    release_blocker_reasons: tuple[str, ...]
    release_evidence: dict[str, Any]

    @property
    def engineering_ok(self) -> bool:
        return self.engineering_gate == "PASS"

    @property
    def physical_device_blocker_ids(self) -> tuple[str, ...]:
        return tuple(str(item["id"]) for item in self.physical_device_blockers)

    @property
    def downstream_audit_blocker_ids(self) -> tuple[str, ...]:
        return tuple(str(item["id"]) for item in self.downstream_audit_blockers)

    @property
    def open_package_ids(self) -> tuple[str, ...]:
        return tuple(str(item["id"]) for item in self.open_packages)

    @property
    def release_blocker_ids(self) -> tuple[str, ...]:
        return tuple(
            dict.fromkeys(
                (
                    *self.physical_device_blocker_ids,
                    *self.downstream_audit_blocker_ids,
                    *self.open_package_ids,
                )
            )
        )

    def to_dict(self) -> dict[str, Any]:
        checks_passed = sum(1 for c in self.checks if c.ok)
        return {
            "schema": self.schema,
            "engineering_gate": self.engineering_gate,
            "product_release_gate": self.product_release_gate,
            "checks_passed": checks_passed,
            "checks_total": len(self.checks),
            "checks": [c.to_dict() for c in self.checks],
            "physical_device_blocker_ids": list(self.physical_device_blocker_ids),
            "physical_device_blockers": list(self.physical_device_blockers),
            "downstream_audit_blocker_ids": list(self.downstream_audit_blocker_ids),
            "downstream_audit_blockers": list(self.downstream_audit_blockers),
            "open_package_ids": list(self.open_package_ids),
            "open_packages": list(self.open_packages),
            "legacy_gate_blockers": list(self.legacy_gate_blockers),
            "release_blocker_ids": list(self.release_blocker_ids),
            "release_blocker_reasons": list(self.release_blocker_reasons),
            "release_evidence": self.release_evidence,
        }

    def format_text(self) -> str:
        checks_passed = sum(1 for c in self.checks if c.ok)
        lines = [
            f"SPEC-010 LIB Readiness Dashboard ({self.schema})",
            (
                f"Engineering Gate: {self.engineering_gate} ({checks_passed}/{len(self.checks)} checks passed) | "
                f"Product Release Gate: {self.product_release_gate}"
            ),
            "",
            "Automated Checks:",
        ]

        for check in self.checks:
            tag = "PASS" if check.ok else "FAIL"
            detail = _format_check_detail(check)
            lines.append(f"  - [{tag}] {check.id} ({check.script}): {detail}")

        lines.append("")
        lines.append("Physical-Device Blockers:")
        if self.physical_device_blockers:
            for item in self.physical_device_blockers:
                prereqs = ", ".join(item.get("open_prereqs") or ()) or "-"
                verdict = item.get("review_verdict") or "-"
                lines.append(
                    f"  - {item['id']} ({item['parent']}) [{item['status']}] "
                    f"env={item['environment']} owner={item['owner']} "
                    f"verdict={verdict} open_prereqs={prereqs}"
                )
        else:
            lines.append("  - none")

        lines.append("")
        lines.append("Open Packages & Downstream Audit Blockers:")
        if self.open_packages:
            for pkg in self.open_packages:
                prereqs = ", ".join(pkg.get("open_prereqs") or ()) or "-"
                verdict = pkg.get("review_verdict") or "-"
                lines.append(
                    f"  - {pkg['id']} [{pkg['status']}] owner={pkg['owner']} "
                    f"verdict={verdict} open_prereqs={prereqs}"
                )
        if self.downstream_audit_blockers:
            for unit in self.downstream_audit_blockers:
                prereqs = ", ".join(unit.get("open_prereqs") or ()) or "-"
                lines.append(
                    f"  - {unit['id']} ({unit['parent']}) [{unit['status']}] "
                    f"open_prereqs={prereqs}"
                )
        if not self.open_packages and not self.downstream_audit_blockers:
            lines.append("  - none")

        lines.append("")
        lines.append(f"Release bundle verified: {self.release_evidence['bundle_verified']}")
        lines.append(f"Post-retirement reruns verified: {self.release_evidence['reruns_verified']}")
        if self.release_blocker_reasons:
            lines.append("")
            lines.append("Release Gate Blockers:")
            for reason in self.release_blocker_reasons:
                lines.append(f"  - {reason}")

        return "\n".join(lines)


AUDITOR_SPECS: tuple[AuditorSpec, ...] = (
    AuditorSpec(
        id="lib_stl",
        title="ADR-0012 Zero-STL LIB Scan",
        script_relpath="scripts/library/check_lib_stl.py",
        args_factory=lambda root: ("--root", str(root), "--json"),
    ),
    AuditorSpec(
        id="lib_evidence",
        title="SPEC-010 Evidence Consistency",
        script_relpath="scripts/library/check_lib_evidence.py",
        args_factory=lambda root: ("--root", str(root), "--json"),
    ),
    AuditorSpec(
        id="public_surface",
        title="LBAUDIT-01 Public Header Surface",
        script_relpath="tests/library/audit/check_public_surface.py",
        args_factory=lambda root: ("--repo-root", str(root), "--json"),
    ),
    AuditorSpec(
        id="abi_parity",
        title="LBAUDIT-01 ABI & Enum Parity",
        script_relpath="tests/library/audit/check_abi_parity.py",
        args_factory=lambda root: ("--repo-root", str(root), "--json"),
    ),
    AuditorSpec(
        id="legacy_callers",
        title="LBAUDIT-02 Legacy Caller Inventory",
        script_relpath="tests/library/audit/inventory_legacy_callers.py",
        args_factory=lambda root: ("--repo-root", str(root), "--format", "json"),
    ),
    AuditorSpec(
        id="cmake_exports",
        title="LBAUDIT-01 CMake Exports & DAG",
        script_relpath="tests/library/audit/check_cmake_exports.py",
        args_factory=lambda root: ("--repo-root", str(root), "--json"),
    ),
    AuditorSpec(
        id="symbol_visibility",
        title="LBAUDIT-01 C ABI Symbol Visibility",
        script_relpath="tests/library/audit/check_symbol_visibility.py",
        args_factory=lambda root: ("--repo-root", str(root), "--json"),
    ),
    AuditorSpec(
        id="fault_coverage",
        title="LBAUDIT-01 Fault & Status Coverage",
        script_relpath="tests/library/audit/check_fault_coverage.py",
        args_factory=lambda root: ("--repo-root", str(root), "--json"),
    ),
    AuditorSpec(
        id="deterministic_builds",
        title="LBAUDIT-01 Deterministic & Shipping Builds",
        script_relpath="tests/library/audit/check_deterministic_builds.py",
        args_factory=lambda root: ("--repo-root", str(root), "--json"),
    ),
    AuditorSpec(
        id="doc_code_sync",
        title="SPEC-010 Doc-to-Code Sync",
        script_relpath="tests/library/audit/check_doc_code_sync.py",
        args_factory=lambda root: ("--repo-root", str(root), "--json"),
    ),
    AuditorSpec(
        id="third_party_boundaries",
        title="LBAUDIT-01 Third-Party Boundaries & Licenses",
        script_relpath="tests/library/audit/check_third_party_boundaries.py",
        args_factory=lambda root: ("--repo-root", str(root), "--json"),
    ),
    AuditorSpec(
        id="include_hygiene",
        title="LBAUDIT-01 Include Hygiene & MSVC Self-Containment",
        script_relpath="tests/library/audit/check_include_hygiene.py",
        args_factory=lambda root: ("--repo-root", str(root), "--json"),
    ),
    AuditorSpec(
        id="legacy_retirement_plan",
        title="LBAUDIT-02 Legacy Retirement Plan Cross-Check",
        script_relpath="tests/library/audit/check_legacy_retirement_plan.py",
        args_factory=lambda root: ("--repo-root", str(root), "--json"),
    ),
    AuditorSpec(
        id="release_bundle_manifest",
        title="LBAUDIT-01 Release Bundle Manifest Gate",
        script_relpath="tests/library/audit/check_release_bundle_manifest.py",
        args_factory=lambda root: ("--repo-root", str(root), "--json"),
    ),
)

RunnerFn = Callable[[AuditorSpec, Path, Sequence[str], int], SubprocessOutcome]


def _format_check_detail(check: CheckResult) -> str:
    if check.error:
        return f"error={check.error} (rc={check.returncode})"
    s = check.summary
    if check.id == "lib_stl":
        return (
            f"files={s.get('files_scanned', 0)}, targets={s.get('targets_count', 0)}, "
            f"violations={s.get('violation_count', 0)}"
        )
    if check.id == "lib_evidence":
        return (
            f"packages_done={s.get('packages_done', 0)}/{s.get('packages_total', 0)}, "
            f"units_done={s.get('units_done', 0)}/{s.get('units_total', 0)}, "
            f"verified_done={s.get('done_items_verified', 0)}, "
            f"findings={s.get('findings', 0)}"
        )
    if check.id == "public_surface":
        return (
            f"headers={s.get('total_headers', 0)} "
            f"(shipping={s.get('shipping_headers', 0)}, dev={s.get('dev_only_headers', 0)}), "
            f"findings={s.get('total_findings', 0)}"
        )
    if check.id == "abi_parity":
        return (
            f"checks={s.get('checks_passed', 0)}/{s.get('checks_total', 0)}, "
            f"findings={s.get('findings_count', 0)}"
        )
    if check.id == "legacy_callers":
        return (
            f"scanned={s.get('scanned_text_files', 0)}, "
            f"matched={s.get('total_matched_files', 0)}, "
            f"lib_leaks={s.get('lib_leak_count', 0)}, "
            f"ready_to_retire={s.get('all_legacy_entries_ready_to_retire', False)}"
        )
    if check.id == "cmake_exports":
        return (
            f"packages={s.get('package_count', 0)}, "
            f"targets={s.get('target_count', 0)}, "
            f"findings={s.get('finding_count', 0)}"
        )
    if check.id == "symbol_visibility":
        return (
            f"files={s.get('total_files', 0)} "
            f"(public={s.get('public_headers', 0)}, shells={s.get('shell_files', 0)}), "
            f"extern_c={s.get('extern_c_records', 0)}, "
            f"findings={s.get('total_findings', 0)}"
        )
    if check.id == "fault_coverage":
        return (
            f"checks={s.get('checks_passed', 0)}/{s.get('checks_total', 0)}, "
            f"faults={s.get('fault_covered', 0)}/{s.get('fault_declared', 0)}, "
            f"findings={s.get('findings_count', 0)}"
        )
    if check.id == "deterministic_builds":
        platforms = ",".join(s.get("platforms", ())) or "-"
        return (
            f"files={s.get('checked_file_count', 0)}, "
            f"platforms={platforms}, "
            f"findings={s.get('finding_count', 0)}"
        )
    if check.id == "doc_code_sync":
        return (
            f"docs={s.get('docs_scanned', 0)}, "
            f"links={s.get('relative_links_checked', 0)}, "
            f"cli_flags={s.get('cli_flags_checked', 0)}, "
            f"findings={s.get('finding_count', 0)}"
        )
    if check.id == "third_party_boundaries":
        return (
            f"cmake={s.get('lib_cmake_files_scanned', 0)}, "
            f"pub_hdrs={s.get('public_headers_scanned', 0)}, "
            f"bridges={s.get('bridge_files_scanned', 0)}, "
            f"digests={s.get('license_digests_checked', 0)}, "
            f"findings={s.get('finding_count', 0)}"
        )
    if check.id == "include_hygiene":
        return (
            f"headers={s.get('total_headers', 0)}, "
            f"msvc={s.get('compiled_passed', 0)}/{s.get('compiled_units', 0)} ({s.get('compile_mode', '-')}), "
            f"findings={s.get('total_findings', 0)}"
        )
    if check.id == "legacy_retirement_plan":
        return (
            f"verdict={s.get('verdict', '-')}, "
            f"retirement_ready={s.get('retirement_ready', False)}, "
            f"baseline={s.get('acceptance_baseline_done', 0)}/{s.get('acceptance_total', 0)}, "
            f"hw_blockers={s.get('hardware_blockers', 0)}, "
            f"findings={s.get('integrity_findings', 0)}"
        )
    if check.id == "release_bundle_manifest":
        return (
            f"verdict={s.get('verdict', '-')}, "
            f"lbaudit01_ready={s.get('lbaudit01_ready', False)}, "
            f"preaudit={s.get('pre_audit_scripts_present', 0)}/{s.get('pre_audit_scripts_total', 0)}, "
            f"blocked_platforms={len(s.get('blocked_platforms', ()))}, "
            f"findings={s.get('finding_count', 0)}"
        )
    return f"rc={check.returncode}"


def _reject_non_finite_json(token: str) -> Any:
    raise ValueError(f"non-finite JSON constant not allowed: {token}")


def _parse_json_object(raw: str) -> tuple[dict[str, Any] | None, str | None]:
    def unique_keys(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
        obj = dict(pairs)
        if len(obj) != len(pairs):
            raise ValueError("duplicate JSON key")
        return obj

    if not raw or not raw.strip():
        return None, "empty JSON stdout"
    try:
        parsed = json.loads(raw, parse_constant=_reject_non_finite_json, object_pairs_hook=unique_keys)
    except (ValueError, RecursionError) as exc:
        return None, f"invalid JSON output: {exc}"
    if not isinstance(parsed, dict):
        return None, f"expected JSON object, got {type(parsed).__name__}"
    return parsed, None


def _default_runner(
    spec: AuditorSpec,
    repo_root: Path,
    args: Sequence[str],
    timeout: int,
) -> SubprocessOutcome:
    script_path = repo_root / spec.script_relpath
    if not script_path.is_file():
        return SubprocessOutcome(
            returncode=127,
            stdout="",
            stderr="",
            error=f"missing auditor script: {spec.script_relpath}",
        )
    cmd = [sys.executable, "-B", str(script_path), *args]
    try:
        proc = subprocess.run(
            cmd,
            cwd=str(repo_root),
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=timeout,
            check=False,
        )
    except subprocess.TimeoutExpired:
        return SubprocessOutcome(
            returncode=124,
            stdout="",
            stderr="",
            error=f"auditor timed out after {timeout}s",
        )
    except OSError as exc:
        return SubprocessOutcome(
            returncode=126,
            stdout="",
            stderr="",
            error=f"failed to launch auditor: {type(exc).__name__}",
        )
    return SubprocessOutcome(
        returncode=proc.returncode,
        stdout=proc.stdout,
        stderr=proc.stderr,
    )


def _evaluate_auditor(
    spec: AuditorSpec,
    outcome: SubprocessOutcome,
) -> tuple[CheckResult, dict[str, Any] | None]:
    if outcome.error is not None:
        return (
            CheckResult(
                id=spec.id,
                title=spec.title,
                script=spec.script_relpath,
                ok=False,
                returncode=outcome.returncode,
                summary={},
                error=outcome.error,
            ),
            None,
        )

    payload, parse_err = _parse_json_object(outcome.stdout)
    if parse_err is not None or payload is None:
        detail = parse_err or "invalid JSON output"
        stderr_snippet = outcome.stderr.strip().splitlines()[:1]
        if stderr_snippet:
            detail = f"{detail}; stderr={stderr_snippet[0]}"
        return (
            CheckResult(
                id=spec.id,
                title=spec.title,
                script=spec.script_relpath,
                ok=False,
                returncode=outcome.returncode,
                summary={},
                error=detail,
            ),
            None,
        )

    if spec.id == "lib_stl":
        violation_count = payload.get("violation_count")
        missing_targets = payload.get("missing_targets", [])
        ok = (
            outcome.returncode == 0
            and payload.get("ok") is True
            and violation_count == 0
            and not missing_targets
        )
        summary = {
            "files_scanned": payload.get("files_scanned", 0),
            "targets_count": len(payload.get("targets", [])),
            "missing_targets": list(missing_targets) if isinstance(missing_targets, list) else [],
            "violation_count": violation_count if type(violation_count) is int else -1,
        }
        error = None if ok else (f"STL violations={violation_count}" if violation_count else f"rc={outcome.returncode}")
    elif spec.id == "lib_evidence":
        counts = payload.get("counts", {}) if isinstance(payload.get("counts"), dict) else {}
        findings_count = counts.get("findings", -1)
        ok = (
            outcome.returncode == 0
            and payload.get("ok") is True
            and findings_count == 0
        )
        summary = {
            "packages_total": counts.get("packages_total", 0),
            "packages_done": counts.get("packages_done", 0),
            "packages_open": counts.get("packages_open", 0),
            "units_total": counts.get("units_total", 0),
            "units_done": counts.get("units_done", 0),
            "units_open": counts.get("units_open", 0),
            "units_blocked": counts.get("units_blocked", 0),
            "units_planned": counts.get("units_planned", 0),
            "done_items_verified": counts.get("done_items_verified", 0),
            "evidence_files_parsed": counts.get("evidence_files_parsed", 0),
            "findings": findings_count,
        }
        error = None if ok else f"evidence findings={findings_count}, rc={outcome.returncode}"
    elif spec.id == "public_surface":
        surf = payload.get("summary", {}) if isinstance(payload.get("summary"), dict) else {}
        total_findings = surf.get("total_findings", -1)
        ok = (
            outcome.returncode == 0
            and payload.get("passed") is True
            and total_findings == 0
        )
        summary = {
            "roots_scanned_count": len(payload.get("roots_scanned", [])),
            "total_headers": surf.get("total_headers", 0),
            "shipping_headers": surf.get("shipping_headers", 0),
            "dev_only_headers": surf.get("dev_only_headers", 0),
            "total_findings": total_findings,
        }
        error = None if ok else f"public surface findings={total_findings}, rc={outcome.returncode}"
    elif spec.id == "abi_parity":
        findings = payload.get("findings", [])
        findings_count = len(findings) if isinstance(findings, list) else -1
        ok = (
            outcome.returncode == 0
            and payload.get("ok") is True
            and findings_count == 0
        )
        summary = {
            "checked_files_count": len(payload.get("checked_files", [])),
            "checks_passed": payload.get("checks_passed", 0),
            "checks_total": payload.get("checks_total", 0),
            "findings_count": findings_count,
        }
        error = None if ok else f"ABI parity findings={findings_count}, rc={outcome.returncode}"
    elif spec.id == "legacy_callers":
        inv = payload.get("summary", {}) if isinstance(payload.get("summary"), dict) else {}
        lib_leak_count = inv.get("lib_leak_count", -1)
        missing_roots = inv.get("missing_scan_roots", [])
        ok = (
            outcome.returncode == 0
            and type(lib_leak_count) is int
            and lib_leak_count == 0
            and isinstance(missing_roots, list)
            and not missing_roots
        )
        ext_counts = inv.get("external_status_counts", {})
        summary = {
            "scanned_text_files": inv.get("scanned_text_files", 0),
            "total_matched_files": inv.get("total_matched_files", 0),
            "lib_leak_count": lib_leak_count if type(lib_leak_count) is int else -1,
            "missing_scan_roots": list(missing_roots) if isinstance(missing_roots, list) else [],
            "all_legacy_entries_ready_to_retire": bool(inv.get("all_legacy_entries_ready_to_retire", False)),
            "external_status_counts": dict(sorted(ext_counts.items())) if isinstance(ext_counts, dict) else {},
            "checklist_sha256": payload.get("checklist_sha256", ""),
        }
        error = None if ok else f"lib_leak_count={lib_leak_count}, rc={outcome.returncode}"
    elif spec.id == "cmake_exports":
        finding_count = payload.get("finding_count", -1)
        findings = payload.get("findings", [])
        ok = (
            outcome.returncode == 0
            and payload.get("passed") is True
            and type(finding_count) is int
            and finding_count == 0
            and isinstance(findings, list)
            and len(findings) == 0
        )
        summary = {
            "package_count": payload.get("package_count", 0),
            "target_count": payload.get("target_count", 0),
            "finding_count": finding_count if type(finding_count) is int else -1,
        }
        error = None if ok else f"cmake_exports findings={finding_count}, rc={outcome.returncode}"
    elif spec.id == "symbol_visibility":
        sym = payload.get("summary", {}) if isinstance(payload.get("summary"), dict) else {}
        total_findings = sym.get("total_findings", -1)
        findings = payload.get("findings", [])
        ok = (
            outcome.returncode == 0
            and payload.get("passed") is True
            and type(total_findings) is int
            and total_findings == 0
            and isinstance(findings, list)
            and len(findings) == 0
        )
        summary = {
            "total_files": sym.get("total_files", 0),
            "public_headers": sym.get("public_headers", 0),
            "shell_files": sym.get("shell_files", 0),
            "extern_c_records": sym.get("extern_c_records", 0),
            "total_findings": total_findings if type(total_findings) is int else -1,
        }
        error = None if ok else f"symbol_visibility findings={total_findings}, rc={outcome.returncode}"
    elif spec.id == "fault_coverage":
        findings = payload.get("findings", [])
        findings_count = len(findings) if isinstance(findings, list) else -1
        fsum = payload.get("summary", {}) if isinstance(payload.get("summary"), dict) else {}
        checks_passed = payload.get("checks_passed", 0)
        checks_total = payload.get("checks_total", 0)
        ok = (
            outcome.returncode == 0
            and payload.get("ok") is True
            and findings_count == 0
            and type(checks_passed) is int
            and type(checks_total) is int
            and checks_total > 0
            and checks_passed == checks_total
        )
        summary = {
            "checked_files_count": len(payload.get("checked_files", [])) if isinstance(payload.get("checked_files"), list) else 0,
            "checks_passed": checks_passed if type(checks_passed) is int else 0,
            "checks_total": checks_total if type(checks_total) is int else 0,
            "fault_covered": fsum.get("faultCoveredCount", 0),
            "fault_declared": fsum.get("faultDeclaredCount", 0),
            "failure_point_covered": fsum.get("failurePointCoveredCount", 0),
            "failure_point_declared": fsum.get("failurePointDeclaredCount", 0),
            "findings_count": findings_count,
        }
        error = None if ok else f"fault_coverage findings={findings_count}, rc={outcome.returncode}"
    elif spec.id == "deterministic_builds":
        finding_count = payload.get("findingCount", -1)
        findings = payload.get("findings", [])
        platforms = payload.get("platforms", [])
        ok = (
            outcome.returncode == 0
            and payload.get("status") == "PASSED"
            and type(finding_count) is int
            and finding_count == 0
            and isinstance(findings, list)
            and len(findings) == 0
        )
        summary = {
            "checked_file_count": payload.get("checkedFileCount", 0),
            "platforms": list(platforms) if isinstance(platforms, list) else [],
            "finding_count": finding_count if type(finding_count) is int else -1,
        }
        error = None if ok else f"deterministic_builds status={payload.get('status')!r}, findings={finding_count}, rc={outcome.returncode}"
    elif spec.id == "doc_code_sync":
        dsum = payload.get("summary", {}) if isinstance(payload.get("summary"), dict) else {}
        finding_count = dsum.get("finding_count", -1)
        findings = payload.get("findings", [])
        ok = (
            outcome.returncode == 0
            and dsum.get("ok") is True
            and type(finding_count) is int
            and finding_count == 0
            and isinstance(findings, list)
            and len(findings) == 0
        )
        summary = {
            "docs_scanned": dsum.get("docs_scanned", 0),
            "relative_links_checked": dsum.get("relative_links_checked", 0),
            "repo_paths_checked": dsum.get("repo_paths_checked", 0),
            "cli_flags_checked": dsum.get("cli_flags_checked", 0),
            "finding_count": finding_count if type(finding_count) is int else -1,
            "report_sha256": payload.get("report_sha256", ""),
        }
        error = None if ok else f"doc_code_sync findings={finding_count}, rc={outcome.returncode}"
    elif spec.id == "third_party_boundaries":
        tsum = payload.get("summary", {}) if isinstance(payload.get("summary"), dict) else {}
        finding_count = tsum.get("finding_count", -1)
        findings = payload.get("findings", [])
        ok = (
            outcome.returncode == 0
            and tsum.get("ok") is True
            and type(finding_count) is int
            and finding_count == 0
            and isinstance(findings, list)
            and len(findings) == 0
        )
        summary = {
            "lib_cmake_files_scanned": tsum.get("lib_cmake_files_scanned", 0),
            "cmake_scope_directives_checked": tsum.get("cmake_scope_directives_checked", 0),
            "public_headers_scanned": tsum.get("public_headers_scanned", 0),
            "bridge_files_scanned": tsum.get("bridge_files_scanned", 0),
            "third_party_packages_scanned": tsum.get("third_party_packages_scanned", 0),
            "notices_links_checked": tsum.get("notices_links_checked", 0),
            "license_digests_checked": tsum.get("license_digests_checked", 0),
            "finding_count": finding_count if type(finding_count) is int else -1,
            "report_sha256": payload.get("report_sha256", ""),
        }
        error = None if ok else f"third_party_boundaries findings={finding_count}, rc={outcome.returncode}"
    elif spec.id == "include_hygiene":
        isum = payload.get("summary", {}) if isinstance(payload.get("summary"), dict) else {}
        msvc = payload.get("msvc_check", {}) if isinstance(payload.get("msvc_check"), dict) else {}
        total_findings = isum.get("total_findings", -1)
        findings = payload.get("findings", [])
        total_headers = isum.get("total_headers", 0)
        compiled_units = isum.get("compiled_units", 0)
        compiled_passed = isum.get("compiled_passed", 0)
        compile_mode = msvc.get("mode", "")
        ok = (
            outcome.returncode == 0
            and payload.get("passed") is True
            and type(total_findings) is int
            and total_findings == 0
            and isinstance(findings, list)
            and len(findings) == 0
            and type(total_headers) is int
            and total_headers > 0
            and compile_mode == "msvc"
            and type(compiled_units) is int
            and type(compiled_passed) is int
            and compiled_units > 0
            and compiled_passed == compiled_units
        )
        summary = {
            "total_headers": total_headers if type(total_headers) is int else 0,
            "compile_mode": compile_mode if isinstance(compile_mode, str) else "",
            "compiled_passed": compiled_passed if type(compiled_passed) is int else 0,
            "compiled_units": compiled_units if type(compiled_units) is int else 0,
            "total_findings": total_findings if type(total_findings) is int else -1,
        }
        error = None if ok else (
            f"include_hygiene findings={total_findings}, mode={compile_mode!r}, "
            f"msvc={compiled_passed}/{compiled_units}, rc={outcome.returncode}"
        )
    elif spec.id == "legacy_retirement_plan":
        rsum = payload.get("summary", {}) if isinstance(payload.get("summary"), dict) else {}
        integrity_finding_count = rsum.get("integrityFindingCount", -1)
        integrity_findings = payload.get("integrityFindings", [])
        lib_leak_count = rsum.get("libLeakCount", -1)
        verdict = payload.get("verdict")
        retirement_ready = payload.get("retirementReady")
        ok = (
            outcome.returncode == 0
            and payload.get("auditPassed") is True
            and type(retirement_ready) is bool
            and verdict in ("READY_FOR_RETIREMENT", "BLOCKED_PRE_RETIREMENT")
            and (verdict == "READY_FOR_RETIREMENT") == retirement_ready
            and type(integrity_finding_count) is int
            and integrity_finding_count == 0
            and isinstance(integrity_findings, list)
            and len(integrity_findings) == 0
            and type(lib_leak_count) is int
            and lib_leak_count == 0
        )
        summary = {
            "verdict": verdict if isinstance(verdict, str) else "",
            "retirement_ready": retirement_ready if type(retirement_ready) is bool else False,
            "external_callers": rsum.get("externalCallerCount", 0),
            "consumer_migration_callers": rsum.get("consumerMigrationCallerCount", 0),
            "subpath_relocation_callers": rsum.get("subpathRelocationCallerCount", 0),
            "acceptance_baseline_done": rsum.get("affectedAcceptanceBaselineDone", 0),
            "acceptance_total": rsum.get("affectedAcceptanceCaseTotal", 0),
            "hardware_blockers": rsum.get("hardwareBlockerCount", 0),
            "lib_leak_count": lib_leak_count if type(lib_leak_count) is int else -1,
            "integrity_findings": integrity_finding_count if type(integrity_finding_count) is int else -1,
            "plan_sha256": payload.get("planSha256", ""),
        }
        error = None if ok else (
            f"legacy_retirement_plan verdict={verdict!r}, auditPassed={payload.get('auditPassed')!r}, "
            f"findings={integrity_finding_count}, lib_leaks={lib_leak_count}, rc={outcome.returncode}"
        )
    elif spec.id == "release_bundle_manifest":
        verdict = payload.get("verdict")
        lbaudit01_ready = payload.get("lbaudit01Ready")
        finding_count = payload.get("findingCount", -1)
        findings = payload.get("findings", [])
        blocker_count = payload.get("blockerCount", -1)
        failed_platforms = payload.get("failedPlatforms", [])
        passed_platforms = payload.get("passedPlatforms", [])
        blocked_platforms = payload.get("blockedPlatforms", [])
        required_platforms = payload.get("requiredPlatforms", [])
        pre_present = payload.get("preAuditScriptsPresent", 0)
        pre_total = payload.get("preAuditScriptsTotal", 0)
        ok = (
            outcome.returncode == 0
            and verdict in ("PASSED", "BLOCKED")
            and type(lbaudit01_ready) is bool
            and (verdict == "PASSED") == lbaudit01_ready
            and type(finding_count) is int
            and finding_count == 0
            and isinstance(findings, list)
            and len(findings) == 0
            and isinstance(failed_platforms, list)
            and len(failed_platforms) == 0
            and isinstance(required_platforms, list)
            and len(required_platforms) > 0
            and type(blocker_count) is int
            and blocker_count >= 0
            and type(pre_present) is int
            and type(pre_total) is int
            and pre_total > 0
            and pre_present == pre_total
        )
        summary = {
            "mode": payload.get("mode", ""),
            "verdict": verdict if isinstance(verdict, str) else "",
            "lbaudit01_ready": lbaudit01_ready if type(lbaudit01_ready) is bool else False,
            "pre_audit_scripts_present": pre_present if type(pre_present) is int else 0,
            "pre_audit_scripts_total": pre_total if type(pre_total) is int else 0,
            "passed_platforms": list(passed_platforms) if isinstance(passed_platforms, list) else [],
            "blocked_platforms": list(blocked_platforms) if isinstance(blocked_platforms, list) else [],
            "failed_platforms": list(failed_platforms) if isinstance(failed_platforms, list) else [],
            "finding_count": finding_count if type(finding_count) is int else -1,
            "blocker_count": blocker_count if type(blocker_count) is int else -1,
        }
        error = None if ok else (
            f"release_bundle_manifest verdict={verdict!r}, findings={finding_count}, "
            f"preaudit={pre_present}/{pre_total}, rc={outcome.returncode}"
        )
    else:
        ok = outcome.returncode == 0
        summary = {}
        error = None if ok else f"rc={outcome.returncode}"

    return (
        CheckResult(
            id=spec.id,
            title=spec.title,
            script=spec.script_relpath,
            ok=ok,
            returncode=outcome.returncode,
            summary=summary,
            error=error,
        ),
        payload,
    )


def _normalize_open_record(raw: dict[str, Any]) -> dict[str, Any]:
    return {
        "id": str(raw.get("id", "")),
        "parent": str(raw.get("parent", "")),
        "status": str(raw.get("status", "")),
        "owner": str(raw.get("owner", "-")),
        "environment": str(raw.get("environment", "-")),
        "category": str(raw.get("category", "open")),
        "open_prereqs": list(raw.get("open_prereqs", [])),
        "transitive_device_blockers": list(raw.get("transitive_device_blockers", [])),
        "review_verdict": raw.get("review_verdict"),
    }


def _check_release_evidence(
    root: Path, runner: RunnerFn, timeout: int, reasons: list[str],
    manifest: Path | None, manifest_pin: str | None, reruns: Path | None, reruns_pin: str | None,
    inventory_pin: str | None,
) -> dict[str, Any]:
    evidence = {"manifest_sha256": manifest_pin, "reruns_sha256": reruns_pin,
                "bundle_verified": False, "reruns_verified": False}
    have_reruns = reruns is not None and re.fullmatch("[a-f0-9]{64}", reruns_pin or "") is not None
    if not have_reruns:
        reasons.append("Post-retirement verification requires --reruns and --reruns-pin")
    if manifest is None or not re.fullmatch("[a-f0-9]{64}", manifest_pin or ""):
        reasons.append("Multi-platform release bundle gate not ready (require --manifest and --manifest-pin)")
        return evidence

    auditors = {spec.id: spec for spec in AUDITOR_SPECS}
    args = ("--manifest", str(manifest.absolute()), "--manifest-pin", manifest_pin, "--json")
    outcome = runner(auditors["release_bundle_manifest"], root, args, timeout)
    report, error = _parse_json_object(outcome.stdout)
    bundle = report or {}
    platforms = ["windows", "web", "android", "ios"]
    targets = bundle.get("platforms")
    web = targets.get("web") if isinstance(targets, dict) else None
    mobile = web.get("mobileWeb") if isinstance(web, dict) else None
    evidence["bundle_verified"] = (
        outcome.returncode == 0 and not outcome.error and error is None
        and bundle.get("mode") == "bundle" and bundle.get("manifestSha256") == manifest_pin
        and bundle.get("verdict") == "PASSED" and bundle.get("lbaudit01Ready") is True
        and bundle.get("requiredPlatforms") == platforms and bundle.get("passedPlatforms") == platforms
        and isinstance(mobile, dict) and mobile.get("verdict") == "PASSED"
        and mobile.get("requiredTargets") == ["android-chrome", "ios-safari"]
        and mobile.get("physicalExecution") == "complete" and mobile.get("missing") == {}
        and mobile.get("passedCells") == mobile.get("totalCells") == 8
        and all(type(bundle.get(field)) is int and bundle[field] == 0
                for field in ("findingCount", "blockerCount"))
        and all(bundle.get(field) == [] for field in (
            "failedPlatforms", "blockedPlatforms", "findings", "blockers", "missingVariants"))
    )
    if not evidence["bundle_verified"]:
        detail = outcome.error or outcome.stderr.strip()[:300] or error or bundle.get("verdict")
        reasons.append(f"Multi-platform release bundle gate not ready (rc={outcome.returncode}, {detail})")
    if not have_reruns:
        return evidence

    spec = auditors["legacy_retirement_plan"]
    args = (*spec.args_factory(root), "--reruns", str(reruns.absolute()), "--reruns-pin", reruns_pin,
            "--manifest-pin", manifest_pin)
    check, report = _evaluate_auditor(spec, runner(spec, root, args, timeout))
    plan = report or {}
    cases = plan.get("affectedAcceptanceCases")
    evidence["reruns_verified"] = (
        check.ok and plan.get("postRetirementVerified") is True and plan.get("retirementReady") is True
        and plan.get("manifestSha256") == manifest_pin and plan.get("rerunsSha256") == reruns_pin
        and bool(inventory_pin) and plan.get("inventoryChecklistSha256") == inventory_pin
        and plan["summary"].get("affectedAcceptancePostRetirementVerified") == 13
        and isinstance(cases, list) and len(cases) == 13
        and all(isinstance(case, dict) and case.get("testId") == f"TEST-010-{idx:02d}"
                and case.get("postRetirementRerunStatus") == "verified_post_retirement"
                for idx, case in enumerate(cases, 1))
    )
    if not evidence["reruns_verified"]:
        findings = plan.get("integrityFindings")
        detail = check.error or "inconsistent evidence"
        if isinstance(findings, list) and findings and isinstance(findings[0], dict):
            detail = str(findings[0].get("message", detail))[:300]
        reasons.append(f"Post-retirement rerun verification failed ({detail})")
    return evidence


def run_readiness_dashboard(
    repo_root: Path = REPO_ROOT,
    *,
    timeout: int = DEFAULT_TIMEOUT_SECONDS,
    runner: RunnerFn | None = None,
    manifest: Path | None = None,
    manifest_pin: str | None = None,
    reruns: Path | None = None,
    reruns_pin: str | None = None,
) -> ReadinessReport:
    """Execute all 14 SPEC-010 LIB auditors and aggregate readiness gates."""
    resolved_root = repo_root.resolve()
    exec_fn = _default_runner if runner is None else runner

    results: list[CheckResult] = []
    payloads: dict[str, dict[str, Any]] = {}

    for spec in AUDITOR_SPECS:
        args = spec.args_factory(resolved_root)
        outcome = exec_fn(spec, resolved_root, args, timeout)
        result, payload = _evaluate_auditor(spec, outcome)
        results.append(result)
        if payload is not None:
            payloads[spec.id] = payload

    engineering_ok = all(r.ok for r in results)
    engineering_gate = "PASS" if engineering_ok else "FAIL"

    evidence_payload = payloads.get("lib_evidence", {})
    raw_open_units = evidence_payload.get("open_units", [])
    raw_open_packages = evidence_payload.get("open_packages", [])

    physical_device_blockers: list[dict[str, Any]] = []
    downstream_audit_blockers: list[dict[str, Any]] = []
    if isinstance(raw_open_units, list):
        for item in raw_open_units:
            if not isinstance(item, dict):
                continue
            normalized = _normalize_open_record(item)
            if normalized["category"] == "physical-device":
                physical_device_blockers.append(normalized)
            else:
                downstream_audit_blockers.append(normalized)

    open_packages: list[dict[str, Any]] = []
    if isinstance(raw_open_packages, list):
        for item in raw_open_packages:
            if isinstance(item, dict):
                open_packages.append(_normalize_open_record(item))

    legacy_summary = (
        payloads.get("legacy_callers", {}).get("summary", {})
        if isinstance(payloads.get("legacy_callers"), dict)
        else {}
    )
    raw_legacy_blockers = legacy_summary.get("global_lbaudit_gate_blockers", [])
    legacy_gate_blockers = (
        tuple(sorted(str(x) for x in raw_legacy_blockers))
        if isinstance(raw_legacy_blockers, list)
        else ()
    )
    all_legacy_ready = bool(legacy_summary.get("all_legacy_entries_ready_to_retire", False))

    release_blocker_reasons: list[str] = []
    if not engineering_ok:
        failed_ids = ", ".join(r.id for r in results if not r.ok)
        release_blocker_reasons.append(f"Automated engineering auditors failed: {failed_ids}")
    if "lib_evidence" not in payloads:
        release_blocker_reasons.append("Evidence consistency report unavailable (fail-closed)")
    if physical_device_blockers:
        ids = ", ".join(item["id"] for item in physical_device_blockers)
        release_blocker_reasons.append(
            f"Physical-device validation incomplete ({len(physical_device_blockers)} items): {ids}"
        )
    if open_packages:
        ids = ", ".join(f"{item['id']}({item['status']})" for item in open_packages)
        release_blocker_reasons.append(
            f"SPEC-010 packages still open ({len(open_packages)}): {ids}"
        )
    if downstream_audit_blockers:
        ids = ", ".join(item["id"] for item in downstream_audit_blockers)
        release_blocker_reasons.append(
            f"Downstream audit items gated ({len(downstream_audit_blockers)}): {ids}"
        )
    if "legacy_callers" not in payloads:
        release_blocker_reasons.append("Legacy caller inventory unavailable (fail-closed)")
    elif not all_legacy_ready or legacy_gate_blockers:
        release_blocker_reasons.append(
            "Legacy production entry points cannot retire yet "
            f"(all_legacy_entries_ready_to_retire={all_legacy_ready}, "
            f"gate_blockers={len(legacy_gate_blockers)})"
        )
    if "legacy_retirement_plan" not in payloads:
        release_blocker_reasons.append("Legacy retirement plan report unavailable (fail-closed)")
    else:
        ret_payload = payloads["legacy_retirement_plan"]
        ret_ready = ret_payload.get("retirementReady") is True
        ret_verdict = ret_payload.get("verdict")
        if not ret_ready or ret_verdict != "READY_FOR_RETIREMENT":
            ret_sum = (
                ret_payload.get("summary", {})
                if isinstance(ret_payload.get("summary"), dict)
                else {}
            )
            release_blocker_reasons.append(
                "Legacy retirement plan not ready "
                f"(verdict={ret_verdict}, "
                f"unmigrated_callers={ret_sum.get('consumerMigrationCallerCount', '?')}, "
                f"relocation_callers={ret_sum.get('subpathRelocationCallerCount', '?')}, "
                f"hw_blockers={ret_sum.get('hardwareBlockerCount', '?')})"
            )
    release_evidence = _check_release_evidence(
        resolved_root, exec_fn, timeout, release_blocker_reasons, manifest, manifest_pin,
        reruns, reruns_pin, payloads.get("legacy_retirement_plan", {}).get("inventoryChecklistSha256"),
    )
    if "release_bundle_manifest" not in payloads:
        release_blocker_reasons.append("Release bundle manifest report unavailable (fail-closed)")
    else:
        # A separately verified bundle only supersedes the repository's missing bundle.
        repo = payloads["release_bundle_manifest"]
        blockers = repo.get("blockers")
        if (repo.get("mode") != "repo_readiness" or not isinstance(blockers, list)
                or len(blockers) != repo.get("blockerCount")
                or any(not isinstance(b, dict) or b.get("code") != "RELEASE_BUNDLE_NOT_PINNED"
                       for b in blockers)):
            release_blocker_reasons.append("Multi-platform release bundle gate not ready (repository prerequisites)")

    product_release_gate = "BLOCKED" if release_blocker_reasons else "READY_FOR_FINAL_REVIEW"

    return ReadinessReport(
        schema=SCHEMA_VERSION,
        engineering_gate=engineering_gate,
        product_release_gate=product_release_gate,
        checks=tuple(results),
        physical_device_blockers=tuple(physical_device_blockers),
        downstream_audit_blockers=tuple(downstream_audit_blockers),
        open_packages=tuple(open_packages),
        legacy_gate_blockers=legacy_gate_blockers,
        release_blocker_reasons=tuple(release_blocker_reasons),
        release_evidence=release_evidence,
    )


def _safe_print(text: str, *, stream=None, json_fallback_obj: object | None = None) -> None:
    target = sys.stdout if stream is None else stream
    try:
        print(text, file=target)
    except UnicodeEncodeError:
        if json_fallback_obj is not None:
            print(
                json.dumps(json_fallback_obj, ensure_ascii=True, indent=2, sort_keys=True),
                file=target,
            )
            return
        encoding = getattr(target, "encoding", None) or "utf-8"
        print(text.encode(encoding, "backslashreplace").decode(encoding), file=target)


def main(argv: Iterable[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Single-command read-only SPEC-010 LIB readiness dashboard runner."
    )
    parser.add_argument(
        "--root",
        type=Path,
        default=REPO_ROOT,
        help="NovaEngine repository root (defaults to auto-detected repo root).",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        help="Emit deterministic JSON readiness report to stdout.",
    )
    parser.add_argument(
        "--gate-mode",
        choices=("engineering", "release"),
        default="engineering",
        help=(
            "Exit-code policy: 'engineering' exits 0 iff all 14 automated checks pass "
            "(default; still reports product_release_gate=BLOCKED); 'release' exits 2 "
            "when product_release_gate is BLOCKED."
        ),
    )
    parser.add_argument(
        "--timeout",
        type=int,
        default=DEFAULT_TIMEOUT_SECONDS,
        help=f"Per-auditor timeout in seconds (default: {DEFAULT_TIMEOUT_SECONDS}).",
    )
    parser.add_argument("--manifest", type=Path, help="LBAUDIT-01 release bundle manifest")
    parser.add_argument("--manifest-pin", help="expected SHA-256 of --manifest")
    parser.add_argument("--reruns", type=Path, help="LBAUDIT-02 post-retirement receipt index")
    parser.add_argument("--reruns-pin", help="expected SHA-256 of --reruns")
    args = parser.parse_args(list(argv) if argv is not None else None)

    report = run_readiness_dashboard(
        args.root, timeout=args.timeout, manifest=args.manifest, manifest_pin=args.manifest_pin,
        reruns=args.reruns, reruns_pin=args.reruns_pin,
    )
    if args.json:
        payload = report.to_dict()
        _safe_print(
            json.dumps(payload, ensure_ascii=False, indent=2, sort_keys=True),
            json_fallback_obj=payload,
        )
    else:
        _safe_print(report.format_text())

    if not report.engineering_ok:
        return 1
    if args.gate_mode == "release" and report.product_release_gate != "READY_FOR_FINAL_REVIEW":
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
