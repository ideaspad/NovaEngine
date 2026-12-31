"""Unit, negative mutation, and live-repo tests for LBAUDIT-02 legacy retirement readiness scanner."""
from __future__ import annotations

from contextlib import redirect_stderr, redirect_stdout
import hashlib
import io
import json
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True

AUDIT_DIR = Path(__file__).resolve().parent
if str(AUDIT_DIR) not in sys.path:
    sys.path.insert(0, str(AUDIT_DIR))

import check_legacy_retirement_plan as planner
import inventory_legacy_callers as inventory_mod

REAL_REPO_ROOT = planner.default_repo_root()

# Retain the original six open device gates in the fixture as the live table advances.
INITIAL_HARDWARE = {
    "LBPORT-02": "Blocked",
    "LBPORT-03": "Planned",
    "LBPORT-04": "Blocked",
    "LBSHIP-02": "Planned",
    "LBSHIP-04": "Planned",
    "LBSHIP-05": "Planned",
}


def _seal_inventory(payload: dict) -> dict:
    copy = {k: v for k, v in payload.items() if k != "checklist_sha256"}
    canonical = json.dumps(
        copy, sort_keys=True, separators=(",", ":"), ensure_ascii=False
    ).encode("utf-8")
    copy["checklist_sha256"] = hashlib.sha256(canonical).hexdigest()
    return copy


class LegacyRetirementPlanUnitTests(unittest.TestCase):
    def setUp(self) -> None:
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self._seed_spec_files_from_real_repo()
        self._set_statuses("work", INITIAL_HARDWARE)
        self._seed_minimal_repo_tree()

    def _seed_spec_files_from_real_repo(self) -> None:
        for rel in (
            "specs/010-library/spec.md",
            "specs/010-library/tasks.md",
            "specs/010-library/work.md",
            "specs/010-library/research.md",
        ):
            src = REAL_REPO_ROOT / rel
            dst = self.root / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, dst)
        for ev in sorted((REAL_REPO_ROOT / "specs/010-library/evidence").glob("TASK-010-*.md")):
            dst = self.root / "specs/010-library/evidence" / ev.name
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(ev, dst)

    def _seed_minimal_repo_tree(self) -> None:
        # Replacement directories expected on disk.
        for rel_dir in (
            "cmake/library",
            "engine/library",
            "engine/asset/library",
            "engine/scene/library",
            "engine/rendering/library",
            "engine/scripting/language",
            "engine/extension",
            "engine/modules/coreclr",
            "engine/modules/managed/web",
            "engine/modules/managed/android",
            "engine/modules/managed/ios",
            "shells/windows_dx12/library",
            "shells/web/library",
            "shells/android/library",
            "shells/ios/library",
            "templates/library/windows",
            "templates/library/web",
            "templates/library/android",
            "templates/library/ios",
            "tests/library",
        ):
            (self.root / rel_dir).mkdir(parents=True, exist_ok=True)
        self._write("tools/project_builder/nova_builder/platform_windows.py", "# stub\n")
        self._write("tools/project_builder/nova_builder/platform_web.py", "# stub\n")
        self._write("tools/project_builder/nova_builder/platform_android.py", "# stub\n")
        self._write("tools/project_builder/nova_builder/platform_ios.py", "# stub\n")
        self._write("tools/project_builder/nova_builder/library_project.py", "# stub\n")

        # Legacy entry-point directories + representative external callers.
        self._write("engine/runtime_2d/runtime_app.cpp", "// legacy runtime_2d\n")
        self._write("engine/modules/dascript/vm.cpp", "// legacy dascript\n")
        self._write("templates/web/runtime2d_main.cpp.tmpl", "// legacy web template\n")
        self._write("templates/native/native_package.cpp.tmpl", "// legacy native template\n")
        self._write(
            "CMakeLists.txt",
            "option(NOVA_BUILD_RUNTIME_2D \"legacy\" ON)\n"
            "add_subdirectory(engine/runtime_2d/presentation)\n",
        )
        self._write(
            "shells/windows_dx12/legacy_host.cpp",
            '#include "runtime_app.hpp"\n',
        )
        self._write(
            "tests/runtime/legacy_check.cpp",
            '#include "dascript_vm.hpp"\n',
        )

    def _write(self, rel: str, content: str) -> Path:
        p = self.root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(content, encoding="utf-8", newline="\n")
        return p

    def _read(self, rel: str) -> str:
        return (self.root / rel).read_text(encoding="utf-8")

    def _replace(self, rel: str, old: str, new: str) -> None:
        text = self._read(rel)
        self.assertIn(old, text)
        self._write(rel, text.replace(old, new, 1))

    def _set_statuses(self, table: str, updates: dict[str, str]) -> None:
        rel = f"specs/010-library/{table}.md"
        rows = self._read(rel).splitlines()
        remaining = dict(updates)
        for index, line in enumerate(rows):
            parts = line.split("|")
            if line.startswith("|") and parts[1].strip() in remaining:
                # Both tables end in status, owner and evidence.
                parts[-4] = f" {remaining.pop(parts[1].strip())} "
                rows[index] = "|".join(parts)
        self.assertFalse(remaining, f"Missing rows in {rel}")
        self._write(rel, "\n".join(rows) + "\n")

    def _finding_rules(self, report: dict) -> set[str]:
        return {f["rule"] for f in report["integrityFindings"]}

    # ------------------------------------------------------------------
    # Positive / pre-retirement baseline tests
    # ------------------------------------------------------------------

    def test_synthetic_repo_reports_honest_blocked_pre_retirement_with_zero_findings(self) -> None:
        report = planner.analyze_retirement_readiness(self.root)
        self.assertTrue(report["auditPassed"], report["integrityFindings"])
        self.assertFalse(report["retirementReady"])
        self.assertEqual(report["verdict"], "BLOCKED_PRE_RETIREMENT")
        self.assertEqual(report["schema"], planner.SCHEMA_VERSION)
        self.assertEqual(len(report["affectedAcceptanceCases"]), 13)
        self.assertEqual(report["summary"]["affectedAcceptanceBaselineDone"], 11)
        self.assertEqual(report["summary"]["affectedAcceptanceHardwareBlocked"], 2)
        self.assertEqual(report["summary"]["affectedAcceptancePostRetirementVerified"], 0)
        self.assertEqual(len(report["blockers"]["hardwareGates"]), 6)
        self.assertEqual(report["blockers"]["subpathRelocationCallerCount"], 1)
        self.assertIn("CMakeLists.txt", report["blockers"]["subpathRelocationPaths"])
        for entry in report["legacyEntryPoints"]:
            self.assertFalse(entry["canRetireNow"])

    def test_mobile_probe_progress_preserves_independent_hardware_gates(self) -> None:
        self._set_statuses("work", {
            "LBPORT-02": "Done", "LBPORT-04": "Done",
            "LBSHIP-04": "Blocked", "LBSHIP-05": "Active",
        })
        report = planner.analyze_retirement_readiness(self.root)
        self.assertTrue(report["auditPassed"], report["integrityFindings"])
        self.assertFalse(report["retirementReady"])
        self.assertEqual(report["verdict"], "BLOCKED_PRE_RETIREMENT")
        expected = [
            "LBPORT-03:Planned (iOS-managed)",
            "LBSHIP-02:Planned (iOS-devices)",
            "LBSHIP-04:Blocked (Android-devices)",
            "LBSHIP-05:Active (Web-devices)",
        ]
        self.assertEqual(report["blockers"]["hardwareGates"], expected)
        self.assertEqual(report["summary"]["hardwareBlockerCount"], len(expected))
        cases = {case["testId"]: case for case in report["affectedAcceptanceCases"]}
        self.assertEqual(cases["TEST-010-07"]["hardwareBlockers"], expected[:1])
        self.assertEqual(cases["TEST-010-13"]["hardwareBlockers"], expected[1:])

    def test_determinism_across_repeated_runs_and_precomputed_inventory_json(self) -> None:
        r1 = planner.analyze_retirement_readiness(self.root)
        r2 = planner.analyze_retirement_readiness(self.root)
        self.assertEqual(planner.format_json(r1), planner.format_json(r2))
        self.assertEqual(r1["planSha256"], r2["planSha256"])

        inv = inventory_mod.scan_repository(self.root, include_self_internal=True)
        inv_path = self.root / "out" / "inventory.json"
        inv_path.parent.mkdir(parents=True, exist_ok=True)
        inv_path.write_text(inventory_mod.format_json(inv), encoding="utf-8", newline="\n")

        loaded = planner.load_inventory_json(inv_path)
        r3 = planner.analyze_retirement_readiness(self.root, inventory_data=loaded)
        self.assertEqual(r1["planSha256"], r3["planSha256"])

    def _close_prerequisites(self) -> None:
        # Remove legacy external callers and close all hardware/audit prerequisites in fixture.
        self._write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.23)\n")
        (self.root / "shells/windows_dx12/legacy_host.cpp").unlink()
        (self.root / "tests/runtime/legacy_check.cpp").unlink()

        # Close TASK-010-07, TASK-010-13, and hardware/LBAUDIT-01 items in fixture copy.
        self._set_statuses("tasks", {"TASK-010-07": "Done", "TASK-010-13": "Done"})
        self._set_statuses("work", dict.fromkeys((*INITIAL_HARDWARE, "LBAUDIT-01"), "Done"))

    def test_fully_migrated_and_closed_fixture_becomes_retirement_ready(self) -> None:
        self._close_prerequisites()
        report = planner.analyze_retirement_readiness(self.root)
        self.assertTrue(report["auditPassed"], report["integrityFindings"])
        self.assertTrue(report["retirementReady"], report["blockers"])
        self.assertEqual(report["verdict"], "READY_FOR_RETIREMENT")
        self.assertEqual(report["summary"]["affectedAcceptanceBaselineDone"], 13)
        self.assertEqual(report["summary"]["affectedAcceptanceHardwareBlocked"], 0)

        out = io.StringIO()
        with redirect_stdout(out):
            rc = planner.main(["--repo-root", str(self.root), "--require-retirement-ready", "--json"])
        self.assertEqual(rc, 0)

    def _retired_fixture(self):
        self._close_prerequisites()
        self._set_statuses("work", {"LBAUDIT-02": "Done"})
        self._set_statuses("tasks", {"TASK-010-14": "Done"})
        self._replace("specs/010-library/tasks.md", "| Done | - | - |",
                      "| Done | fixture | [audit](evidence/TASK-010-14.md) |")
        self._write("specs/010-library/evidence/TASK-010-14.md", "# fixture")
        for entry in inventory_mod.LEGACY_ENTRY_POINTS:
            shutil.rmtree(self.root / entry)
        report = planner.analyze_retirement_readiness(self.root)
        self.assertTrue(report["auditPassed"], report["integrityFindings"])
        self.assertTrue(report["retirementReady"])
        self.assertFalse(report["postRetirementVerified"])
        self.assertEqual(report["summary"]["affectedAcceptancePostRetirementVerified"], 0)
        self.assertTrue(all(case["postRetirementRerunStatus"] == "pending_lbaudit_02_rerun"
                            for case in report["affectedAcceptanceCases"]))
        return report["inventoryChecklistSha256"]

    def _receipts(self, inventory_pin, **changes):
        cases = {}
        for test_id in planner.AFFECTED_ACCEPTANCE_CASE_IDS:
            receipt = dict(testId=test_id, phase="post_retirement", verdict="PASSED", exitCode=0,
                           command="fixture run", output=f"{test_id} passed",
                           inventoryChecklistSha256=inventory_pin, manifestSha256="a" * 64)
            if test_id == "TEST-010-13":
                receipt.update(changes)
            path = self._write(f"out/{test_id}.json", json.dumps(receipt))
            cases[test_id] = dict(path=path.name, sha256=hashlib.sha256(path.read_bytes()).hexdigest())
        path = self._write("out/index.json", json.dumps(dict(schema=planner.RERUN_SCHEMA, cases=cases)))
        return dict(reruns=path, reruns_pin=hashlib.sha256(path.read_bytes()).hexdigest(),
                    manifest_pin="a" * 64)

    def test_post_retirement_needs_pinned_receipts_for_every_test(self):
        args = self._receipts(self._retired_fixture())
        with redirect_stdout(io.StringIO()) as out:
            rc = planner.main(["--repo-root", str(self.root), "--json", "--reruns", str(args["reruns"]),
                               "--reruns-pin", args["reruns_pin"], "--manifest-pin", args["manifest_pin"]])
        self.assertEqual(rc, 0, out.getvalue())
        result = json.loads(out.getvalue())
        self.assertTrue(result["postRetirementVerified"])
        self.assertEqual(result["summary"]["affectedAcceptancePostRetirementVerified"], 13)
        self.assertEqual(result["rerunsSha256"], args["reruns_pin"])
        self.assertEqual(result["manifestSha256"], args["manifest_pin"])

    def test_rerun_integrity_and_no_partial_credit(self):
        inv = self._retired_fixture()

        def rejected(args):
            report = planner.analyze_retirement_readiness(self.root, **args)
            self.assertIn("invalid_retirement_reruns", self._finding_rules(report))
            self.assertFalse(report["postRetirementVerified"])
            self.assertEqual(report["summary"]["affectedAcceptancePostRetirementVerified"], 0)

        for change in (dict(exitCode=False), dict(exitCode=1), dict(verdict="FAILED"),
                       dict(testId="TEST-010-12"), dict(phase="baseline"), dict(output=""),
                       dict(inventoryChecklistSha256="c"*64), dict(manifestSha256="b"*64)):
            with self.subTest(change=change):
                rejected(self._receipts(inv, **change))
        args = self._receipts(inv)
        rejected(dict(args, reruns_pin="0"*64))
        rejected(dict(args, inventory_data=inventory_mod.scan_repository(self.root, include_self_internal=True)))
        self._write("out/TEST-010-13.json", "{}")
        rejected(args)
        for fault in ("missing", "escape", "duplicate"):
            args = self._receipts(inv)
            index = json.loads(self._read("out/index.json"))
            if fault == "missing":
                del index["cases"]["TEST-010-13"]
            if fault == "escape":
                index["cases"]["TEST-010-13"]["path"] = "../out/TEST-010-13.json"
            raw = json.dumps(index)
            if fault == "duplicate":
                raw = '{"cases":{},' + raw[1:]
            path = self._write("out/index.json", raw)
            rejected(dict(args, reruns_pin=hashlib.sha256(path.read_bytes()).hexdigest()))
        args = self._receipts(inv)
        (self.root / inventory_mod.LEGACY_ENTRY_POINTS[0]).mkdir()
        rejected(args)

    # ------------------------------------------------------------------
    # Negative tests: LIB leaks, premature/false claims, tampering, CLI
    # ------------------------------------------------------------------

    def test_lib_surface_leak_causes_audit_failed_and_nonzero_exit(self) -> None:
        self._write("engine/library/src/bad_leak.cpp", '#include "runtime_app.hpp"\n')
        report = planner.analyze_retirement_readiness(self.root)
        self.assertFalse(report["auditPassed"])
        self.assertFalse(report["retirementReady"])
        self.assertEqual(report["verdict"], "AUDIT_FAILED")
        self.assertIn("lib_surface_legacy_leak", self._finding_rules(report))

        out = io.StringIO()
        with redirect_stdout(out):
            rc = planner.main(["--repo-root", str(self.root), "--json"])
        self.assertEqual(rc, 1)

    def test_premature_lbaudit_02_or_task_14_done_rejected(self) -> None:
        self._replace(
            "specs/010-library/tasks.md",
            "| TASK-010-14 | FR-010-14 | TASK-010-07,TASK-010-13 | 独立复核 |",
            "| TASK-010-14 | FR-010-14 | TASK-010-07,TASK-010-13 | 独立复核 |",
        )
        # Flip TASK-010-14 Planned -> Active while TASK-010-07/13 remain Active.
        tasks_lines = []
        for line in self._read("specs/010-library/tasks.md").splitlines():
            if line.startswith("| TASK-010-14 |"):
                line = line.replace("| Planned |", "| Active |")
            tasks_lines.append(line)
        self._write("specs/010-library/tasks.md", "\n".join(tasks_lines) + "\n")

        # Flip LBAUDIT-02 Planned -> Done prematurely.
        work_lines = []
        for line in self._read("specs/010-library/work.md").splitlines():
            if line.startswith("| LBAUDIT-02 |"):
                line = line.replace("| Planned |", "| Done |")
            work_lines.append(line)
        self._write("specs/010-library/work.md", "\n".join(work_lines) + "\n")

        report = planner.analyze_retirement_readiness(self.root)
        self.assertFalse(report["auditPassed"])
        self.assertFalse(report["retirementReady"])
        self.assertIn("premature_lbaudit_closure", self._finding_rules(report))

    def test_premature_task_closure_without_evidence_or_with_open_children_rejected(self) -> None:
        # Remove TASK-010-01 evidence file while TASK-010-01 is Done.
        (self.root / "specs/010-library/evidence/TASK-010-01.md").unlink()
        # Mark TASK-010-07 Done while LBPORT-02/03/04 are still open.
        self._set_statuses("tasks", {"TASK-010-07": "Done"})

        report = planner.analyze_retirement_readiness(self.root)
        self.assertFalse(report["auditPassed"])
        rules = [f["rule"] for f in report["integrityFindings"]]
        self.assertGreaterEqual(rules.count("premature_task_closure"), 2)

    def test_missing_acceptance_case_in_spec_rejected(self) -> None:
        self._replace("specs/010-library/spec.md", "TEST-010-09", "TEST-999-09")
        report = planner.analyze_retirement_readiness(self.root)
        self.assertFalse(report["auditPassed"])
        self.assertIn("missing_acceptance_case", self._finding_rules(report))

    def test_deleted_hardware_gate_work_item_cannot_bypass_retirement_gate(self) -> None:
        lines = [
            line for line in self._read("specs/010-library/work.md").splitlines()
            if not line.startswith("| LBPORT-03 |")
        ]
        self._write("specs/010-library/work.md", "\n".join(lines) + "\n")
        report = planner.analyze_retirement_readiness(self.root)
        self.assertFalse(report["auditPassed"])
        self.assertFalse(report["retirementReady"])
        self.assertIn("missing_gate_work_item", self._finding_rules(report))

    def test_cli_rejects_corrupt_inventory_json_with_exit_1(self) -> None:
        bad = self.root / "bad_inv.json"
        bad.write_text('{"schema": "wrong"}', encoding="utf-8")
        err = io.StringIO()
        with redirect_stderr(err):
            rc = planner.main(["--repo-root", str(self.root), "--inventory-json", str(bad)])
        self.assertEqual(rc, 1)
        self.assertIn("unexpected inventory schema", err.getvalue())

    def test_tampered_inventory_json_duplicate_keys_and_nan_rejected(self) -> None:
        inv = inventory_mod.scan_repository(self.root, include_self_internal=True)
        # 1. Tamper checklist without updating SHA-256.
        tampered = dict(inv)
        tampered["summary"] = dict(inv["summary"], lib_leak_count=99)
        tampered_path = self.root / "tampered.json"
        tampered_path.write_text(json.dumps(tampered), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "checklist_sha256 mismatch"):
            planner.load_inventory_json(tampered_path)

        # 2. Duplicate JSON key rejected.
        dup_path = self.root / "dup.json"
        dup_path.write_text('{"schema": "a", "schema": "b"}', encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "duplicate JSON key"):
            planner.load_inventory_json(dup_path)

        # 3. Non-finite NaN rejected.
        nan_path = self.root / "nan.json"
        nan_path.write_text('{"schema": "a", "x": NaN}', encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "non-finite JSON"):
            planner.load_inventory_json(nan_path)

        # 4. Contradictory inventory claiming all_legacy_entries_ready_to_retire=True rejected.
        contradictory = dict(inv)
        contradictory["summary"] = dict(inv["summary"], all_legacy_entries_ready_to_retire=True)
        sealed = _seal_inventory(contradictory)
        report = planner.analyze_retirement_readiness(self.root, inventory_data=sealed)
        self.assertFalse(report["auditPassed"])
        self.assertIn("inventory_readiness_contradiction", self._finding_rules(report))

    def test_cli_require_retirement_ready_returns_exit_2_while_blocked(self) -> None:
        out_path = self.root / "out" / "plan.json"
        stdout = io.StringIO()
        stderr = io.StringIO()
        with redirect_stdout(stdout), redirect_stderr(stderr):
            rc_default = planner.main(["--repo-root", str(self.root), "--json", "--out", str(out_path)])
        self.assertEqual(rc_default, 0)
        self.assertEqual(out_path.read_text(encoding="utf-8"), stdout.getvalue())
        payload = json.loads(stdout.getvalue())
        self.assertTrue(payload["auditPassed"])
        self.assertFalse(payload["retirementReady"])

        stdout2 = io.StringIO()
        with redirect_stdout(stdout2):
            rc_gate = planner.main(["--repo-root", str(self.root), "--require-retirement-ready"])
        self.assertEqual(rc_gate, 2)
        self.assertIn("BLOCKED_PRE_RETIREMENT", stdout2.getvalue())


class LiveRepoLegacyRetirementPlanTests(unittest.TestCase):
    """Run the LBAUDIT-02 retirement readiness scanner against the live NovaEngine repo."""

    def test_live_repo_runs_cleanly_with_honest_blocked_pre_retirement(self) -> None:
        report = planner.analyze_retirement_readiness(REAL_REPO_ROOT)
        self.assertTrue(report["auditPassed"], report["integrityFindings"])
        self.assertFalse(report["retirementReady"])
        self.assertEqual(report["verdict"], "BLOCKED_PRE_RETIREMENT")
        self.assertEqual(report["summary"]["libLeakCount"], 0)
        self.assertEqual(report["summary"]["integrityFindingCount"], 0)
        self.assertEqual(len(report["affectedAcceptanceCases"]), 13)
        self.assertEqual(report["summary"]["affectedAcceptanceBaselineDone"], 11)
        self.assertEqual(report["summary"]["affectedAcceptanceHardwareBlocked"], 2)
        self.assertEqual(report["summary"]["affectedAcceptancePostRetirementVerified"], 0)
        # Compare the actual rows independently of the planner's hardware gate parser.
        work = (REAL_REPO_ROOT / "specs/010-library/work.md").read_text(encoding="utf-8")
        hardware = {}
        for line in work.splitlines():
            cells = [cell.strip() for cell in line.strip("|").split("|")]
            if len(cells) == 10 and cells[0] in INITIAL_HARDWARE:
                self.assertNotIn(cells[0], hardware)
                hardware[cells[0]] = (cells[7], cells[6])
        self.assertEqual(hardware.keys(), INITIAL_HARDWARE.keys())
        expected = sorted(
            f"{item}:{status} ({env})" for item, (status, env) in hardware.items()
            if status != "Done"
        )
        self.assertEqual(report["blockers"]["hardwareGates"], expected)
        self.assertEqual(report["summary"]["hardwareBlockerCount"], len(expected))
        self.assertGreater(report["summary"]["externalCallerCount"], 100)
        self.assertGreater(report["summary"]["subpathRelocationCallerCount"], 0)
        self.assertEqual(len(report["legacyEntryPoints"]), 4)
        for entry in report["legacyEntryPoints"]:
            self.assertFalse(entry["canRetireNow"])


if __name__ == "__main__":
    unittest.main()
