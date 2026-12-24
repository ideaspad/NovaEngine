"""Unit tests for tools/qa_cli (TASK-005-11 / QA-01..03)."""
from __future__ import annotations

import ast
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import sys
import tempfile
import unittest
from unittest import mock
import zlib

sys.dont_write_bytecode = True

CLI_DIR = Path(__file__).resolve().parent
REPO_ROOT = CLI_DIR.parents[1]
FIXTURE_DIR = REPO_ROOT / "tests" / "authoring" / "fixture_project"
if str(CLI_DIR) not in sys.path:
    sys.path.insert(0, str(CLI_DIR))

from qa_core.pipeline import (
    QaBuildError,
    _check_export_identity,
    _install_qa,
    _qa_output_identity,
    _resolve_export,
    audit_exported_shaders,
    run_headless_build,
    run_project_preflight,
    validate_exported_shaders,
)
from nova_qa import main as qa_main
from qa_core.runner import audit_link_map, audit_native_pe_imports, audit_wasm_imports, validate_png_bytes
from qa_core.session import (
    export_failure_report,
    load_project_inputs,
    replay_from_failure_report,
    run_compile_check,
    run_deterministic_replay,
    run_gpu_capture_verification,
    run_qa02_session,
    verify_gpu_capture_session,
)


def _make_valid_rgba8_png(width: int = 4, height: int = 2) -> bytes:
    def chunk(tag: bytes, payload: bytes) -> bytes:
        crc = zlib.crc32(tag + payload) & 0xFFFFFFFF
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    raw = b"".join(b"\x00" + bytes([20, 120, 220, 255]) * width for _ in range(height))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b"")


class TestQaCli(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = Path(tempfile.mkdtemp(prefix="nova_qa_unit_"))

    def tearDown(self) -> None:
        shutil.rmtree(self.tmp, ignore_errors=True)

    def test_gpu_request_rejected_without_runner_or_software_fallback(self) -> None:
        for cmd, extra in (
            ("capture-frame", ["--project", str(FIXTURE_DIR)]),
            ("run", ["--project", str(FIXTURE_DIR)]),
            ("session-qa02", ["--project", str(FIXTURE_DIR)]),
            ("replay", ["--report", str(self.tmp / "missing.json")]),
        ):
            with self.subTest(cmd=cmd), mock.patch("nova_qa._emit") as emit, \
                    mock.patch("qa_core.session.invoke_qa_runner") as runner:
                rc = qa_main([cmd, "--runner", "unused", "--capture-provider", "gpu",
                              "--out", str(self.tmp / "out"), *extra])
                runner.assert_not_called()
                self.assertEqual(rc, 2)
                error = emit.call_args.args[0]
                self.assertFalse(error["ok"])
                self.assertEqual(error["code"], "UnsupportedPlatform")
                self.assertEqual(error["captureStatus"], "unsupported_gpu")
                self.assertEqual(error["captureSource"], "none")
                self.assertIs(error["gpuReadback"], False)
                self.assertIsNone(error["pixels"])
                self.assertFalse((self.tmp / "out").exists())

    def test_legacy_offscreen_png_explicitly_labelled_software(self) -> None:
        result = {"ok": True, "leaks": 0, "captureStatus": "captured_offscreen",
                  "pixels": {"pngHex": _make_valid_rgba8_png().hex()}}
        with mock.patch("qa_core.session.invoke_qa_runner", return_value=(0, result, "")):
            rc, summary = run_deterministic_replay(
                project_dir=FIXTURE_DIR, native_runner=self.tmp / "runner", repeats=1,
                capture_provider="offscreen", out_dir=self.tmp,
            )
        self.assertEqual(rc, 0, summary)
        for entry in (summary, summary["pixels"], json.loads((self.tmp / "replay_summary.json").read_text())):
            self.assertEqual(entry["captureSource"], "software_offscreen")
            self.assertIs(entry["gpuReadback"], False)

    def test_qa02_rejects_gpu_claim_from_software_runner(self) -> None:
        for claim in ({"gpuReadback": True}, {"captureSource": "gpu"}, {"captureStatus": "captured_gpu"}):
            result = {"ok": True, "leaks": 0, "captureStatus": "captured_offscreen", **claim}
            with self.subTest(claim=claim), mock.patch("qa_core.session.invoke_qa_runner", return_value=(0, result, "")):
                rc, summary = run_qa02_session(
                    project_dir=FIXTURE_DIR, runner_path=self.tmp / "runner",
                    capture_provider="offscreen", out_dir=self.tmp,
                )
                self.assertEqual(rc, 2)
                self.assertEqual(summary["error"], "capture_source_mismatch")
                self.assertFalse(list(self.tmp.glob("*.png")))

    def test_no_shell_true_anywhere_in_qa_cli(self) -> None:
        py_files = sorted(CLI_DIR.rglob("*.py"))
        self.assertGreaterEqual(len(py_files), 5)
        for path in py_files:
            if path.name == "test_qa_cli.py":
                continue
            tree = ast.parse(path.read_text(encoding="utf-8"), filename=str(path))
            for node in ast.walk(tree):
                if isinstance(node, ast.Call):
                    for kw in node.keywords:
                        if kw.arg == "shell":
                            self.assertIsInstance(kw.value, ast.Constant, f"{path}: non-constant shell=")
                            self.assertFalse(kw.value.value, f"{path}: shell=True is strictly forbidden")

    def test_link_map_audit_accepts_headless_and_rejects_gpu_window(self) -> None:
        clean_map = self.tmp / "clean.map"
        clean_map.write_text(
            "libnova_ai_probe.a(ai_probe.cpp.obj)\n"
            "libnova_script_reload.a(reload_session.cpp.obj)\n"
            "libnova_localization.a(localization_server.cpp.obj)\n"
            "libnova_vfx.a(vfx_system.cpp.obj)\n"
            "libnova_scene.a(world.cpp.obj)\n",
            encoding="utf-8",
        )
        res = audit_link_map(clean_map)
        self.assertTrue(res["ok"])
        self.assertEqual(res["forbiddenMatches"], [])

        for bad_entry in (
            "libnova_rhi.a(null_device.cpp.obj)",
            "libnova_renderer_2d.a(batcher.cpp.obj)",
            "libnova_ui.a(rmlui.cpp.obj)",
            "libnova_render_core.a(render_pass.cpp.obj)",
            "vulkan-1.dll",
            "opengl32.dll",
            "user32.dll",
            "gdi32.dll",
            "glfw3.lib",
        ):
            bad_map = self.tmp / "bad.map"
            bad_map.write_text(f"libnova_ai_probe.a(x.o)\n{bad_entry}\n", encoding="utf-8")
            bad_res = audit_link_map(bad_map)
            self.assertFalse(bad_res["ok"], f"expected link audit failure for {bad_entry}")

    def test_png_structural_validation(self) -> None:
        valid_png = _make_valid_rgba8_png(4, 2)
        info = validate_png_bytes(valid_png)
        self.assertTrue(info["valid"])
        self.assertEqual(info["width"], 4)
        self.assertEqual(info["height"], 2)
        self.assertEqual(len(info["sha256"]), 64)

        # Fake / non-PNG bytes must fail.
        with self.assertRaises(ValueError):
            validate_png_bytes(b"FAKE_PNG_NOT_REAL_BYTES")

        # Corrupted CRC must fail.
        corrupted = bytearray(valid_png)
        corrupted[-1] ^= 0xFF
        with self.assertRaises(ValueError):
            validate_png_bytes(bytes(corrupted))

        # Trailing bytes after IEND must fail.
        with self.assertRaises(ValueError):
            validate_png_bytes(valid_png + b"\x00")

        # Duplicate IHDR must fail.
        ihdr_chunk = valid_png[8 : 8 + 12 + 13]
        with self.assertRaises(ValueError):
            validate_png_bytes(valid_png[:8] + ihdr_chunk + valid_png[8:])

    def test_fixture_project_loads_cleanly(self) -> None:
        proj = load_project_inputs(FIXTURE_DIR)
        self.assertEqual(proj["projectName"], "AuthoringFixture2D")
        self.assertEqual(proj["seed"], 42)
        self.assertEqual(proj["ticks"], 24)
        self.assertIn("delta * 10", proj["script"])
        self.assertIn("delta * 20", proj["upgradeScript"])
        self.assertIn("delta : float", proj["brokenScript"])
        self.assertIn("ui.score", proj["enCsv"])
        self.assertIn("得分", proj["zhCsv"])

    def test_in_repo_output_rejected(self) -> None:
        with self.assertRaises(QaBuildError) as ctx:
            run_headless_build(
                project_dir=FIXTURE_DIR,
                out_dir=REPO_ROOT / "tests" / "authoring" / "should_never_exist",
                targets=("wasm",),
            )
        self.assertEqual(ctx.exception.code, "in_repo_output")

    def _qa_tree(self, path: Path, content: str) -> None:
        path.mkdir(parents=True)
        (path / "qa-build-manifest.json").write_text(json.dumps({
            "ok": True, "runners": {"wasm": {}}, "publishedDir": str(self.tmp / "out")
        }), encoding="utf-8")
        (path / "proof").write_text(content, encoding="utf-8")

    def test_install_restores_previous_and_same_candidate_can_retry(self) -> None:
        out, candidate = self.tmp / "out", self.tmp / "work" / "new"
        self._qa_tree(out, "old")
        self._qa_tree(candidate, "new")
        identity = _qa_output_identity(out)
        replace = os.replace

        def locked(source: Path, target: Path) -> None:
            if source == candidate:
                raise PermissionError("in use")
            replace(source, target)

        with mock.patch.object(os, "replace", side_effect=locked), self.assertRaises(QaBuildError) as ctx:
            _install_qa(candidate, out, identity)
        self.assertEqual(ctx.exception.code, "install_failed")
        self.assertEqual((out / "proof").read_text(), "old")
        self.assertEqual((candidate / "proof").read_text(), "new")
        self.assertFalse((candidate.parent / "previous").exists())
        _install_qa(candidate, out, identity)
        self.assertEqual((out / "proof").read_text(), "new")
        self.assertEqual(list(candidate.parent.iterdir()), [])

    def test_qa_interrupt_after_either_rename_preserves_live_directory(self) -> None:
        out, candidate = self.tmp / "out", self.tmp / "work" / "new"
        self._qa_tree(out, "previous")
        self._qa_tree(candidate, "replacement")
        original = _qa_output_identity(out)
        backup = candidate.parent / "previous"
        replace = os.replace

        def interrupt_after_backup(source: Path, target: Path) -> None:
            replace(source, target)
            if target == backup:
                raise KeyboardInterrupt

        with mock.patch.object(os, "replace", side_effect=interrupt_after_backup), self.assertRaises(KeyboardInterrupt):
            _install_qa(candidate, out, original)
        self.assertTrue((out / "proof").is_file())
        self.assertEqual((out / "proof").read_text(), "previous")
        self.assertEqual((candidate / "proof").read_text(), "replacement")
        self.assertFalse(backup.exists())

        def interrupt_after_install(source: Path, target: Path) -> None:
            replace(source, target)
            if source == candidate:
                raise KeyboardInterrupt

        with mock.patch.object(os, "replace", side_effect=interrupt_after_install), self.assertRaises(KeyboardInterrupt):
            _install_qa(candidate, out, original)
        self.assertEqual((out / "proof").read_text(), "replacement")
        self.assertFalse(candidate.exists())
        self.assertEqual((backup / "proof").read_text(), "previous")

    def test_qa_prior_publication_can_upgrade_in_place_but_not_as_a_copy(self) -> None:
        out, candidate = self.tmp / "out", self.tmp / "work" / "new"
        self._qa_tree(out, "previous")
        self._qa_tree(candidate, "replacement")
        copied = self.tmp / "manual-copy"
        shutil.copytree(out, copied)
        with self.assertRaises(QaBuildError) as ctx:
            _qa_output_identity(copied)
        self.assertEqual(ctx.exception.code, "unrelated_output")
        _install_qa(candidate, out, _qa_output_identity(out))
        self.assertEqual((out / "proof").read_text(), "replacement")
        self.assertEqual((copied / "proof").read_text(), "previous")
        self.assertFalse((candidate.parent / "previous").exists())

    @unittest.skipUnless(os.name == "nt", "Windows publication paths")
    def test_qa_publication_checks_the_final_windows_path_before_either_rename(self) -> None:
        def extended(path: Path) -> Path:
            raw = str(path.absolute())
            if raw.startswith("\\\\?\\"):
                return path
            if raw.startswith("\\\\"):
                return Path("\\\\?\\UNC\\" + raw[2:])
            return Path("\\\\?\\" + raw)

        def units(path: Path) -> int:
            return len(str(path).encode("utf-16-le")) // 2

        for use_prefix in (False, True):
            with self.subTest(extended=use_prefix):
                base = self.tmp / ("extended" if use_prefix else "plain")
                base.mkdir()
                root = extended(base) if use_prefix else base
                out = root / ("out" + "\U0001f680" * 24)
                candidate = root / "work" / "new"
                self._qa_tree(out, "previous")
                self._qa_tree(candidate, "new")
                for tree in (out, candidate):
                    manifest = tree / "qa-build-manifest.json"
                    data = json.loads(manifest.read_text(encoding="utf-8"))
                    data["publishedDir"] = str(out)
                    manifest.write_text(json.dumps(data), encoding="utf-8")
                relative = Path("exported_package") / ("x" * (262 - units(out / "exported_package") - 1))
                final = out / relative
                self.assertEqual(units(final), 262)
                self.assertLess(len(str(final)), 260)
                (candidate / relative).parent.mkdir()
                (candidate / relative).write_bytes(b"asset")

                # Establish the host's actual read capability independently.
                control = root / ("c" * (262 - units(root) - 1))
                extended(control).write_bytes(b"control")
                try:
                    try:
                        supported = control.read_bytes() == b"control"
                    except OSError:
                        supported = False
                finally:
                    extended(control).unlink()
                if use_prefix:
                    self.assertTrue(supported)
                previous = _qa_output_identity(out)
                if supported:
                    _install_qa(candidate, out, previous)
                    try:
                        self.assertEqual(final.read_bytes(), b"asset")
                        self.assertEqual((out / "proof").read_text(), "new")
                    finally:
                        extended(final).unlink()
                else:
                    with mock.patch.object(os, "replace") as move, self.assertRaises(QaBuildError) as ctx:
                        _install_qa(candidate, out, previous)
                    move.assert_not_called()
                    self.assertEqual(ctx.exception.code, "output_path_unusable")
                    self.assertEqual(ctx.exception.details["utf16Units"], 262)
                    self.assertEqual((out / "proof").read_text(), "previous")
                    self.assertEqual((candidate / relative).read_bytes(), b"asset")
                self.assertFalse((candidate.parent / "previous").exists())

    @unittest.skipUnless(os.name == "nt", "Windows extended and ordinary path aliases")
    def test_qa_mixed_windows_path_forms_preserve_overlap_checks(self) -> None:
        base = self.tmp.resolve()
        ordinary = str(base)
        if ordinary.startswith("\\\\?\\UNC\\"):
            base = Path("\\\\" + ordinary[8:])
        elif ordinary.startswith("\\\\?\\"):
            base = Path(ordinary[4:])
        raw = str(base)
        extended = Path("\\\\?\\UNC\\" + raw[2:] if raw.startswith("\\\\") else "\\\\?\\" + raw)
        source, repo = base / "data" / "game", base / "repo"
        source.mkdir(parents=True)
        repo.mkdir()
        with mock.patch("qa_core.pipeline.REPO_ROOT", repo), mock.patch("qa_core.pipeline._resolve_export") as resolve:
            resolve.side_effect = AssertionError("Overlap reached export resolution")
            for project, out, reason in (
                (source, extended / "data" / "game" / "out", "project_overlap"),
                (extended / "data" / "game", source / "new" / "out", "project_overlap"),
                (source, extended / "data", "project_overlap"),
                (source, extended / "repo" / "out", "in_repo_output"),
                (source, extended, "in_repo_output"),
            ):
                with self.subTest(project=project, out=out):
                    with self.assertRaises(QaBuildError) as ctx:
                        run_headless_build(project_dir=project, out_dir=out, targets=("wasm",))
                    self.assertEqual(ctx.exception.code, reason)
            resolve.assert_not_called()

    def test_blocked_restore_reports_and_preserves_previous(self) -> None:
        out, candidate = self.tmp / "out", self.tmp / "work" / "new"
        self._qa_tree(out, "only previous copy")
        self._qa_tree(candidate, "candidate")
        replace = os.replace

        def locked(source: Path, target: Path) -> None:
            if target == out:
                raise PermissionError("busy")
            replace(source, target)

        with mock.patch.object(os, "replace", side_effect=locked), self.assertRaises(QaBuildError) as ctx:
            _install_qa(candidate, out, _qa_output_identity(out))
        self.assertEqual(ctx.exception.code, "restore_failed")
        recovery = Path(ctx.exception.details["previous"])
        self.assertEqual(recovery, candidate.parent / "previous")
        self.assertEqual((recovery / "proof").read_text(), "only previous copy")
        self.assertFalse(out.exists())

    def test_foreign_or_replaced_output_is_not_removed(self) -> None:
        out, candidate = self.tmp / "out", self.tmp / "work" / "new"
        self._qa_tree(candidate, "candidate")
        out.mkdir()
        (out / "user.txt").write_text("keep")
        with self.assertRaises(QaBuildError) as ctx:
            run_headless_build(project_dir=FIXTURE_DIR, out_dir=out, targets=("wasm",))
        self.assertEqual(ctx.exception.code, "unrelated_output")
        self.assertEqual((out / "user.txt").read_text(), "keep")
        out.rename(self.tmp / "unrelated")
        self._qa_tree(out, "first")
        identity = _qa_output_identity(out)
        out.rename(self.tmp / "first")
        self._qa_tree(out, "second")
        for original in (None, identity):
            with self.assertRaises(QaBuildError) as ctx:
                _install_qa(candidate, out, original)
            self.assertEqual(ctx.exception.code, "output_changed")
        self.assertEqual((out / "proof").read_text(), "second")
        self.assertEqual((candidate / "proof").read_text(), "candidate")

    def test_qa_private_staging_preserves_old_name_and_output(self) -> None:
        # A nested export used to repeat the destination name in two staging paths.
        out = self.tmp / ("out" + "x" * 50)
        old_staging = self.tmp / f".{out.name}.staging"
        old_staging.mkdir()
        (old_staging / "marker").write_bytes(b"previous attempt")
        out.mkdir()
        original = set(self.tmp.iterdir())
        with self.assertRaises(QaBuildError) as ctx:
            run_headless_build(project_dir=FIXTURE_DIR, out_dir=out, targets=("wasm",),
                               fail_export_stage="05_plan_generate")
        self.assertEqual(ctx.exception.code, "project_export_failed")
        diagnostic = json.loads(ctx.exception.details["stderr"])
        self.assertEqual(diagnostic["code"], "injected_mid_stage_failure")
        self.assertEqual(diagnostic["stage"], "05_plan_generate")
        self.assertEqual((old_staging / "marker").read_bytes(), b"previous attempt")
        self.assertEqual(list(out.iterdir()), [])
        self.assertEqual(set(self.tmp.iterdir()), original)

    def test_negative_cook_failure_blocks_publication(self) -> None:
        out_dir = self.tmp / "neg_cook_pub"
        with self.assertRaises(QaBuildError) as ctx:
            run_headless_build(
                project_dir=FIXTURE_DIR,
                out_dir=out_dir,
                targets=("wasm",),
                fail_cook=True,
            )
        self.assertEqual(ctx.exception.code, "asset_cook_failed")
        self.assertNotIn("unrecognized arguments", ctx.exception.details.get("stderr", ""))
        self.assertFalse(out_dir.exists(), "failed asset cook must never publish out_dir")

    def test_negative_export_failure_blocks_publication(self) -> None:
        out_dir = self.tmp / "neg_export_pub"
        with self.assertRaises(QaBuildError) as ctx:
            run_headless_build(
                project_dir=FIXTURE_DIR,
                out_dir=out_dir,
                targets=("wasm",),
                fail_export_stage="05_plan_generate",
            )
        self.assertEqual(ctx.exception.code, "project_export_failed")
        diagnostic = json.loads(ctx.exception.details["stderr"])
        self.assertEqual(diagnostic["code"], "injected_mid_stage_failure")
        self.assertEqual(diagnostic["stage"], "05_plan_generate")
        self.assertFalse(out_dir.exists(), "failed project export must never publish out_dir")

    def test_adr0021_retired_native_runner_and_windows_vulkan_rejected_cleanly(self) -> None:
        out_dir = self.tmp / "adr21_pub"
        with mock.patch("nova_qa._emit") as emit:
            rc = qa_main([
                "build",
                "--project", str(FIXTURE_DIR),
                "--out", str(out_dir),
                "--targets", "native,wasm",
            ])
            self.assertEqual(rc, 2)
            payload = emit.call_args.args[0]
            self.assertFalse(payload["ok"])
            self.assertEqual(payload["code"], "retired_target_adr0021")
            self.assertIn("ADR-0021", payload["message"])
            self.assertFalse(out_dir.exists())

        with mock.patch("nova_qa._emit") as emit:
            rc = qa_main([
                "build",
                "--project", str(FIXTURE_DIR),
                "--out", str(out_dir),
                "--targets", "wasm",
                "--cook-profile", "windows_vulkan",
            ])
            self.assertEqual(rc, 2)
            payload = emit.call_args.args[0]
            self.assertFalse(payload["ok"])
            self.assertEqual(payload["code"], "retired_cook_profile_adr0021")
            self.assertIn("ADR-0021", payload["message"])
            self.assertFalse(out_dir.exists())

        pe_audit = audit_native_pe_imports(self.tmp / "unused.exe", cwd=self.tmp, env={})
        self.assertFalse(pe_audit["ok"])
        self.assertEqual(pe_audit["code"], "retired_target_adr0021")

    def test_adr0020_retired_export_targets_and_profiles_rejected_cleanly(self) -> None:
        out_dir = self.tmp / "existing_pub"
        out_dir.mkdir()
        sentinel = out_dir / "keep.txt"
        sentinel.write_text("intact", encoding="utf-8")

        for retired_target in ("minigame_wx", "minigame_tt", "wechat", "douyin", "ohos", "harmonyos"):
            with self.subTest(export_target=retired_target), mock.patch("nova_qa._emit") as emit:
                rc = qa_main([
                    "build",
                    "--project", str(FIXTURE_DIR),
                    "--out", str(out_dir),
                    "--export-target", retired_target,
                ])
                self.assertEqual(rc, 2)
                payload = emit.call_args.args[0]
                self.assertFalse(payload["ok"])
                self.assertEqual(payload["code"], "retired_target_adr0020")
                self.assertIn("ADR-0020", payload["message"])
                self.assertEqual(sentinel.read_text(encoding="utf-8"), "intact")

        for retired_profile in ("release-2d-minigame-static", "release-2d-minigame-source"):
            with self.subTest(export_profile=retired_profile), mock.patch("nova_qa._emit") as emit:
                rc = qa_main([
                    "build",
                    "--project", str(FIXTURE_DIR),
                    "--out", str(out_dir),
                    "--export-target", "web",
                    "--export-profile", retired_profile,
                ])
                self.assertEqual(rc, 2)
                payload = emit.call_args.args[0]
                self.assertFalse(payload["ok"])
                self.assertEqual(payload["code"], "retired_profile_adr0020")
                self.assertIn("ADR-0020", payload["message"])
                self.assertEqual(sentinel.read_text(encoding="utf-8"), "intact")

    def test_qa_export_forwards_concrete_backend_and_cook_profile(self) -> None:
        for target, profile, request, backend, cook in (
            ("web", "web-static", None, "WebGL2", "web_webgl2"),
            ("web", "web-source", "WebGL2", "WebGL2", "web_webgl2"),
            ("windows", "windows-static", None, "D3D12", "windows_d3d12"),
            ("ios", "mobile", None, "Metal", "ios_metal"),
            ("android", "mobile", "GLES3", "GLES3", "android_gles3"),
            ("android", "mobile", "Vulkan", "Vulkan", "android_vulkan"),
        ):
            with self.subTest(target=target, backend=backend), mock.patch("nova_qa._emit") as emit, \
                    mock.patch("qa_core.pipeline.verify_cooked_bundle_dir") as readback, \
                    mock.patch("qa_core.pipeline.run_argv") as runner:
                # Exercise orchestration only. Stop before creating any package or QA runner.
                runner.side_effect = [(0, json.dumps({"tree": "a" * 64}), ""), (2, "", "stop at export")]
                args = ["build", "--project", str(FIXTURE_DIR), "--out", str(self.tmp / "pub"),
                        "--export-target", target, "--export-profile", "release-2d-" + profile]
                if request is not None:
                    args += ["--backend", request]
                self.assertEqual(qa_main(args), 2)
                self.assertEqual(emit.call_args.args[0]["code"], "project_export_failed")
                cook_cmd, export_cmd = [call.args[0] for call in runner.call_args_list]
                self.assertEqual(cook_cmd[cook_cmd.index("--profile") + 1], cook)
                self.assertEqual(readback.call_args.kwargs, {"expected_profile": cook, "expected_tree": "a" * 64})
                self.assertEqual(export_cmd[export_cmd.index("--target") + 1], target)
                self.assertEqual(export_cmd[export_cmd.index("--backend") + 1], backend)
                self.assertEqual(export_cmd[export_cmd.index("--profile") + 1], "release-2d-" + profile)
                if profile == "web-static":
                    self.assertEqual(export_cmd[export_cmd.index("--web-script-profile") + 1], "nano-aot")
                else:
                    self.assertNotIn("--web-script-profile", export_cmd)
                self.assertFalse((self.tmp / "pub").exists())

    def test_build_runner_errors_precede_export_and_preserve_prior_qa(self) -> None:
        out = self.tmp / "out"
        self._qa_tree(out, "keep")
        for targets, expected in (
            ((), "empty_targets"),
            (("wasm", "wasm"), "duplicate_target"),
            (("wasm", "other"), "unsupported_target"),
            (("other", "native", "native"), "retired_target_adr0021"),
        ):
            with self.subTest(targets=targets), mock.patch("qa_core.pipeline.run_argv") as runner:
                with self.assertRaises(QaBuildError) as ctx:
                    run_headless_build(project_dir=self.tmp / "missing", out_dir=out, targets=targets)
                self.assertEqual((ctx.exception.step, ctx.exception.code), ("00_preflight", expected))
                with mock.patch("nova_qa._emit") as emit:
                    rc = qa_main(["build", "--project", str(FIXTURE_DIR), "--out", str(out),
                                  "--targets", ",".join(targets) or " , "])
                self.assertEqual(rc, 2)
                self.assertEqual(emit.call_args.args[0]["code"], expected)
                runner.assert_not_called()
                self.assertEqual((out / "proof").read_text(), "keep")
                self.assertEqual(list(self.tmp.iterdir()), [out])

    def test_default_build_records_only_published_runner_paths(self) -> None:
        out = self.tmp / "out"
        self._qa_tree(out, "previous")
        caps, _ = _resolve_export(FIXTURE_DIR, "web", "release-2d-web-static", None, None)
        identity = {"target": caps["target"], "profile": caps["profile"], "buildId": "a" * 64}

        def invoke(argv, **kwargs):
            if "cook" in argv:
                return 0, json.dumps({"tree": "b" * 64}), ""
            if "export" in argv:
                dest = Path(argv[argv.index("--out") + 1])
                dest.mkdir()
                (dest / "build-manifest.json").write_text(
                    json.dumps({**identity, "capabilityTable": caps}), encoding="utf-8")
                return 0, json.dumps({**identity, "ok": True, "backend": caps["gpuBackend"]}), ""
            if "validate" in argv:
                return 0, '{"ok": true}', ""
            if "--build" in argv:
                build = Path(argv[argv.index("--build") + 1])
                (build / "bin").mkdir(parents=True)
                (build / "nova_qa_runner.map").write_text("libnova_test.a(test.o)", encoding="utf-8")
                for name in ("nova_qa_runner", "nova_qa_purity_probe"):
                    for ext in (".js", ".wasm"):
                        (build / "bin" / (name + ext)).write_bytes(b"artifact")
                return 0, "", ""
            if argv[0] == "node":
                return 0, "NOVA_QA_PURITY ok leaks=0", ""
            self.assertIn("-G", argv)
            return 0, "", ""

        with mock.patch("qa_core.pipeline.run_argv", side_effect=invoke), \
                mock.patch("qa_core.pipeline.verify_cooked_bundle_dir"), \
                mock.patch("qa_core.pipeline.audit_wasm_imports", return_value={"ok": True}):
            result = run_headless_build(project_dir=FIXTURE_DIR, out_dir=out)
        self.assertEqual(result, json.loads((out / "qa-build-manifest.json").read_text(encoding="utf-8")))
        self.assertEqual(set(result["runners"]), {"wasm"})
        record = result["runners"]["wasm"]
        for path, name in ((record["runnerPath"], "nova_qa_runner.js"),
                           (record["purityPath"], "nova_qa_purity_probe.js"),
                           (record["linkMapAudit"]["mapPath"], "nova_qa_runner.map")):
            self.assertEqual(Path(path), out.resolve() / "bin" / "wasm" / name)
            self.assertTrue(Path(path).read_bytes())
        self.assertTrue((out / "exported_package" / "build-manifest.json").is_file())
        self.assertFalse((out / "proof").exists())
        self.assertEqual(list(self.tmp.iterdir()), [out])

    def test_qa_export_mismatches_fail_before_cooking(self) -> None:
        out = self.tmp / "pub"
        out.mkdir()
        sentinel = out / "existing"
        sentinel.write_text("keep", encoding="utf-8")
        for target, profile, options, code in (
            ("windows", "web-static", [], "empty_target_profile_intersection"),
            ("windows", "windows-static", ["--backend", "Vulkan"], "unsupported_backend"),
            ("android", "mobile", [], "missing_backend"),
            ("android", "mobile", ["--backend", "WebGL2"], "unsupported_backend"),
            ("android", "mobile", ["--backend", "GLES3", "--cook-profile", "web_webgl2"], "cook_profile_mismatch"),
            ("android", "mobile", ["--backend", "Vulkan", "--cook-profile", "android_gles3"], "cook_profile_mismatch"),
            ("ios", "mobile", ["--backend", "metal"], "unsupported_backend"),
            ("web", "web-source", ["--backend", "Auto"], "unsupported_backend"),
        ):
            with self.subTest(target=target, options=options), mock.patch("nova_qa._emit") as emit, \
                    mock.patch("qa_core.pipeline.run_argv") as runner:
                self.assertEqual(qa_main(["build", "--project", str(FIXTURE_DIR), "--out", str(out),
                                          "--export-target", target, "--export-profile", "release-2d-" + profile,
                                          *options]), 2)
                self.assertEqual(emit.call_args.args[0]["code"], code)
                runner.assert_not_called()
                self.assertEqual(sentinel.read_text(encoding="utf-8"), "keep")

    def test_project_and_actual_manifest_must_match_request(self) -> None:
        (self.tmp / "nova.project.json").write_text('{"backend":"Vulkan"}', encoding="utf-8")
        with self.assertRaises(QaBuildError) as conflict:
            _resolve_export(self.tmp, "android", "release-2d-mobile", "GLES3", None)
        self.assertEqual(conflict.exception.code, "project_target_conflict")
        caps, _ = _resolve_export(self.tmp, "android", "release-2d-mobile", "Vulkan", "android_vulkan")
        identity = {"target": "android", "profile": "release-2d-mobile", "buildId": "a" * 64}
        report = {**identity, "ok": True, "backend": "Vulkan"}
        manifest = {**identity, "capabilityTable": caps}
        _check_export_identity(manifest, report, caps)
        for wrong in ({"gpuBackend": "GLES3"}, {"abis": ["x64"]}, {"profile": "release-2d-web-static"}):
            with self.subTest(wrong=wrong), self.assertRaises(QaBuildError) as mismatch:
                _check_export_identity({**manifest, "capabilityTable": {**caps, **wrong}}, report, caps)
            self.assertEqual(mismatch.exception.code, "export_identity_mismatch")
        for wrong in ({"buildId": "b" * 64}, {"backend": "GLES3"}):
            with self.subTest(wrong=wrong), self.assertRaises(QaBuildError):
                _check_export_identity(manifest, {**report, **wrong}, caps)

    def test_headless_refuses_fabricated_pixels_in_qa02_and_qa03(self) -> None:
        fake_payload_qa02 = {
            "ok": True,
            "leaks": 0,
            "captureStatus": "captured_offscreen",
            "pixels": {"fake": True},
            "frames": [{"pngHex": "00"}],
        }
        with mock.patch("qa_core.session.invoke_qa_runner", return_value=(0, fake_payload_qa02, "")):
            rc, res = run_qa02_session(
                project_dir=FIXTURE_DIR,
                runner_path=self.tmp / "dummy.js",
                out_dir=self.tmp / "qa02_bad",
                capture_provider="headless",
            )
            self.assertNotEqual(rc, 0)
            self.assertEqual(res["error"], "headless_qa02_fabricated_pixels")

        fake_payload_qa03 = {
            "failureDetected": True,
            "leaks": 0,
            "captureStatus": "captured_offscreen",
            "pixels": "fabricated",
            "fabricatedPixels": True,
        }
        with mock.patch("qa_core.session.invoke_qa_runner", return_value=(2, fake_payload_qa03, "")):
            rc, res = export_failure_report(
                project_dir=FIXTURE_DIR,
                runner_path=self.tmp / "dummy.js",
                scenario="headless_capture",
                report_path=self.tmp / "bad_report.json",
                work_dir=self.tmp,
            )
            self.assertNotEqual(rc, 0)
            self.assertEqual(res["error"], "headless_failure_report_fabricated_pixels")
            self.assertFalse((self.tmp / "bad_report.json").exists())

    def test_replay_without_out_uses_isolated_system_temp_dir(self) -> None:
        observed: list[tuple[Path, dict[str, str]]] = []
        ok_payload = {
            "ok": True,
            "leaks": 0,
            "captureStatus": "unsupported_headless",
            "pixels": None,
            "fabricatedPixels": False,
            "stateHash": "abc",
            "probeStateHash": "abc",
            "vfxDigest": "3",
            "localeDigest": "5",
            "score": 50,
            "vfxAliveParticles": 1,
        }

        def fake_invoke(_runner, _args, *, cwd, env, timeout=120):
            observed.append((Path(cwd).resolve(), dict(env)))
            self.assertTrue(Path(cwd).is_dir())
            return 0, dict(ok_payload), ""

        prev_cwd = Path.cwd()
        os.chdir(REPO_ROOT)
        try:
            with mock.patch("qa_core.session.invoke_qa_runner", side_effect=fake_invoke):
                rc, res = run_deterministic_replay(
                    project_dir=FIXTURE_DIR,
                    native_runner=self.tmp / "dummy.js",
                    repeats=2,
                    capture_provider="headless",
                    out_dir=None,
                )
        finally:
            os.chdir(prev_cwd)

        self.assertEqual(rc, 0)
        self.assertTrue(res["ok"])
        self.assertEqual(len(observed), 2)
        sys_temp = Path(tempfile.gettempdir()).resolve()
        for cwd_path, env_map in observed:
            self.assertFalse(cwd_path.is_relative_to(REPO_ROOT), f"cwd leaked into repo: {cwd_path}")
            self.assertTrue(cwd_path.is_relative_to(sys_temp), f"cwd not inside system temp: {cwd_path}")
            for var in ("TEMP", "TMP", "TMPDIR"):
                val = Path(env_map[var]).resolve()
                self.assertEqual(val, cwd_path)
                self.assertFalse(val.is_relative_to(REPO_ROOT), f"{var} leaked into repo: {val}")
            self.assertFalse(cwd_path.exists(), f"temporary work_dir was not cleaned up: {cwd_path}")

    def test_session_functions_reject_in_repo_output_and_isolate_default_work_dir(self) -> None:
        in_repo = REPO_ROOT / "should_never_be_created_by_qa_cli"
        with self.assertRaises(ValueError):
            run_deterministic_replay(
                project_dir=FIXTURE_DIR,
                native_runner=self.tmp / "dummy.js",
                out_dir=in_repo,
            )
        with self.assertRaises(ValueError):
            run_qa02_session(
                project_dir=FIXTURE_DIR,
                runner_path=self.tmp / "dummy.js",
                out_dir=in_repo,
            )
        with self.assertRaises(ValueError):
            export_failure_report(
                project_dir=FIXTURE_DIR,
                runner_path=self.tmp / "dummy.js",
                scenario="broken_script",
                report_path=in_repo / "report.json",
            )
        with self.assertRaises(ValueError):
            run_compile_check(
                project_dir=FIXTURE_DIR,
                runner_path=self.tmp / "dummy.js",
                work_dir=in_repo,
            )

        observed_cc: list[Path] = []

        def fake_cc(_runner, _args, *, cwd, env, timeout=120):
            observed_cc.append(Path(cwd).resolve())
            self.assertEqual(Path(env["TEMP"]).resolve(), Path(cwd).resolve())
            return 0, {"ok": True, "leaks": 0}, ""

        with mock.patch("qa_core.session.invoke_qa_runner", side_effect=fake_cc):
            rc, _ = run_compile_check(
                project_dir=FIXTURE_DIR,
                runner_path=self.tmp / "dummy.js",
                work_dir=None,
            )
        self.assertEqual(rc, 0)
        self.assertEqual(len(observed_cc), 1)
        self.assertFalse(observed_cc[0].is_relative_to(REPO_ROOT))
        self.assertFalse(observed_cc[0].exists())

        report_file = self.tmp / "failure_report.json"
        report_file.write_text(
            json.dumps({
                "projectDir": str(FIXTURE_DIR),
                "seed": 42,
                "ticks": 24,
                "scenario": "broken_script",
                "module": "script",
                "resourcePath": "scripts/game_broken.das",
                "line": 4,
                "tick": 0,
                "errorCode": "compile_error",
            }),
            encoding="utf-8",
        )
        observed_rep: list[Path] = []

        def fake_rep(_runner, _args, *, cwd, env, timeout=120):
            observed_rep.append(Path(cwd).resolve())
            self.assertEqual(Path(env["TEMP"]).resolve(), Path(cwd).resolve())
            return 2, {
                "failureDetected": True,
                "module": "script",
                "resourcePath": "scripts/game_broken.das",
                "line": 4,
                "tick": 0,
                "errorCode": "compile_error",
                "captureStatus": "unsupported_headless",
                "pixels": None,
                "fabricatedPixels": False,
                "leaks": 0,
            }, ""

        with mock.patch("qa_core.session.invoke_qa_runner", side_effect=fake_rep):
            rc, res = replay_from_failure_report(
                report_path=report_file,
                runner_path=self.tmp / "dummy.js",
                work_dir=None,
                verify_reproduction=True,
            )
        self.assertEqual(rc, 0)
        self.assertTrue(res["ok"])
        self.assertEqual(len(observed_rep), 1)
        self.assertFalse(observed_rep[0].is_relative_to(REPO_ROOT))
        self.assertFalse(observed_rep[0].exists())

    def _make_gpu_payload(
        self,
        *,
        source: str = "gpu_webgl2",
        adapter: str = "ANGLE (NVIDIA, NVIDIA GeForce RTX 2070 Direct3D11 vs_5_0 ps_5_0)",
    ) -> dict:
        png1 = _make_valid_rgba8_png(16, 16)
        png2 = _make_valid_rgba8_png(16, 16)
        sha1 = validate_png_bytes(png1)["sha256"]
        sha2 = validate_png_bytes(png2)["sha256"]
        return {
            "ok": True,
            "leaks": 0,
            "sessionId": 908,
            "worldEpoch": 1,
            "deviceEpoch": 7,
            "captureSource": source,
            "captures": [
                {
                    "captureSource": source,
                    "gpuReadback": True,
                    "fabricatedPixels": False,
                    "captureStatus": "captured_gpu",
                    "adapter": adapter,
                    "sessionId": 908,
                    "worldEpoch": 1,
                    "deviceEpoch": 7,
                    "gpuFrameId": 1,
                    "submittedFrameId": 1,
                    "simTick": 1,
                    "inputSeq": 2,
                    "domVersion": 2,
                    "domHitBox": {"id": "hit", "rect": [2, 2, 8, 6], "visible": True, "clickable": True},
                    "sceneSnapshot": {"sessionId": 908, "worldEpoch": 1, "simTick": 1, "inputSeq": 2, "domVersion": 2},
                    "pixels": {"pngHex": png1.hex(), "sha256": sha1},
                },
                {
                    "captureSource": source,
                    "gpuReadback": True,
                    "fabricatedPixels": False,
                    "captureStatus": "captured_gpu",
                    "adapter": adapter,
                    "sessionId": 908,
                    "worldEpoch": 1,
                    "deviceEpoch": 7,
                    "gpuFrameId": 2,
                    "submittedFrameId": 2,
                    "simTick": 2,
                    "inputSeq": 4,
                    "domVersion": 3,
                    "domHitBox": {"id": "hit", "rect": [2, 2, 8, 6], "visible": True, "clickable": True},
                    "sceneSnapshot": {"sessionId": 908, "worldEpoch": 1, "simTick": 2, "inputSeq": 4, "domVersion": 3},
                    "pixels": {"pngHex": png2.hex(), "sha256": sha2},
                },
            ],
        }

    def test_probe08_gpu_capture_malformed_fields(self) -> None:
        from qa_core.session import verify_gpu_capture_session

        def check(mutate, expected):
            payload = self._make_gpu_payload()
            mutate(payload, payload["captures"][0])
            rc, summary = verify_gpu_capture_session(payload)
            self.assertEqual(rc, 2, summary)
            self.assertEqual(summary["code"], expected, summary)

        for value in [float("nan"), float("inf"), -float("inf"), 10**500, False]:
            check(lambda _, r: r["domHitBox"]["rect"].__setitem__(0, value), "VersionMismatch")
        check(lambda _, r: r.pop("submittedFrameId"), "VersionMismatch")
        for key, value in [("simTick", True), ("worldEpoch", 1.0), ("deviceEpoch", 8),
                           ("frameId", 88), ("stateHash", "different")]:
            check(lambda _, r: r["sceneSnapshot"].update({key: value}), "VersionMismatch")
        check(lambda p, _: p.update(ok="false"), "InvalidState")
        check(lambda p, _: p.update(leaks=False), "InvalidState")

    def test_probe08_gpu_capture_verification_positive_and_four_negatives(self) -> None:
        for src, adapter in (
            ("gpu_webgl2", "ANGLE (NVIDIA, NVIDIA GeForce RTX 2070 Direct3D11 vs_5_0 ps_5_0)"),
            ("gpu_vulkan", "Adreno (TM) 640"),
            ("gpu_gles3", "Adreno (TM) 640"),
        ):
            payload = self._make_gpu_payload(source=src, adapter=adapter)
            out_dir = self.tmp / f"gpu_ok_{src}"
            report_file = self.tmp / f"{src}_report.json"
            report_file.write_text(json.dumps(payload), encoding="utf-8")
            rc, summary = run_gpu_capture_verification(report_path=report_file, out_dir=out_dir, expected_source=src)
            self.assertEqual(rc, 0, summary)
            self.assertTrue(summary["ok"])
            self.assertEqual(summary["captureSource"], src)
            self.assertIs(summary["gpuReadback"], True)
            self.assertEqual(len(summary["captures"]), 2)
            self.assertTrue((out_dir / "gpu_frame_001.png").is_file())
            self.assertTrue((out_dir / "gpu_capture_summary.json").is_file())

        # Negative 1: Software frame / software adapter rejected.
        for mutate in (
            lambda p: p["captures"][0].update({"captureSource": "software_offscreen"}),
            lambda p: p["captures"][0].update({"gpuReadback": False}),
            lambda p: p["captures"][0].update({"adapter": "Google SwiftShader"}),
        ):
            bad = self._make_gpu_payload()
            mutate(bad)
            rc, res = verify_gpu_capture_session(bad)
            self.assertEqual(rc, 2)
            self.assertEqual(res["code"], "UnsupportedPlatform")
            self.assertEqual(res["error"], "software_frame_rejected")

        # Negative 2: Stale device epoch rejected.
        stale = self._make_gpu_payload()
        stale["captures"][1]["deviceEpoch"] = 6
        rc, res = verify_gpu_capture_session(stale)
        self.assertEqual(rc, 2)
        self.assertEqual(res["code"], "DeviceLost")
        self.assertEqual(res["error"], "stale_device_epoch_rejected")

        # Negative 3: Missing readback / corrupt PNG rejected.
        missing = self._make_gpu_payload()
        missing["captures"][0]["pixels"] = None
        rc, res = verify_gpu_capture_session(missing)
        self.assertEqual(rc, 2)
        self.assertEqual(res["error"], "missing_gpu_readback_rejected")

        # Negative 4: Cross-session / cross-epoch / stale-frame splicing rejected.
        cross_sess = self._make_gpu_payload()
        cross_sess["captures"][1]["sessionId"] = 999
        rc, res = verify_gpu_capture_session(cross_sess)
        self.assertEqual(rc, 2)
        self.assertEqual(res["code"], "CrossContext")
        self.assertEqual(res["error"], "cross_session_splice_rejected")

        cross_epoch = self._make_gpu_payload()
        cross_epoch["captures"][1]["worldEpoch"] = 2
        rc, res = verify_gpu_capture_session(cross_epoch)
        self.assertEqual(rc, 2)
        self.assertEqual(res["code"], "CrossContext")
        self.assertEqual(res["error"], "cross_session_splice_rejected")

        stale_snap = self._make_gpu_payload()
        stale_snap["captures"][1]["sceneSnapshot"]["domVersion"] = 99
        rc, res = verify_gpu_capture_session(stale_snap)
        self.assertEqual(rc, 2)
        self.assertEqual(res["code"], "VersionMismatch")
        self.assertEqual(res["error"], "scene_snapshot_correlation_mismatch")

    def test_audit_wasm_imports_accepts_emscripten_3156_and_rejects_graphics(self) -> None:
        clean_imports = json.dumps([
            {"module": "env", "name": "emscripten_memcpy_js", "kind": "function"},
            {"module": "env", "name": "emscripten_memcpy_big", "kind": "function"},
            {"module": "env", "name": "__handle_stack_overflow", "kind": "function"},
            {"module": "wasi_snapshot_preview1", "name": "fd_write", "kind": "function"},
        ])
        with mock.patch("qa_core.runner.run_argv", return_value=(0, clean_imports, "")):
            res = audit_wasm_imports(self.tmp / "clean.wasm", cwd=self.tmp, env={})
            self.assertTrue(res["ok"], res)
            self.assertEqual(res["unexpectedNames"], [])
            self.assertEqual(res["unexpectedModules"], [])

        bad_imports = json.dumps([
            {"module": "env", "name": "emscripten_webgl_create_context", "kind": "function"},
            {"module": "wasi_snapshot_preview1", "name": "fd_write", "kind": "function"},
        ])
        with mock.patch("qa_core.runner.run_argv", return_value=(0, bad_imports, "")):
            res = audit_wasm_imports(self.tmp / "bad.wasm", cwd=self.tmp, env={})
            self.assertFalse(res["ok"])
            self.assertIn("emscripten_webgl_create_context", res["unexpectedNames"])

    def test_probe08_gpu_capture_accepts_generic_non_demo_world_payload(self) -> None:
        png = _make_valid_rgba8_png(16, 16)
        sha = validate_png_bytes(png)["sha256"]
        payload = {
            "ok": True,
            "leaks": 0,
            "sessionId": 4201,
            "worldEpoch": 2,
            "deviceEpoch": 3,
            "captureSource": "gpu_webgl2",
            "captures": [
                {
                    "captureSource": "gpu_webgl2",
                    "gpuReadback": True,
                    "fabricatedPixels": False,
                    "captureStatus": "captured_gpu",
                    "adapter": "ANGLE (NVIDIA, NVIDIA GeForce RTX 3060 Ti Direct3D11 vs_5_0 ps_5_0)",
                    "sessionId": 4201,
                    "worldEpoch": 2,
                    "deviceEpoch": 3,
                    "gpuFrameId": 1,
                    "submittedFrameId": 1,
                    "simTick": 12,
                    "inputSeq": 5,
                    "domVersion": 4,
                    "stateHash": "0x1122334455667788",
                    "domHitBox": {"id": "btn_attack", "rect": [2, 2, 10, 6], "visible": True, "clickable": True},
                    "sceneSnapshot": {
                        "sessionId": 4201,
                        "worldEpoch": 2,
                        "simTick": 12,
                        "inputSeq": 5,
                        "domVersion": 4,
                        "stateHash": "0x1122334455667788",
                        "entities": [{"name": "Hero", "observed": {"hp": 100, "wave": 3}}],
                    },
                    "pixels": {"pngHex": png.hex(), "sha256": sha},
                },
            ],
        }
        rc, summary = verify_gpu_capture_session(payload, expected_source="gpu_webgl2")
        self.assertEqual(rc, 0, summary)
        self.assertTrue(summary["ok"])
        self.assertEqual(summary["captures"][0]["domHitBox"]["id"], "btn_attack")

        payload["captures"][0]["sceneSnapshot"]["stateHash"] = "0xdeadbeefcafebabe"
        rc_bad, bad = verify_gpu_capture_session(payload, expected_source="gpu_webgl2")
        self.assertEqual(rc_bad, 2)
        self.assertEqual(bad["code"], "VersionMismatch")
        self.assertEqual(bad["error"], "scene_snapshot_correlation_mismatch")

    def _scaffold_external_project(self, name: str = "qa_preflight_game") -> Path:
        from nova_builder.scaffold import scaffold_project

        project_dir = self.tmp / name
        scaffold_project(project_dir, game_id=name, template="starter-2d")
        return project_dir

    def test_project_preflight_passes_on_valid_external_project_and_writes_report(self) -> None:
        project_dir = self._scaffold_external_project("qa_preflight_ok")
        out_dir = self.tmp / "preflight_out"

        rc, report = run_project_preflight(project_dir=project_dir, tier=0, out_dir=out_dir)
        self.assertEqual(rc, 0, report)
        self.assertTrue(report["ok"])
        self.assertEqual(report["mode"], "preflight")
        self.assertEqual(report["errorCount"], 0)
        self.assertEqual(report["failedStages"], [])
        self.assertTrue(report["checks"]["projectCheck"]["ok"])
        self.assertTrue(report["checks"]["vfxPreflight"]["ok"])
        self.assertGreaterEqual(report["checks"]["vfxPreflight"]["effectCount"], 1)
        self.assertEqual(report["checks"]["vfxPreflight"]["failedCount"], 0)

        report_file = out_dir / "preflight_report.json"
        self.assertTrue(report_file.is_file())
        loaded = json.loads(report_file.read_text(encoding="utf-8"))
        self.assertEqual(loaded, report)

        # CLI `nova_qa.py preflight` returns 0 and emits the structured report.
        with mock.patch("nova_qa._emit") as emit:
            cli_rc = qa_main(["preflight", "--project", str(project_dir), "--tier", "1"])
        self.assertEqual(cli_rc, 0)
        emitted = emit.call_args.args[0]
        self.assertTrue(emitted["ok"])
        self.assertEqual(emitted["tier"], 1)

    def test_project_preflight_reports_manifest_locale_and_schema2_vfx_failures(self) -> None:
        project_dir = self._scaffold_external_project("qa_preflight_fail")
        # Break Schema-2 VFX asset and locale CSV in the external temp project.
        vfx_path = project_dir / "vfx" / "spark_burst.effect.json"
        vfx_path.write_text(
            json.dumps({"schemaVersion": 2, "assetGuid": "bad_guid", "emitters": []}),
            encoding="utf-8",
        )
        en_locale = project_dir / "locales" / "en-US.csv"
        en_locale.write_text("key,text\nui.title,\"unterminated\n", encoding="utf-8")

        rc, report = run_project_preflight(project_dir=project_dir, tier=0)
        self.assertEqual(rc, 1, report)
        self.assertFalse(report["ok"])
        self.assertGreater(report["errorCount"], 0)
        self.assertIn("vfx-preflight", report["failedStages"])
        self.assertFalse(report["checks"]["vfxPreflight"]["ok"])
        self.assertGreaterEqual(report["checks"]["vfxPreflight"]["failedCount"], 1)
        vfx_codes = {d.get("code") for d in report["checks"]["vfxPreflight"]["diagnostics"]}
        self.assertIn("invalid_schema_version", vfx_codes)
        self.assertIn("invalid_guid", vfx_codes)
        self.assertTrue(any(d.get("source") == "vfx-preflight" for d in report["diagnostics"]))

        # CLI `run --preflight` blocks before invoking the runtime QA runner.
        with mock.patch("nova_qa._emit") as emit, \
                mock.patch("qa_core.session.invoke_qa_runner") as runner:
            cli_rc = qa_main([
                "run",
                "--project", str(project_dir),
                "--runner", str(self.tmp / "unused_runner.js"),
                "--preflight",
            ])
        runner.assert_not_called()
        self.assertEqual(cli_rc, 1)
        payload = emit.call_args.args[0]
        self.assertFalse(payload["ok"])
        self.assertEqual(payload["code"], "project_preflight_failed")
        self.assertFalse(payload["preflight"]["ok"])

    def test_project_preflight_rejects_in_repo_output_and_blocks_failed_build(self) -> None:
        project_dir = self._scaffold_external_project("qa_preflight_build_fail")
        with self.assertRaises(QaBuildError) as ctx:
            run_project_preflight(
                project_dir=project_dir,
                out_dir=REPO_ROOT / "should_never_be_created_preflight",
            )
        self.assertEqual(ctx.exception.code, "in_repo_output")

        # Corrupt the Schema-2 VFX file and verify `build --preflight` fails before cooking/publishing.
        (project_dir / "vfx" / "spark_burst.effect.json").write_text(
            json.dumps({"schema": 2, "assetGuid": "0000000000000000", "emitters": []}),
            encoding="utf-8",
        )
        out_dir = self.tmp / "blocked_build_out"
        with mock.patch("nova_qa._emit") as emit:
            cli_rc = qa_main([
                "build",
                "--project", str(project_dir),
                "--out", str(out_dir),
                "--preflight",
            ])
        self.assertEqual(cli_rc, 2)
        payload = emit.call_args.args[0]
        self.assertFalse(payload["ok"])
        self.assertEqual(payload["step"], "00_preflight")
        self.assertEqual(payload["code"], "project_preflight_failed")
        self.assertFalse(out_dir.exists(), "failed preflight must not publish out_dir")

    def test_cli_run_with_preflight_attaches_report_on_pass(self) -> None:
        project_dir = self._scaffold_external_project("qa_preflight_attach")
        out_dir = self.tmp / "run_with_preflight_out"
        fake_replay_result = (0, {"ok": True, "mode": "replay", "leaks": 0})
        with mock.patch("nova_qa._emit") as emit, \
                mock.patch("nova_qa.run_deterministic_replay", return_value=fake_replay_result) as replay:
            cli_rc = qa_main([
                "run",
                "--project", str(project_dir),
                "--runner", str(self.tmp / "dummy.js"),
                "--out", str(out_dir),
                "--preflight",
            ])
        self.assertEqual(cli_rc, 0)
        replay.assert_called_once()
        payload = emit.call_args.args[0]
        self.assertTrue(payload["ok"])
        self.assertTrue(payload["preflight"]["ok"])
        self.assertTrue((out_dir / "preflight_report.json").is_file())

    def test_project_preflight_locale_audit_passes_clean_multi_locale_project(self) -> None:
        project_dir = self._scaffold_external_project("qa_preflight_i18n_ok")
        cfg_path = project_dir / "nova.project.json"
        cfg = json.loads(cfg_path.read_text(encoding="utf-8"))

        # Add a third locale (ja-JP) with matching {placeholder} tokens across all locales.
        (project_dir / "locales" / "en.csv").write_text(
            "key,text\n"
            "ui.title,Nova Arena\n"
            "ui.score,\"Score: {score, number}\"\n"
            "ui.coins,\"{count, plural, one {# coin} other {# coins}}\"\n"
            "ui.combo,\"{player} x{combo}\"\n",
            encoding="utf-8",
            newline="\n",
        )
        (project_dir / "locales" / "zh-CN.csv").write_text(
            "key,text\n"
            "ui.title,星穹竞技场\n"
            "ui.score,\"得分：{score, number}\"\n"
            "ui.coins,\"{count, number} 枚金币\"\n"
            "ui.combo,\"{player} 连击 x{combo}\"\n",
            encoding="utf-8",
            newline="\n",
        )
        (project_dir / "locales" / "ja-JP.csv").write_text(
            "key,text\n"
            "ui.title,ノヴァアリーナ\n"
            "ui.score,\"スコア：{score, number}\"\n"
            "ui.coins,\"コイン {count, number} 枚\"\n"
            "ui.combo,\"{player} コンボ x{combo}\"\n",
            encoding="utf-8",
            newline="\n",
        )
        cfg["locales"] = {
            "en": "locales/en.csv",
            "zh-CN": "locales/zh-CN.csv",
            "ja-JP": "locales/ja-JP.csv",
        }
        if "locales/ja-JP.csv" not in cfg["requiredProjectFiles"]:
            cfg["requiredProjectFiles"].append("locales/ja-JP.csv")
        cfg_path.write_text(json.dumps(cfg, indent=2) + "\n", encoding="utf-8", newline="\n")

        graph_path = project_dir / "locales" / "locale_graph.json"
        if graph_path.is_file():
            graph_obj = json.loads(graph_path.read_text(encoding="utf-8"))
            graph_obj["locales"] = dict(cfg["locales"])
            graph_obj["defaultLocale"] = "en"
            graph_obj["fallbackEdges"] = [
                {"from": "zh-CN", "to": "en"},
                {"from": "ja-JP", "to": "en"},
            ]
            graph_path.write_text(json.dumps(graph_obj, indent=2) + "\n", encoding="utf-8", newline="\n")

        out_dir = self.tmp / "i18n_ok_out"
        rc, report = run_project_preflight(project_dir=project_dir, tier=0, out_dir=out_dir)
        self.assertEqual(rc, 0, report)
        self.assertTrue(report["ok"])
        self.assertEqual(report["errorCount"], 0)
        self.assertEqual(report["failedStages"], [])

        loc_audit = report["localeAudit"]
        self.assertEqual(report["checks"]["localeAudit"], loc_audit)
        self.assertTrue(loc_audit["ok"])
        self.assertTrue(loc_audit["audited"])
        self.assertEqual(loc_audit["baseLocale"], "en")
        self.assertEqual(loc_audit["localeCount"], 3)
        self.assertEqual(loc_audit["baseKeyCount"], 4)
        self.assertEqual(loc_audit["placeholderErrorCount"], 0)
        self.assertEqual(loc_audit["placeholderErrors"], [])
        self.assertEqual(loc_audit["missingKeyWarningCount"], 0)
        self.assertEqual(loc_audit["warningCount"], 0)
        for tag in ("en", "zh-CN", "ja-JP"):
            self.assertEqual(loc_audit["locales"][tag]["coverageRate"], 1.0)
            self.assertEqual(loc_audit["locales"][tag]["missingKeys"], [])

        loaded = json.loads((out_dir / "preflight_report.json").read_text(encoding="utf-8"))
        self.assertEqual(loaded["localeAudit"], loc_audit)

    def test_project_preflight_fails_deterministically_on_broken_placeholder_parity(self) -> None:
        project_dir = self._scaffold_external_project("qa_preflight_i18n_bad_ph")
        (project_dir / "locales" / "en.csv").write_text(
            "key,text\n"
            "ui.title,Nova Arena\n"
            "ui.combo,\"Combo x{count} ({player})\"\n"
            "ui.coins,\"{coins, number} coins\"\n",
            encoding="utf-8",
            newline="\n",
        )
        (project_dir / "locales" / "zh-CN.csv").write_text(
            "key,text\n"
            "ui.title,星穹竞技场\n"
            "ui.combo,\"连击 x{wrong_arg}\"\n"
            "ui.coins,\"{coins, number 枚金币\"\n",
            encoding="utf-8",
            newline="\n",
        )

        rc1, report1 = run_project_preflight(project_dir=project_dir, tier=0)
        rc2, report2 = run_project_preflight(project_dir=project_dir, tier=0)
        self.assertEqual(rc1, 1, report1)
        self.assertEqual(rc2, 1, report2)
        self.assertEqual(report1, report2)

        self.assertFalse(report1["ok"])
        self.assertIn("check", report1["failedStages"])
        self.assertIn("locale-audit", report1["failedStages"])
        self.assertGreaterEqual(report1["errorCount"], 2)

        loc_audit = report1["localeAudit"]
        self.assertFalse(loc_audit["ok"])
        self.assertTrue(loc_audit["audited"])
        self.assertEqual(loc_audit["placeholderErrorCount"], 2)
        by_key = {item["key"]: item for item in loc_audit["placeholderErrors"]}
        self.assertIn("ui.combo", by_key)
        self.assertEqual(by_key["ui.combo"]["code"], "locale_placeholder_mismatch")
        self.assertEqual(by_key["ui.combo"]["missing"], ["count", "player"])
        self.assertEqual(by_key["ui.combo"]["extra"], ["wrong_arg"])
        self.assertIn("ui.coins", by_key)
        self.assertEqual(by_key["ui.coins"]["code"], "locale_malformed_placeholder")

        # `nova_qa.py build --preflight` must fail closed and refuse to publish out_dir.
        out_dir = self.tmp / "blocked_i18n_build_out"
        with mock.patch("nova_qa._emit") as emit:
            cli_rc = qa_main([
                "build",
                "--project", str(project_dir),
                "--out", str(out_dir),
                "--preflight",
            ])
        self.assertEqual(cli_rc, 2)
        payload = emit.call_args.args[0]
        self.assertFalse(payload["ok"])
        self.assertEqual(payload["code"], "project_preflight_failed")
        self.assertFalse(payload["details"]["localeAudit"]["ok"])
        self.assertEqual(payload["details"]["localeAudit"]["placeholderErrorCount"], 2)
        self.assertFalse(out_dir.exists())

    def test_project_preflight_surfaces_missing_key_coverage_warnings_without_failing(self) -> None:
        project_dir = self._scaffold_external_project("qa_preflight_i18n_warn")
        (project_dir / "locales" / "en.csv").write_text(
            "key,text\n"
            "ui.title,Nova Arena\n"
            "ui.score,\"Score: {score}\"\n"
            "ui.bonus,\"Bonus +{amount}\"\n"
            "ui.tip,Press Space\n",
            encoding="utf-8",
            newline="\n",
        )
        (project_dir / "locales" / "zh-CN.csv").write_text(
            "key,text\n"
            "ui.title,星穹竞技场\n"
            "ui.score,\"得分：{score}\"\n"
            "ui.tip,\n",
            encoding="utf-8",
            newline="\n",
        )

        rc, report = run_project_preflight(project_dir=project_dir, tier=0)
        self.assertEqual(rc, 0, report)
        self.assertTrue(report["ok"])
        self.assertEqual(report["errorCount"], 0)
        self.assertGreaterEqual(report["warningCount"], 2)
        self.assertEqual(report["failedStages"], [])

        loc_audit = report["localeAudit"]
        self.assertTrue(loc_audit["ok"])
        self.assertTrue(loc_audit["audited"])
        self.assertEqual(loc_audit["placeholderErrorCount"], 0)
        self.assertGreaterEqual(loc_audit["missingKeyWarningCount"], 2)
        self.assertEqual(loc_audit["locales"]["en"]["coverageRate"], 1.0)
        self.assertEqual(loc_audit["locales"]["zh-CN"]["missingKeys"], ["ui.bonus"])
        self.assertEqual(loc_audit["locales"]["zh-CN"]["emptyKeys"], ["ui.tip"])
        self.assertEqual(loc_audit["locales"]["zh-CN"]["coverageRate"], 0.5)
        warn_codes = {w["code"] for w in loc_audit["missingKeyWarnings"]}
        self.assertIn("locale_missing_keys", warn_codes)
        self.assertIn("locale_empty_translation", warn_codes)

    @staticmethod
    def _reseal_nvsh(blob: bytearray) -> bytes:
        blob[56:88] = bytes(32)
        blob[56:88] = hashlib.sha256(blob).digest()
        return bytes(blob)

    @classmethod
    def _make_valid_dxil_nvsh_v1(cls) -> bytes:
        from nova_builder.shader_inspect import (
            BACKEND_D3D12,
            NVSH_HEADER_SIZE,
            NVSH_MAGIC,
            NVSH_V1_ENTRY_SIZE,
            NVSH_V1_VERSION,
            PAYLOAD_FMT_DXIL,
            STAGE_VERTEX,
            SURFACE_DIRECT,
        )

        profile = (1 << 16) | 0x0060  # VS 6.0
        dxil_payload = struct.pack(
            "<4s16s5I4sIc4sIII4sIII4s",
            b"DXBC",
            b"\x22" * 16,
            1,
            85,
            2,
            40,
            49,
            b"TEST",
            1,
            b"x",
            b"DXIL",
            28,
            profile,
            7,
            b"DXIL",
            0x100,
            16,
            4,
            b"BC\xc0\xde",
        )
        sid, vk, ep = b"Dx.VS", b"dx_vs_01", b"VSMain"
        strings = bytearray()
        sid_off = len(strings)
        strings.extend(sid + b"\x00")
        vk_off = len(strings)
        strings.extend(vk + b"\x00")
        ep_off = len(strings)
        strings.extend(ep + b"\x00")

        payload_sha = hashlib.sha256(dxil_payload).digest()
        layout_sha = b"\x33" * 32
        refl_sha = b"\x44" * 32

        vh = hashlib.sha256()
        vh.update(b"NVSHVAR1")
        for part in (sid, vk, ep):
            vh.update(struct.pack("<Q", len(part)))
            vh.update(part)
        vh.update(struct.pack("<IBBBB", STAGE_VERTEX, BACKEND_D3D12, PAYLOAD_FMT_DXIL, SURFACE_DIRECT, 1))
        vh.update(layout_sha)
        vh.update(payload_sha)
        vhash64 = struct.unpack_from("<Q", vh.digest(), 0)[0] or 1

        entry_off = NVSH_HEADER_SIZE
        string_off = entry_off + NVSH_V1_ENTRY_SIZE
        payload_off = (string_off + len(strings) + 3) & ~3
        total_size = payload_off + len(dxil_payload)

        buf = bytearray(total_size)
        struct.pack_into(
            "<IHHIBxxx10I",
            buf,
            0,
            NVSH_MAGIC,
            NVSH_V1_VERSION,
            0,
            NVSH_HEADER_SIZE,
            BACKEND_D3D12,
            total_size,
            1,
            entry_off,
            0,
            string_off,
            0,
            string_off,
            string_off,
            len(strings),
            payload_off,
        )
        struct.pack_into(
            "<7I4BI4H7IQ",
            buf,
            entry_off,
            sid_off, len(sid),
            vk_off, len(vk),
            ep_off, len(ep),
            STAGE_VERTEX,
            BACKEND_D3D12,
            PAYLOAD_FMT_DXIL,
            SURFACE_DIRECT,
            0,
            1,  # compiled
            0, 1, 2, 0,
            payload_off, len(dxil_payload),
            0, 0, 0, 0,
            0,
            vhash64,
        )
        buf[entry_off + 80 : entry_off + 112] = payload_sha
        buf[entry_off + 112 : entry_off + 144] = refl_sha
        buf[entry_off + 144 : entry_off + 176] = layout_sha
        buf[string_off : string_off + len(strings)] = strings
        buf[payload_off : payload_off + len(dxil_payload)] = dxil_payload
        return cls._reseal_nvsh(buf)

    @classmethod
    def _make_valid_metal_nvsh_v2(cls) -> bytes:
        from nova_builder.shader_inspect import STAGE_FRAGMENT, STAGE_VERTEX, SURFACE_DIRECT

        min_ios = 15 << 16
        msl_ver = (2 << 16) | (4 << 8)
        funcs = [(0, b"vsMain"), (1, b"fsMain")]
        records = b"".join(
            struct.pack("<I4s5H4sH7s4sHB4s", 42, b"VERS", 8, 2, 4, 2, 4, b"NAME", 7, name + b"\x00", b"TYPE", 1, kind, b"ENDT")
            for kind, name in funcs
        )
        mtlb = bytearray(92) + records + bytes(4)
        struct.pack_into("<4s5HBBQQQ", mtlb, 0, b"MTLB", 1, 2, 6, 0x8200, 15, 0, 0, len(mtlb), 88, len(records))
        struct.pack_into("<QQI", mtlb, 72, 92 + len(records), 4, len(funcs))
        mtlb_bytes = bytes(mtlb)
        mtlb_sha = hashlib.sha256(mtlb_bytes).digest()

        stage_specs = [
            (b"\x11" * 32, STAGE_VERTEX, b"vsMain", [(0, 0, 0, 1, 2)]),
            (b"\x22" * 32, STAGE_FRAGMENT, b"fsMain", [(0, 0, 0, 2, 0), (0, 1, 0, 3, 0)]),
        ]
        all_maps = [row for _, _, _, bnds in stage_specs for row in bnds]
        names_blob = b"".join(ep for _, _, ep, _ in stage_specs)
        lib_off = 88 + 128 * len(stage_specs)
        map_off = lib_off + 48
        names_off = map_off + 20 * len(all_maps)
        payload_off = (names_off + len(names_blob) + 7) & ~7
        total_size = payload_off + len(mtlb_bytes)

        buf = bytearray(total_size)
        struct.pack_into(
            "<4sHHI4B10I",
            buf,
            0,
            b"NVSH", 2, 0, 88, 5, 1, 1, 0,
            total_size, len(stage_specs), 88, 1, lib_off, len(all_maps), map_off, names_off, len(names_blob), payload_off,
        )
        name_cursor = names_off
        map_cursor = 0
        for idx, (key, stage_bit, ep_bytes, bnds) in enumerate(stage_specs):
            row_off = 88 + idx * 128
            struct.pack_into(
                "<32s32s32sBBH5IQ",
                buf,
                row_off,
                key, b"\xaa" * 32, b"\xbb" * 32,
                stage_bit, SURFACE_DIRECT, 0, 0,
                name_cursor, len(ep_bytes), map_cursor, len(bnds), 0,
            )
            buf[name_cursor : name_cursor + len(ep_bytes)] = ep_bytes
            name_cursor += len(ep_bytes)
            map_cursor += len(bnds)

        struct.pack_into("<32s4I", buf, lib_off, mtlb_sha, payload_off, len(mtlb_bytes), min_ios, msl_ver)
        for idx, row in enumerate(all_maps):
            struct.pack_into("<5I", buf, map_off + idx * 20, *row)
        buf[payload_off : payload_off + len(mtlb_bytes)] = mtlb_bytes
        return cls._reseal_nvsh(buf)

    def test_shader_audit_passes_valid_exported_nvsh_across_all_backends(self) -> None:
        from nova_builder.prewarm_v2 import build_default_builtin_prewarm_v2

        # 1. Production builtin bundles via prewarm_v2 (WebGL2, GLES3, Vulkan).
        for target, gpu_backend, exp_nvsh_backend, exp_format in (
            ("web", "WebGL2", "WebGL2", "GlslEs300"),
            ("android", "GLES3", "WebGL2", "GlslEs300"),
            ("android", "Vulkan", "Vulkan", "Spirv13"),
        ):
            with self.subTest(target=target, backend=gpu_backend):
                exp_dir = self.tmp / f"exp_{target}_{gpu_backend}"
                prewarm_obj, nvsh_files = build_default_builtin_prewarm_v2(
                    target=target, backend_type=gpu_backend, build_id="qa-shader-test-01",
                )
                artifacts = []
                for rel, raw in sorted(nvsh_files.items()):
                    dst = exp_dir / rel
                    dst.parent.mkdir(parents=True, exist_ok=True)
                    dst.write_bytes(raw)
                    artifacts.append({"path": rel, "sha256": hashlib.sha256(raw).hexdigest()})
                manifest = {
                    "prewarmManifest": {"schemaVersion": 2, "path": f"shaders/{target}/{gpu_backend}/pso_prewarm.json"},
                    "artifacts": artifacts,
                }
                caps = {"target": target, "gpuBackend": gpu_backend}

                audit1 = validate_exported_shaders(exp_dir, caps, manifest=manifest)
                audit2 = validate_exported_shaders(exp_dir, caps, manifest=manifest)
                self.assertEqual(audit1, audit2)
                self.assertTrue(audit1["ok"])
                self.assertEqual(audit1["packageCount"], len(nvsh_files))
                self.assertEqual(audit1["validCount"], len(nvsh_files))
                self.assertEqual(audit1["backends"], [exp_nvsh_backend])
                self.assertEqual(audit1["payloadFormats"], [exp_format])
                self.assertEqual(audit1["errors"], [])
                self.assertEqual(prewarm_obj["backendType"], gpu_backend)

        # 2. Windows D3D12 (NVSH v1 DXIL) and iOS Metal (NVSH v2 MTLB).
        for target, gpu_backend, exp_ver, exp_fmt, blob in (
            ("windows", "D3D12", 1, "Dxil", self._make_valid_dxil_nvsh_v1()),
            ("ios", "Metal", 2, "MetalLibrary", self._make_valid_metal_nvsh_v2()),
        ):
            with self.subTest(target=target, backend=gpu_backend):
                exp_dir = self.tmp / f"exp_{target}_{gpu_backend}"
                rel = f"shaders/{target}/{gpu_backend}/builtin.nvsh"
                dst = exp_dir / rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                dst.write_bytes(blob)
                manifest = {
                    "prewarmManifest": {"schemaVersion": 2},
                    "artifacts": [{"path": rel, "sha256": hashlib.sha256(blob).hexdigest()}],
                }
                audit = validate_exported_shaders(
                    exp_dir, {"target": target, "gpuBackend": gpu_backend}, manifest=manifest,
                )
                self.assertTrue(audit["ok"])
                self.assertEqual(audit["packageCount"], 1)
                self.assertEqual(audit["validCount"], 1)
                self.assertEqual(audit["backends"], [gpu_backend])
                self.assertEqual(audit["payloadFormats"], [exp_fmt])
                self.assertEqual(audit["packages"][0]["formatVersion"], exp_ver)
                self.assertEqual(audit["errors"], [])

    def test_run_headless_build_records_shader_audit_for_valid_exported_nvsh(self) -> None:
        from nova_builder.prewarm_v2 import build_default_builtin_prewarm_v2

        out = self.tmp / "out_valid_nvsh"
        caps, _ = _resolve_export(FIXTURE_DIR, "web", "release-2d-web-static", None, None)
        identity = {"target": caps["target"], "profile": caps["profile"], "buildId": "nova-qa-shader-valid-01"}
        _, nvsh_files = build_default_builtin_prewarm_v2(
            target="web", backend_type="WebGL2", build_id=identity["buildId"],
        )
        self.assertGreaterEqual(len(nvsh_files), 1)

        def invoke(argv, **kwargs):
            if "cook" in argv:
                return 0, json.dumps({"tree": "d" * 64}), ""
            if "export" in argv:
                dest = Path(argv[argv.index("--out") + 1])
                dest.mkdir()
                artifacts = []
                for rel, raw in sorted(nvsh_files.items()):
                    dst = dest / rel
                    dst.parent.mkdir(parents=True, exist_ok=True)
                    dst.write_bytes(raw)
                    artifacts.append({"path": rel, "sha256": hashlib.sha256(raw).hexdigest()})
                (dest / "build-manifest.json").write_text(
                    json.dumps({
                        **identity,
                        "capabilityTable": caps,
                        "prewarmManifest": {"schemaVersion": 2, "path": "shaders/web/WebGL2/pso_prewarm.json"},
                        "artifacts": artifacts,
                    }),
                    encoding="utf-8",
                )
                return 0, json.dumps({**identity, "ok": True, "backend": caps["gpuBackend"]}), ""
            if "validate" in argv:
                return 0, '{"ok": true}', ""
            if "--build" in argv:
                build = Path(argv[argv.index("--build") + 1])
                (build / "bin").mkdir(parents=True)
                (build / "nova_qa_runner.map").write_text("libnova_test.a(test.o)", encoding="utf-8")
                for name in ("nova_qa_runner", "nova_qa_purity_probe"):
                    for ext in (".js", ".wasm"):
                        (build / "bin" / (name + ext)).write_bytes(b"artifact")
                return 0, "", ""
            if argv[0] == "node":
                return 0, "NOVA_QA_PURITY ok leaks=0", ""
            return 0, "", ""

        with mock.patch("qa_core.pipeline.run_argv", side_effect=invoke), \
                mock.patch("qa_core.pipeline.verify_cooked_bundle_dir"), \
                mock.patch("qa_core.pipeline.audit_wasm_imports", return_value={"ok": True}):
            result = run_headless_build(project_dir=FIXTURE_DIR, out_dir=out)

        shader_audit = result["shaderAudit"]
        self.assertTrue(shader_audit["ok"])
        self.assertEqual(shader_audit["packageCount"], len(nvsh_files))
        self.assertEqual(shader_audit["validCount"], len(nvsh_files))
        self.assertEqual(shader_audit["backends"], ["WebGL2"])
        self.assertEqual(shader_audit["payloadFormats"], ["GlslEs300"])
        self.assertEqual(shader_audit["errors"], [])
        persisted = json.loads((out / "qa-build-manifest.json").read_text(encoding="utf-8"))
        self.assertEqual(persisted["shaderAudit"], shader_audit)

    def test_shader_audit_fails_closed_on_corrupt_truncated_and_wrong_backend_nvsh(self) -> None:
        from nova_builder.prewarm_v2 import build_default_builtin_prewarm_v2

        _, web_nvsh = build_default_builtin_prewarm_v2(target="web", backend_type="WebGL2", build_id="neg-web")
        _, vk_nvsh = build_default_builtin_prewarm_v2(target="android", backend_type="Vulkan", build_id="neg-vk")
        valid_web_bytes = next(iter(web_nvsh.values()))
        valid_vk_bytes = next(iter(vk_nvsh.values()))

        corrupt_checksum = bytearray(valid_web_bytes)
        corrupt_checksum[-1] ^= 0xFF

        cases = [
            ("corrupt_checksum", {"target": "web", "gpuBackend": "WebGL2"}, bytes(corrupt_checksum), "nvsh_corrupt_table"),
            ("truncated_body", {"target": "web", "gpuBackend": "WebGL2"}, valid_web_bytes[:-16], "nvsh_truncated"),
            ("empty_file", {"target": "web", "gpuBackend": "WebGL2"}, b"", "nvsh_truncated"),
            ("bad_magic", {"target": "web", "gpuBackend": "WebGL2"}, b"NOPE" + valid_web_bytes[4:], "nvsh_bad_magic"),
            ("wrong_backend", {"target": "web", "gpuBackend": "WebGL2"}, valid_vk_bytes, "shader_backend_mismatch"),
            ("wrong_version_for_metal", {"target": "ios", "gpuBackend": "Metal"}, valid_web_bytes, "shader_version_mismatch"),
        ]

        for name, caps, blob, expected_err_code in cases:
            with self.subTest(case=name):
                exp_dir = self.tmp / f"bad_{name}"
                nvsh_path = exp_dir / "shaders" / "builtin.nvsh"
                nvsh_path.parent.mkdir(parents=True, exist_ok=True)
                nvsh_path.write_bytes(blob)

                with self.assertRaises(QaBuildError) as ctx:
                    validate_exported_shaders(exp_dir, caps)
                self.assertEqual(ctx.exception.step, "03_shader_audit")
                self.assertEqual(ctx.exception.code, "shader_package_invalid")
                audit = ctx.exception.details["shaderAudit"]
                self.assertFalse(audit["ok"])
                self.assertEqual(audit["packageCount"], 1)
                self.assertEqual(audit["validCount"], 0)
                self.assertTrue(
                    any(e["code"] == expected_err_code for e in audit["errors"]),
                    f"Expected error code {expected_err_code!r}, got {audit['errors']}",
                )

        # Manifest SHA-256 mismatch also fails closed.
        exp_sha = self.tmp / "bad_manifest_sha"
        rel = "shaders/web/WebGL2/builtin.nvsh"
        (exp_sha / rel).parent.mkdir(parents=True, exist_ok=True)
        (exp_sha / rel).write_bytes(valid_web_bytes)
        with self.assertRaises(QaBuildError) as ctx:
            validate_exported_shaders(
                exp_sha,
                {"target": "web", "gpuBackend": "WebGL2"},
                manifest={"artifacts": [{"path": rel, "sha256": "0" * 64}]},
            )
        self.assertEqual(ctx.exception.code, "shader_package_invalid")
        self.assertEqual(ctx.exception.details["shaderAudit"]["errors"][0]["code"], "manifest_sha256_mismatch")

    def test_run_headless_build_blocks_publication_on_corrupt_or_truncated_nvsh(self) -> None:
        from nova_builder.prewarm_v2 import build_default_builtin_prewarm_v2

        out = self.tmp / "out"
        self._qa_tree(out, "keep-previous")
        caps, _ = _resolve_export(FIXTURE_DIR, "web", "release-2d-web-static", None, None)
        identity = {"target": caps["target"], "profile": caps["profile"], "buildId": "nova-qa-shader-corrupt-01"}
        _, web_nvsh = build_default_builtin_prewarm_v2(
            target="web", backend_type="WebGL2", build_id=identity["buildId"],
        )
        rel, raw = next(iter(web_nvsh.items()))
        truncated = raw[:-12]

        def invoke(argv, **kwargs):
            if "cook" in argv:
                return 0, json.dumps({"tree": "f" * 64}), ""
            if "export" in argv:
                dest = Path(argv[argv.index("--out") + 1])
                dest.mkdir()
                dst = dest / rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                dst.write_bytes(truncated)
                (dest / "build-manifest.json").write_text(
                    json.dumps({
                        **identity,
                        "capabilityTable": caps,
                        "prewarmManifest": {"schemaVersion": 2},
                        "artifacts": [{"path": rel, "sha256": hashlib.sha256(truncated).hexdigest()}],
                    }),
                    encoding="utf-8",
                )
                return 0, json.dumps({**identity, "ok": True, "backend": caps["gpuBackend"]}), ""
            if "validate" in argv:
                return 0, '{"ok": true}', ""
            raise AssertionError(f"Pipeline must fail before runner build: {argv}")

        with mock.patch("qa_core.pipeline.run_argv", side_effect=invoke), \
                mock.patch("qa_core.pipeline.verify_cooked_bundle_dir"), \
                mock.patch("nova_qa._emit") as emit:
            rc = qa_main(["build", "--project", str(FIXTURE_DIR), "--out", str(out)])

        self.assertEqual(rc, 2)
        payload = emit.call_args.args[0]
        self.assertFalse(payload["ok"])
        self.assertEqual(payload["step"], "03_shader_audit")
        self.assertEqual(payload["code"], "shader_package_invalid")
        audit = payload["details"]["shaderAudit"]
        self.assertFalse(audit["ok"])
        self.assertEqual(audit["packageCount"], 1)
        self.assertEqual(audit["validCount"], 0)
        self.assertEqual(audit["errors"][0]["integrityStatus"], "truncated")
        # Previous live QA output must remain completely intact.
        self.assertEqual((out / "proof").read_text(encoding="utf-8"), "keep-previous")

    def test_shader_audit_empty_and_missing_shader_behavior_per_contract(self) -> None:
        # 1. Deferred native metadata-only export / headless export with 0 .nvsh and no prewarmManifest passes cleanly.
        empty_dir = self.tmp / "empty_export"
        empty_dir.mkdir()
        for caps in (
            {"target": "windows", "gpuBackend": "D3D12"},
            {"target": "ios", "gpuBackend": "Metal"},
            {"target": "headless", "gpuBackend": "None"},
        ):
            with self.subTest(deferred_caps=caps):
                audit = validate_exported_shaders(empty_dir, caps, manifest={"artifacts": []})
                self.assertTrue(audit["ok"])
                self.assertEqual(audit["packageCount"], 0)
                self.assertEqual(audit["validCount"], 0)
                self.assertEqual(audit["backends"], [])
                self.assertEqual(audit["errors"], [])

        # 2. Missing .nvsh when prewarmManifest is declared in build-manifest.json fails closed.
        with self.assertRaises(QaBuildError) as ctx:
            validate_exported_shaders(
                empty_dir,
                {"target": "web", "gpuBackend": "WebGL2"},
                manifest={"prewarmManifest": {"schemaVersion": 2, "path": "shaders/web/WebGL2/pso_prewarm.json"}},
            )
        self.assertEqual(ctx.exception.code, "shader_package_invalid")
        self.assertEqual(ctx.exception.details["shaderAudit"]["errors"][0]["code"], "missing_shader_packages")

        # 3. Missing .nvsh when pso_prewarm.json exists on disk fails closed.
        prewarm_only_dir = self.tmp / "prewarm_only"
        (prewarm_only_dir / "shaders" / "web" / "WebGL2").mkdir(parents=True)
        (prewarm_only_dir / "shaders" / "web" / "WebGL2" / "pso_prewarm.json").write_text("{}", encoding="utf-8")
        with self.assertRaises(QaBuildError) as ctx:
            validate_exported_shaders(prewarm_only_dir, {"target": "web", "gpuBackend": "WebGL2"})
        self.assertEqual(ctx.exception.code, "shader_package_invalid")
        self.assertEqual(ctx.exception.details["shaderAudit"]["errors"][0]["code"], "missing_shader_packages")

        # 4. Missing manifest-declared .nvsh artifact on disk fails closed.
        with self.assertRaises(QaBuildError) as ctx:
            validate_exported_shaders(
                empty_dir,
                {"target": "web", "gpuBackend": "WebGL2"},
                manifest={"artifacts": [{"path": "shaders/web/WebGL2/deleted.nvsh", "sha256": "a" * 64}]},
            )
        self.assertEqual(ctx.exception.code, "shader_package_invalid")
        audit = ctx.exception.details["shaderAudit"]
        self.assertEqual(audit["packageCount"], 1)
        self.assertEqual(audit["validCount"], 0)
        self.assertEqual(audit["errors"][0]["code"], "missing_shader_package")

        # 5. Explicit require_shaders=True on empty export fails closed.
        direct_audit = audit_exported_shaders(
            empty_dir, {"target": "web", "gpuBackend": "WebGL2"}, require_shaders=True,
        )
        self.assertFalse(direct_audit["ok"])
        self.assertEqual(direct_audit["errors"][0]["code"], "missing_shader_packages")


if __name__ == "__main__":
    unittest.main()
