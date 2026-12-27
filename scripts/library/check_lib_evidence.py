"""Read-only evidence consistency auditor for NovaEngine SPEC-010 (LIB).

Parses specs/010-library/tasks.md, specs/010-library/work.md, and all
specs/010-library/evidence/TASK-010-*.md independent-review tables without
mutating any repository file.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from collections import defaultdict
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable

sys.dont_write_bytecode = True

ROOT = Path(__file__).resolve().parents[2]
SPEC_REL = Path("specs") / "010-library"

VALID_STATES = frozenset({"Planned", "Ready", "Active", "Review", "Blocked", "Done"})
OWNER_REQUIRED_STATES = frozenset({"Active", "Review", "Blocked", "Done"})
EVIDENCE_REQUIRED_STATES = frozenset({"Review", "Blocked", "Done"})
PASSING_VERDICT = "通过"

PLACEHOLDER_VALUES = frozenset({
    "",
    "-",
    "--",
    "—",
    "–",
    "待补",
    "未测",
    "待复核",
    "待实机",
    "tbd",
    "n/a",
    "na",
    "none",
    "null",
})

# Fallback group -> parent package mapping for standalone fixtures without specs/coverage.md.
DEFAULT_GROUP_TO_PACKAGE: dict[str, str] = {
    "LBBASE": "TASK-010-01",
    "LBFRAME": "TASK-010-02",
    "LBMOD": "TASK-010-03",
    "LBTYPE": "TASK-010-04",
    "LBWORLD": "TASK-010-05",
    "LBLANG": "TASK-010-06",
    "LBPORT": "TASK-010-07",
    "LBASSET": "TASK-010-08",
    "LBCOOK": "TASK-010-09",
    "LBRES": "TASK-010-10",
    "LBDEV": "TASK-010-11",
    "LBTRACE": "TASK-010-12",
    "LBSHIP": "TASK-010-13",
    "LBAUDIT": "TASK-010-14",
}

FENCE_RE = re.compile(r"^(`{3,}|~{3,})(.*)$")
LINK_RE = re.compile(r"\[[^\]\n]+\]\(([^)#\s]+)(?:#[^)\s]*)?\)")
SEPARATOR_CELL_RE = re.compile(r":?-+:?")
TASK_ID_RE = re.compile(r"TASK-010-(\d{2})")
FR_ID_RE = re.compile(r"FR-010-(\d{2})")
UNIT_ID_RE = re.compile(r"([A-Z][A-Z0-9]*)-(?:0[1-9]|[1-9][0-9])")
EVIDENCE_FILE_RE = re.compile(r"(TASK-010-\d{2})\.md")


@dataclass(frozen=True)
class PackageRecord:
    id: str
    fr: str
    deps: tuple[str, ...]
    role: str
    scope: str
    status: str
    owner: str
    evidence: str
    test_id: str
    source: str


@dataclass(frozen=True)
class UnitRecord:
    id: str
    parent: str
    title: str
    extra_deps: tuple[str, ...]
    deps: tuple[str, ...]
    size: str
    environment: str
    status: str
    owner: str
    evidence: str
    test_id: str
    source: str


@dataclass(frozen=True)
class ReviewRecord:
    subject: str
    test_id: str
    baseline: str
    artifact: str
    run_id: str
    reviewer: str
    verdict: str
    file: str
    source: str


@dataclass(frozen=True)
class AuditFinding:
    code: str
    item_id: str
    location: str
    message: str

    def to_dict(self) -> dict[str, str]:
        return {
            "code": self.code,
            "item_id": self.item_id,
            "location": self.location,
            "message": self.message,
        }


@dataclass(frozen=True)
class OpenItemSummary:
    id: str
    kind: str  # "unit" | "package"
    parent: str
    title: str
    status: str
    owner: str
    environment: str
    category: str  # "physical-device" | "downstream-gated" | "open"
    open_prereqs: tuple[str, ...]
    transitive_device_blockers: tuple[str, ...]
    evidence: str
    review_verdict: str | None

    def to_dict(self) -> dict[str, object]:
        return {
            "id": self.id,
            "kind": self.kind,
            "parent": self.parent,
            "title": self.title,
            "status": self.status,
            "owner": self.owner,
            "environment": self.environment,
            "category": self.category,
            "open_prereqs": list(self.open_prereqs),
            "transitive_device_blockers": list(self.transitive_device_blockers),
            "evidence": self.evidence,
            "review_verdict": self.review_verdict,
        }


@dataclass(frozen=True)
class AuditReport:
    root: str
    spec_dir: str
    packages: tuple[PackageRecord, ...]
    units: tuple[UnitRecord, ...]
    reviews: dict[str, dict[str, ReviewRecord]]
    checked_done_items: tuple[str, ...]
    open_packages: tuple[OpenItemSummary, ...]
    open_units: tuple[OpenItemSummary, ...]
    findings: tuple[AuditFinding, ...]

    @property
    def ok(self) -> bool:
        return len(self.findings) == 0

    @property
    def physical_device_units(self) -> tuple[OpenItemSummary, ...]:
        return tuple(u for u in self.open_units if u.category == "physical-device")

    @property
    def downstream_gated_units(self) -> tuple[OpenItemSummary, ...]:
        return tuple(u for u in self.open_units if u.category == "downstream-gated")

    def to_dict(self) -> dict[str, object]:
        done_packages = sum(1 for p in self.packages if p.status == "Done")
        done_units = sum(1 for u in self.units if u.status == "Done")
        blocked_units = sum(1 for u in self.open_units if u.status == "Blocked")
        planned_units = sum(1 for u in self.open_units if u.status == "Planned")
        return {
            "ok": self.ok,
            "root": self.root,
            "spec_dir": self.spec_dir,
            "counts": {
                "packages_total": len(self.packages),
                "packages_done": done_packages,
                "packages_open": len(self.open_packages),
                "units_total": len(self.units),
                "units_done": done_units,
                "units_open": len(self.open_units),
                "units_blocked": blocked_units,
                "units_planned": planned_units,
                "done_items_verified": len(self.checked_done_items),
                "evidence_files_parsed": len(self.reviews),
                "findings": len(self.findings),
            },
            "checked_done_items": list(self.checked_done_items),
            "open_packages": [p.to_dict() for p in self.open_packages],
            "open_units": [u.to_dict() for u in self.open_units],
            "physical_device_unit_ids": [u.id for u in self.physical_device_units],
            "downstream_gated_unit_ids": [u.id for u in self.downstream_gated_units],
            "open_unit_ids": [u.id for u in self.open_units],
            "findings": [f.to_dict() for f in self.findings],
        }

    def format_text(self) -> str:
        done_packages = sum(1 for p in self.packages if p.status == "Done")
        done_units = sum(1 for u in self.units if u.status == "Done")
        status_banner = "OK" if self.ok else "FAILED"
        lines = [
            f"[{status_banner}] SPEC-010 Evidence Consistency Audit",
            (
                f"Packages: {done_packages}/{len(self.packages)} Done | "
                f"Units: {done_units}/{len(self.units)} Done | "
                f"Verified Done items: {len(self.checked_done_items)} | "
                f"Evidence files: {len(self.reviews)} | "
                f"Findings: {len(self.findings)}"
            ),
        ]

        if self.open_packages:
            lines.append("")
            lines.append("Open packages:")
            for pkg in self.open_packages:
                prereqs = ", ".join(pkg.open_prereqs) if pkg.open_prereqs else "-"
                verdict = pkg.review_verdict or "-"
                lines.append(
                    f"  - {pkg.id} [{pkg.status}] owner={pkg.owner} "
                    f"verdict={verdict} open_prereqs={prereqs}"
                )

        if self.open_units:
            lines.append("")
            lines.append("Open / blocked physical-device & gated items:")
            for unit in self.open_units:
                prereqs = ", ".join(unit.open_prereqs) if unit.open_prereqs else "-"
                verdict = unit.review_verdict or "-"
                lines.append(
                    f"  - {unit.id} ({unit.parent}) [{unit.status}] "
                    f"category={unit.category} env={unit.environment} "
                    f"owner={unit.owner} verdict={verdict} open_prereqs={prereqs}"
                )

        if self.findings:
            lines.append("")
            lines.append("Findings:")
            for finding in self.findings:
                lines.append(
                    f"  - [{finding.code}] {finding.location} ({finding.item_id}): {finding.message}"
                )

        return "\n".join(lines)


def _is_placeholder(value: str) -> bool:
    return value.strip().casefold() in PLACEHOLDER_VALUES


def _match_fence(line: str) -> tuple[str, int, str] | None:
    stripped = line.lstrip(" ")
    if len(line) - len(stripped) > 3:
        return None
    match = FENCE_RE.match(stripped)
    if not match:
        return None
    marker = match.group(1)
    return marker[0], len(marker), match.group(2)


def _prose_lines(body: str, rel_name: str, findings: list[AuditFinding]) -> list[tuple[int, str]]:
    """Return non-fenced markdown lines as (1-indexed line number, text)."""
    lines: list[tuple[int, str]] = []
    fence_ch: str | None = None
    fence_len = 0
    fence_start = 0

    for lineno, line in enumerate(body.splitlines(), 1):
        fence = _match_fence(line)
        if fence is not None:
            ch, flen, rest = fence
            if fence_ch is None:
                if ch == "~" or "`" not in rest:
                    fence_ch = ch
                    fence_len = flen
                    fence_start = lineno
                    continue
            elif ch == fence_ch and flen >= fence_len and not rest.strip():
                fence_ch = None
                fence_len = 0
                fence_start = 0
                continue
        if fence_ch is None:
            lines.append((lineno, line))

    if fence_ch is not None:
        findings.append(
            AuditFinding(
                code="unclosed_fence",
                item_id=rel_name,
                location=f"{rel_name}:{fence_start}",
                message="unclosed fenced code block",
            )
        )
    return lines


def _extract_tables(
    body: str,
    rel_name: str,
    first_header: str,
    expected_cols: int,
    findings: list[AuditFinding],
) -> list[list[tuple[str, list[str]]]]:
    """Extract all pipe tables whose first header cell equals first_header."""
    prose = _prose_lines(body, rel_name, findings)
    tables: list[list[tuple[str, list[str]]]] = []
    in_table = False
    saw_separator = False
    current_rows: list[tuple[str, list[str]]] = []

    def finish_table() -> None:
        nonlocal in_table, saw_separator, current_rows
        if in_table:
            tables.append(current_rows)
        in_table = False
        saw_separator = False
        current_rows = []

    for lineno, line in prose:
        loc = f"{rel_name}:{lineno}"
        if not line.startswith("|"):
            if in_table:
                finish_table()
            continue

        stripped = line.rstrip()
        if not stripped.endswith("|"):
            first_cell = line.strip().strip("|").split("|")[0].strip()
            if in_table or first_cell == first_header:
                findings.append(
                    AuditFinding(
                        code="malformed_table",
                        item_id=rel_name,
                        location=loc,
                        message="malformed markdown table row (missing trailing '|')",
                    )
                )
                if not in_table:
                    continue
            continue

        cells = [cell.strip() for cell in stripped.strip("|").split("|")]
        if not in_table:
            if cells and cells[0] == first_header:
                in_table = True
                saw_separator = False
                current_rows = []
                if len(cells) != expected_cols or not all(cells):
                    findings.append(
                        AuditFinding(
                            code="malformed_table",
                            item_id=rel_name,
                            location=loc,
                            message=f"expected {expected_cols} non-empty header cells for table '{first_header}'",
                        )
                    )
            continue

        if not saw_separator and cells and SEPARATOR_CELL_RE.fullmatch(cells[0]):
            saw_separator = True
            if len(cells) != expected_cols or not all(SEPARATOR_CELL_RE.fullmatch(c) for c in cells):
                findings.append(
                    AuditFinding(
                        code="malformed_table",
                        item_id=rel_name,
                        location=loc,
                        message="malformed table separator row",
                    )
                )
            continue

        if len(cells) != expected_cols:
            findings.append(
                AuditFinding(
                    code="malformed_table",
                    item_id=rel_name,
                    location=loc,
                    message=f"expected {expected_cols} columns, got {len(cells)}",
                )
            )
            continue

        if not all(cells):
            empty_cols = [str(i + 1) for i, cell in enumerate(cells) if not cell]
            findings.append(
                AuditFinding(
                    code="malformed_table",
                    item_id=rel_name,
                    location=loc,
                    message=f"empty cell in column(s) {', '.join(empty_cols)}",
                )
            )
            continue

        current_rows.append((loc, cells))

    finish_table()
    return tables


def _read_text_readonly(path: Path, rel_name: str, findings: list[AuditFinding]) -> str | None:
    if not path.is_file():
        findings.append(
            AuditFinding(
                code="missing_file",
                item_id=rel_name,
                location=rel_name,
                message=f"required file missing: {rel_name}",
            )
        )
        return None
    try:
        return path.read_text(encoding="utf-8-sig")
    except (OSError, UnicodeError) as exc:
        findings.append(
            AuditFinding(
                code="missing_file",
                item_id=rel_name,
                location=rel_name,
                message=f"failed to read UTF-8 file {rel_name}: {type(exc).__name__}",
            )
        )
        return None


def _split_deps(raw: str, loc: str, item_id: str, findings: list[AuditFinding]) -> tuple[str, ...]:
    if raw == "-":
        return ()
    result: list[str] = []
    seen: set[str] = set()
    for token in raw.split(","):
        if not token or token != token.strip() or any(ch.isspace() for ch in token):
            findings.append(
                AuditFinding(
                    code="malformed_deps",
                    item_id=item_id,
                    location=loc,
                    message=f"malformed dependency list {raw!r}",
                )
            )
            continue
        if token in seen:
            findings.append(
                AuditFinding(
                    code="malformed_deps",
                    item_id=item_id,
                    location=loc,
                    message=f"duplicate dependency {token}",
                )
            )
            continue
        seen.add(token)
        result.append(token)
    return tuple(result)


def _extract_links(cell: str) -> list[str]:
    return [m.group(1) for m in LINK_RE.finditer(cell)]


def _load_group_to_package(root: Path, findings: list[AuditFinding]) -> dict[str, str]:
    coverage_path = root / "specs" / "coverage.md"
    if not coverage_path.is_file():
        return dict(DEFAULT_GROUP_TO_PACKAGE)
    try:
        body = coverage_path.read_text(encoding="utf-8-sig")
    except (OSError, UnicodeError):
        return dict(DEFAULT_GROUP_TO_PACKAGE)

    mapping: dict[str, str] = {}
    parse_findings: list[AuditFinding] = []
    tables = _extract_tables(body, "specs/coverage.md", "功能组", 7, parse_findings)
    if tables and not parse_findings:
        for _, cells in tables[0]:
            code, phase, parent = cells[0], cells[1], cells[2]
            if phase == "LIB" and TASK_ID_RE.fullmatch(parent):
                mapping[code] = parent
    return mapping or dict(DEFAULT_GROUP_TO_PACKAGE)


def _load_fr_to_test(spec_dir: Path, rel_prefix: str, findings: list[AuditFinding]) -> dict[str, str]:
    spec_path = spec_dir / "spec.md"
    if not spec_path.is_file():
        return {}
    try:
        body = spec_path.read_text(encoding="utf-8-sig")
    except (OSError, UnicodeError):
        return {}

    fr_to_test: dict[str, str] = {}
    parse_findings: list[AuditFinding] = []
    tables = _extract_tables(body, f"{rel_prefix}spec.md", "需求项", 8, parse_findings)
    if tables and not parse_findings:
        for _, cells in tables[0]:
            fr, test_id = cells[0], cells[4]
            if FR_ID_RE.fullmatch(fr):
                fr_to_test[fr] = test_id
    return fr_to_test


def _expected_test_id(task_id: str, fr: str, fr_to_test: dict[str, str]) -> str:
    if fr in fr_to_test:
        return fr_to_test[fr]
    m = TASK_ID_RE.fullmatch(task_id)
    if m:
        return f"TEST-010-{m.group(1)}"
    return "-"


def _parse_packages(
    spec_dir: Path,
    rel_prefix: str,
    fr_to_test: dict[str, str],
    findings: list[AuditFinding],
) -> tuple[PackageRecord, ...]:
    rel_name = f"{rel_prefix}tasks.md"
    body = _read_text_readonly(spec_dir / "tasks.md", rel_name, findings)
    if body is None:
        return ()

    tables = _extract_tables(body, rel_name, "任务", 8, findings)
    if not tables or not tables[0]:
        findings.append(
            AuditFinding(
                code="malformed_table",
                item_id=rel_name,
                location=rel_name,
                message="missing or empty package table '任务'",
            )
        )
        return ()

    packages: list[PackageRecord] = []
    seen: set[str] = set()
    for loc, cells in tables[0]:
        task_id, fr, raw_deps, role, scope, status, owner, evidence = cells
        if not TASK_ID_RE.fullmatch(task_id):
            findings.append(
                AuditFinding(
                    code="invalid_id",
                    item_id=task_id,
                    location=loc,
                    message=f"invalid SPEC-010 task ID {task_id!r}",
                )
            )
            continue
        if task_id in seen:
            findings.append(
                AuditFinding(
                    code="duplicate_id",
                    item_id=task_id,
                    location=loc,
                    message=f"duplicate task ID {task_id}",
                )
            )
            continue
        seen.add(task_id)

        if status not in VALID_STATES:
            findings.append(
                AuditFinding(
                    code="invalid_status",
                    item_id=task_id,
                    location=loc,
                    message=f"invalid status {status!r} for {task_id}",
                )
            )
        if status in OWNER_REQUIRED_STATES and _is_placeholder(owner):
            findings.append(
                AuditFinding(
                    code="missing_owner",
                    item_id=task_id,
                    location=loc,
                    message=f"status {status} requires a non-empty owner for {task_id}",
                )
            )

        deps = _split_deps(raw_deps, loc, task_id, findings)
        packages.append(
            PackageRecord(
                id=task_id,
                fr=fr,
                deps=deps,
                role=role,
                scope=scope,
                status=status,
                owner=owner,
                evidence=evidence,
                test_id=_expected_test_id(task_id, fr, fr_to_test),
                source=loc,
            )
        )

    return tuple(packages)


def _parse_units(
    spec_dir: Path,
    rel_prefix: str,
    packages_by_id: dict[str, PackageRecord],
    group_to_package: dict[str, str],
    findings: list[AuditFinding],
) -> tuple[UnitRecord, ...]:
    rel_name = f"{rel_prefix}work.md"
    body = _read_text_readonly(spec_dir / "work.md", rel_name, findings)
    if body is None:
        return ()

    tables = _extract_tables(body, rel_name, "子项", 10, findings)
    if not tables or not tables[0]:
        findings.append(
            AuditFinding(
                code="malformed_table",
                item_id=rel_name,
                location=rel_name,
                message="missing or empty execution-unit table '子项'",
            )
        )
        return ()

    units: list[UnitRecord] = []
    seen: set[str] = set()
    for loc, cells in tables[0]:
        unit_id, title, raw_deps, _normal, _fault, size, env, status, owner, evidence = cells
        match = UNIT_ID_RE.fullmatch(unit_id)
        if not match:
            findings.append(
                AuditFinding(
                    code="invalid_id",
                    item_id=unit_id,
                    location=loc,
                    message=f"invalid execution-unit ID {unit_id!r}",
                )
            )
            continue
        if unit_id in seen:
            findings.append(
                AuditFinding(
                    code="duplicate_id",
                    item_id=unit_id,
                    location=loc,
                    message=f"duplicate execution-unit ID {unit_id}",
                )
            )
            continue
        seen.add(unit_id)

        group = match.group(1)
        parent_id = group_to_package.get(group, "")
        parent = packages_by_id.get(parent_id)
        if not parent:
            findings.append(
                AuditFinding(
                    code="unknown_parent",
                    item_id=unit_id,
                    location=loc,
                    message=f"unit {unit_id} (group {group}) has no parent package in tasks.md",
                )
            )
            continue

        if status not in VALID_STATES:
            findings.append(
                AuditFinding(
                    code="invalid_status",
                    item_id=unit_id,
                    location=loc,
                    message=f"invalid status {status!r} for {unit_id}",
                )
            )
        if status in OWNER_REQUIRED_STATES and _is_placeholder(owner):
            findings.append(
                AuditFinding(
                    code="missing_owner",
                    item_id=unit_id,
                    location=loc,
                    message=f"status {status} requires a non-empty owner for {unit_id}",
                )
            )

        extra_deps = _split_deps(raw_deps, loc, unit_id, findings)
        combined_deps = tuple(dict.fromkeys((*extra_deps, *parent.deps)))
        units.append(
            UnitRecord(
                id=unit_id,
                parent=parent.id,
                title=title,
                extra_deps=extra_deps,
                deps=combined_deps,
                size=size,
                environment=env,
                status=status,
                owner=owner,
                evidence=evidence,
                test_id=parent.test_id,
                source=loc,
            )
        )

    return tuple(units)


def _parse_evidence_files(
    spec_dir: Path,
    rel_prefix: str,
    packages_by_id: dict[str, PackageRecord],
    children_by_parent: dict[str, list[UnitRecord]],
    findings: list[AuditFinding],
) -> dict[str, dict[str, ReviewRecord]]:
    evidence_dir = spec_dir / "evidence"
    reviews: dict[str, dict[str, ReviewRecord]] = {}

    if not evidence_dir.is_dir():
        findings.append(
            AuditFinding(
                code="missing_file",
                item_id=f"{rel_prefix}evidence",
                location=f"{rel_prefix}evidence",
                message="evidence directory does not exist",
            )
        )
        return reviews

    for path in sorted(evidence_dir.glob("TASK-010-*.md"), key=lambda p: p.name):
        rel_evidence = f"evidence/{path.name}"
        full_rel = f"{rel_prefix}{rel_evidence}"
        match = EVIDENCE_FILE_RE.fullmatch(path.name)
        if not match:
            continue
        pkg_id = match.group(1)
        if pkg_id not in packages_by_id:
            findings.append(
                AuditFinding(
                    code="orphan_evidence_file",
                    item_id=pkg_id,
                    location=full_rel,
                    message=f"evidence file {rel_evidence} has no matching package in tasks.md",
                )
            )

        body = _read_text_readonly(path, full_rel, findings)
        if body is None:
            continue

        tables = _extract_tables(body, full_rel, "复核对象", 7, findings)
        if not tables or not tables[0]:
            findings.append(
                AuditFinding(
                    code="malformed_table",
                    item_id=pkg_id,
                    location=full_rel,
                    message=f"missing or empty independent-review table '复核对象' in {rel_evidence}",
                )
            )
            reviews[rel_evidence] = {}
            continue

        if len(tables) > 1:
            findings.append(
                AuditFinding(
                    code="duplicate_review_table",
                    item_id=pkg_id,
                    location=full_rel,
                    message=f"multiple '复核对象' tables found in {rel_evidence}; only one current table is allowed",
                )
            )

        allowed_subjects = {pkg_id} | {u.id for u in children_by_parent.get(pkg_id, ())}
        file_reviews: dict[str, ReviewRecord] = {}
        for table in tables:
            for loc, cells in table:
                subject, test_id, baseline, artifact, run_id, reviewer, verdict = cells
                if subject in file_reviews:
                    findings.append(
                        AuditFinding(
                            code="duplicate_review",
                            item_id=subject,
                            location=loc,
                            message=f"duplicate independent-review row for {subject} in {rel_evidence}",
                        )
                    )
                    continue
                if pkg_id in packages_by_id and subject not in allowed_subjects:
                    findings.append(
                        AuditFinding(
                            code="unexpected_review_subject",
                            item_id=subject,
                            location=loc,
                            message=f"review subject {subject} does not belong to {pkg_id}",
                        )
                    )
                file_reviews[subject] = ReviewRecord(
                    subject=subject,
                    test_id=test_id,
                    baseline=baseline,
                    artifact=artifact,
                    run_id=run_id,
                    reviewer=reviewer,
                    verdict=verdict,
                    file=rel_evidence,
                    source=loc,
                )
        reviews[rel_evidence] = file_reviews

    return reviews


def _verify_item_evidence(
    *,
    item_id: str,
    parent_id: str,
    status: str,
    owner: str,
    evidence_cell: str,
    expected_test: str,
    source: str,
    reviews: dict[str, dict[str, ReviewRecord]],
    findings: list[AuditFinding],
) -> bool:
    """Verify evidence link and independent-review row. Returns True if item is Done."""
    expected_report = f"evidence/{parent_id}.md"
    links = _extract_links(evidence_cell)

    if status in EVIDENCE_REQUIRED_STATES:
        if expected_report not in links:
            findings.append(
                AuditFinding(
                    code="missing_evidence_link",
                    item_id=item_id,
                    location=source,
                    message=f"{status} item {item_id} must link to {expected_report}",
                )
            )
            return status == "Done"
        if expected_report not in reviews:
            findings.append(
                AuditFinding(
                    code="missing_file",
                    item_id=item_id,
                    location=source,
                    message=f"linked evidence file {expected_report} is missing for {item_id}",
                )
            )
            return status == "Done"

    record = reviews.get(expected_report, {}).get(item_id)

    if status != "Done":
        if record is not None:
            if record.verdict == PASSING_VERDICT:
                findings.append(
                    AuditFinding(
                        code="premature_passing_verdict",
                        item_id=item_id,
                        location=record.source,
                        message=(
                            f"non-Done item {item_id} (status={status}) has passing verdict "
                            f"'{PASSING_VERDICT}' in {expected_report}"
                        ),
                    )
                )
            if expected_test != "-" and record.test_id != expected_test:
                findings.append(
                    AuditFinding(
                        code="mismatched_test_id",
                        item_id=item_id,
                        location=record.source,
                        message=(
                            f"review row for {item_id} has test {record.test_id!r}, "
                            f"expected {expected_test!r}"
                        ),
                    )
                )
        return False

    # status == "Done": strict independent-review enforcement.
    if record is None:
        findings.append(
            AuditFinding(
                code="missing_review_row",
                item_id=item_id,
                location=source,
                message=f"Done item {item_id} has no review row in {expected_report}",
            )
        )
        return True

    if expected_test != "-" and record.test_id != expected_test:
        findings.append(
            AuditFinding(
                code="mismatched_test_id",
                item_id=item_id,
                location=record.source,
                message=(
                    f"Done item {item_id} review row has test {record.test_id!r}, "
                    f"expected {expected_test!r}"
                ),
            )
        )

    if _is_placeholder(record.baseline):
        findings.append(
            AuditFinding(
                code="missing_baseline",
                item_id=item_id,
                location=record.source,
                message=f"Done item {item_id} has empty/placeholder baseline {record.baseline!r}",
            )
        )

    if _is_placeholder(record.artifact):
        findings.append(
            AuditFinding(
                code="missing_artifact",
                item_id=item_id,
                location=record.source,
                message=f"Done item {item_id} has empty/placeholder artifact {record.artifact!r}",
            )
        )

    if _is_placeholder(record.run_id):
        findings.append(
            AuditFinding(
                code="missing_run_id",
                item_id=item_id,
                location=record.source,
                message=f"Done item {item_id} has empty/placeholder runId {record.run_id!r}",
            )
        )

    if _is_placeholder(record.reviewer):
        findings.append(
            AuditFinding(
                code="missing_reviewer",
                item_id=item_id,
                location=record.source,
                message=f"Done item {item_id} has empty/placeholder independent reviewer {record.reviewer!r}",
            )
        )
    elif not _is_placeholder(owner):
        owner_key = owner.strip().casefold()
        reviewer_key = record.reviewer.strip().casefold()
        reviewer_tokens = {
            tok.strip().casefold()
            for tok in re.split(r"[,/;、+]+", record.reviewer)
            if tok.strip()
        }
        if reviewer_key == owner_key or owner_key in reviewer_tokens:
            findings.append(
                AuditFinding(
                    code="self_review",
                    item_id=item_id,
                    location=record.source,
                    message=(
                        f"Done item {item_id} reviewer {record.reviewer!r} is not distinct "
                        f"from owner {owner!r}"
                    ),
                )
            )

    if record.verdict != PASSING_VERDICT:
        findings.append(
            AuditFinding(
                code="non_passing_verdict",
                item_id=item_id,
                location=record.source,
                message=(
                    f"Done item {item_id} has non-passing verdict {record.verdict!r} "
                    f"(expected {PASSING_VERDICT!r})"
                ),
            )
        )

    return True


def _check_dependency_and_hierarchy_consistency(
    packages: tuple[PackageRecord, ...],
    units: tuple[UnitRecord, ...],
    children_by_parent: dict[str, list[UnitRecord]],
    findings: list[AuditFinding],
) -> None:
    status_by_id: dict[str, str] = {p.id: p.status for p in packages}
    status_by_id.update({u.id: u.status for u in units})

    for pkg in packages:
        if pkg.status == "Done":
            for child in children_by_parent.get(pkg.id, ()):
                if child.status != "Done":
                    findings.append(
                        AuditFinding(
                            code="unfinished_child",
                            item_id=pkg.id,
                            location=pkg.source,
                            message=f"Done package {pkg.id} has unfinished child {child.id} ({child.status})",
                        )
                    )
        if pkg.status in {"Ready", "Active", "Review", "Done"}:
            for dep in pkg.deps:
                if dep in status_by_id and status_by_id[dep] != "Done":
                    findings.append(
                        AuditFinding(
                            code="unfinished_prerequisite",
                            item_id=pkg.id,
                            location=pkg.source,
                            message=f"{pkg.status} package {pkg.id} has unfinished prerequisite {dep} ({status_by_id[dep]})",
                        )
                    )

    # SPEC-010 platform gate: TASK-010-13 cannot close before TASK-010-07 closes.
    if status_by_id.get("TASK-010-13") == "Done" and status_by_id.get("TASK-010-07") not in (None, "Done"):
        pkg13 = next(p for p in packages if p.id == "TASK-010-13")
        findings.append(
            AuditFinding(
                code="unfinished_prerequisite",
                item_id="TASK-010-13",
                location=pkg13.source,
                message=(
                    f"Done package TASK-010-13 cannot close before TASK-010-07 "
                    f"({status_by_id['TASK-010-07']})"
                ),
            )
        )

    for unit in units:
        parent_status = status_by_id.get(unit.parent)
        if unit.status in {"Active", "Review", "Done"} and parent_status == "Planned":
            findings.append(
                AuditFinding(
                    code="parent_not_started",
                    item_id=unit.id,
                    location=unit.source,
                    message=f"{unit.status} unit {unit.id} cannot progress while parent {unit.parent} is Planned",
                )
            )
        if unit.status == "Active" and parent_status in {"Blocked", "Review"}:
            findings.append(
                AuditFinding(
                    code="active_child_under_paused_parent",
                    item_id=unit.id,
                    location=unit.source,
                    message=f"Active unit {unit.id} under paused parent {unit.parent} ({parent_status})",
                )
            )
        if unit.status in {"Ready", "Active", "Review", "Done"}:
            for dep in unit.deps:
                if dep in status_by_id and status_by_id[dep] != "Done":
                    findings.append(
                        AuditFinding(
                            code="unfinished_prerequisite",
                            item_id=unit.id,
                            location=unit.source,
                            message=(
                                f"{unit.status} unit {unit.id} has unfinished prerequisite "
                                f"{dep} ({status_by_id[dep]})"
                            ),
                        )
                    )


def _summarize_open_items(
    packages: tuple[PackageRecord, ...],
    units: tuple[UnitRecord, ...],
    children_by_parent: dict[str, list[UnitRecord]],
    reviews: dict[str, dict[str, ReviewRecord]],
) -> tuple[tuple[OpenItemSummary, ...], tuple[OpenItemSummary, ...]]:
    status_by_id: dict[str, str] = {p.id: p.status for p in packages}
    status_by_id.update({u.id: u.status for u in units})

    # Build dependency graph where a package also depends on its children so
    # downstream items (e.g. LBAUDIT-01/02) trace transitively to open device units.
    graph: dict[str, list[str]] = {}
    for pkg in packages:
        graph[pkg.id] = list(pkg.deps) + [c.id for c in children_by_parent.get(pkg.id, ())]
    for unit in units:
        graph[unit.id] = list(unit.deps)

    unit_by_id = {u.id: u for u in units}
    open_device_unit_ids = {
        u.id for u in units if u.status != "Done" and not _is_placeholder(u.environment)
    }

    def transitive_device_blockers(start_id: str) -> tuple[str, ...]:
        visited: set[str] = set()
        stack = list(graph.get(start_id, ()))
        blockers: list[str] = []
        while stack:
            node = stack.pop()
            if node in visited or status_by_id.get(node) == "Done":
                continue
            visited.add(node)
            if node in open_device_unit_ids and node != start_id:
                blockers.append(node)
            stack.extend(graph.get(node, ()))
        # Preserve canonical work.md order for deterministic output.
        order = {u.id: idx for idx, u in enumerate(units)}
        return tuple(sorted(blockers, key=lambda item: order.get(item, 10**6)))

    open_packages: list[OpenItemSummary] = []
    for pkg in packages:
        if pkg.status == "Done":
            continue
        direct_open = tuple(
            dep for dep in pkg.deps if status_by_id.get(dep) != "Done"
        )
        open_children = tuple(
            c.id for c in children_by_parent.get(pkg.id, ()) if c.status != "Done"
        )
        combined_open = tuple(dict.fromkeys((*direct_open, *open_children)))
        dev_blockers = transitive_device_blockers(pkg.id)
        review = reviews.get(f"evidence/{pkg.id}.md", {}).get(pkg.id)
        category = "downstream-gated" if dev_blockers else "open"
        open_packages.append(
            OpenItemSummary(
                id=pkg.id,
                kind="package",
                parent=pkg.id,
                title=pkg.role,
                status=pkg.status,
                owner=pkg.owner,
                environment="-",
                category=category,
                open_prereqs=combined_open,
                transitive_device_blockers=dev_blockers,
                evidence=pkg.evidence,
                review_verdict=review.verdict if review else None,
            )
        )

    open_units: list[OpenItemSummary] = []
    for unit in units:
        if unit.status == "Done":
            continue
        open_prereqs = tuple(
            dep for dep in unit.deps if status_by_id.get(dep) != "Done"
        )
        dev_blockers = transitive_device_blockers(unit.id)
        if not _is_placeholder(unit.environment):
            category = "physical-device"
        elif dev_blockers:
            category = "downstream-gated"
        else:
            category = "open"
        review = reviews.get(f"evidence/{unit.parent}.md", {}).get(unit.id)
        open_units.append(
            OpenItemSummary(
                id=unit.id,
                kind="unit",
                parent=unit.parent,
                title=unit.title,
                status=unit.status,
                owner=unit.owner,
                environment=unit.environment,
                category=category,
                open_prereqs=open_prereqs,
                transitive_device_blockers=dev_blockers,
                evidence=unit.evidence,
                review_verdict=review.verdict if review else None,
            )
        )

    return tuple(open_packages), tuple(open_units)


def audit_lib_evidence(root: Path = ROOT, *, spec_dir: Path | None = None) -> AuditReport:
    """Audit SPEC-010 tasks, work items, and TASK-010-*.md evidence tables."""
    resolved_root = root.resolve()
    resolved_spec_dir = (resolved_root / SPEC_REL) if spec_dir is None else spec_dir.resolve()
    try:
        rel_spec = resolved_spec_dir.relative_to(resolved_root).as_posix().rstrip("/")
        rel_prefix = f"{rel_spec}/" if rel_spec else ""
    except ValueError:
        rel_prefix = ""

    findings: list[AuditFinding] = []
    group_to_package = _load_group_to_package(resolved_root, findings)
    fr_to_test = _load_fr_to_test(resolved_spec_dir, rel_prefix, findings)

    packages = _parse_packages(resolved_spec_dir, rel_prefix, fr_to_test, findings)
    packages_by_id = {p.id: p for p in packages}
    units = _parse_units(resolved_spec_dir, rel_prefix, packages_by_id, group_to_package, findings)

    children_by_parent: dict[str, list[UnitRecord]] = defaultdict(list)
    for unit in units:
        children_by_parent[unit.parent].append(unit)

    reviews = _parse_evidence_files(
        resolved_spec_dir, rel_prefix, packages_by_id, children_by_parent, findings
    )

    checked_done: list[str] = []
    for pkg in packages:
        if _verify_item_evidence(
            item_id=pkg.id,
            parent_id=pkg.id,
            status=pkg.status,
            owner=pkg.owner,
            evidence_cell=pkg.evidence,
            expected_test=pkg.test_id,
            source=pkg.source,
            reviews=reviews,
            findings=findings,
        ):
            checked_done.append(pkg.id)

    for unit in units:
        if _verify_item_evidence(
            item_id=unit.id,
            parent_id=unit.parent,
            status=unit.status,
            owner=unit.owner,
            evidence_cell=unit.evidence,
            expected_test=unit.test_id,
            source=unit.source,
            reviews=reviews,
            findings=findings,
        ):
            checked_done.append(unit.id)

    _check_dependency_and_hierarchy_consistency(packages, units, children_by_parent, findings)
    open_packages, open_units = _summarize_open_items(packages, units, children_by_parent, reviews)

    sorted_findings = tuple(
        sorted(findings, key=lambda f: (f.location, f.item_id, f.code, f.message))
    )

    return AuditReport(
        root=resolved_root.as_posix(),
        spec_dir=resolved_spec_dir.as_posix(),
        packages=packages,
        units=units,
        reviews=reviews,
        checked_done_items=tuple(checked_done),
        open_packages=open_packages,
        open_units=open_units,
        findings=sorted_findings,
    )


def _safe_print(text: str, *, stream=None, json_fallback_obj: object | None = None) -> None:
    target = sys.stdout if stream is None else stream
    try:
        print(text, file=target)
    except UnicodeEncodeError:
        if json_fallback_obj is not None:
            print(json.dumps(json_fallback_obj, ensure_ascii=True, indent=2), file=target)
            return
        encoding = getattr(target, "encoding", None) or "utf-8"
        print(text.encode(encoding, "backslashreplace").decode(encoding), file=target)


def main(argv: Iterable[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Read-only SPEC-010 evidence consistency auditor."
    )
    parser.add_argument(
        "--root",
        type=Path,
        default=ROOT,
        help="NovaEngine repository root (defaults to the repo containing this script).",
    )
    parser.add_argument(
        "--spec-dir",
        type=Path,
        default=None,
        help="Optional override for specs/010-library directory.",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        help="Emit machine-readable JSON output.",
    )
    args = parser.parse_args(list(argv) if argv is not None else None)

    report = audit_lib_evidence(args.root, spec_dir=args.spec_dir)
    if args.json:
        payload = report.to_dict()
        _safe_print(
            json.dumps(payload, ensure_ascii=False, indent=2),
            json_fallback_obj=payload,
        )
    else:
        _safe_print(report.format_text())
    return 0 if report.ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
