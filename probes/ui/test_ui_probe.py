"""Unit and negative tests for TASK-001-02 (RML-01..05) audit, parity, and packaging checks."""
import copy
import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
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
            good_sha = ui_run.sha256_file(bdir / "manifest.json")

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


if __name__ == "__main__":
    unittest.main()
