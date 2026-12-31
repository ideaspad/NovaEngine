"""Unit and negative mutation tests for tests/library/audit/check_fault_coverage.py."""
from __future__ import annotations

from contextlib import redirect_stdout
import io
import json
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

_AUDIT_DIR = Path(__file__).resolve().parent
if str(_AUDIT_DIR) not in sys.path:
    sys.path.insert(0, str(_AUDIT_DIR))

import check_fault_coverage as fault_audit  # noqa: E402


REPO_ROOT = fault_audit.default_repo_root()


def _clone_audited_tree(dest: Path) -> Path:
    """Copy all audited files and source directories into a fresh temp workspace."""
    for rel in fault_audit.REQUIRED_FILES.values():
        src = REPO_ROOT / rel
        dst = dest / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, dst)
    for rel in fault_audit.REQUIRED_DIRS.values():
        shutil.copytree(REPO_ROOT / rel, dest / rel)
    return dest


def _mutate_text(root: Path, key: str, old: str, new: str, *, count: int = 1) -> None:
    path = root / fault_audit.REQUIRED_FILES[key]
    text = path.read_text(encoding="utf-8")
    if old not in text:
        raise AssertionError(f"expected substring {old!r} not found in {path}")
    path.write_text(text.replace(old, new, count), encoding="utf-8")


class RealRepoFaultCoverageTests(unittest.TestCase):
    def test_real_repo_passes_all_checks(self) -> None:
        report = fault_audit.verify_fault_coverage(REPO_ROOT)
        self.assertTrue(report.ok, f"unexpected findings: {report.findings}")
        self.assertEqual(report.findings, ())
        self.assertEqual(report.checks_passed, report.checks_total)
        self.assertEqual(report.checks_total, 8)
        self.assertEqual(len(report.summary["runtimeStatuses"]), 13)
        self.assertEqual(len(report.summary["abiStatuses"]), 17)
        self.assertEqual(len(report.summary["metadataStatuses"]), 12)
        self.assertEqual(len(report.summary["metadataMismatches"]), 4)
        self.assertEqual(report.summary["faultDeclaredCount"], 28)
        self.assertEqual(report.summary["faultCoveredCount"], 28)
        self.assertEqual(report.summary["failurePointDeclaredCount"], 9)
        self.assertEqual(report.summary["failurePointCoveredCount"], 9)
        self.assertEqual(
            report.summary["iosStatusConstants"],
            {"Ok": 0, "Pending": 1, "Cancelled": 8},
        )
        self.assertEqual(
            report.summary["androidStatusChecks"],
            {"stop_pending_code": 1, "start_ok_code": 0},
        )

    def test_cli_json_and_text_on_real_repo(self) -> None:
        buf = io.StringIO()
        with redirect_stdout(buf):
            rc = fault_audit.main(["--repo-root", str(REPO_ROOT), "--json"])
        self.assertEqual(rc, 0)
        payload = json.loads(buf.getvalue())
        self.assertTrue(payload["ok"])
        self.assertEqual(payload["checks_passed"], 8)
        self.assertEqual(payload["findings"], [])

        buf_text = io.StringIO()
        with redirect_stdout(buf_text):
            rc_text = fault_audit.main(["--repo-root", str(REPO_ROOT)])
        self.assertEqual(rc_text, 0)
        self.assertIn("Status & Fault Coverage Audit: PASS (8/8 checks passed)", buf_text.getvalue())


class NegativeMutationFaultCoverageTests(unittest.TestCase):
    def _run_mutated(self, mutator) -> fault_audit.FaultCoverageReport:
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_audited_tree(Path(tmp))
            mutator(root)
            return fault_audit.verify_fault_coverage(root)

    def _assert_has_code(self, report: fault_audit.FaultCoverageReport, expected_code: str) -> None:
        self.assertFalse(report.ok, f"expected failure with {expected_code!r}, but report passed")
        codes = {f.code for f in report.findings}
        self.assertIn(expected_code, codes, f"expected {expected_code!r} in {codes}; findings={report.findings}")

    def test_missing_required_file_fails_cleanly(self) -> None:
        def mutate(root: Path) -> None:
            (root / fault_audit.REQUIRED_FILES["metadata_hpp"]).unlink()

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "missing_file")

    def test_cli_nonzero_exit_on_failure(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_audited_tree(Path(tmp))
            _mutate_text(root, "ios_app_delegate_cs", "StatusCancelled = 8;", "StatusCancelled = 9;")
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = fault_audit.main(["--repo-root", str(root), "--json"])
            self.assertEqual(rc, 1)
            payload = json.loads(buf.getvalue())
            self.assertFalse(payload["ok"])
            self.assertTrue(any(f["code"] == "ios_status_numeric_drift" for f in payload["findings"]))

    # --- Runtime Status / Bridge Roundtrip mutations ---
    def test_from_runtime_missing_case_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(root, "language_cpp", "    case Status::Reentrant: return NOVA_LANG_REENTRANT;\n", "")

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "from_runtime_missing_case")

    def test_from_runtime_swapped_macro_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "language_cpp",
                "case Status::Stale: return NOVA_LANG_STALE;",
                "case Status::Stale: return NOVA_LANG_CONFLICT;",
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "from_runtime_wrong_mapping")
        self._assert_has_code(report, "status_roundtrip_mismatch")

    def test_to_runtime_broken_roundtrip_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "language_cpp",
                "case NOVA_LANG_WRONG_THREAD: return Status::WrongThread;",
                "case NOVA_LANG_WRONG_THREAD: return Status::Invalid;",
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "status_roundtrip_mismatch")

    def test_to_runtime_bad_default_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "language_cpp",
                "default: return Status::Failed;",
                "default: return Status::Invalid;",
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "to_runtime_bad_default")

    def test_generate_py_status_count_drift_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(root, "csharp_generate_py", "range(17)", "range(16)")

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "generate_status_count_drift")

    # --- Metadata / Halo Status & Mismatch mutations ---
    def test_metadata_py_status_order_drift_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "library_metadata_py",
                '"Unavailable", "Cancelled"',
                '"Cancelled", "Unavailable"',
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "metadata_py_status_drift")

    def test_generate_py_halo_status_drift_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "csharp_generate_py",
                'names = "Ok Invalid Stale Conflict Capacity Denied Incompatible Failed Pending Unsupported Unavailable Cancelled"',
                'names = "Ok Invalid Stale Conflict Capacity Denied Incompatible Failed Pending Unsupported Unavailable"',
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "generate_py_halo_status_drift")

    def test_halo_status_switch_missing_case_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(root, "language_cpp", "    case halo::Status::Denied: return NOVA_LANG_DENIED;\n", "")

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "halo_status_missing_case")

    def test_halo_status_switch_wrong_mapping_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "language_cpp",
                "case halo::Status::Denied: return NOVA_LANG_DENIED;",
                "case halo::Status::Denied: return NOVA_LANG_FAILED;",
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "halo_status_wrong_mapping")

    def test_metadata_mismatch_drift_in_generate_py_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "csharp_generate_py",
                '{"None": 0, "Version": 1, "Signature": 2, "Digest": 3}',
                '{"None": 0, "Version": 1, "Signature": 2, "Digest": 4}',
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "generate_py_mismatch_drift")

    def test_metadata_mismatch_drift_in_library_metadata_py_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "library_metadata_py",
                'MISMATCH = ["None", "Version", "Signature", "Digest"]',
                'MISMATCH = ["None", "Version", "Digest", "Signature"]',
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "metadata_py_mismatch_drift")

    # --- C# platform binding status mutations ---
    def test_ios_app_delegate_status_numeric_drift_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(root, "ios_app_delegate_cs", "StatusCancelled = 8;", "StatusCancelled = 12;")

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "ios_status_numeric_drift")

    def test_ios_app_delegate_unknown_status_name_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(root, "ios_app_delegate_cs", "StatusCancelled = 8;", "StatusTimeout = 8;")

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "ios_unknown_runtime_status")

    def test_android_main_activity_stop_pending_drift_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(root, "android_main_activity_cs", "const int Pending = 1;", "const int Pending = 8;")

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "android_stop_pending_drift")

    def test_android_main_activity_start_ok_drift_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(root, "android_main_activity_cs", "if (status != 0)\n            {",
                         "if (status != 1)\n            {")

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "android_start_ok_drift")

    def test_android_stop_retry_required(self) -> None:
        for old, new in [
            ("_stopPending = status == Pending;", "_stopPending = status != Pending;"),
            ("scheduler.PostFrameCallback(StopFrame);", "PumpStop();"),
        ]:
            with self.subTest(old=old):
                report = self._run_mutated(lambda root: _mutate_text(root, "android_main_activity_cs", old, new))
                self._assert_has_code(report, "android_stop_pending_check_missing")

    def test_android_start_failure_must_return(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(root, "android_main_activity_cs", 'Fail("NovaAndroidStart", status);\n                return;',
                         'Fail("NovaAndroidStart", status);')

        self._assert_has_code(self._run_mutated(mutate), "android_start_status_check_missing")

    # --- Fault & FailurePoint coverage mutations ---
    def test_unreferenced_resources_fault_enumerator_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(root, "resources_hpp", "    Cancelled\n", "    Cancelled,\n    OrphanFault\n")

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "fault_unreferenced_enumerator")

    def test_undefined_fault_reference_in_resources_src_detected(self) -> None:
        def mutate(root: Path) -> None:
            probe = root / fault_audit.REQUIRED_DIRS["resources_src_dir"] / "synthetic_fault.cpp"
            probe.write_text("void f() { auto x = Fault::BogusFault; }\n", encoding="utf-8")

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "fault_undefined_reference")

    def test_unreferenced_failure_point_enumerator_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "runtime_hpp",
                "enum class FailurePoint : uint32_t { None, Start, Poll, Delivery, Game, Submit, Cancel, Drain, Cleanup };",
                "enum class FailurePoint : uint32_t { None, Start, Poll, Delivery, Game, Submit, Cancel, Drain, Cleanup, OrphanPoint };",
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "failure_point_unreferenced_enumerator")

    def test_undefined_failure_point_in_runtime_src_detected(self) -> None:
        def mutate(root: Path) -> None:
            probe = root / fault_audit.REQUIRED_DIRS["runtime_src_dir"] / "synthetic_fp.cpp"
            probe.write_text("void g() { auto p = FailurePoint::Ghost; }\n", encoding="utf-8")

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "failure_point_undefined_reference")


if __name__ == "__main__":
    unittest.main()
