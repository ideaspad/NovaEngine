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
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory(prefix="nova-publish-"))).resolve()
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


if __name__ == "__main__":
    if len(sys.argv) == 4 and sys.argv[1] == "--interrupt":
        interrupt_export(Path(sys.argv[2]), sys.argv[3])
    else:
        unittest.main()
