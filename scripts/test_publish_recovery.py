"""C25-01: interrupt a real Web template export between directory renames."""
from hashlib import sha256
import json
import os
from pathlib import Path
from runpy import run_path
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[1]
with patch.object(sys, "path", [str(ROOT / "tools/project_builder"), *sys.path]):
    from nova_builder import pipeline

write_project = run_path(str(ROOT / "tests/export/verify.py"))["write_sample_project"]


def export(root, **options):
    options.setdefault("web_script_profile", "nano-aot")
    with patch.object(pipeline, "_probe_compiler_version", return_value="not probed"):
        return pipeline.run_export_pipeline(
            project_dir=root / "game", out_dir=root / "web", target="web",
            profile="release-2d-web-static", templates_root=ROOT / "templates", **options,
        )


def snapshot(folder):
    return {p.relative_to(folder).as_posix(): sha256(p.read_bytes()).hexdigest()
            for p in folder.rglob("*") if p.is_file()}


def interrupt_export(root, destination):
    rename = os.replace

    def rename_and_exit(src, dst):
        rename(src, dst)
        if dst == root / destination:
            os._exit(73)  # Skip Python handlers and simulate abrupt process death.

    with patch.object(os, "replace", rename_and_exit):
        export(root)


class PublishRecovery(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory(prefix="p"))).resolve()
        self.out = self.root / "web"
        self.backup = self.root / ".nova_prev_web"
        write_project(self.root / "game")
        self.assertTrue(export(self.root)["ok"])
        (self.out / "previous.txt").write_bytes(b"previous release")
        self.previous = snapshot(self.out)

    def interrupt(self, destination):
        child = subprocess.run(
            [sys.executable, "-B", __file__, "--interrupt", str(self.root), destination.name],
            capture_output=True, timeout=60,
        )
        self.assertEqual(child.returncode, 73, child.stderr)
        self.assertEqual(snapshot(self.backup), self.previous)

    def test_interrupted_swap_then_failed_install_preserves_last_release(self):
        self.interrupt(self.backup)
        self.assertFalse(self.out.exists())
        rename = os.replace

        def fail_install(src, dst):
            if dst == self.out and src != self.backup:
                raise PermissionError("install blocked")
            rename(src, dst)

        with patch.object(os, "replace", fail_install):
            for _ in range(2):
                with self.assertRaisesRegex(PermissionError, "install blocked"):
                    export(self.root)
                self.assertEqual(snapshot(self.out), self.previous)
        self.assertTrue(export(self.root)["ok"])
        self.assertFalse(self.backup.exists())
        self.assertFalse((self.out / "previous.txt").exists())
        self.assertTrue((self.out / "build-manifest.json").is_file())

    def test_occupied_native_retry_restores_old_package_without_reusing_inputs(self):
        # State after a hard exit between old-package backup and new-package install.
        self.out.rename(self.backup)
        generated = self.root / "new-native"
        generated.mkdir()
        (generated / "marker").write_bytes(b"retain this directory")
        for _ in range(2):
            with self.assertRaises(pipeline.PipelineError) as failure:
                pipeline.run_export_pipeline(
                    project_dir=self.root / "game", out_dir=self.out, target="android",
                    backend="GLES3", profile="release-2d-mobile", templates_root=ROOT / "templates",
                    native_package_dir=generated, fail_at_stage="01_validate_config",
                )
            self.assertEqual(failure.exception.code, "invalid_native_package_dir")
            self.assertEqual(snapshot(self.out), self.previous)
            self.assertFalse(self.backup.exists())
            self.assertEqual((generated / "marker").read_bytes(), b"retain this directory")

    def test_unpublished_manifest_unavailable_after_stage_rejection(self):
        for step in ("07_assemble_sign", "09_smoke_report"):
            with self.subTest(step=step), self.assertRaises(pipeline.PipelineError) as failure:
                export(self.root, fail_at_stage=step)
            self.assertEqual(failure.exception.code, "injected_mid_stage_failure")
            stage = self.root / ".nova_staging_web"
            self.assertTrue((stage / "stages" / step / "stage.log").is_file())
            self.assertFalse((stage / "package/build-manifest.json").exists())
            self.assertEqual(snapshot(self.out), self.previous)

    def test_changed_templates_cannot_publish(self):
        real = pipeline._compute_template_fingerprint
        with patch.object(pipeline, "_compute_template_fingerprint",
                          side_effect=[real(ROOT / "templates", "web"), "changed"]):
            with self.assertRaises(pipeline.PipelineError) as failure:
                export(self.root)
        self.assertEqual(failure.exception.code, "source_changed")
        self.assertEqual(snapshot(self.out), self.previous)

    def test_failed_publish_restores_logs_and_releases_new_native_path(self):
        generated = self.root / "generated"
        candidate = self.root / "new-native"
        stages, logs = self.root / "stages", self.root / "logs"
        for path in (generated, stages, logs):
            path.mkdir()
        (stages / "stage.log").write_bytes(b"new")
        (logs / "stage.log").write_bytes(b"old")
        (generated / "native_package.cpp").write_bytes(b"payload")
        index = json.dumps({"files": snapshot(generated)}).encode()
        (generated / "native_package.json").write_bytes(index)
        manifest = {"nativePackageSha256": sha256(index).hexdigest()}
        package = self.root / "staged-game"
        package.mkdir()
        (package / "game").write_bytes(b"new game")

        def publish():
            pipeline._publish_outputs(package, self.out, self.backup, stages, logs, generated, candidate, manifest)

        rename = os.replace
        def blocked(src, dst):
            if src == package:
                raise PermissionError("install blocked")
            rename(src, dst)

        candidate.mkdir()
        (candidate / "unrelated").write_bytes(b"unrelated")
        with self.assertRaisesRegex(pipeline.PipelineError, "native_package_copy_failed"):
            publish()
        self.assertEqual((candidate / "unrelated").read_bytes(), b"unrelated")
        candidate.rename(self.root / "other-candidate")
        (logs / "notes").write_bytes(b"unrelated")
        with self.assertRaisesRegex(pipeline.PipelineError, "stage_logs_invalid"):
            publish()
        self.assertEqual((logs / "notes").read_bytes(), b"unrelated")
        self.assertFalse(candidate.exists())
        (logs / "notes").rename(self.root / "notes")
        (generated / "native_package.cpp").write_bytes(b"bad")
        with self.assertRaises(pipeline.PipelineError) as failure:
            publish()
        self.assertEqual(failure.exception.code, "native_package_changed")
        self.assertFalse(candidate.exists())
        self.assertEqual(snapshot(self.out), self.previous)
        (generated / "native_package.cpp").write_bytes(b"payload")
        with patch.object(os, "replace", blocked), self.assertRaisesRegex(PermissionError, "install blocked"):
            publish()
        self.assertFalse(candidate.exists())
        self.assertEqual(snapshot(self.out), self.previous)
        self.assertEqual((logs / "stage.log").read_bytes(), b"old")
        publish()
        self.assertEqual(snapshot(candidate), snapshot(generated))
        self.assertEqual((logs / "stage.log").read_bytes(), b"new")
        self.assertEqual((self.out / "game").read_bytes(), b"new game")

    def test_blocked_rollback_preserves_previous_logs_for_recovery(self):
        package, stages, logs = (self.root / name for name in ("incoming", "stages", "logs"))
        for folder in (package, stages, logs):
            folder.mkdir()
        (stages / "stage.log").write_bytes(b"new")
        (logs / "stage.log").write_bytes(b"old")
        original = snapshot(logs)
        rename, replace = os.rename, os.replace

        def fail_install(src, dst):
            if src == package:
                raise PermissionError("install blocked")
            replace(src, dst)

        def fail_restore(src, dst):
            if src.name == "previous" and dst == logs:
                raise PermissionError("logs busy")
            rename(src, dst)

        with (patch.object(os, "replace", fail_install), patch.object(os, "rename", fail_restore),
              self.assertRaises(pipeline.PipelineError) as caught):
            pipeline._publish_outputs(package, self.out, self.backup, stages, logs, None, None, {})
        self.assertEqual(caught.exception.code, "auxiliary_restore_failed")
        self.assertEqual(snapshot(self.out), self.previous)
        self.assertFalse(logs.exists())
        saved, = self.root.glob(".nova_aux_*/previous")
        self.assertIn(str(saved), caught.exception.message)
        self.assertEqual(snapshot(saved), original)
        saved.rename(logs)
        self.assertEqual(snapshot(logs), original)

        # A later occupant of the same temporary name does not belong to this export.
        scratch = self.root / "private"
        candidate = scratch / "candidate"
        candidate.mkdir(parents=True)
        owned = candidate.stat()
        candidate.rename(scratch / "moved")
        candidate.mkdir()
        (candidate / "notes").write_bytes(b"keep")
        pipeline._discard_candidate(candidate, owned)
        self.assertEqual((candidate / "notes").read_bytes(), b"keep")

    def test_recover_before_staging_and_retry_failed_recovery(self):
        self.out.rename(self.backup)
        with patch.object(os, "replace", side_effect=PermissionError("restore blocked")):
            with self.assertRaisesRegex(PermissionError, "restore blocked"):
                export(self.root, fail_at_stage="01_validate_config")
        self.assertEqual(snapshot(self.backup), self.previous)
        with self.assertRaises(pipeline.PipelineError) as failure:
            export(self.root, fail_at_stage="01_validate_config")
        self.assertEqual(failure.exception.code, "injected_mid_stage_failure")
        self.assertEqual(snapshot(self.out), self.previous)
        self.assertFalse(self.backup.exists())

    def test_interrupted_cleanup_never_reverts_committed_release(self):
        self.interrupt(self.out)
        committed = snapshot(self.out)
        self.assertIn("build-manifest.json", committed)
        self.assertNotIn("previous.txt", committed)
        with self.assertRaises(pipeline.PipelineError):
            export(self.root, fail_at_stage="09_smoke_report")
        self.assertEqual(snapshot(self.out), committed)
        self.assertTrue(export(self.root)["ok"])
        self.assertFalse(self.backup.exists())

    def test_log_cleanup_cannot_remove_release_or_use_its_backup(self):
        self.out.rename(self.backup)
        for logs in (self.root, self.backup, self.backup / "logs"):
            with self.subTest(logs=logs):
                with self.assertRaises(pipeline.PipelineError) as failure:
                    export(self.root, stage_logs_dir=logs)
                self.assertEqual(failure.exception.code, "stage_logs_inside_output")
                self.assertFalse(self.out.exists())
                self.assertEqual(snapshot(self.backup), self.previous)
        with self.assertRaises(pipeline.PipelineError) as failure:
            export(self.root, stage_logs_dir=self.root / "logs", fail_at_stage="05_plan_generate")
        self.assertEqual(failure.exception.code, "injected_mid_stage_failure")
        self.assertEqual(snapshot(self.out), self.previous)
        self.assertFalse(self.backup.exists())

    def test_cache_overlap_rejected_before_restore_and_before_cooking(self):
        staging = self.root / ".nova_staging_web"
        for interrupted in (False, True):
            if interrupted:
                self.out.rename(self.backup)
            for cache in (self.out, self.out / "cache", self.root, staging, staging / "cache",
                          self.backup, self.backup / "cache"):
                with self.subTest(cache=cache, interrupted=interrupted):
                    with self.assertRaises(pipeline.PipelineError) as failure:
                        export(self.root, cache_dir=cache, fail_at_stage="05_plan_generate")
                    self.assertEqual(failure.exception.stage, "01_validate_config")
                    self.assertTrue(failure.exception.code.startswith("cache_dir_overlaps_"))
                    self.assertEqual(snapshot(self.backup if interrupted else self.out), self.previous)
                    self.assertFalse((self.out if interrupted else self.backup).exists())
                    self.assertFalse(staging.exists())
        # A disjoint retry restores the old release and still reaches the injected failure.
        cache = self.root / "web_cache"
        with self.assertRaises(pipeline.PipelineError) as failure:
            export(self.root, cache_dir=cache, fail_at_stage="05_plan_generate")
        self.assertEqual(failure.exception.stage, "05_plan_generate")
        self.assertEqual(snapshot(self.out), self.previous)
        self.assertFalse(self.backup.exists())
        self.assertTrue((cache / "build_cache.json").is_file())

    def test_publish_directory_aliases_rejected(self):
        staging = self.root / ".nova_staging_web"
        alias = self.root / "alias"

        def make_alias(link, target):
            try:
                link.symlink_to(target, target_is_directory=True)
            except OSError as exc:
                if sys.platform != "win32" or exc.winerror != 1314:
                    raise
                # Windows without SeCreateSymbolicLinkPrivilege still supports
                # directory junctions. Exercise the same real path collisions.
                import _winapi
                _winapi.CreateJunction(str(target), str(link))
                self.assertEqual(link.lstat().st_reparse_tag, stat.IO_REPARSE_TAG_MOUNT_POINT)
                self.assertTrue(link.samefile(target))
                return True
            self.assertTrue(link.is_symlink())
            return False

        try:
            make_alias(alias, self.out)
        except NotImplementedError as exc:
            self.skipTest(f"directory symlinks unavailable: {exc}")
        for options in ({"cache_dir": alias / "missing"}, {"stage_logs_dir": alias}):
            with self.subTest(options=options):
                with self.assertRaises(pipeline.PipelineError) as failure:
                    export(self.root, **options)
                self.assertEqual(failure.exception.stage, "01_validate_config")
                self.assertEqual(snapshot(self.out), self.previous)
                self.assertFalse(staging.exists())
        for link, target, code in (
            (staging, self.out, "staging_dir_overlaps_output"),
            (self.backup, self.out, "backup_dir_overlaps_output"),
            (self.backup, staging, "backup_dir_overlaps_staging"),
        ):
            with self.subTest(link=link, target=target):
                target.mkdir(exist_ok=True)
                junction = make_alias(link, target)
                try:
                    with self.assertRaises(pipeline.PipelineError) as failure:
                        export(self.root)
                    self.assertEqual(failure.exception.stage, "01_validate_config")
                    # Symlinks are rejected before the real-path overlap check for junctions.
                    self.assertEqual(failure.exception.code, code if junction else "staging_symlink_rejected")
                    if junction:
                        self.assertEqual(link.lstat().st_reparse_tag, stat.IO_REPARSE_TAG_MOUNT_POINT)
                    else:
                        self.assertTrue(link.is_symlink())
                        # Still cover the overlap diagnostic on hosts without junctions.
                        with self.assertRaises(pipeline.PipelineError) as overlap:
                            pipeline._check_publish_directories(output=self.out, staging=staging, backup=self.backup)
                        self.assertEqual(overlap.exception.code, code)
                    self.assertTrue(link.samefile(target))
                    self.assertEqual(snapshot(self.out), self.previous)
                finally:
                    if junction:
                        link.rmdir()
                    else:
                        link.unlink()

    def test_logs_cannot_replace_the_validated_package_or_overlap_staging(self):
        staging = self.root / ".nova_staging_web"
        staging.mkdir()
        marker = staging / "prior-stage.txt"
        marker.write_bytes(b"prior stage")
        for logs in (staging / "package", staging / "package/logs", staging / "stages", staging, self.root):
            with self.subTest(logs=logs):
                with self.assertRaises(pipeline.PipelineError) as failure:
                    export(self.root, stage_logs_dir=logs)
                self.assertEqual(failure.exception.stage, "01_validate_config")
                self.assertEqual(failure.exception.code, "stage_logs_inside_output")
                self.assertEqual(snapshot(self.out), self.previous)
                self.assertEqual(marker.read_bytes(), b"prior stage")

        # A sibling with the same prefix is a valid log destination.
        separate = self.root / ".nova_staging_web_logs"
        result = export(self.root, stage_logs_dir=separate)
        self.assertTrue(result["ok"])
        self.assertTrue(Path(result["manifestPath"]).is_file())
        self.assertTrue((separate / "09_smoke_report/stage.log").is_file())
        self.assertFalse(list(self.out.rglob("stage.log")))

    def test_c25_invalid_inputs_and_low_disk_space_preserve_previous_release(self):
        # 1. Insufficient disk space before swap stops publish and preserves previous release.
        low_disk = shutil._ntuple_diskusage(1024, 1020, 4)
        with patch.object(shutil, "disk_usage", return_value=low_disk):
            with self.assertRaises(pipeline.PipelineError) as failure:
                export(self.root)
            self.assertEqual(failure.exception.code, "insufficient_disk_space")
            self.assertEqual(snapshot(self.out), self.previous)
            self.assertFalse(self.backup.exists())

        # 2. Missing simulationMode fails before touching published release.
        cfg_path = self.root / "game" / "nova.project.json"
        orig_cfg = cfg_path.read_text(encoding="utf-8")
        bad_cfg = json.loads(orig_cfg)
        bad_cfg.pop("simulationMode", None)
        cfg_path.write_text(json.dumps(bad_cfg, indent=2), encoding="utf-8")
        try:
            with self.assertRaises(pipeline.PipelineError) as failure:
                export(self.root)
            self.assertEqual(failure.exception.code, "missing_simulation_mode")
            self.assertEqual(snapshot(self.out), self.previous)
        finally:
            cfg_path.write_text(orig_cfg, encoding="utf-8")

        # 3. Recovery after abrupt interruption followed by clean export succeeds and replaces release atomically.
        self.interrupt(self.backup)
        self.assertFalse(self.out.exists())
        self.assertTrue(export(self.root)["ok"])
        self.assertFalse(self.backup.exists())
        self.assertTrue((self.out / "build-manifest.json").is_file())


def load_tests(loader, tests, pattern):
    if __package__:
        from .script_case_workers import independent_cases
    else:
        from script_case_workers import independent_cases
    # Estimate the expensive exports (including the abrupt child). Early
    # validation rejections do not normally reach shader packaging.
    costs = None
    if os.environ.get("NOVA_SCRIPT_TEST_OVERLAP") == "1":
        costs = {
            "test_interrupted_swap_then_failed_install_preserves_last_release": 5,
            "test_interrupted_cleanup_never_reverts_committed_release": 4,
            "test_c25_invalid_inputs_and_low_disk_space_preserve_previous_release": 3,
            "test_unpublished_manifest_unavailable_after_stage_rejection": 3,
            "test_logs_cannot_replace_the_validated_package_or_overlap_staging": 2,
        }
    return independent_cases(tests, loader=loader, pattern=pattern, costs=costs)


if __name__ == "__main__":
    if len(sys.argv) == 4 and sys.argv[1] == "--interrupt":
        interrupt_export(Path(sys.argv[2]), sys.argv[3])
    else:
        unittest.main()
