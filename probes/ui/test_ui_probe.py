"""Unit and negative tests for TASK-001-02 (RML-01..05) audit, parity, containment, and packaging checks."""
import os
import sys

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

import ast
import copy
import ctypes
import json
from pathlib import Path
import re
import subprocess
import tempfile
import unittest
from unittest import mock

_UI_DIR = Path(__file__).resolve().parent
if str(_UI_DIR) not in sys.path:
    sys.path.insert(0, str(_UI_DIR))
import run as ui_run  # noqa: E402


def make_valid_probe_result(target: str) -> dict:
    return {
        "target": target,
        "boxes": {
            "hud_panel": {"x": 40, "y": 40, "width": 400, "height": 180},
            "score_label": {"x": 56, "y": 56, "width": 360, "height": 28},
            "clip_box": {"x": 56, "y": 124, "width": 140, "height": 28},
            "btn_add_score": {"x": 56, "y": 164, "width": 200, "height": 68},
        },
        "textMeasurements": [
            {"text": "加分", "sizePx": 20, "widthPx": 40, "lineHeightPx": 24, "ascentPx": 16, "descentPx": 4, "codepointCount": 2, "cjkCount": 2, "asciiCount": 0, "missingCount": 0, "utf8Errors": 0, "pixelAligned": 1},
            {"text": "得分 10", "sizePx": 20, "widthPx": 70, "lineHeightPx": 24, "ascentPx": 16, "descentPx": 4, "codepointCount": 5, "cjkCount": 2, "asciiCount": 3, "missingCount": 0, "utf8Errors": 0, "pixelAligned": 1},
            {"text": "Score 10", "sizePx": 20, "widthPx": 82, "lineHeightPx": 24, "ascentPx": 16, "descentPx": 4, "codepointCount": 8, "cjkCount": 0, "asciiCount": 8, "missingCount": 0, "utf8Errors": 0, "pixelAligned": 1},
            {"text": "得分 10 / Score 10", "sizePx": 20, "widthPx": 182, "lineHeightPx": 24, "ascentPx": 16, "descentPx": 4, "codepointCount": 16, "cjkCount": 2, "asciiCount": 14, "missingCount": 0, "utf8Errors": 0, "pixelAligned": 1},
        ],
        "missingGlyphRecovery": {
            "codepoint": 0x5206,
            "missingBefore": 2,
            "placeholderBefore": 2,
            "versionBefore": 2,
            "versionAfter": 3,
            "refilledAfter": 1,
            "widthBeforePx": 50,
            "widthAfterPx": 60,
            "geometryRegenerated": 1,
        },
        "fontStats": {
            "atlasWidth": 256,
            "atlasHeight": 256,
            "atlasPaddingPx": 1,
            "atlasPages": 1,
            "glyphsRasterized": 24,
            "missingGlyphHits": 2,
            "placeholderRenders": 2,
            "refilledGlyphs": 1,
            "fontVersion": 3,
            "versionBumps": 2,
            "utf8DecodeErrors": 0,
        },
        "renderStatsInitial": {
            "compiledGeometries": 7,
            "activeGeometries": 7,
            "releasedGeometries": 0,
            "invalidIndexRejections": 0,
            "drawCommandsLastFrame": 7,
            "verticesLastFrame": 64,
            "indicesLastFrame": 96,
            "scissorEnableCalls": 1,
            "scissorDisableCalls": 1,
            "scissorSetCalls": 1,
            "lastScissorRect": {"x": 56, "y": 124, "width": 140, "height": 28},
            "texturesGenerated": 1,
            "activeTextures": 1,
            "texturesReleased": 0,
            "staleTextureRejections": 0,
            "staleGeometryRejections": 0,
            "transformSetCalls": 0,
        },
        "renderStatsFinal": {
            "compiledGeometries": 10,
            "activeGeometries": 7,
            "releasedGeometries": 3,
            "invalidIndexRejections": 0,
            "drawCommandsLastFrame": 7,
            "verticesLastFrame": 64,
            "indicesLastFrame": 96,
            "scissorEnableCalls": 10,
            "scissorDisableCalls": 10,
            "scissorSetCalls": 10,
            "lastScissorRect": {"x": 56, "y": 124, "width": 140, "height": 28},
            "texturesGenerated": 3,
            "activeTextures": 1,
            "texturesReleased": 2,
            "staleTextureRejections": 1,
            "staleGeometryRejections": 0,
            "transformSetCalls": 0,
        },
        "staleTexture": {
            "oldHandle": 4097,
            "newHandle": 8193,
            "reusedSameSlot": 1,
            "staleRejected": 1,
            "newAccepted": 1,
            "newTextureDrawHits": 1,
            "staleRejectionCountAfter": 1,
        },
        "interaction": {
            "hudBefore": "得分 0",
            "missLeft": {"relayoutDelta": 0, "scoreEventDelta": 0},
            "missRight": {"relayoutDelta": 0, "scoreEventDelta": 0},
            "missBottom": {"relayoutDelta": 0, "scoreEventDelta": 0},
            "scoreAfterMiss": 0,
            "xAfterMiss": 360,
            "hudAfterMiss": "得分 0",
            "hitCenter": {"relayoutDelta": 1, "scoreEventDelta": 1},
            "scoreAfterHit": 10,
            "xAfterHit": 376,
            "hudAfterHit": "得分 10",
        },
        "replayTrace": {
            "single": [
                {"tick": 1, "clicks": 0, "rc": 0, "snapshot": [1, 0, 360, 640, 0, 0], "hudText": "得分 0", "lastClickRelayoutDelta": 0, "drawCommandsLastFrame": 7},
                {"tick": 2, "clicks": 1, "rc": 0, "snapshot": [2, 10, 376, 640, 1, 1], "hudText": "得分 10", "lastClickRelayoutDelta": 1, "drawCommandsLastFrame": 7},
            ]
        },
    }


def _make_baseline_fixture(bdir: Path) -> str:
    lock = {
        "schema": 1,
        "dependencies": {
            "daScript": {"commit": "a" * 40, "patches": []},
            "RmlUi": {"commit": "b" * 40, "patches": []},
        },
        "exports": ["nova_reset", "nova_step", "nova_read"],
        "hz": 60,
        "brotli": {"quality": 11, "lgwin": 22},
    }
    inp = {"schema": 1, "runs": [{"name": "single", "end": 2, "clicks": [2]}]}
    (bdir / "baseline.lock.json").write_text(json.dumps(lock), encoding="utf-8")
    (bdir / "input.json").write_text(json.dumps(inp), encoding="utf-8")
    manifest = {
        "schema": 1,
        "test": "TEST-001-00",
        "sources": {
            "baseline.lock.json": ui_run.sha256_file(bdir / "baseline.lock.json"),
            "input.json": ui_run.sha256_file(bdir / "input.json"),
        },
        "artifacts": {
            "wasm/nova_m0.wasm": {"bytes": 578},
            "wasm/nova_m0.wasm.br": {"bytes": 351},
        },
    }
    (bdir / "manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
    return ui_run.sha256_file(bdir / "manifest.json")


class UiProbeAuditTest(unittest.TestCase):
    def test_rml01_audit_accepts_locked_cache(self):
        cache = "\n".join(f"{k}={v}" for k, v in ui_run.REQUIRED_CMAKE_CACHE_ENTRIES.items())
        self.assertEqual(ui_run.audit_cmake_cache(cache), [])

    def test_rml01_audit_rejects_reenabled_dependencies(self):
        base = dict(ui_run.REQUIRED_CMAKE_CACHE_ENTRIES)
        for key, bad_val in (
            ("RMLUI_FONT_ENGINE:STRING", "freetype"),
            ("RMLUI_SVG_PLUGIN:BOOL", "ON"),
            ("RMLUI_LOTTIE_PLUGIN:BOOL", "ON"),
            ("BUILD_SHARED_LIBS:BOOL", "ON"),
            ("RMLUI_SAMPLES:BOOL", "ON"),
        ):
            mutated = dict(base)
            mutated[key] = bad_val
            text = "\n".join(f"{k}={v}" for k, v in mutated.items())
            violations = ui_run.audit_cmake_cache(text)
            self.assertTrue(violations, f"expected violation for {key}={bad_val}")

    def test_rml01_audit_rejects_duplicate_cache_keys_and_invalid_inputs(self):
        base = "\n".join(f"{k}={v}" for k, v in ui_run.REQUIRED_CMAKE_CACHE_ENTRIES.items())
        dup = "RMLUI_FONT_ENGINE:STRING=freetype\n" + base
        self.assertTrue(ui_run.audit_cmake_cache(dup))
        self.assertTrue(ui_run.audit_cmake_cache("RMLUI_FONT_ENGINE:STRING=none\x00"))
        self.assertTrue(ui_run.audit_cmake_cache(None))
        self.assertTrue(ui_run.audit_link_and_symbols("0x100 ok\x00", "nul.map"))
        self.assertTrue(ui_run.audit_link_and_symbols(None, "none.map"))

    def test_rml01_audit_rejects_forbidden_symbols(self):
        self.assertEqual(ui_run.audit_link_and_symbols("0x100 Rml::Context::Update\n", "clean.map"), [])
        self.assertTrue(ui_run.audit_link_and_symbols("", "empty.map"))
        for bad_line in (
            "0x100 FT_Init_FreeType",
            "0x200 /usr/lib/libfreetype.a",
            "0x300 Rml::FontEngineInterfaceDefault::Initialize",
            "0x400 lunasvg::Document::loadFromData",
            "0x500 rlottie::Animation::loadFromData",
        ):
            self.assertTrue(ui_run.audit_link_and_symbols(bad_line, "bad.map"), f"missed {bad_line}")

    def test_rml05_deltas_reject_mismatched_baseline_fingerprint(self):
        with tempfile.TemporaryDirectory() as tmp:
            bdir = Path(tmp)
            good_sha = _make_baseline_fixture(bdir)

            sizes = {
                "wasmRawBytes": 400578,
                "wasmBrotliBytes": 120351,
                "jsRawBytes": 15000,
                "jsBrotliBytes": 4500,
                "combinedRawBytes": 415578,
                "combinedBrotliBytes": 124851,
            }
            delta = ui_run.compute_packaging_deltas(bdir, good_sha, sizes)
            self.assertEqual(delta["delta"]["wasmRawDeltaBytes"], 400000)
            self.assertEqual(delta["delta"]["wasmBrotliDeltaBytes"], 120000)
            self.assertEqual(delta["delta"]["combinedRawDeltaBytes"], 415000)
            self.assertEqual(delta["delta"]["combinedBrotliDeltaBytes"], 124500)

            with self.assertRaises(ValueError):
                ui_run.compute_packaging_deltas(bdir, "f" * 64, sizes)

    def test_rml05_deltas_reject_invalid_sha_and_bad_sizes(self):
        with tempfile.TemporaryDirectory() as tmp:
            bdir = Path(tmp)
            good_sha = _make_baseline_fixture(bdir)
            valid_sizes = {
                "wasmRawBytes": 400578,
                "wasmBrotliBytes": 120351,
                "jsRawBytes": 15000,
                "jsBrotliBytes": 4500,
                "combinedRawBytes": 415578,
                "combinedBrotliBytes": 124851,
            }
            for bad_sha in ("", "not-a-sha", "A" * 64, None):
                with self.assertRaises(ValueError):
                    ui_run.compute_packaging_deltas(bdir, bad_sha, valid_sizes)

            bad_bool = dict(valid_sizes, jsRawBytes=True)
            with self.assertRaises(ValueError):
                ui_run.compute_packaging_deltas(bdir, good_sha, bad_bool)

            bad_neg = dict(valid_sizes, wasmRawBytes=-1)
            with self.assertRaises(ValueError):
                ui_run.compute_packaging_deltas(bdir, good_sha, bad_neg)

            bad_sum = dict(valid_sizes, combinedRawBytes=valid_sizes["combinedRawBytes"] + 1)
            with self.assertRaises(ValueError):
                ui_run.compute_packaging_deltas(bdir, good_sha, bad_sum)

    def test_assertions_and_parity_catch_regressions(self):
        sessions = {"single": [0, 1]}
        native = make_valid_probe_result("win-x64")
        wasm = make_valid_probe_result("wasm32")

        ui_run.assert_probe_results(native, sessions)
        ui_run.assert_probe_results(wasm, sessions)
        ui_run.compare_dual_targets(native, wasm)

        # Extra relayout must fail RML-04
        bad_relayout = copy.deepcopy(native)
        bad_relayout["interaction"]["hitCenter"]["relayoutDelta"] = 2
        with self.assertRaises(AssertionError):
            ui_run.assert_probe_results(bad_relayout, sessions)

        # Outside click scoring must fail RML-04
        bad_miss = copy.deepcopy(native)
        bad_miss["interaction"]["missLeft"]["scoreEventDelta"] = 1
        with self.assertRaises(AssertionError):
            ui_run.assert_probe_results(bad_miss, sessions)

        # Stale texture hitting new slot must fail RML-03
        bad_stale = copy.deepcopy(native)
        bad_stale["staleTexture"]["staleRejected"] = 0
        with self.assertRaises(AssertionError):
            ui_run.assert_probe_results(bad_stale, sessions)

        # Missing glyph recovery failing to bump version must fail RML-02
        bad_glyph = copy.deepcopy(native)
        bad_glyph["missingGlyphRecovery"]["versionAfter"] = bad_glyph["missingGlyphRecovery"]["versionBefore"]
        with self.assertRaises(AssertionError):
            ui_run.assert_probe_results(bad_glyph, sessions)

        # Cross-target divergence must fail parity check
        bad_wasm = copy.deepcopy(wasm)
        bad_wasm["boxes"]["btn_add_score"]["x"] += 1
        with self.assertRaises(AssertionError):
            ui_run.compare_dual_targets(native, bad_wasm)

    def test_assertions_reject_bool_as_int_and_missing_samples_or_sessions(self):
        sessions = {"single": [0, 1]}
        base = make_valid_probe_result("win-x64")

        bad_bool = copy.deepcopy(base)
        bad_bool["textMeasurements"][0]["pixelAligned"] = True
        with self.assertRaises(AssertionError):
            ui_run.assert_probe_results(bad_bool, sessions)

        bad_missing_sample = copy.deepcopy(base)
        bad_missing_sample["textMeasurements"].pop()
        with self.assertRaises(AssertionError):
            ui_run.assert_probe_results(bad_missing_sample, sessions)

        bad_dup_sample = copy.deepcopy(base)
        bad_dup_sample["textMeasurements"][-1] = copy.deepcopy(bad_dup_sample["textMeasurements"][0])
        with self.assertRaises(AssertionError):
            ui_run.assert_probe_results(bad_dup_sample, sessions)

        bad_extra_session = copy.deepcopy(base)
        bad_extra_session["replayTrace"]["extra"] = []
        with self.assertRaises(AssertionError):
            ui_run.assert_probe_results(bad_extra_session, sessions)

    def test_strict_json_rejects_nan_inf_duplicates_bom_nul(self):
        for bad_val in (float("nan"), float("inf"), float("-inf")):
            with self.assertRaises(ValueError):
                ui_run.strict_json_dumps({"x": bad_val})

        with tempfile.TemporaryDirectory() as tmp:
            target = Path(tmp) / "out.json"
            with self.assertRaises(ValueError):
                ui_run.save_json(target, {"bad": float("nan")})
            self.assertFalse(target.exists())

            ui_run.save_json(target, {"ok": 1, "label": "得分"})
            parsed = ui_run.strict_json_loads(target.read_bytes())
            self.assertEqual(parsed, {"ok": 1, "label": "得分"})

        for bad_raw in (
            '{"a": NaN}',
            '{"a": Infinity}',
            '{"a": -Infinity}',
            '{"a": 1e309}',
            '{"a": 1, "a": 2}',
            '\ufeff{"a": 1}',
            '{"a": "x\x00y"}',
            b'\xef\xbb\xbf{"a": 1}',
            b'{"a": 1}\x00',
        ):
            with self.assertRaises(ValueError, msg=f"expected strict_json_loads to reject {bad_raw!r}"):
                ui_run.strict_json_loads(bad_raw)

        with self.assertRaises(TypeError):
            ui_run.strict_json_loads(123)

    def test_output_dir_validation_rejects_in_repo_ancestors_and_malformed_paths(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp).resolve()
            fake_repo = base / "repo"
            fake_repo.mkdir()
            clean_out = base / "isolated_out"

            self.assertEqual(ui_run.validate_output_dir(clean_out, forbidden_roots=(fake_repo,)), clean_out)

            # In-repo and repo root
            for bad in (fake_repo, fake_repo / "sub", fake_repo / "a" / "b"):
                with self.assertRaises(ValueError, msg=f"should reject in-repo {bad}"):
                    ui_run.validate_output_dir(bad, forbidden_roots=(fake_repo,))

            # Lexical ancestors of repo (parent & filesystem root)
            for bad in (fake_repo.parent, Path(fake_repo.anchor)):
                with self.assertRaises(ValueError, msg=f"should reject ancestor {bad}"):
                    ui_run.validate_output_dir(bad, forbidden_roots=(fake_repo,))

            # Existing regular file
            regular_file = base / "not_a_dir.txt"
            regular_file.write_text("x", encoding="utf-8")
            with self.assertRaises(ValueError):
                ui_run.validate_output_dir(regular_file, forbidden_roots=(fake_repo,))
            with self.assertRaises(ValueError):
                ui_run.validate_output_dir(regular_file / "child", forbidden_roots=(fake_repo,))

            # Malformed paths (empty, NUL, control, UNC/device prefixes, drive-relative, ADS)
            bad_strings = [
                "",
                "   ",
                str(clean_out) + "\x00",
                str(clean_out) + "\n",
                "\\\\?\\" + str(clean_out),
                "\\\\.\\" + str(clean_out),
                "//?/" + str(clean_out),
                "//./" + str(clean_out),
                r"\\127.0.0.1\c$\temp\out",
                "//127.0.0.1/c$/temp/out",
                r"\/127.0.0.1/c$/temp/out",
                r"/\127.0.0.1\c$\temp\out",
                r"\\localhost\c$\NovaEngine\probes\ui\out",
                str(clean_out) + ":stream",
            ]
            if os.name == "nt":
                bad_strings.append("C:relative_out")
                if fake_repo.drive:
                    share_drive = fake_repo.drive[0].lower() + "$"
                    rel_repo = "\\".join(fake_repo.parts[1:])
                    bad_strings.append(f"\\\\127.0.0.1\\{share_drive}\\{rel_repo}\\out")
                    bad_strings.append(f"//127.0.0.1/{share_drive}/{rel_repo.replace(chr(92), '/')}/out")
            for bad_str in bad_strings:
                with self.assertRaises(ValueError, msg=f"should reject malformed path {bad_str!r}"):
                    ui_run.validate_output_dir(bad_str, forbidden_roots=(fake_repo,))

    def test_output_dir_validation_rejects_ntfs_junction_and_symlink(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp).resolve()
            fake_repo = base / "repo"
            fake_repo.mkdir()
            target_dir = base / "real_target"
            target_dir.mkdir()
            link_dir = base / "link_dir"

            created_link = False
            if os.name == "nt":
                proc = subprocess.run(
                    ["cmd", "/c", "mklink", "/J", str(link_dir), str(target_dir)],
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    text=True,
                    timeout=30,
                    shell=False,
                )
                created_link = proc.returncode == 0
            else:
                os.symlink(target_dir, link_dir)
                created_link = True

            self.assertTrue(created_link, "failed to create NTFS junction / symlink fixture")
            try:
                for candidate in (
                    link_dir,
                    link_dir / "nested",
                    link_dir / ".." / "sibling",
                ):
                    with self.assertRaises(ValueError, msg=f"should reject link path {candidate}"):
                        ui_run.validate_output_dir(candidate, forbidden_roots=(fake_repo,))

                # Also reject a junction pointing directly into the repo
                repo_link = base / "repo_escape_link"
                if os.name == "nt":
                    proc2 = subprocess.run(
                        ["cmd", "/c", "mklink", "/J", str(repo_link), str(fake_repo)],
                        stdout=subprocess.PIPE,
                        stderr=subprocess.PIPE,
                        text=True,
                        timeout=30,
                        shell=False,
                    )
                    self.assertEqual(proc2.returncode, 0)
                else:
                    os.symlink(fake_repo, repo_link)
                try:
                    with self.assertRaises(ValueError):
                        ui_run.validate_output_dir(repo_link / "build", forbidden_roots=(fake_repo,))
                finally:
                    if os.name == "nt":
                        subprocess.run(["cmd", "/c", "rmdir", str(repo_link)], timeout=30, shell=False)
                    elif repo_link.is_symlink():
                        repo_link.unlink()
            finally:
                if os.name == "nt":
                    subprocess.run(["cmd", "/c", "rmdir", str(link_dir)], timeout=30, shell=False)
                elif link_dir.is_symlink():
                    link_dir.unlink()

    def test_subprocess_execute_enforces_shell_false_timeout_and_env(self):
        with tempfile.TemporaryDirectory() as tmp:
            tdir = Path(tmp)
            for bad_timeout in (0, -5, True, False, float("nan"), float("inf"), None, "10"):
                with self.assertRaises(ValueError, msg=f"should reject timeout={bad_timeout!r}"):
                    ui_run.execute(tdir, "cmake", "--version", timeout=bad_timeout)

            for bad_cmd in ([], [""], ["ok", None], ["ok\x00bad"]):
                with self.assertRaises(ValueError, msg=f"should reject cmd={bad_cmd!r}"):
                    ui_run._validate_cmd(bad_cmd)

            fake_proc = subprocess.CompletedProcess(args=["tool"], returncode=0, stdout="ok\n", stderr="")
            with mock.patch("subprocess.run", return_value=fake_proc) as mocked_run:
                ui_run.execute(tdir, "tool", "--flag", timeout=42)
                self.assertEqual(mocked_run.call_count, 1)
                kwargs = mocked_run.call_args.kwargs
                self.assertIs(kwargs["shell"], False)
                self.assertEqual(kwargs["timeout"], 42.0)
                self.assertEqual(kwargs["env"]["PYTHONDONTWRITEBYTECODE"], "1")

            commit = "a" * 40
            with mock.patch(
                "subprocess.run",
                side_effect=[
                    subprocess.CompletedProcess(args=["git"], returncode=0, stdout=commit + "\n", stderr=""),
                    subprocess.CompletedProcess(args=["git"], returncode=0, stdout="", stderr=""),
                ],
            ) as mocked_git:
                meta = ui_run.verify_locked_rmlui_checkout(tdir, commit, timeout=30)
                self.assertEqual(meta["commit"], commit)
                self.assertFalse(meta["dirty"])
                self.assertEqual(mocked_git.call_count, 2)
                for call in mocked_git.call_args_list:
                    self.assertIs(call.kwargs["shell"], False)
                    self.assertEqual(call.kwargs["timeout"], 30.0)
                    self.assertEqual(call.kwargs["env"]["PYTHONDONTWRITEBYTECODE"], "1")

            with self.assertRaises(ValueError):
                ui_run.verify_locked_rmlui_checkout(tdir, "not-a-commit", timeout=30)

    def test_public_headers_zero_stl_zero_rmlui_and_abi_sizes(self):
        expected_abi_sizes = {
            ui_run.NovaUiRect: 16,
            ui_run.NovaUiTextMetrics: 40,
            ui_run.NovaUiFontStats: 44,
            ui_run.NovaUiRenderStats: 80,
            ui_run.NovaUiStaleTextureResult: 28,
            ui_run.NovaUiGlyphRecoveryResult: 36,
            ui_run.NovaUiState: 84,
        }
        for struct_cls, expected_size in expected_abi_sizes.items():
            self.assertEqual(ctypes.sizeof(struct_cls), expected_size, f"{struct_cls.__name__} ABI size mismatch")

        for hdr_name in ui_run.PUBLIC_HEADERS:
            text = (_UI_DIR / hdr_name).read_text(encoding="utf-8")
            self.assertNotIn("RmlUi", re.sub(r"//[^\n]*", "", text), f"{hdr_name} leaks RmlUi in code")
            self.assertNotIn("Rml::", text, f"{hdr_name} leaks Rml:: symbol")
            self.assertNotIn("std::", text, f"{hdr_name} leaks std:: symbol")
            self.assertIn("static_assert(", text, f"{hdr_name} missing ABI/bounds static_assert")

    def test_python_scripts_pure_stdlib_bytecode_disabled_and_no_shell_true(self):
        self.assertTrue(sys.dont_write_bytecode)
        self.assertEqual(os.environ.get("PYTHONDONTWRITEBYTECODE"), "1")
        stdlib_names = set(sys.stdlib_module_names)
        allowed_local = {"replay", "run"}
        for script_name in ("run.py", "test_ui_probe.py"):
            src = (_UI_DIR / script_name).read_text(encoding="utf-8")
            self.assertIn("sys.dont_write_bytecode = True", src)
            self.assertIn('os.environ["PYTHONDONTWRITEBYTECODE"] = "1"', src)
            self.assertNotRegex(src, r"shell\s*=\s*True")
            tree = ast.parse(src, filename=script_name)
            for node in ast.walk(tree):
                if isinstance(node, ast.Import):
                    for alias in node.names:
                        top = alias.name.split(".")[0]
                        self.assertIn(top, stdlib_names | allowed_local, f"{script_name} non-stdlib import {top}")
                elif isinstance(node, ast.ImportFrom) and node.module:
                    top = node.module.split(".")[0]
                    self.assertIn(top, stdlib_names | allowed_local, f"{script_name} non-stdlib import {top}")


if __name__ == "__main__":
    unittest.main()
