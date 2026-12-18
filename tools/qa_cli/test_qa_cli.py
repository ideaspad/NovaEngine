"""Unit tests for tools/qa_cli (TASK-005-11 / QA-01..03)."""
from __future__ import annotations

import ast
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

CLI_DIR = Path(__file__).resolve().parent
REPO_ROOT = CLI_DIR.parents[1]
FIXTURE_DIR = REPO_ROOT / "tests" / "authoring" / "fixture_project"
if str(CLI_DIR) not in sys.path:
    sys.path.insert(0, str(CLI_DIR))

from qa_core.pipeline import QaBuildError, _check_export_identity, _resolve_export, run_headless_build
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


if __name__ == "__main__":
    unittest.main()
