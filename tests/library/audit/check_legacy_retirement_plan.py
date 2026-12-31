"""SPEC-010 LBAUDIT-02 legacy retirement readiness scanner and cross-checker.

Pure-Python 3.11+ read-only pre-audit tool (stdlib only) that consumes
``inventory_legacy_callers.py``'s deterministic legacy caller inventory and
cross-checks every caller against:

  1. ``specs/010-library/spec.md`` — the 13 affected acceptance cases
     (``TEST-010-01`` .. ``TEST-010-13``) plus ``TEST-010-14`` (``FR-010-14``).
  2. ``specs/010-library/tasks.md`` — all 14 ``TASK-010-01`` .. ``TASK-010-14``
     package statuses, prerequisites, and evidence file presence.
  3. ``specs/010-library/work.md`` — all 39 ``LB*`` sub-item statuses and
     physical-device / hardware gates (``LBPORT-02/03/04``, ``LBSHIP-02/04/05``,
     ``LBAUDIT-01/02``).
  4. ``specs/010-library/research.md`` — the 4 retirement boundaries
     (``runtime_kernel_script``, ``builder_templates_shells``,
     ``probe_tools_bridges``, ``tests_verifiers_final_review``).

Emits a deterministic JSON or human-readable text retirement readiness report
with strict honesty guarantees:
  - ``retirementReady`` remains ``false`` until consumer migration, subpath
    relocation, all 13 affected acceptance baselines, hardware gates
    (``TASK-010-07`` & ``TASK-010-13``), and ``LBAUDIT-01`` all close.
  - Fails closed (``auditPassed: false``, exit 1) on any LIB surface leak,
    premature ``Done`` / false claim, missing acceptance case, tampered
    inventory JSON, duplicate JSON key, non-finite number, or symlink escape.

Post-retirement verification needs an independently pinned JSON index
{"schema": "nova.library.audit.retirement_reruns.v1", "cases": {
  "TEST-010-01": {"path": "01.json", "sha256": "..."}, ...}}.
Each file records testId, phase="post_retirement", manifestSha256,
inventoryChecklistSha256 (live post-removal inventory), command, output,
exitCode=0 and verdict="PASSED". The release dashboard separately verifies
the pinned manifest and all target reports. Never execute receipt commands.
"""
from __future__ import annotations

import argparse
from collections.abc import Sequence
from dataclasses import asdict, dataclass
import hashlib
import json
from pathlib import Path
import re
import stat
import sys
from typing import Any

sys.dont_write_bytecode = True

AUDIT_DIR = Path(__file__).resolve().parent
if str(AUDIT_DIR) not in sys.path:
    sys.path.insert(0, str(AUDIT_DIR))

import inventory_legacy_callers as inventory_mod

SCHEMA_VERSION = "nova.library.audit.legacy_retirement_plan.v1"
RERUN_SCHEMA = "nova.library.audit.retirement_reruns.v1"

AFFECTED_ACCEPTANCE_CASE_IDS: tuple[str, ...] = tuple(
    f"TEST-010-{idx:02d}" for idx in range(1, 14)
)
AUDIT_ACCEPTANCE_CASE_ID = "TEST-010-14"

WORK_PREFIX_TO_TASK_INDEX: dict[str, int] = {
    "LBBASE": 1,
    "LBFRAME": 2,
    "LBMOD": 3,
    "LBTYPE": 4,
    "LBWORLD": 5,
    "LBLANG": 6,
    "LBPORT": 7,
    "LBASSET": 8,
    "LBCOOK": 9,
    "LBRES": 10,
    "LBDEV": 11,
    "LBTRACE": 12,
    "LBSHIP": 13,
    "LBAUDIT": 14,
}

# Physical-device / hardware-gated SPEC-010 sub-items that cannot be waived by
# desktop or offline simulations.
PHYSICAL_HARDWARE_WORK_ITEMS: frozenset[str] = frozenset({
    "LBPORT-02",
    "LBPORT-03",
    "LBPORT-04",
    "LBSHIP-02",
    "LBSHIP-04",
    "LBSHIP-05",
})

REQUIRED_GATE_WORK_ITEMS: frozenset[str] = PHYSICAL_HARDWARE_WORK_ITEMS | frozenset({
    "LBAUDIT-01",
    "LBAUDIT-02",
})

# Legacy entry points whose retirement directly impacts each of the 13
# acceptance cases (TEST-010-01 .. TEST-010-13) per specs/010-library/research.md.
ACCEPTANCE_CASE_LEGACY_IMPACT: dict[str, tuple[str, ...]] = {
    "TEST-010-01": ("engine/runtime_2d/",),
    "TEST-010-02": ("engine/runtime_2d/",),
    "TEST-010-03": ("engine/runtime_2d/",),
    "TEST-010-04": ("engine/modules/dascript/", "engine/runtime_2d/"),
    "TEST-010-05": ("engine/runtime_2d/",),
    "TEST-010-06": ("engine/modules/dascript/", "engine/runtime_2d/"),
    "TEST-010-07": ("engine/modules/dascript/", "templates/web/", "templates/native/"),
    "TEST-010-08": ("engine/runtime_2d/",),
    "TEST-010-09": ("templates/web/", "templates/native/", "engine/runtime_2d/"),
    "TEST-010-10": ("engine/runtime_2d/",),
    "TEST-010-11": ("engine/runtime_2d/",),
    "TEST-010-12": ("engine/runtime_2d/",),
    "TEST-010-13": (
        "engine/runtime_2d/",
        "engine/modules/dascript/",
        "templates/web/",
        "templates/native/",
    ),
}

# Four retirement boundaries defined in specs/010-library/research.md
# ("退出旧入口前逐项核对").
RETIREMENT_BOUNDARIES: dict[str, dict[str, Any]] = {
    "runtime_kernel_script": {
        "title": "Kernel, Runtime2D, Legacy Simulation Loop & Script Bridge",
        "replacement_tasks": ("TASK-010-01", "TASK-010-02", "TASK-010-03", "TASK-010-05", "TASK-010-06"),
        "acceptance_cases": ("TEST-010-01", "TEST-010-02", "TEST-010-03", "TEST-010-05", "TEST-010-06"),
        "caller_domains": frozenset({
            "build_root",
            "engine_legacy_runtime_2d",
            "engine_legacy_dascript",
            "engine_other",
        }),
    },
    "builder_templates_shells": {
        "title": "Project Builder, Default Templates & Platform Shells",
        "replacement_tasks": ("TASK-010-09", "TASK-010-13"),
        "acceptance_cases": ("TEST-010-07", "TEST-010-09", "TEST-010-13"),
        "caller_domains": frozenset({
            "shell_windows",
            "shell_web",
            "shell_android",
            "shell_ios",
            "shell_headless",
            "template_legacy_web",
            "template_legacy_native",
            "template_legacy_platform",
            "tool_project_builder",
            "tool_binding_generator",
            "tool_shader_compiler",
        }),
    },
    "probe_tools_bridges": {
        "title": "Probe, Offline Tools & Runtime Bridges",
        "replacement_tasks": ("TASK-010-11", "TASK-010-12"),
        "acceptance_cases": ("TEST-010-11", "TEST-010-12"),
        "caller_domains": frozenset({
            "engine_ai_probe",
            "tool_qa_cli",
            "tool_asset_baker",
            "engine_bridge",
        }),
    },
    "tests_verifiers_final_review": {
        "title": "Legacy Tests, Build Verifiers & Final-Review Manifest",
        "replacement_tasks": ("TASK-010-14",),
        "acceptance_cases": AFFECTED_ACCEPTANCE_CASE_IDS,
        "caller_domains": frozenset({
            "test_final_review",
            "test_legacy_dascript",
            "test_legacy_historical",
            "test_legacy_other",
            "test_legacy_platform",
            "test_legacy_presentation",
            "test_legacy_web_host",
            "test_evidence_doc",
        }),
    },
}

_DOMAIN_TO_BOUNDARY: dict[str, str] = {
    domain: boundary_id
    for boundary_id, meta in RETIREMENT_BOUNDARIES.items()
    for domain in meta["caller_domains"]
}

_FENCE_RE = re.compile(r"^(`{3,}|~{3,})(.*)$")
_MD_LINK_RE = re.compile(r"\[[^\]]*\]\(([^)\s]+)\)")
_VALID_STATES: frozenset[str] = frozenset({"Planned", "Ready", "Active", "Review", "Blocked", "Done"})


@dataclass(frozen=True)
class IntegrityFinding:
    rule: str
    severity: str
    file: str
    message: str
    evidence: str = ""

    def format(self) -> str:
        suffix = f" ({self.evidence})" if self.evidence else ""
        return f"[{self.severity.upper()}/{self.rule}] {self.file}: {self.message}{suffix}"

    def to_dict(self) -> dict[str, object]:
        return asdict(self)


# ---------------------------------------------------------------------------
# Path safety & strict JSON / Markdown parsing helpers
# ---------------------------------------------------------------------------


def _is_symlink_or_reparse(path: Path) -> bool:
    try:
        st = path.lstat()
    except OSError:
        return False
    if stat.S_ISLNK(st.st_mode):
        return True
    attrs = getattr(st, "st_file_attributes", 0)
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x0400)
    return bool(reparse_flag and (attrs & reparse_flag))


def _check_plain_under_root(root: Path, rel_path: str) -> tuple[Path | None, str]:
    norm = rel_path.replace("\\", "/")
    if not norm or ":" in norm or Path(norm).is_absolute() or ".." in Path(norm).parts:
        return None, f"unsafe relative path: {rel_path!r}"
    cur = root
    for part in Path(norm).parts:
        cur = cur / part
        if _is_symlink_or_reparse(cur):
            return None, f"symlink or reparse point rejected: {norm}"
    try:
        cur.resolve().relative_to(root.resolve())
    except (ValueError, OSError):
        return None, f"resolved path escapes root: {norm}"
    return cur, ""


def _read_repo_text(
    root: Path,
    rel_path: str,
    findings: list[IntegrityFinding],
) -> str | None:
    target, err = _check_plain_under_root(root, rel_path)
    if target is None:
        findings.append(
            IntegrityFinding(
                rule="unsafe_path",
                severity="error",
                file=rel_path,
                message=err,
                evidence=rel_path,
            )
        )
        return None
    if not target.is_file():
        findings.append(
            IntegrityFinding(
                rule="missing_spec_file",
                severity="error",
                file=rel_path,
                message="required SPEC-010 specification file is missing",
                evidence=rel_path,
            )
        )
        return None
    try:
        return target.read_text(encoding="utf-8-sig")
    except (UnicodeError, OSError) as exc:
        findings.append(
            IntegrityFinding(
                rule="unreadable_spec_file",
                severity="error",
                file=rel_path,
                message=f"failed to read UTF-8 spec file ({type(exc).__name__})",
                evidence=rel_path,
            )
        )
        return None


def _strict_json_pairs(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for key, val in pairs:
        if key in out:
            raise ValueError(f"duplicate JSON key: {key!r}")
        out[key] = val
    return out


def _reject_non_finite(token: str) -> Any:
    raise ValueError(f"non-finite JSON numeric constant forbidden: {token!r}")


def load_inventory_json(path: Path) -> dict[str, Any]:
    """Load and cryptographically verify a pre-generated inventory_legacy_callers JSON file."""
    if _is_symlink_or_reparse(path):
        raise ValueError(f"symlink or reparse point rejected: {path}")
    raw = path.read_text(encoding="utf-8")
    data = json.loads(
        raw,
        object_pairs_hook=_strict_json_pairs,
        parse_constant=_reject_non_finite,
    )
    if not isinstance(data, dict):
        raise ValueError("inventory JSON top-level value must be an object")
    if data.get("schema") != inventory_mod.SCHEMA_VERSION:
        raise ValueError(
            f"unexpected inventory schema: {data.get('schema')!r} "
            f"(expected {inventory_mod.SCHEMA_VERSION!r})"
        )
    claimed_sha = data.get("checklist_sha256")
    if not isinstance(claimed_sha, str) or not re.fullmatch(r"[0-9a-f]{64}", claimed_sha):
        raise ValueError("inventory JSON missing valid 64-hex checklist_sha256")
    verify_copy = {k: v for k, v in data.items() if k != "checklist_sha256"}
    canonical = json.dumps(
        verify_copy, sort_keys=True, separators=(",", ":"), ensure_ascii=False
    ).encode("utf-8")
    actual_sha = hashlib.sha256(canonical).hexdigest()
    if actual_sha != claimed_sha:
        raise ValueError(
            f"inventory checklist_sha256 mismatch: expected {actual_sha}, got {claimed_sha}"
        )
    return data


def _iter_markdown_table_rows(body: str, first_header: str, expected_cols: int) -> list[list[str]]:
    """Parse prose Markdown pipe table rows starting at header cell `first_header`."""
    rows: list[list[str]] = []
    in_fence = False
    fence_ch = ""
    fence_len = 0
    started = False

    for raw_line in body.splitlines():
        stripped_left = raw_line.lstrip(" ")
        if len(raw_line) - len(stripped_left) <= 3:
            fm = _FENCE_RE.match(stripped_left)
            if fm:
                marker = fm.group(1)
                rest = fm.group(2)
                if not in_fence:
                    if marker[0] == "~" or "`" not in rest:
                        in_fence = True
                        fence_ch = marker[0]
                        fence_len = len(marker)
                        continue
                elif marker[0] == fence_ch and len(marker) >= fence_len and not rest.strip():
                    in_fence = False
                    continue
        if in_fence:
            continue

        line = raw_line.strip()
        if not line.startswith("|"):
            if started:
                break
            continue
        if not line.endswith("|"):
            continue
        cells = [c.strip() for c in line.strip("|").split("|")]
        if not started:
            if cells and cells[0] == first_header and len(cells) == expected_cols:
                started = True
            continue
        if len(cells) != expected_cols:
            continue
        if all(re.fullmatch(r":?-+:?", c) for c in cells):
            continue
        rows.append(cells)

    return rows


# ---------------------------------------------------------------------------
# Spec / Tasks / Work parsing
# ---------------------------------------------------------------------------


def _parse_spec_cases(
    root: Path,
    findings: list[IntegrityFinding],
) -> dict[str, dict[str, Any]]:
    rel = "specs/010-library/spec.md"
    body = _read_repo_text(root, rel, findings)
    if body is None:
        return {}
    cases: dict[str, dict[str, Any]] = {}
    for cells in _iter_markdown_table_rows(body, "需求项", 8):
        fr_id, prd, adr, exp, test_id, given, when, then = cells
        cases[test_id] = {
            "testId": test_id,
            "frId": fr_id,
            "prd": prd,
            "adr": adr,
            "experiment": exp,
            "given": given,
            "when": when,
            "then": then,
        }
    return cases


def _parse_tasks_table(
    root: Path,
    findings: list[IntegrityFinding],
) -> dict[str, dict[str, Any]]:
    rel = "specs/010-library/tasks.md"
    body = _read_repo_text(root, rel, findings)
    if body is None:
        return {}
    tasks: dict[str, dict[str, Any]] = {}
    for cells in _iter_markdown_table_rows(body, "任务", 8):
        task_id, fr_id, deps_raw, role, scope_raw, status, owner, evidence_cell = cells
        deps = [] if deps_raw == "-" else [d.strip() for d in deps_raw.split(",") if d.strip()]
        m_link = _MD_LINK_RE.search(evidence_cell)
        evidence_rel = f"specs/010-library/{m_link.group(1)}" if m_link else None
        tasks[task_id] = {
            "taskId": task_id,
            "frId": fr_id,
            "dependencies": deps,
            "role": role,
            "scope": [s.strip() for s in scope_raw.split(",") if s.strip()],
            "status": status,
            "owner": owner,
            "evidenceFile": evidence_rel,
        }
    return tasks


def _parse_work_table(
    root: Path,
    findings: list[IntegrityFinding],
) -> dict[str, dict[str, Any]]:
    rel = "specs/010-library/work.md"
    body = _read_repo_text(root, rel, findings)
    if body is None:
        return {}
    items: dict[str, dict[str, Any]] = {}
    for cells in _iter_markdown_table_rows(body, "子项", 10):
        item_id, title, deps_raw, normal, negative, size, env, status, owner, evidence_cell = cells
        prefix = item_id.split("-")[0]
        task_idx = WORK_PREFIX_TO_TASK_INDEX.get(prefix)
        parent_task = f"TASK-010-{task_idx:02d}" if task_idx is not None else "UNKNOWN"
        m_link = _MD_LINK_RE.search(evidence_cell)
        evidence_rel = f"specs/010-library/{m_link.group(1)}" if m_link else None
        items[item_id] = {
            "id": item_id,
            "title": title,
            "parentTask": parent_task,
            "dependencies": [] if deps_raw == "-" else [d.strip() for d in deps_raw.split(",") if d.strip()],
            "environment": env,
            "status": status,
            "owner": owner,
            "evidenceFile": evidence_rel,
            "physicalHardwareGate": item_id in PHYSICAL_HARDWARE_WORK_ITEMS,
        }
    return items


# ---------------------------------------------------------------------------
# Retirement readiness analysis
# ---------------------------------------------------------------------------


def _map_caller_to_boundary(caller: dict[str, Any]) -> str | None:
    if caller.get("replacement_status") == "violation_lib_leak":
        return "lib_surface_violation"
    domain = caller.get("caller_domain", "")
    if domain in _DOMAIN_TO_BOUNDARY:
        return _DOMAIN_TO_BOUNDARY[domain]
    if domain.startswith("shell_"):
        return "builder_templates_shells"
    if domain.startswith("template_"):
        return "builder_templates_shells"
    if domain.startswith("tool_"):
        return "builder_templates_shells"
    if domain.startswith("test_"):
        return "tests_verifiers_final_review"
    if domain.startswith("engine_"):
        return "runtime_kernel_script"
    return None


def _read_pinned_json(path: Path, digest: str) -> dict[str, Any]:
    if not isinstance(digest, str) or not re.fullmatch("[0-9a-f]{64}", digest):
        raise ValueError(f"missing or invalid SHA-256 for {path}")
    if any(_is_symlink_or_reparse(p) for p in (path, *path.absolute().parents)) or not path.is_file():
        raise ValueError(f"expected a regular file without symlink or reparse points: {path}")
    raw = path.read_bytes()
    if hashlib.sha256(raw).hexdigest() != digest:
        raise ValueError(f"SHA-256 mismatch for {path}")
    value = json.loads(raw.decode("utf-8"), object_pairs_hook=_strict_json_pairs,
                       parse_constant=_reject_non_finite)
    if not isinstance(value, dict):
        raise ValueError(f"expected an object in {path}")
    return value


def _verify_reruns(path: Path, pin: str, manifest_pin: str, inventory_pin: str) -> dict[str, str]:
    if not re.fullmatch("[0-9a-f]{64}", manifest_pin):
        raise ValueError("expected release manifest SHA-256")
    index = _read_pinned_json(path, pin)
    cases = index.get("cases")
    if (index.get("schema") != RERUN_SCHEMA or not isinstance(cases, dict)
            or set(cases) != set(AFFECTED_ACCEPTANCE_CASE_IDS)):
        raise ValueError("rerun index must cover exactly TEST-010-01 through TEST-010-13")
    verified = {}
    for test_id in AFFECTED_ACCEPTANCE_CASE_IDS:
        row = cases[test_id]
        if not isinstance(row, dict) or not isinstance(row.get("path"), str):
            raise ValueError(f"{test_id}: missing receipt path")
        report_path, error = _check_plain_under_root(path.parent, row["path"])
        if report_path is None:
            raise ValueError(f"{test_id}: {error}")
        receipt = _read_pinned_json(report_path, row.get("sha256", ""))
        if (receipt.get("testId") != test_id or receipt.get("phase") != "post_retirement"
                or receipt.get("manifestSha256") != manifest_pin
                or receipt.get("inventoryChecklistSha256") != inventory_pin
                or receipt.get("verdict") != "PASSED"
                or type(receipt.get("exitCode")) is not int or receipt["exitCode"] != 0
                or not all(isinstance(receipt.get(key), str) and receipt[key].strip()
                           for key in ("command", "output"))):
            raise ValueError(f"{test_id}: wrong run identity, incomplete or failed receipt")
        verified[test_id] = row["sha256"]
    return verified


def analyze_retirement_readiness(
    repo_root: Path,
    *,
    inventory_data: dict[str, Any] | None = None,
    reruns: Path | None = None,
    reruns_pin: str | None = None,
    manifest_pin: str | None = None,
) -> dict[str, Any]:
    """Run the LBAUDIT-02 retirement readiness cross-check against repo_root."""
    root = Path(repo_root).resolve()
    findings: list[IntegrityFinding] = []

    if not root.exists() or not root.is_dir():
        findings.append(
            IntegrityFinding(
                rule="missing_repo_root",
                severity="error",
                file=str(repo_root),
                message="repository root does not exist or is not a directory",
            )
        )
        return _finalize_report(
            root=root,
            inventory=None,
            findings=findings,
            acceptance_cases=[],
            boundaries={},
            legacy_entries=[],
            blockers={},
            work_items={},
            tasks={},
        )

    # 1. Obtain legacy caller inventory (live scan or verified pre-computed JSON).
    if inventory_data is None:
        inventory = inventory_mod.scan_repository(root, include_self_internal=True)
    else:
        inventory = inventory_data

    # 2. Parse SPEC-010 spec.md, tasks.md, work.md, and verify research.md exists.
    spec_cases = _parse_spec_cases(root, findings)
    tasks = _parse_tasks_table(root, findings)
    work_items = _parse_work_table(root, findings)
    _read_repo_text(root, "specs/010-library/research.md", findings)

    # Verify all 13 affected acceptance cases + TEST-010-14 are declared in spec.md.
    for req_test in (*AFFECTED_ACCEPTANCE_CASE_IDS, AUDIT_ACCEPTANCE_CASE_ID):
        if req_test not in spec_cases:
            findings.append(
                IntegrityFinding(
                    rule="missing_acceptance_case",
                    severity="error",
                    file="specs/010-library/spec.md",
                    message=f"required acceptance case {req_test} missing from spec.md",
                    evidence=req_test,
                )
            )

    # Verify all 14 TASK-010-01..14 exist and validate status/evidence integrity.
    work_by_task: dict[str, list[dict[str, Any]]] = {}
    for w_item in work_items.values():
        work_by_task.setdefault(w_item["parentTask"], []).append(w_item)
        if w_item["status"] not in _VALID_STATES:
            findings.append(
                IntegrityFinding(
                    rule="invalid_work_status",
                    severity="error",
                    file="specs/010-library/work.md",
                    message=f"invalid status {w_item['status']!r} on {w_item['id']}",
                    evidence=w_item["id"],
                )
            )

    for req_work_id in sorted(REQUIRED_GATE_WORK_ITEMS):
        if req_work_id not in work_items:
            findings.append(
                IntegrityFinding(
                    rule="missing_gate_work_item",
                    severity="error",
                    file="specs/010-library/work.md",
                    message=f"required hardware/audit gate work item {req_work_id} missing from work.md",
                    evidence=req_work_id,
                )
            )

    for idx in range(1, 15):
        task_id = f"TASK-010-{idx:02d}"
        task = tasks.get(task_id)
        if task is None:
            findings.append(
                IntegrityFinding(
                    rule="missing_task_row",
                    severity="error",
                    file="specs/010-library/tasks.md",
                    message=f"required task {task_id} missing from tasks.md",
                    evidence=task_id,
                )
            )
            continue

        if task["status"] not in _VALID_STATES:
            findings.append(
                IntegrityFinding(
                    rule="invalid_task_status",
                    severity="error",
                    file="specs/010-library/tasks.md",
                    message=f"invalid status {task['status']!r} on {task_id}",
                    evidence=task_id,
                )
            )

        ev_rel = task["evidenceFile"]
        ev_exists = False
        if ev_rel:
            ev_path, ev_err = _check_plain_under_root(root, ev_rel)
            if ev_path is not None and ev_path.is_file():
                ev_exists = True
            elif ev_err:
                findings.append(
                    IntegrityFinding(
                        rule="unsafe_evidence_link",
                        severity="error",
                        file="specs/010-library/tasks.md",
                        message=ev_err,
                        evidence=f"{task_id} -> {ev_rel}",
                    )
                )
        task["evidencePresent"] = ev_exists

        children = sorted(work_by_task.get(task_id, []), key=lambda x: x["id"])
        open_children = [c for c in children if c["status"] != "Done"]

        if task["status"] == "Done":
            if not ev_exists:
                findings.append(
                    IntegrityFinding(
                        rule="premature_task_closure",
                        severity="error",
                        file="specs/010-library/tasks.md",
                        message=f"{task_id} marked Done without existing evidence file",
                        evidence=ev_rel or "(none)",
                    )
                )
            if open_children:
                findings.append(
                    IntegrityFinding(
                        rule="premature_task_closure",
                        severity="error",
                        file="specs/010-library/tasks.md",
                        message=(
                            f"{task_id} marked Done while child work item(s) remain open: "
                            + ", ".join(f"{c['id']}:{c['status']}" for c in open_children)
                        ),
                        evidence=task_id,
                    )
                )

    # 3. Audit inventory callers: zero LIB leaks, boundary mapping, migration & relocation tracking.
    inv_summary = inventory.get("summary", {})
    all_callers: list[dict[str, Any]] = inventory.get("callers", [])
    external_callers = [c for c in all_callers if c.get("caller_scope") == "external_caller"]

    lib_leak_paths = sorted(
        c["path"] for c in all_callers if c.get("replacement_status") == "violation_lib_leak"
    )
    for leak_path in lib_leak_paths:
        findings.append(
            IntegrityFinding(
                rule="lib_surface_legacy_leak",
                severity="error",
                file=leak_path,
                message="SPEC-010 LIB protected directory references a legacy production entry point",
                evidence=leak_path,
            )
        )

    boundary_stats: dict[str, dict[str, Any]] = {}
    for b_id, b_meta in RETIREMENT_BOUNDARIES.items():
        boundary_stats[b_id] = {
            "boundaryId": b_id,
            "title": b_meta["title"],
            "replacementTasks": list(b_meta["replacement_tasks"]),
            "acceptanceCases": list(b_meta["acceptance_cases"]),
            "externalCallerCount": 0,
            "readyToRetireCount": 0,
            "historicalRetainCount": 0,
            "inProgressCount": 0,
            "missingReplacementCount": 0,
            "relocationRequiredCount": 0,
            "legacyEntriesReferenced": set(),
            "missingReplacementPaths": set(),
            "blockingSpec010Items": set(),
        }

    unmigrated_external_count = 0
    relocation_required_paths: list[str] = []
    missing_replacement_paths: set[str] = set()
    caller_count_by_item: dict[str, int] = {}
    unmigrated_by_item: dict[str, int] = {}

    for caller in external_callers:
        status = caller.get("replacement_status", "unknown")
        b_id = _map_caller_to_boundary(caller)
        if b_id is None:
            findings.append(
                IntegrityFinding(
                    rule="unmapped_caller_domain",
                    severity="error",
                    file=caller.get("path", "<unknown>"),
                    message=f"external caller domain {caller.get('caller_domain')!r} has no retirement boundary mapping",
                    evidence=caller.get("path", ""),
                )
            )
            continue

        if status != "historical_baseline_retain" and not caller.get("replacement_paths"):
            findings.append(
                IntegrityFinding(
                    rule="missing_replacement_mapping",
                    severity="error",
                    file=caller.get("path", "<unknown>"),
                    message="non-historical external caller has no declared SPEC-010 replacement path",
                    evidence=caller.get("path", ""),
                )
            )

        if b_id in boundary_stats:
            st = boundary_stats[b_id]
            st["externalCallerCount"] += 1
            st["legacyEntriesReferenced"].update(caller.get("legacy_entries", []))
            st["missingReplacementPaths"].update(caller.get("replacement_paths_missing", []))
            st["blockingSpec010Items"].update(caller.get("blocking_spec010_items", []))
            if status == "replaced_ready_to_retire":
                st["readyToRetireCount"] += 1
            elif status == "historical_baseline_retain":
                st["historicalRetainCount"] += 1
            elif status == "replacement_in_progress":
                st["inProgressCount"] += 1
            elif status == "replacement_missing":
                st["missingReplacementCount"] += 1
            if caller.get("needs_subpath_relocation"):
                st["relocationRequiredCount"] += 1

        if status not in ("replaced_ready_to_retire", "historical_baseline_retain"):
            unmigrated_external_count += 1
        if caller.get("needs_subpath_relocation"):
            relocation_required_paths.append(caller["path"])
        missing_replacement_paths.update(caller.get("replacement_paths_missing", []))

        for item_id in caller.get("spec010_items", []):
            caller_count_by_item[item_id] = caller_count_by_item.get(item_id, 0) + 1
            if status not in ("replaced_ready_to_retire", "historical_baseline_retain"):
                unmigrated_by_item[item_id] = unmigrated_by_item.get(item_id, 0) + 1

    # Finalize boundary dicts deterministically.
    finalized_boundaries: dict[str, dict[str, Any]] = {}
    for b_id in sorted(boundary_stats):
        st = boundary_stats[b_id]
        blockers_sorted = sorted(st["blockingSpec010Items"])
        missing_sorted = sorted(st["missingReplacementPaths"])
        open_repl_tasks = [
            f"{t}:{tasks.get(t, {}).get('status', 'Missing')}"
            for t in st["replacementTasks"]
            if tasks.get(t, {}).get("status") != "Done"
        ]
        boundary_ready = (
            st["inProgressCount"] == 0
            and st["missingReplacementCount"] == 0
            and st["relocationRequiredCount"] == 0
            and not blockers_sorted
            and not missing_sorted
            and not open_repl_tasks
        )
        finalized_boundaries[b_id] = {
            "boundaryId": st["boundaryId"],
            "title": st["title"],
            "replacementTasks": st["replacementTasks"],
            "openReplacementTasks": open_repl_tasks,
            "acceptanceCases": st["acceptanceCases"],
            "externalCallerCount": st["externalCallerCount"],
            "readyToRetireCount": st["readyToRetireCount"],
            "historicalRetainCount": st["historicalRetainCount"],
            "inProgressCount": st["inProgressCount"],
            "missingReplacementCount": st["missingReplacementCount"],
            "relocationRequiredCount": st["relocationRequiredCount"],
            "legacyEntriesReferenced": sorted(st["legacyEntriesReferenced"]),
            "missingReplacementPaths": missing_sorted,
            "blockingSpec010Items": blockers_sorted,
            "boundaryReady": boundary_ready,
        }

    # 4. Build the 13 affected acceptance cases matrix (TEST-010-01 .. TEST-010-13).
    legacy_entries_raw = inventory.get("legacy_entry_points", [])
    any_legacy_on_disk = any(row.get("exists_on_disk", False) for row in legacy_entries_raw)

    lbaudit_01 = work_items.get("LBAUDIT-01", {})
    lbaudit_02 = work_items.get("LBAUDIT-02", {})
    task_14 = tasks.get("TASK-010-14", {})

    acceptance_cases: list[dict[str, Any]] = []
    for idx in range(1, 14):
        test_id = f"TEST-010-{idx:02d}"
        fr_id = f"FR-010-{idx:02d}"
        task_id = f"TASK-010-{idx:02d}"
        task_row = tasks.get(task_id, {})
        children = sorted(work_by_task.get(task_id, []), key=lambda x: x["id"])
        open_children = [
            f"{c['id']}:{c['status']}" for c in children if c["status"] != "Done"
        ]
        hw_open = [
            f"{c['id']}:{c['status']} ({c['environment']})"
            for c in children
            if c["status"] != "Done" and c["physicalHardwareGate"]
        ]

        mapped_ext = sum(caller_count_by_item.get(c["id"], 0) for c in children)
        mapped_unmigrated = sum(unmigrated_by_item.get(c["id"], 0) for c in children)
        ev_present = bool(task_row.get("evidencePresent", False))

        if task_row.get("status") == "Done" and not open_children and ev_present:
            baseline_status = "done_pre_retirement"
        elif hw_open:
            baseline_status = "blocked_on_hardware_gates"
        else:
            baseline_status = "incomplete"

        if baseline_status != "done_pre_retirement":
            post_rerun = "blocked_baseline_incomplete"
        elif any_legacy_on_disk:
            post_rerun = "not_run_legacy_entries_still_present"
        else:
            post_rerun = "pending_lbaudit_02_rerun"

        acceptance_cases.append({
            "testId": test_id,
            "frId": fr_id,
            "taskId": task_id,
            "taskStatus": task_row.get("status", "Missing"),
            "evidenceFile": task_row.get("evidenceFile"),
            "evidencePresent": ev_present,
            "workItems": [
                {
                    "id": c["id"],
                    "status": c["status"],
                    "environment": c["environment"],
                    "physicalHardwareGate": c["physicalHardwareGate"],
                }
                for c in children
            ],
            "openWorkItems": open_children,
            "hardwareBlockers": hw_open,
            "affectedLegacyEntries": list(ACCEPTANCE_CASE_LEGACY_IMPACT[test_id]),
            "mappedExternalCallerCount": mapped_ext,
            "mappedUnmigratedCallerCount": mapped_unmigrated,
            "baselineStatus": baseline_status,
            "postRetirementRerunStatus": post_rerun,
        })

    # 5. Compute global hardware, audit, and consumer-migration blockers.
    hardware_blockers = sorted(
        f"{w['id']}:{w['status']} ({w['environment']})"
        for w in work_items.values()
        if w["physicalHardwareGate"] and w["status"] != "Done"
    )
    audit_gate_blockers = sorted(
        f"{wid}:{work_items[wid]['status']}"
        for wid in ("LBAUDIT-01", "LBAUDIT-02")
        if wid in work_items and work_items[wid]["status"] != "Done"
    )
    open_packages = sorted(
        f"{t['taskId']}:{t['status']}"
        for t in tasks.values()
        if t["status"] != "Done"
    )

    # 6. Anti-false-claim checks on TASK-010-14 / LBAUDIT-02!
    task_07_status = tasks.get("TASK-010-07", {}).get("status", "Missing")
    task_13_status = tasks.get("TASK-010-13", {}).get("status", "Missing")
    prereqs_07_13_done = task_07_status == "Done" and task_13_status == "Done"

    if task_14.get("status") in ("Active", "Review", "Done") and not prereqs_07_13_done:
        findings.append(
            IntegrityFinding(
                rule="premature_lbaudit_closure",
                severity="error",
                file="specs/010-library/tasks.md",
                message=(
                    f"TASK-010-14 cannot be {task_14.get('status')} while prerequisites "
                    f"TASK-010-07 ({task_07_status}) or TASK-010-13 ({task_13_status}) are not Done"
                ),
                evidence=f"TASK-010-14:{task_14.get('status')}",
            )
        )

    if lbaudit_02.get("status") == "Done" and (
        not prereqs_07_13_done
        or hardware_blockers
        or lbaudit_01.get("status") != "Done"
        or unmigrated_external_count > 0
        or relocation_required_paths
        or missing_replacement_paths
    ):
        findings.append(
            IntegrityFinding(
                rule="premature_lbaudit_closure",
                severity="error",
                file="specs/010-library/work.md",
                message="LBAUDIT-02 marked Done while hardware gates, LBAUDIT-01, or consumer migrations remain open",
                evidence="LBAUDIT-02:Done",
            )
        )

    if inv_summary.get("all_legacy_entries_ready_to_retire") and (
        hardware_blockers or unmigrated_external_count > 0 or relocation_required_paths
    ):
        findings.append(
            IntegrityFinding(
                rule="inventory_readiness_contradiction",
                severity="error",
                file="tests/library/audit/inventory_legacy_callers.py",
                message="inventory reports all_legacy_entries_ready_to_retire=true despite open blockers",
            )
        )

    blockers = {
        "hardwareGates": hardware_blockers,
        "auditGates": audit_gate_blockers,
        "openPackages": open_packages,
        "consumerMigrationCallerCount": unmigrated_external_count,
        "subpathRelocationCallerCount": len(relocation_required_paths),
        "subpathRelocationPaths": sorted(relocation_required_paths),
        "missingReplacementPaths": sorted(missing_replacement_paths),
        "libLeakPaths": lib_leak_paths,
        "legacyEntriesStillOnDisk": sorted(
            row["entry_point"] for row in legacy_entries_raw if row.get("exists_on_disk")
        ),
    }

    if any(arg is not None for arg in (reruns, reruns_pin, manifest_pin)):
        try:
            if reruns is None or not reruns_pin or not manifest_pin or inventory_data is not None:
                raise ValueError("require --reruns, --reruns-pin, --manifest-pin and a live inventory")
            for entry in inventory_mod.LEGACY_ENTRY_POINTS:
                candidate, error = _check_plain_under_root(root, entry)
                if candidate is None or candidate.exists():
                    raise ValueError(error or f"legacy entry still present: {entry}")
            if (findings or audit_gate_blockers or open_packages or hardware_blockers
                    or unmigrated_external_count or relocation_required_paths or missing_replacement_paths
                    or not inv_summary.get("all_legacy_entries_ready_to_retire")
                    or any(c["baselineStatus"] != "done_pre_retirement" for c in acceptance_cases)):
                raise ValueError("post-retirement verification requires closed migration and audit gates")
            # Validate the entire set before marking even one case verified.
            receipts = _verify_reruns(reruns, reruns_pin, manifest_pin, inventory["checklist_sha256"])
            for case in acceptance_cases:
                case["postRetirementRerunStatus"] = "verified_post_retirement"
                case["receiptSha256"] = receipts[case["testId"]]
        except (ValueError, OSError, RuntimeError) as exc:
            findings.append(IntegrityFinding("invalid_retirement_reruns", "error", str(reruns), str(exc)))

    return _finalize_report(
        root=root,
        inventory=inventory,
        findings=findings,
        acceptance_cases=acceptance_cases,
        boundaries=finalized_boundaries,
        legacy_entries=legacy_entries_raw,
        blockers=blockers,
        work_items=work_items,
        tasks=tasks,
        reruns_pin=reruns_pin,
        manifest_pin=manifest_pin,
    )


def _finalize_report(
    *,
    root: Path,
    inventory: dict[str, Any] | None,
    findings: list[IntegrityFinding],
    acceptance_cases: list[dict[str, Any]],
    boundaries: dict[str, dict[str, Any]],
    legacy_entries: list[dict[str, Any]],
    blockers: dict[str, Any],
    work_items: dict[str, dict[str, Any]],
    tasks: dict[str, dict[str, Any]],
    reruns_pin: str | None = None,
    manifest_pin: str | None = None,
) -> dict[str, Any]:
    findings.sort(key=lambda f: (f.severity, f.rule, f.file, f.evidence, f.message))
    audit_passed = len(findings) == 0

    all_13_baselines_done = (
        len(acceptance_cases) == 13
        and all(c["baselineStatus"] == "done_pre_retirement" for c in acceptance_cases)
    )
    lbaudit_01_done = work_items.get("LBAUDIT-01", {}).get("status") == "Done"
    task_07_done = tasks.get("TASK-010-07", {}).get("status") == "Done"
    task_13_done = tasks.get("TASK-010-13", {}).get("status") == "Done"

    retirement_ready = (
        audit_passed
        and all_13_baselines_done
        and task_07_done
        and task_13_done
        and lbaudit_01_done
        and not blockers.get("hardwareGates")
        and blockers.get("consumerMigrationCallerCount", 1) == 0
        and blockers.get("subpathRelocationCallerCount", 1) == 0
        and not blockers.get("missingReplacementPaths")
        and not blockers.get("libLeakPaths")
    )

    if not audit_passed:
        verdict = "AUDIT_FAILED"
    elif retirement_ready:
        verdict = "READY_FOR_RETIREMENT"
    else:
        verdict = "BLOCKED_PRE_RETIREMENT"

    inv_summary = inventory.get("summary", {}) if inventory else {}
    baseline_done_count = sum(1 for c in acceptance_cases if c["baselineStatus"] == "done_pre_retirement")
    baseline_hw_blocked_count = sum(
        1 for c in acceptance_cases if c["baselineStatus"] == "blocked_on_hardware_gates"
    )
    post_rerun_done_count = sum(
        1 for c in acceptance_cases if c["postRetirementRerunStatus"] == "verified_post_retirement"
    )

    report: dict[str, Any] = {
        "schema": SCHEMA_VERSION,
        "inventorySchema": inventory.get("schema") if inventory else None,
        "inventoryChecklistSha256": inventory.get("checklist_sha256") if inventory else None,
        "auditPassed": audit_passed,
        "retirementReady": retirement_ready,
        "postRetirementVerified": retirement_ready and post_rerun_done_count == 13,
        "rerunsSha256": reruns_pin if post_rerun_done_count == 13 else None,
        "manifestSha256": manifest_pin if post_rerun_done_count == 13 else None,
        "verdict": verdict,
        "summary": {
            "scannedTextFiles": inv_summary.get("scanned_text_files", 0),
            "totalMatchedCallerFiles": inv_summary.get("total_matched_files", 0),
            "externalCallerCount": inv_summary.get("scope_counts", {}).get("external_caller", 0),
            "crossLegacyCallerCount": inv_summary.get("scope_counts", {}).get("cross_legacy", 0),
            "selfInternalFileCount": inv_summary.get("scope_counts", {}).get("self_internal", 0),
            "libLeakCount": len(blockers.get("libLeakPaths", [])),
            "affectedAcceptanceCaseTotal": len(acceptance_cases),
            "affectedAcceptanceBaselineDone": baseline_done_count,
            "affectedAcceptanceHardwareBlocked": baseline_hw_blocked_count,
            "affectedAcceptancePostRetirementVerified": post_rerun_done_count,
            "hardwareBlockerCount": len(blockers.get("hardwareGates", [])),
            "consumerMigrationCallerCount": blockers.get("consumerMigrationCallerCount", 0),
            "subpathRelocationCallerCount": blockers.get("subpathRelocationCallerCount", 0),
            "integrityFindingCount": len(findings),
        },
        "blockers": blockers,
        "legacyEntryPoints": [
            {
                "entryPoint": row["entry_point"],
                "existsOnDisk": row["exists_on_disk"],
                "externalCallerCount": row["external_caller_count"],
                "crossLegacyCallerCount": row["cross_legacy_caller_count"],
                "selfInternalFileCount": row["self_internal_file_count"],
                "relocationRequiredCallerCount": row["relocation_required_caller_count"],
                "blockingSpec010Items": row["blocking_spec010_items"],
                "canRetireNow": bool(row["can_retire_now"] and retirement_ready),
                "gateSummary": row["retirement_gate_summary"],
            }
            for row in legacy_entries
        ],
        "replacementBoundaries": boundaries,
        "affectedAcceptanceCases": acceptance_cases,
        "integrityFindings": [f.to_dict() for f in findings],
    }

    canonical = json.dumps(
        report, sort_keys=True, separators=(",", ":"), ensure_ascii=False
    ).encode("utf-8")
    report["planSha256"] = hashlib.sha256(canonical).hexdigest()
    return report


def format_json(report: dict[str, Any]) -> str:
    return json.dumps(report, indent=2, sort_keys=True, ensure_ascii=False) + "\n"


def format_text(report: dict[str, Any], *, verbose: bool = False) -> str:
    s = report["summary"]
    b = report["blockers"]
    lines: list[str] = [
        f"SPEC-010 LBAUDIT-02 Legacy Retirement Readiness: {report['verdict']}",
        f"  auditPassed={report['auditPassed']} | retirementReady={report['retirementReady']} | "
        f"planSha256={report['planSha256'][:16]}",
        f"  callers: {s['externalCallerCount']} external "
        f"({s['consumerMigrationCallerCount']} unmigrated, {s['subpathRelocationCallerCount']} need subpath relocation), "
        f"{s['crossLegacyCallerCount']} cross-legacy, {s['selfInternalFileCount']} self-internal, "
        f"{s['libLeakCount']} LIB leaks",
        f"  affected acceptance cases (13): {s['affectedAcceptanceBaselineDone']}/{s['affectedAcceptanceCaseTotal']} "
        f"baseline Done, {s['affectedAcceptanceHardwareBlocked']} hardware-blocked, "
        f"{s['affectedAcceptancePostRetirementVerified']}/{s['affectedAcceptanceCaseTotal']} post-retirement verified",
        f"  hardware gates open ({s['hardwareBlockerCount']}): "
        + (", ".join(b.get("hardwareGates", [])) or "(none)"),
        f"  audit gates open: " + (", ".join(b.get("auditGates", [])) or "(none)"),
        f"  integrity findings: {s['integrityFindingCount']}",
    ]

    if verbose:
        lines.append("Legacy Entry Points:")
        for row in report["legacyEntryPoints"]:
            lines.append(
                f"  - {row['entryPoint']}: onDisk={row['existsOnDisk']} "
                f"ext={row['externalCallerCount']} reloc={row['relocationRequiredCallerCount']} "
                f"canRetireNow={row['canRetireNow']}"
            )
        lines.append("Replacement Boundaries (specs/010-library/research.md):")
        for b_id, meta in sorted(report["replacementBoundaries"].items()):
            lines.append(
                f"  - {b_id}: ext={meta['externalCallerCount']} "
                f"ready={meta['readyToRetireCount']} inProgress={meta['inProgressCount']} "
                f"historical={meta['historicalRetainCount']} reloc={meta['relocationRequiredCount']} "
                f"boundaryReady={meta['boundaryReady']}"
            )
        lines.append("13 Affected Acceptance Cases (TEST-010-01 .. TEST-010-13):")
        for case in report["affectedAcceptanceCases"]:
            open_str = ", ".join(case["openWorkItems"]) or "-"
            lines.append(
                f"  - {case['testId']} ({case['taskId']}={case['taskStatus']}): "
                f"baseline={case['baselineStatus']} postRerun={case['postRetirementRerunStatus']} "
                f"open=[{open_str}]"
            )

    for finding in report["integrityFindings"]:
        suffix = f" ({finding['evidence']})" if finding.get("evidence") else ""
        lines.append(
            f"  [{finding['severity'].upper()}/{finding['rule']}] "
            f"{finding['file']}: {finding['message']}{suffix}"
        )

    return "\n".join(lines) + "\n"


def default_repo_root() -> Path:
    return Path(__file__).resolve().parents[3]


def main(argv: Sequence[str] | None = None) -> int:
    if hasattr(sys.stdout, "reconfigure"):
        try:
            sys.stdout.reconfigure(encoding="utf-8", errors="replace")
        except Exception:
            pass

    parser = argparse.ArgumentParser(
        description=(
            "SPEC-010 LBAUDIT-02 legacy retirement readiness scanner: cross-checks "
            "inventory_legacy_callers.py against specs/010-library/ replacement "
            "boundaries and the 13 affected acceptance cases."
        )
    )
    parser.add_argument(
        "--repo-root",
        type=Path,
        default=default_repo_root(),
        help="Repository root directory (defaults to auto-detected NovaEngine root).",
    )
    parser.add_argument(
        "--inventory-json",
        type=Path,
        default=None,
        help="Optional pre-computed inventory_legacy_callers.py JSON file (verified via SHA-256).",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        dest="as_json",
        help="Emit canonical deterministic JSON report to stdout.",
    )
    parser.add_argument(
        "--out",
        type=Path,
        default=None,
        help="Optional output path to write canonical JSON report.",
    )
    parser.add_argument(
        "--verbose",
        action="store_true",
        help="Include per-entry, per-boundary, and 13-case details in text output.",
    )
    parser.add_argument(
        "--require-retirement-ready",
        action="store_true",
        help="Exit 2 unless pre-retirement prerequisites pass. Supply --reruns to verify post-retirement runs.",
    )
    parser.add_argument("--reruns", type=Path, help="post-retirement index of 13 test receipts")
    parser.add_argument("--reruns-pin", help="expected SHA-256 of --reruns")
    parser.add_argument("--manifest-pin", help="release manifest SHA-256 required in every receipt")
    args = parser.parse_args(argv)

    inv_data: dict[str, Any] | None = None
    if args.inventory_json is not None:
        try:
            inv_data = load_inventory_json(args.inventory_json)
        except (OSError, ValueError) as exc:
            print(f"check_legacy_retirement_plan: error: {exc}", file=sys.stderr)
            return 1

    report = analyze_retirement_readiness(
        args.repo_root, inventory_data=inv_data, reruns=args.reruns,
        reruns_pin=args.reruns_pin, manifest_pin=args.manifest_pin,
    )
    serialized = format_json(report)

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(serialized, encoding="utf-8", newline="\n")

    if args.as_json:
        sys.stdout.write(serialized)
    else:
        sys.stdout.write(format_text(report, verbose=args.verbose))

    if not report["auditPassed"]:
        return 1
    if args.require_retirement_ready and not report["retirementReady"]:
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
