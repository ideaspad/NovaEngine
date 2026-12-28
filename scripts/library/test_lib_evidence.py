"""Unit and negative tests for scripts/library/check_lib_evidence.py."""

from __future__ import annotations

import hashlib
import io
import json
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path

sys.dont_write_bytecode = True

SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parents[1]
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import check_lib_evidence as auditor  # noqa: E402


# The two mobile probes and their consumers can advance independently. Use
# the ledger itself as a reference, outside the evidence parser under test.
_DEVICE_DEPS = {
    "LBPORT-02": ("Web-managed", ()),
    "LBPORT-03": ("iOS-managed", ()),
    "LBPORT-04": ("Android-managed", ()),
    "LBSHIP-02": ("iOS-devices", ("LBPORT-03",)),
    "LBSHIP-04": ("Android-devices", ("LBPORT-04",)),
    "LBSHIP-05": ("Web-devices", ("LBPORT-02", "LBSHIP-03")),
}


def _ledger_states() -> dict[str, str]:
    states = {}
    for file, prefix, width in (("tasks.md", "TASK-010-", 8), ("work.md", "LB", 10)):
        for line in (REPO_ROOT / "specs/010-library" / file).read_text(encoding="utf-8").splitlines():
            if not line.lstrip().startswith("|"):
                continue
            cells = [cell.strip() for cell in line.strip().strip("|").split("|")]
            if len(cells) == width and cells[0].startswith(prefix):
                states[cells[0]] = cells[-3]
    return states


def _snapshot_tree(root: Path) -> dict[str, str]:
    snapshot: dict[str, str] = {}
    for path in sorted(root.rglob("*")):
        if path.is_file():
            rel = path.relative_to(root).as_posix()
            snapshot[rel] = hashlib.sha256(path.read_bytes()).hexdigest()
    return snapshot


def _write_fixture(
    root: Path,
    *,
    tasks_rows: list[str] | None = None,
    work_rows: list[str] | None = None,
    evidence_files: dict[str, str] | None = None,
    spec_rows: list[str] | None = None,
) -> Path:
    spec_dir = root / "specs" / "010-library"
    ev_dir = spec_dir / "evidence"
    ev_dir.mkdir(parents=True, exist_ok=True)

    if tasks_rows is None:
        tasks_rows = [
            "| TASK-010-01 | FR-010-01 | - | 公共契约 | engine/library/ | Done | lead-a | [本包证据](evidence/TASK-010-01.md) |",
            "| TASK-010-07 | FR-010-07 | TASK-010-01 | 平台验证 | tests/library/managed/ | Active | lead-a | [本包证据](evidence/TASK-010-07.md) |",
            "| TASK-010-13 | FR-010-13 | TASK-010-01 | 平台集成 | tests/library/platform/ | Active | coord-b | [本包证据](evidence/TASK-010-13.md) |",
            "| TASK-010-14 | FR-010-14 | TASK-010-07,TASK-010-13 | 独立复核 | tests/library/audit/ | Planned | - | - |",
        ]
    tasks_md = (
        "# SPEC-010 工作包登记\n\n"
        "| 任务 | 需求 | 直接前置 | 责任角色 | 候选写入范围 | 状态 | 负责人 | 证据 |\n"
        "| --- | --- | --- | --- | --- | --- | --- | --- |\n"
        + "\n".join(tasks_rows)
        + "\n"
    )
    (spec_dir / "tasks.md").write_text(tasks_md, encoding="utf-8")

    if work_rows is None:
        work_rows = [
            "| LBBASE-01 | 最小库 | - | ok | err | 2 | - | Done | dev-base | [本包证据](evidence/TASK-010-01.md) |",
            "| LBPORT-01 | Windows 样本 | - | ok | err | 3 | Windows-CoreCLR | Done | dev-win | [本包证据](evidence/TASK-010-07.md) |",
            "| LBPORT-02 | Web 移动实机 | - | ok | err | 3 | Web-managed | Blocked | dev-web | [本包证据](evidence/TASK-010-07.md) |",
            "| LBSHIP-01 | Windows 交付 | LBPORT-01 | ok | err | 3 | Windows-CoreCLR | Done | coord-b | [本包证据](evidence/TASK-010-13.md) |",
            "| LBSHIP-05 | Web 移动交付 | LBPORT-02 | ok | err | 3 | Web-devices | Planned | - | - |",
            "| LBAUDIT-01 | 发行隔离 | - | ok | err | 2 | - | Planned | - | - |",
            "| LBAUDIT-02 | 迁移对照 | LBAUDIT-01 | ok | err | 2 | - | Planned | - | - |",
        ]
    work_md = (
        "# LIB 执行子项\n\n"
        "| 子项 | 交付 | 附加前置 | 正常用例 | 反例与恢复要求 | 规模 | 环境 | 状态 | 负责人 | 证据 |\n"
        "| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |\n"
        + "\n".join(work_rows)
        + "\n"
    )
    (spec_dir / "work.md").write_text(work_md, encoding="utf-8")

    if spec_rows is not None:
        spec_md = (
            "# SPEC-010\n\n"
            "| 需求项 | 产品 | 决策 | 实验 | 验收 | Given | When | Then |\n"
            "| --- | --- | --- | --- | --- | --- | --- | --- |\n"
            + "\n".join(spec_rows)
            + "\n"
        )
        (spec_dir / "spec.md").write_text(spec_md, encoding="utf-8")

    if evidence_files is None:
        evidence_files = {
            "TASK-010-01.md": (
                "# TASK-010-01\n\n"
                "## 独立复核\n\n"
                "| 复核对象 | 用例 | 源码基线 | 制品标识 | 运行号 | 独立复核人 | 结论 |\n"
                "| --- | --- | --- | --- | --- | --- | --- |\n"
                "| LBBASE-01 | TEST-010-01 | a6dc7f8 | lib-01 | run-01 | peer-01 | 通过 |\n"
                "| TASK-010-01 | TEST-010-01 | a6dc7f8 | sdk-01 | run-02 | peer-01 | 通过 |\n"
            ),
            "TASK-010-07.md": (
                "# TASK-010-07\n\n"
                "## 独立复核\n\n"
                "| 复核对象 | 用例 | 源码基线 | 制品标识 | 运行号 | 独立复核人 | 结论 |\n"
                "| --- | --- | --- | --- | --- | --- | --- |\n"
                "| LBPORT-01 | TEST-010-07 | a6dc7f8 | probe-01 | run-07-1 | peer-07 | 通过 |\n"
                "| LBPORT-02 | TEST-010-07 | - | - | - | - | 待复核 |\n"
                "| TASK-010-07 | TEST-010-07 | - | - | - | - | 待复核 |\n"
            ),
            "TASK-010-13.md": (
                "# TASK-010-13\n\n"
                "| 复核对象 | 用例 | 源码基线 | 制品标识 | 运行号 | 独立复核人 | 结论 |\n"
                "| --- | --- | --- | --- | --- | --- | --- |\n"
                "| LBSHIP-01 | TEST-010-13 | a6dc7f8 | ship-w2 | run-13-1 | peer-13 | 通过 |\n"
                "| LBSHIP-05 | TEST-010-13 | - | - | - | - | 待实机 |\n"
                "| TASK-010-13 | TEST-010-13 | - | - | - | - | 待复核 |\n"
            ),
        }
    for name, content in evidence_files.items():
        (ev_dir / name).write_text(content, encoding="utf-8")

    return spec_dir


class LiveRepoEvidenceAuditTests(unittest.TestCase):
    def test_live_repo_passes_without_mutating_specs(self):
        spec_dir = REPO_ROOT / "specs" / "010-library"
        before = _snapshot_tree(spec_dir)

        report = auditor.audit_lib_evidence(REPO_ROOT)

        after = _snapshot_tree(spec_dir)
        self.assertEqual(before, after, "auditor must never mutate specs/010-library")
        self.assertTrue(report.ok, f"unexpected findings: {report.findings}")
        self.assertEqual(len(report.packages), 14)
        self.assertEqual(len(report.units), 39)
        self.assertEqual(len(report.reviews), 13)
        states = _ledger_states()
        self.assertEqual({item.id: item.status for item in (*report.packages, *report.units)}, states)
        self.assertEqual(report.checked_done_items, tuple(key for key, state in states.items() if state == "Done"))

        # Every Done item must have distinct reviewer, non-empty fields, and passing verdict.
        pkg_by_id = {p.id: p for p in report.packages}
        unit_by_id = {u.id: u for u in report.units}
        for item_id in report.checked_done_items:
            if item_id in pkg_by_id:
                parent_id = item_id
                owner = pkg_by_id[item_id].owner
            else:
                parent_id = unit_by_id[item_id].parent
                owner = unit_by_id[item_id].owner
            rec = report.reviews[f"evidence/{parent_id}.md"][item_id]
            self.assertNotEqual(rec.reviewer.casefold(), owner.casefold())
            self.assertEqual(rec.verdict, "通过")
            self.assertFalse(auditor._is_placeholder(rec.baseline))
            self.assertFalse(auditor._is_placeholder(rec.artifact))
            self.assertFalse(auditor._is_placeholder(rec.run_id))

    def test_live_repo_exact_open_and_blocked_physical_device_items(self):
        report = auditor.audit_lib_evidence(REPO_ROOT)
        self.assertTrue(report.ok, f"unexpected findings: {report.findings}")

        self.assertEqual(
            [p.id for p in report.open_packages],
            ["TASK-010-07", "TASK-010-13", "TASK-010-14"],
        )
        states = _ledger_states()
        expected_blockers = tuple(name for name in _DEVICE_DEPS if states[name] != "Done")
        self.assertEqual(
            [u.id for u in report.open_units],
            [*expected_blockers, "LBAUDIT-01", "LBAUDIT-02"],
        )
        self.assertEqual(tuple(u.id for u in report.physical_device_units), expected_blockers)
        self.assertEqual(
            [u.id for u in report.downstream_gated_units],
            ["LBAUDIT-01", "LBAUDIT-02"],
        )

        units = {u.id: u for u in report.units}
        by_id = {u.id: u for u in report.open_units}
        # Android evidence cannot sign off iOS or a combined Chrome/Safari run.
        self.assertEqual(by_id["LBPORT-03"].status, "Planned")
        self.assertEqual(by_id["LBSHIP-02"].status, "Planned")
        self.assertIn("LBSHIP-05", by_id)
        for probe in ("LBPORT-02", "LBPORT-04"):
            self.assertIn(states[probe], {"Blocked", "Active", "Review", "Done"})
        for name, (environment, deps) in _DEVICE_DEPS.items():
            with self.subTest(item=name):
                self.assertEqual(units[name].environment, environment)
                self.assertEqual(units[name].extra_deps, deps)
                if states[name] == "Done":
                    self.assertIn(name, report.checked_done_items)
                    self.assertTrue(all(states[dep] == "Done" for dep in deps))
                    continue
                unit = by_id[name]
                pending = "待复核" if name.startswith("LBPORT") else "待实机"
                self.assertEqual(unit.status, states[name])
                self.assertEqual(unit.environment, environment)
                self.assertEqual(unit.open_prereqs, tuple(dep for dep in deps if states[dep] != "Done"))
                if unit.open_prereqs:
                    self.assertEqual(unit.status, "Planned")
                if unit.status == "Blocked":
                    self.assertIn(unit.review_verdict, (pending, "阻塞", "失败"))
                else:
                    self.assertEqual(unit.review_verdict, pending)

        self.assertEqual(by_id["LBAUDIT-01"].status, "Planned")
        self.assertEqual(by_id["LBAUDIT-01"].transitive_device_blockers, expected_blockers)
        self.assertIsNone(by_id["LBAUDIT-01"].review_verdict)

        self.assertEqual(by_id["LBAUDIT-02"].status, "Planned")
        self.assertEqual(by_id["LBAUDIT-02"].transitive_device_blockers, expected_blockers)
        self.assertIn("LBAUDIT-01", by_id["LBAUDIT-02"].open_prereqs)

    def test_cli_text_and_json_modes_against_live_repo(self):
        proc_json = subprocess.run(
            [sys.executable, "-B", str(SCRIPT_DIR / "check_lib_evidence.py"), "--json"],
            cwd=str(REPO_ROOT),
            capture_output=True,
            text=True,
            encoding="utf-8",
            check=False,
        )
        self.assertEqual(proc_json.returncode, 0, proc_json.stderr)
        payload = json.loads(proc_json.stdout)
        self.assertTrue(payload["ok"])
        states = _ledger_states()
        done = [key for key, state in states.items() if state == "Done"]
        pending = [key for key in _DEVICE_DEPS if states[key] != "Done"]
        self.assertEqual(payload["counts"]["done_items_verified"], len(done))
        self.assertEqual(payload["checked_done_items"], done)
        self.assertEqual(payload["open_unit_ids"], [*pending, "LBAUDIT-01", "LBAUDIT-02"])

        proc_text = subprocess.run(
            [sys.executable, "-B", str(SCRIPT_DIR / "check_lib_evidence.py")],
            cwd=str(REPO_ROOT),
            capture_output=True,
            text=True,
            encoding="utf-8",
            check=False,
        )
        self.assertEqual(proc_text.returncode, 0, proc_text.stderr)
        self.assertIn("[OK] SPEC-010 Evidence Consistency Audit", proc_text.stdout)
        self.assertIn(f"Verified Done items: {len(done)} |", proc_text.stdout)
        rows = [line.split()[1] for line in proc_text.stdout.splitlines() if line.startswith("  - LB")]
        self.assertEqual(rows, [*pending, "LBAUDIT-01", "LBAUDIT-02"])


class SyntheticEvidenceAuditTests(unittest.TestCase):
    def test_valid_fixture_passes_and_ignores_fenced_example_tables(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_fixture(root)
            ev1 = root / "specs" / "010-library" / "evidence" / "TASK-010-01.md"
            ev1.write_text(
                ev1.read_text(encoding="utf-8")
                + "\n```text\n"
                + "| 复核对象 | 用例 | 源码基线 | 制品标识 | 运行号 | 独立复核人 | 结论 |\n"
                + "| --- | --- | --- | --- | --- | --- | --- |\n"
                + "| LBBASE-01 | TEST-010-01 | - | - | - | dev-base | 待复核 |\n"
                + "```\n",
                encoding="utf-8",
            )
            report = auditor.audit_lib_evidence(root)
            self.assertTrue(report.ok, f"unexpected findings: {report.findings}")
            self.assertEqual(len(report.checked_done_items), 4)
            self.assertEqual(
                [u.id for u in report.open_units],
                ["LBPORT-02", "LBSHIP-05", "LBAUDIT-01", "LBAUDIT-02"],
            )
            self.assertEqual(
                [u.id for u in report.physical_device_units],
                ["LBPORT-02", "LBSHIP-05"],
            )
            self.assertEqual(
                [u.id for u in report.downstream_gated_units],
                ["LBAUDIT-01", "LBAUDIT-02"],
            )

    def test_mobile_probe_signoff_only_clears_its_own_prerequisite(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            spec = _write_fixture(root)
            work = spec / "work.md"
            ev = spec / "evidence/TASK-010-07.md"

            initial = auditor.audit_lib_evidence(root)
            self.assertTrue(initial.ok, initial.findings)
            before = {u.id: u for u in initial.open_units}
            self.assertEqual(before["LBPORT-02"].status, "Blocked")
            self.assertEqual(before["LBPORT-02"].review_verdict, "待复核")
            self.assertEqual(before["LBSHIP-05"].open_prereqs, ("LBPORT-02",))
            self.assertEqual(before["LBAUDIT-02"].transitive_device_blockers, ("LBPORT-02", "LBSHIP-05"))

            work.write_text(
                work.read_text(encoding="utf-8").replace("Web-managed | Blocked", "Web-managed | Done"),
                encoding="utf-8",
            )
            unsigned = auditor.audit_lib_evidence(root)
            self.assertFalse(unsigned.ok)
            self.assertIn(("LBPORT-02", "non_passing_verdict"), {(f.item_id, f.code) for f in unsigned.findings})

            ev.write_text(
                ev.read_text(encoding="utf-8").replace(
                    "| LBPORT-02 | TEST-010-07 | - | - | - | - | 待复核 |",
                    "| LBPORT-02 | TEST-010-07 | a6dc7f8 | probe-02 | run-07-2 | peer-07 | 通过 |",
                ),
                encoding="utf-8",
            )
            signed = auditor.audit_lib_evidence(root)
            self.assertTrue(signed.ok, signed.findings)
            self.assertEqual(len(signed.checked_done_items), 5)
            self.assertIn("LBPORT-02", signed.checked_done_items)
            self.assertEqual([u.id for u in signed.physical_device_units], ["LBSHIP-05"])
            after = {u.id: u for u in signed.open_units}
            self.assertEqual(after["LBSHIP-05"].open_prereqs, ())
            self.assertEqual(after["LBSHIP-05"].review_verdict, "待实机")
            for item in ("LBAUDIT-01", "LBAUDIT-02"):
                self.assertEqual(after[item].transitive_device_blockers, ("LBSHIP-05",))

    def test_rejects_self_review_exact_casefold_and_composite(self):
        for reviewer in ("dev-base", "DEV-BASE", "dev-base / peer-02", "peer-02, dev-base"):
            with self.subTest(reviewer=reviewer), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                _write_fixture(root)
                ev1 = root / "specs" / "010-library" / "evidence" / "TASK-010-01.md"
                ev1.write_text(
                    ev1.read_text(encoding="utf-8").replace(
                        "| LBBASE-01 | TEST-010-01 | a6dc7f8 | lib-01 | run-01 | peer-01 | 通过 |",
                        f"| LBBASE-01 | TEST-010-01 | a6dc7f8 | lib-01 | run-01 | {reviewer} | 通过 |",
                    ),
                    encoding="utf-8",
                )
                report = auditor.audit_lib_evidence(root)
                self.assertFalse(report.ok)
                self.assertIn("self_review", {f.code for f in report.findings})

    def test_rejects_missing_or_placeholder_review_fields(self):
        cases = [
            ("baseline", "-", "missing_baseline"),
            ("baseline", "待补", "missing_baseline"),
            ("artifact", "-", "missing_artifact"),
            ("artifact", "TBD", "missing_artifact"),
            ("run_id", "-", "missing_run_id"),
            ("run_id", "N/A", "missing_run_id"),
            ("reviewer", "-", "missing_reviewer"),
            ("reviewer", "待复核", "missing_reviewer"),
            ("baseline", "   ", "malformed_table"),
            ("artifact", "   ", "malformed_table"),
            ("run_id", "   ", "malformed_table"),
        ]
        for field_name, bad_value, expected_code in cases:
            with self.subTest(field=field_name, value=bad_value), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                _write_fixture(root)
                vals = {
                    "baseline": "a6dc7f8",
                    "artifact": "lib-01",
                    "run_id": "run-01",
                    "reviewer": "peer-01",
                }
                vals[field_name] = bad_value
                row = (
                    f"| LBBASE-01 | TEST-010-01 | {vals['baseline']} | "
                    f"{vals['artifact']} | {vals['run_id']} | {vals['reviewer']} | 通过 |"
                )
                ev1 = root / "specs" / "010-library" / "evidence" / "TASK-010-01.md"
                ev1.write_text(
                    ev1.read_text(encoding="utf-8").replace(
                        "| LBBASE-01 | TEST-010-01 | a6dc7f8 | lib-01 | run-01 | peer-01 | 通过 |",
                        row,
                    ),
                    encoding="utf-8",
                )
                report = auditor.audit_lib_evidence(root)
                self.assertFalse(report.ok)
                self.assertIn(expected_code, {f.code for f in report.findings})

    def test_rejects_non_passing_verdict_for_done_item(self):
        for verdict in ("待复核", "待实机", "失败", "未测", "-"):
            with self.subTest(verdict=verdict), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                _write_fixture(root)
                ev1 = root / "specs" / "010-library" / "evidence" / "TASK-010-01.md"
                ev1.write_text(
                    ev1.read_text(encoding="utf-8").replace(
                        "| LBBASE-01 | TEST-010-01 | a6dc7f8 | lib-01 | run-01 | peer-01 | 通过 |",
                        f"| LBBASE-01 | TEST-010-01 | a6dc7f8 | lib-01 | run-01 | peer-01 | {verdict} |",
                    ),
                    encoding="utf-8",
                )
                report = auditor.audit_lib_evidence(root)
                self.assertFalse(report.ok)
                self.assertIn("non_passing_verdict", {f.code for f in report.findings})

    def test_rejects_premature_passing_verdict_on_non_done_item(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_fixture(root)
            ev7 = root / "specs" / "010-library" / "evidence" / "TASK-010-07.md"
            ev7.write_text(
                ev7.read_text(encoding="utf-8").replace(
                    "| LBPORT-02 | TEST-010-07 | - | - | - | - | 待复核 |",
                    "| LBPORT-02 | TEST-010-07 | a6dc7f8 | web-02 | run-web | peer-web | 通过 |",
                ),
                encoding="utf-8",
            )
            report = auditor.audit_lib_evidence(root)
            self.assertFalse(report.ok)
            self.assertIn("premature_passing_verdict", {f.code for f in report.findings})

    def test_rejects_missing_and_duplicate_review_rows_and_tables(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_fixture(root)
            ev1 = root / "specs" / "010-library" / "evidence" / "TASK-010-01.md"
            # Missing package row TASK-010-01
            ev1.write_text(
                ev1.read_text(encoding="utf-8").replace(
                    "| TASK-010-01 | TEST-010-01 | a6dc7f8 | sdk-01 | run-02 | peer-01 | 通过 |\n",
                    "",
                ),
                encoding="utf-8",
            )
            report = auditor.audit_lib_evidence(root)
            self.assertFalse(report.ok)
            self.assertIn("missing_review_row", {f.code for f in report.findings})

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_fixture(root)
            ev1 = root / "specs" / "010-library" / "evidence" / "TASK-010-01.md"
            ev1.write_text(
                ev1.read_text(encoding="utf-8")
                + "| LBBASE-01 | TEST-010-01 | a6dc7f8 | lib-01 | run-03 | peer-02 | 通过 |\n",
                encoding="utf-8",
            )
            report = auditor.audit_lib_evidence(root)
            self.assertFalse(report.ok)
            self.assertIn("duplicate_review", {f.code for f in report.findings})

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_fixture(root)
            ev1 = root / "specs" / "010-library" / "evidence" / "TASK-010-01.md"
            ev1.write_text(
                ev1.read_text(encoding="utf-8")
                + "\n## 旧复核\n\n"
                + "| 复核对象 | 用例 | 源码基线 | 制品标识 | 运行号 | 独立复核人 | 结论 |\n"
                + "| --- | --- | --- | --- | --- | --- | --- |\n"
                + "| LBBASE-01 | TEST-010-01 | old | old | old | peer-01 | 通过 |\n",
                encoding="utf-8",
            )
            report = auditor.audit_lib_evidence(root)
            self.assertFalse(report.ok)
            codes = {f.code for f in report.findings}
            self.assertIn("duplicate_review_table", codes)
            self.assertIn("duplicate_review", codes)

    def test_rejects_mismatched_test_id_and_unexpected_subject(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_fixture(root)
            ev1 = root / "specs" / "010-library" / "evidence" / "TASK-010-01.md"
            ev1.write_text(
                ev1.read_text(encoding="utf-8").replace(
                    "| LBBASE-01 | TEST-010-01 |",
                    "| LBBASE-01 | TEST-010-02 |",
                )
                + "| LBPORT-01 | TEST-010-01 | a6dc7f8 | x | r | peer | 通过 |\n",
                encoding="utf-8",
            )
            report = auditor.audit_lib_evidence(root)
            self.assertFalse(report.ok)
            codes = {f.code for f in report.findings}
            self.assertIn("mismatched_test_id", codes)
            self.assertIn("unexpected_review_subject", codes)

    def test_rejects_missing_wrong_evidence_link_and_missing_evidence_file(self):
        for bad_link in ("-", "[old](old-core.md)", "[wrong](evidence/TASK-010-07.md)"):
            with self.subTest(link=bad_link), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                _write_fixture(root)
                work = root / "specs" / "010-library" / "work.md"
                work.write_text(
                    work.read_text(encoding="utf-8").replace(
                        "| LBBASE-01 | 最小库 | - | ok | err | 2 | - | Done | dev-base | [本包证据](evidence/TASK-010-01.md) |",
                        f"| LBBASE-01 | 最小库 | - | ok | err | 2 | - | Done | dev-base | {bad_link} |",
                    ),
                    encoding="utf-8",
                )
                report = auditor.audit_lib_evidence(root)
                self.assertFalse(report.ok)
                self.assertIn("missing_evidence_link", {f.code for f in report.findings})

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_fixture(root)
            (root / "specs" / "010-library" / "evidence" / "TASK-010-01.md").unlink()
            report = auditor.audit_lib_evidence(root)
            self.assertFalse(report.ok)
            self.assertIn("missing_file", {f.code for f in report.findings})

    def test_rejects_unfinished_child_and_unfinished_prerequisites_and_platform_gate(self):
        # Done package with Blocked child
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_fixture(root)
            tasks = root / "specs" / "010-library" / "tasks.md"
            tasks.write_text(
                tasks.read_text(encoding="utf-8").replace(
                    "| TASK-010-07 | FR-010-07 | TASK-010-01 | 平台验证 | tests/library/managed/ | Active | lead-a |",
                    "| TASK-010-07 | FR-010-07 | TASK-010-01 | 平台验证 | tests/library/managed/ | Done | lead-a |",
                ),
                encoding="utf-8",
            )
            ev7 = root / "specs" / "010-library" / "evidence" / "TASK-010-07.md"
            ev7.write_text(
                ev7.read_text(encoding="utf-8").replace(
                    "| TASK-010-07 | TEST-010-07 | - | - | - | - | 待复核 |",
                    "| TASK-010-07 | TEST-010-07 | a6dc7f8 | sdk-07 | run-07 | peer-07 | 通过 |",
                ),
                encoding="utf-8",
            )
            report = auditor.audit_lib_evidence(root)
            self.assertFalse(report.ok)
            self.assertIn("unfinished_child", {f.code for f in report.findings})

        # LBSHIP-05 Done while LBPORT-02 is Blocked
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_fixture(root)
            work = root / "specs" / "010-library" / "work.md"
            work.write_text(
                work.read_text(encoding="utf-8").replace(
                    "| LBSHIP-05 | Web 移动交付 | LBPORT-02 | ok | err | 3 | Web-devices | Planned | - | - |",
                    "| LBSHIP-05 | Web 移动交付 | LBPORT-02 | ok | err | 3 | Web-devices | Done | coord-b | [本包证据](evidence/TASK-010-13.md) |",
                ),
                encoding="utf-8",
            )
            ev13 = root / "specs" / "010-library" / "evidence" / "TASK-010-13.md"
            ev13.write_text(
                ev13.read_text(encoding="utf-8").replace(
                    "| LBSHIP-05 | TEST-010-13 | - | - | - | - | 待实机 |",
                    "| LBSHIP-05 | TEST-010-13 | a6dc7f8 | mob-web | run-13-5 | peer-13 | 通过 |",
                ),
                encoding="utf-8",
            )
            report = auditor.audit_lib_evidence(root)
            self.assertFalse(report.ok)
            self.assertIn("unfinished_prerequisite", {f.code for f in report.findings})

        # TASK-010-13 Done while TASK-010-07 is Active
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_fixture(
                root,
                tasks_rows=[
                    "| TASK-010-01 | FR-010-01 | - | 公共契约 | engine/library/ | Done | lead-a | [本包证据](evidence/TASK-010-01.md) |",
                    "| TASK-010-07 | FR-010-07 | TASK-010-01 | 平台验证 | tests/library/managed/ | Active | lead-a | [本包证据](evidence/TASK-010-07.md) |",
                    "| TASK-010-13 | FR-010-13 | TASK-010-01 | 平台集成 | tests/library/platform/ | Done | coord-b | [本包证据](evidence/TASK-010-13.md) |",
                ],
                work_rows=[
                    "| LBBASE-01 | 最小库 | - | ok | err | 2 | - | Done | dev-base | [本包证据](evidence/TASK-010-01.md) |",
                    "| LBPORT-01 | Windows 样本 | - | ok | err | 3 | Windows-CoreCLR | Done | dev-win | [本包证据](evidence/TASK-010-07.md) |",
                    "| LBPORT-02 | Web 移动实机 | - | ok | err | 3 | Web-managed | Blocked | dev-web | [本包证据](evidence/TASK-010-07.md) |",
                    "| LBSHIP-01 | Windows 交付 | LBPORT-01 | ok | err | 3 | Windows-CoreCLR | Done | coord-b | [本包证据](evidence/TASK-010-13.md) |",
                ],
                evidence_files={
                    "TASK-010-01.md": (
                        "| 复核对象 | 用例 | 源码基线 | 制品标识 | 运行号 | 独立复核人 | 结论 |\n"
                        "| --- | --- | --- | --- | --- | --- | --- |\n"
                        "| LBBASE-01 | TEST-010-01 | a6dc7f8 | lib-01 | run-01 | peer-01 | 通过 |\n"
                        "| TASK-010-01 | TEST-010-01 | a6dc7f8 | sdk-01 | run-02 | peer-01 | 通过 |\n"
                    ),
                    "TASK-010-07.md": (
                        "| 复核对象 | 用例 | 源码基线 | 制品标识 | 运行号 | 独立复核人 | 结论 |\n"
                        "| --- | --- | --- | --- | --- | --- | --- |\n"
                        "| LBPORT-01 | TEST-010-07 | a6dc7f8 | probe-01 | run-07-1 | peer-07 | 通过 |\n"
                        "| LBPORT-02 | TEST-010-07 | - | - | - | - | 待复核 |\n"
                        "| TASK-010-07 | TEST-010-07 | - | - | - | - | 待复核 |\n"
                    ),
                    "TASK-010-13.md": (
                        "| 复核对象 | 用例 | 源码基线 | 制品标识 | 运行号 | 独立复核人 | 结论 |\n"
                        "| --- | --- | --- | --- | --- | --- | --- |\n"
                        "| LBSHIP-01 | TEST-010-13 | a6dc7f8 | ship-w2 | run-13-1 | peer-13 | 通过 |\n"
                        "| TASK-010-13 | TEST-010-13 | a6dc7f8 | ship-all | run-13-2 | peer-13 | 通过 |\n"
                    ),
                },
            )
            report = auditor.audit_lib_evidence(root)
            self.assertFalse(report.ok)
            self.assertIn("unfinished_prerequisite", {f.code for f in report.findings})

    def test_rejects_malformed_table_unclosed_fence_orphan_file_and_parent_not_started(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_fixture(root)
            ev1 = root / "specs" / "010-library" / "evidence" / "TASK-010-01.md"
            ev1.write_text(
                ev1.read_text(encoding="utf-8") + "\n```powershell\n# unclosed fence\n",
                encoding="utf-8",
            )
            (root / "specs" / "010-library" / "evidence" / "TASK-010-99.md").write_text(
                "| 复核对象 | 用例 | 源码基线 | 制品标识 | 运行号 | 独立复核人 | 结论 |\n"
                "| --- | --- | --- | --- | --- | --- | --- |\n"
                "| TASK-010-99 | TEST-010-99 | - | - | - | - | 待复核 |\n",
                encoding="utf-8",
            )
            work = root / "specs" / "010-library" / "work.md"
            work.write_text(
                work.read_text(encoding="utf-8").replace(
                    "| LBAUDIT-01 | 发行隔离 | - | ok | err | 2 | - | Planned | - | - |",
                    "| LBAUDIT-01 | 发行隔离 | - | ok | err | 2 | - | Active | auditor-1 | - |",
                ),
                encoding="utf-8",
            )
            report = auditor.audit_lib_evidence(root)
            self.assertFalse(report.ok)
            codes = {f.code for f in report.findings}
            self.assertIn("unclosed_fence", codes)
            self.assertIn("orphan_evidence_file", codes)
            self.assertIn("parent_not_started", codes)

    def test_cli_returns_nonzero_and_json_findings_on_failure(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_fixture(root)
            ev1 = root / "specs" / "010-library" / "evidence" / "TASK-010-01.md"
            ev1.write_text(
                ev1.read_text(encoding="utf-8").replace("peer-01", "lead-a"),
                encoding="utf-8",
            )
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = auditor.main(["--root", str(root), "--json"])
            self.assertEqual(rc, 1)
            payload = json.loads(buf.getvalue())
            self.assertFalse(payload["ok"])
            self.assertIn("self_review", {f["code"] for f in payload["findings"]})


if __name__ == "__main__":
    unittest.main()
