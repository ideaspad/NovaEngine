"""Unit, negative, tamper/restore, and live-repo tests for check_mac_handoff_bundle.py.

HOST CONTRACT ONLY / PASSED_OFFLINE_ONLY / MAC-HANDOFF-REQUIRED:
All tests run offline on Windows/Linux without claiming macOS/Xcode compilation
or physical iPhone/iPad device execution.
"""
from __future__ import annotations

from hashlib import sha256
import io
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[3]
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import check_mac_handoff_bundle as cmhb


def _seed_synthetic_repo(root: Path, *, include_optional: bool = False) -> None:
    """Create a minimal valid synthetic repo tree satisfying all REQUIRED_SPECS (+ optional)."""
    specs = list(cmhb.REQUIRED_SPECS)
    if include_optional:
        specs.extend(cmhb.OPTIONAL_SPECS)
    for spec in specs:
        target = root / spec.path
        target.parent.mkdir(parents=True, exist_ok=True)
        lines = [f"# synthetic {spec.path}"]
        for token in spec.must_contain:
            lines.append(token)
        target.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")


class MacHandoffBundleTests(unittest.TestCase):
    def test_01_live_repo_preflight_passes_and_is_deterministic(self) -> None:
        m1 = cmhb.inspect_bundle(REPO_ROOT, require_lbport03=False)
        m2 = cmhb.inspect_bundle(REPO_ROOT, require_lbport03=False)
        self.assertEqual(m1, m2)
        b1 = cmhb._canonical_bytes(m1) + b"\n"
        b2 = cmhb._canonical_bytes(m2) + b"\n"
        self.assertEqual(sha256(b1).hexdigest(), sha256(b2).hexdigest())

        self.assertEqual(m1["schema"], cmhb.SCHEMA)
        self.assertEqual(m1["status"], "PASSED_OFFLINE_ONLY")
        self.assertEqual(m1["handoffStatus"], "MAC-HANDOFF-REQUIRED")
        self.assertEqual(m1["deviceExecution"], "not_run")
        self.assertIs(m1["macHandoffRequired"], True)
        self.assertEqual(m1["summary"]["requiredFiles"], len(cmhb.REQUIRED_SPECS))
        self.assertEqual(m1["summary"]["optionalFilesTracked"], len(cmhb.OPTIONAL_SPECS))
        # Ensure zero machine-local paths leaked into manifest JSON.
        text = b1.decode("utf-8")
        self.assertNotIn("F:/NovaEngine", text)
        self.assertNotIn("C:/Users/", text)
        self.assertNotIn("\\", text)

        # Write out-of-repo manifest and verify bit-exact roundtrip against live repo.
        with tempfile.TemporaryDirectory(prefix="nova_mac_handoff_live_") as tmp:
            out_file = Path(tmp) / "mac_handoff_manifest.json"
            pin = cmhb.write_manifest(m1, out_file, REPO_ROOT)
            receipt = cmhb.verify_manifest(REPO_ROOT, out_file, pin)
            self.assertTrue(receipt["ok"])
            self.assertEqual(receipt["deviceExecution"], "not_run")
            self.assertIs(receipt["macHandoffRequired"], True)
            self.assertEqual(receipt["bundleDigest"], m1["bundleDigest"])

    def test_02_optional_lbport03_present_and_require_flag(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova_mac_handoff_opt_") as tmp:
            tmp_path = Path(tmp)
            repo_no_opt = tmp_path / "repo_no_opt"
            repo_with_opt = tmp_path / "repo_with_opt"
            _seed_synthetic_repo(repo_no_opt, include_optional=False)
            _seed_synthetic_repo(repo_with_opt, include_optional=True)

            # Without optional LBPORT-03 files: passes by default, fails with --require-lbport03.
            m_no = cmhb.inspect_bundle(repo_no_opt, require_lbport03=False)
            self.assertFalse(m_no["summary"]["lbport03ProbePresent"])
            self.assertEqual(m_no["summary"]["optionalFilesPresent"], 0)
            self.assertIn("LBPORT-03 inputs are incomplete", " ".join(m_no["macPreflightSteps"]))
            self.assertNotIn("check_probe.py", " ".join(m_no["macPreflightSteps"]))
            with self.assertRaisesRegex(cmhb.HandoffBundleError, "missing .* required"):
                cmhb.inspect_bundle(repo_no_opt, require_lbport03=True)

            # With optional LBPORT-03 + Wave-3 files: passes both modes and pins all optional digests.
            m_yes = cmhb.inspect_bundle(repo_with_opt, require_lbport03=True)
            self.assertTrue(m_yes["summary"]["lbport03ProbePresent"])
            self.assertEqual(m_yes["summary"]["optionalFilesPresent"], len(cmhb.OPTIONAL_SPECS))
            self.assertNotEqual(m_no["bundleDigest"], m_yes["bundleDigest"])

            out_file = tmp_path / "opt_manifest.json"
            pin = cmhb.write_manifest(m_yes, out_file, repo_with_opt)
            receipt = cmhb.verify_manifest(repo_with_opt, out_file, pin)
            self.assertEqual(receipt["verifiedFiles"], len(cmhb.REQUIRED_SPECS) + len(cmhb.OPTIONAL_SPECS))

    def test_preflight_routes_probe_and_signed_packages_to_their_own_tools(self) -> None:
        steps = cmhb.inspect_bundle(REPO_ROOT, require_lbport03=True)["macPreflightSteps"]
        probe, = (step for step in steps if "LBPORT-03" in step)
        self.assertIn("probes/library_managed/ios/NovaIosProbe.csproj", probe)
        self.assertIn("NOVA_LB03", probe)
        self.assertNotIn("run_device.py", probe)
        packages, = (step for step in steps if "check_ios_matrix.py" in step)
        self.assertIn("signed LBSHIP-02", packages)
        self.assertIn("receipt pins", packages)
        capture, = (step for step in steps if "run_device.py" in step)
        self.assertLess(steps.index(probe), steps.index(packages))
        self.assertLess(steps.index(packages), steps.index(capture))
        self.assertIn("LBSHIP-02", capture)
        self.assertIn("iOS 17+ only", capture)
        self.assertIn("iOS 15.x/16.x use signed distribution", capture)
        self.assertIn("check_device_matrix.py", capture)

        for step in steps:
            for path in re.findall(r"[A-Za-z0-9_/]+\.(?:py|csproj|md)\b", step):
                if "/" in path:
                    self.assertTrue((REPO_ROOT / path).is_file(), path)
        for step, script, flags in (
            (probe, "tests/library/managed/ios/check_probe.py",
             {"--metadata", "--device-log", "--emit-receipt", "--receipt", "--pin"}),
            (capture, "tests/library/platform/ios/run_device.py", {"--logs"}),
        ):
            self.assertIn(script, step)
            # Only inspect the CLI parser. Never run a device command in preflight.
            result = subprocess.run([sys.executable, "-B", script, "--help"], cwd=REPO_ROOT,
                                    capture_output=True, check=True)
            self.assertEqual(set(re.findall(r"--[a-z-]+", step)), flags)
            self.assertTrue(flags <= set(re.findall(r"--[a-z-]+", result.stdout.decode("ascii", "ignore"))))

    def test_03_negative_missing_required_file_and_restore(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova_mac_handoff_miss_") as tmp:
            repo = Path(tmp) / "repo"
            _seed_synthetic_repo(repo)
            victim = repo / "shells/ios/library/host.mm"
            saved = victim.read_bytes()
            victim.unlink()
            with self.assertRaisesRegex(cmhb.HandoffBundleError, "shells/ios/library/host.mm"):
                cmhb.inspect_bundle(repo)
            # Restore -> passes cleanly.
            victim.write_bytes(saved)
            manifest = cmhb.inspect_bundle(repo)
            self.assertEqual(manifest["summary"]["requiredFiles"], len(cmhb.REQUIRED_SPECS))

    def test_04_negative_forbidden_token_and_missing_contract_token(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova_mac_handoff_tok_") as tmp:
            repo = Path(tmp) / "repo"
            _seed_synthetic_repo(repo)

            # Inject forbidden dlopen( into host.mm -> must fail closed.
            host_mm = repo / "shells/ios/library/host.mm"
            orig_mm = host_mm.read_text(encoding="utf-8")
            host_mm.write_text(orig_mm + "\nvoid* x = dlopen(\"evil.dylib\", 0);\n", encoding="utf-8")
            with self.assertRaisesRegex(cmhb.HandoffBundleError, "forbidden token 'dlopen\\('"):
                cmhb.inspect_bundle(repo)
            host_mm.write_text(orig_mm, encoding="utf-8")

            # Remove required MinimumOSVersion from Info.plist.in -> must fail closed.
            plist = repo / "templates/library/ios/Info.plist.in"
            orig_plist = plist.read_text(encoding="utf-8")
            plist.write_text(orig_plist.replace("MinimumOSVersion", "RemovedKey"), encoding="utf-8")
            with self.assertRaisesRegex(cmhb.HandoffBundleError, "MinimumOSVersion"):
                cmhb.inspect_bundle(repo)
            plist.write_text(orig_plist, encoding="utf-8")

            # Clean restore passes.
            self.assertEqual(cmhb.inspect_bundle(repo)["status"], "PASSED_OFFLINE_ONLY")

    def test_05_negative_verify_tampered_file_and_tampered_manifest(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova_mac_handoff_tamper_") as tmp:
            tmp_path = Path(tmp)
            repo = tmp_path / "repo"
            _seed_synthetic_repo(repo, include_optional=True)
            manifest = cmhb.inspect_bundle(repo)
            manifest_path = tmp_path / "handoff.json"
            pin = cmhb.write_manifest(manifest, manifest_path, repo)

            # 5a. Wrong pin rejected.
            with self.assertRaisesRegex(cmhb.HandoffBundleError, "SHA-256 mismatch"):
                cmhb.verify_manifest(repo, manifest_path, "0" * 64)

            # 5b. Tamper required file byte (same length -> triggers SHA-256 mismatch).
            target = repo / "engine/rendering/library/src/quad_metal.metal"
            orig_bytes = target.read_bytes()
            mutated = orig_bytes[:-1] + (b"X" if orig_bytes[-1:] != b"X" else b"Y")
            target.write_bytes(mutated)
            with self.assertRaisesRegex(cmhb.HandoffBundleError, "SHA-256 mismatch"):
                cmhb.verify_manifest(repo, manifest_path, pin)

            # 5c. Size mismatch on required file.
            target.write_bytes(orig_bytes + b"extra")
            with self.assertRaisesRegex(cmhb.HandoffBundleError, "size mismatch"):
                cmhb.verify_manifest(repo, manifest_path, pin)
            target.write_bytes(orig_bytes)

            # 5d. Re-pinned manifest claiming deviceExecution="passed" or macHandoffRequired=False rejected.
            bad_exec = dict(manifest, deviceExecution="passed")
            bad_exec_path = tmp_path / "bad_exec.json"
            bad_exec_pin = cmhb.write_manifest(bad_exec, bad_exec_path, repo)
            with self.assertRaisesRegex(cmhb.HandoffBundleError, "deviceExecution"):
                cmhb.verify_manifest(repo, bad_exec_path, bad_exec_pin)

            bad_flag = dict(manifest, macHandoffRequired=False)
            bad_flag_path = tmp_path / "bad_flag.json"
            bad_flag_pin = cmhb.write_manifest(bad_flag, bad_flag_path, repo)
            with self.assertRaisesRegex(cmhb.HandoffBundleError, "macHandoffRequired"):
                cmhb.verify_manifest(repo, bad_flag_path, bad_flag_pin)

            # 5e. Clean restore verifies OK.
            self.assertTrue(cmhb.verify_manifest(repo, manifest_path, pin)["ok"])

    def test_06_negative_duplicate_json_key_and_nan_rejected(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova_mac_handoff_json_") as tmp:
            tmp_path = Path(tmp)
            repo = tmp_path / "repo"
            _seed_synthetic_repo(repo)

            dup_path = tmp_path / "dup.json"
            dup_bytes = b'{"schema":"nova.platform.ios.mac_handoff_bundle.v1","schema":"dup"}\n'
            dup_path.write_bytes(dup_bytes)
            with self.assertRaisesRegex(cmhb.HandoffBundleError, "duplicate JSON key"):
                cmhb.verify_manifest(repo, dup_path, sha256(dup_bytes).hexdigest())

            nan_path = tmp_path / "nan.json"
            nan_bytes = b'{"schema":"nova.platform.ios.mac_handoff_bundle.v1","x":NaN}\n'
            nan_path.write_bytes(nan_bytes)
            with self.assertRaisesRegex(cmhb.HandoffBundleError, "non-finite JSON constant"):
                cmhb.verify_manifest(repo, nan_path, sha256(nan_bytes).hexdigest())

    def test_07_path_safety_drive_relative_traversal_symlink_and_out_in_repo(self) -> None:
        for bad_rel in ("", "/abs/path", "C:drive_rel.txt", "a\\b.txt", "../escape.txt", "a/../b.txt", "a/./b.txt"):
            with self.assertRaises(cmhb.HandoffBundleError):
                cmhb._validate_rel_path(bad_rel)

        with tempfile.TemporaryDirectory(prefix="nova_mac_handoff_sec_") as tmp:
            tmp_path = Path(tmp)
            repo = tmp_path / "repo"
            _seed_synthetic_repo(repo)
            manifest = cmhb.inspect_bundle(repo)

            # Reject writing manifest inside repo_root.
            with self.assertRaisesRegex(cmhb.HandoffBundleError, "outside repo root"):
                cmhb.write_manifest(manifest, repo / "leaked_manifest.json", repo)

            # Reject overwriting existing output file.
            out_file = tmp_path / "existing.json"
            out_file.write_text("existing", encoding="utf-8")
            with self.assertRaisesRegex(cmhb.HandoffBundleError, "already exists"):
                cmhb.write_manifest(manifest, out_file, repo)

            # Pre-.resolve() symlink/reparse rejection (mocked lstat + real Windows NTFS junction if on nt).
            fake_stat = mock.Mock()
            fake_stat.st_mode = 0o120777  # S_IFLNK
            fake_stat.st_file_attributes = 0
            with mock.patch.object(Path, "lstat", return_value=fake_stat):
                with self.assertRaisesRegex(cmhb.HandoffBundleError, "linked or reparse entry rejected"):
                    cmhb._check_plain(repo)

            if os.name == "nt":
                junction = tmp_path / "repo_junction"
                proc = subprocess.run(
                    ["cmd", "/c", "mklink", "/J", str(junction), str(repo)],
                    capture_output=True,
                    text=True,
                )
                if proc.returncode == 0:
                    try:
                        with self.assertRaisesRegex(cmhb.HandoffBundleError, "linked or reparse entry rejected"):
                            cmhb.inspect_bundle(junction)
                    finally:
                        subprocess.run(["cmd", "/c", "rmdir", str(junction)], capture_output=True)

    def test_08_cli_generate_and_verify_end_to_end(self) -> None:
        with tempfile.TemporaryDirectory(prefix="nova_mac_handoff_cli_") as tmp:
            out_file = Path(tmp) / "bundle.json"
            buf_out = io.StringIO()
            buf_err = io.StringIO()
            with mock.patch.object(sys, "stdout", buf_out), mock.patch.object(sys, "stderr", buf_err):
                rc = cmhb.main(["generate", "--repo-root", str(REPO_ROOT), "--out", str(out_file), "--json"])
            self.assertEqual(rc, 0, msg=buf_err.getvalue())
            payload = json.loads(buf_out.getvalue())
            self.assertTrue(payload["ok"])
            pin = payload["manifestPin"]
            self.assertEqual(len(pin), 64)

            buf_out2 = io.StringIO()
            buf_err2 = io.StringIO()
            with mock.patch.object(sys, "stdout", buf_out2), mock.patch.object(sys, "stderr", buf_err2):
                rc2 = cmhb.main([
                    "verify", "--repo-root", str(REPO_ROOT),
                    "--manifest", str(out_file), "--pin", pin, "--json",
                ])
            self.assertEqual(rc2, 0, msg=buf_err2.getvalue())
            ver = json.loads(buf_out2.getvalue())
            self.assertTrue(ver["ok"])
            self.assertEqual(ver["deviceExecution"], "not_run")
            self.assertIs(ver["macHandoffRequired"], True)

            # Negative CLI verify with wrong pin returns exit 1.
            buf_err3 = io.StringIO()
            with mock.patch.object(sys, "stderr", buf_err3):
                rc3 = cmhb.main([
                    "verify", "--repo-root", str(REPO_ROOT),
                    "--manifest", str(out_file), "--pin", "f" * 64, "--json",
                ])
            self.assertEqual(rc3, 1)


if __name__ == "__main__":
    unittest.main()
