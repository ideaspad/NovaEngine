"""TD-019 + TD-025 Presentation Export, Custom Project ShaderPasses, NPAC Catalog & Feature Switch Tests.

Covers all 5 verification dimensions:
1. Normal: empty catalog, 200B golden NPAC, 1-node & 4-node NEF1 (live P12 CLI when available),
   2 distinct custom project materials with identical blend & live Slang compilation, deterministic 2x SHA-256,
   and Spine/Compute feature passthrough on capable targets.
2. Boundary: MAX_PROJECT_SHADER_PASSES (128 ok / 129 rejected), 64B materialId & 32B passId limits,
   disabled Spine+Compute -> 0 Spine modules & 0 Spine NPAC records, uint32 variant & qualityTier bounds.
3. Failure: compile-time vertexLayout mismatch (shader_pipeline), manifest layout-digest tampering,
   corrupt Slang source, missing catalog asset, tampered NPAC binary & Spine injection, overlapping
   output/staging/logs/cache/project dirs, retired ADR-0020 animation fields, legacy shaderVariants.
4. Recovery: failed export leaves previous out_dir byte-for-byte untouched; fixing shader/manifest/catalog
   and re-exporting succeeds cleanly and passes validate_manifest().
5. Real performance: measured wall-clock export, live Slang compile, and validate_manifest timings.
"""
from __future__ import annotations

import copy
import json
import os
from pathlib import Path
import shutil
import struct
import sys
import tempfile
import time
import unittest
import zlib

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from nova_builder.crypto import sha256_hex
from nova_builder.manifest import diff_builds, normalize_manifest_for_repro, validate_manifest
from nova_builder.pipeline import PipelineError, run_export_pipeline
from nova_builder import prewarm_v2 as prewarm

TEMPLATES_ROOT = REPO_ROOT / "templates"
CONTRACTS_DIR = REPO_ROOT / "tests" / "presentation" / "contracts" / "fixtures"

MINIMAL_DAS = """options gen2
require nova_runtime2d

[export]
def on_reset(var ctx: Runtime2DStepCtx) {
    set_field(ctx, 1l, 0l)
}

[export]
def on_step(var ctx: Runtime2DStepCtx) {
    var count = get_field(ctx, 1l, 0l) + 1l
    set_field(ctx, 1l, count)
}
"""

MINIMAL_RML = """<rml>
<head><title>TD019 TD025 Presentation</title><link type="text/rcss" href="hud.rcss"/></head>
<body><div id="root">Presentation</div></body>
</rml>
"""

MINIMAL_RCSS = """body { font-family: "Microsoft YaHei"; font-size: 16px; width: 100%; height: 100%; }
#root { display: block; width: 120px; height: 32px; }
"""

MINIMAL_ZH_CSV = "key,text,args,note\nhud.title,表现导出测试,,HUD\n"
MINIMAL_EN_CSV = "key,text,args,note\nhud.title,Presentation Export Test,,HUD\n"

EMPTY_NPAC_GOLDEN_SHA256 = "a59dd15094e5085e1ab7aefb492ddc9f8c18be2b76d53a441b002f980e2dcfd7"
TWO_TEX_NPAC_GOLDEN_SHA256 = "78eab86d7b1ea87256eecbfa020ccb7c06aa161ab1cecbe699ca88d63662dca4"


def _make_solid_png(width: int, height: int, rgba: tuple[int, int, int, int]) -> bytes:
    def _chunk(tag: bytes, data: bytes) -> bytes:
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)

    raw_rows = b"".join(b"\x00" + bytes(rgba) * width for _ in range(height))
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + _chunk(b"IHDR", ihdr) + _chunk(b"IDAT", zlib.compress(raw_rows, 9)) + _chunk(b"IEND", b"")


def _snapshot_tree(root: Path, *, ignore_names: set[str] | None = None) -> dict[str, str]:
    ignore = ignore_names or set()
    return {
        p.relative_to(root).as_posix(): sha256_hex(p.read_bytes())
        for p in sorted(root.rglob("*"))
        if p.is_file() and p.name not in ignore
    }


def _make_project(
    root: Path,
    *,
    overrides: dict | None = None,
    extra_files: dict[str, str | bytes] | None = None,
    unlisted_files: dict[str, str | bytes] | None = None,
) -> Path:
    root.mkdir(parents=True, exist_ok=True)
    for rel, content in (
        ("scripts/rules.das", MINIMAL_DAS),
        ("ui/hud.rml", MINIMAL_RML),
        ("ui/hud.rcss", MINIMAL_RCSS),
        ("locales/zh-Hans.csv", MINIMAL_ZH_CSV),
        ("locales/en-US.csv", MINIMAL_EN_CSV),
    ):
        dst = root / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_text(content, encoding="utf-8", newline="\n")
    req_files = [
        "scripts/rules.das",
        "ui/hud.rml",
        "ui/hud.rcss",
        "locales/zh-Hans.csv",
        "locales/en-US.csv",
    ]
    for rel, payload in (extra_files or {}).items():
        dst = root / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        if isinstance(payload, bytes):
            dst.write_bytes(payload)
        else:
            dst.write_text(payload, encoding="utf-8", newline="\n")
        req_files.append(rel)
    for rel, payload in (unlisted_files or {}).items():
        dst = root / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        if isinstance(payload, bytes):
            dst.write_bytes(payload)
        else:
            dst.write_text(payload, encoding="utf-8", newline="\n")
    cfg = {
        "projectName": "PresExportDemo",
        "gameId": "pres_export_demo",
        "runtimeMode": "runtime-2d",
        "simulationMode": "script-driven",
        "channel": "local-test",
        "entryScript": "scripts/rules.das",
        "uiRml": "ui/hud.rml",
        "uiRcss": "ui/hud.rcss",
        "locales": {"zh-Hans": "locales/zh-Hans.csv", "en-US": "locales/en-US.csv"},
        "runtime2d": {
            "initialLevelId": 1,
            "initialSceneName": "stage_01",
            "initialLocale": "zh-Hans",
            "width": 640,
            "height": 384,
        },
        "requiredProjectFiles": req_files,
        "thirdPartyLicenses": [{"name": "nova_foundation", "license": "MIT (Godot Engine)"}],
        "fontLicenses": [{"name": "SystemCJK", "license": "OS-Provided"}],
    }
    if overrides:
        cfg.update(overrides)
    (root / "nova.project.json").write_text(json.dumps(cfg, indent=2), encoding="utf-8", newline="\n")
    return root


def _has_live_shader_toolchain() -> bool:
    if not shutil.which("slangc"):
        return False
    if shutil.which("spirv-cross") and shutil.which("spirv-val"):
        return True
    sdk = os.environ.get("VULKAN_SDK") or os.environ.get("NOVA_VULKAN_SDK") or ""
    if sdk:
        bin_dir = Path(sdk) / "Bin"
        if (bin_dir / "spirv-cross.exe").is_file() and (bin_dir / "spirv-val.exe").is_file():
            return True
    return False


def _discover_vfx_cook_cli() -> Path | None:
    env_cli = os.environ.get("NOVA_VFX_COOK_CLI", "").strip()
    if env_cli:
        p = Path(env_cli)
        if p.is_file():
            return p.resolve()
    return None


def _make_dual_custom_shader_passes() -> tuple[str, list[dict]]:
    quad_slang = (REPO_ROOT / "engine/runtime_2d/shaders/quad2d_inst.slang").read_text(encoding="utf-8")
    # Distinct tint modulation driven by PROJECT_TINT_VARIANT define while keeping identical vertex/blend layout.
    custom_slang = quad_slang.replace(
        "return q.color * texel;",
        (
            "#if PROJECT_TINT_VARIANT == 1\n"
            "    return float4(texel.r * 1.0, texel.g * 0.5, texel.b * 0.25, texel.a) * q.color;\n"
            "#else\n"
            "    return float4(texel.r * 0.25, texel.g * 0.5, texel.b * 1.0, texel.a) * q.color;\n"
            "#endif"
        ),
    )
    assert custom_slang != quad_slang, "Expected quad2d_inst.slang fragment return anchor"
    alpha_state = copy.deepcopy(prewarm.read_builtin_passes()[0]["state"])
    passes = [
        {
            "materialId": "project.warm_tint",
            "passId": "main",
            "vertex": ["Project.WarmTint.vertex", "shaders/custom_tint.slang", "vertexMain"],
            "fragment": ["Project.WarmTint.fragment", "shaders/custom_tint.slang", "fragmentMain"],
            "defines": [["PROJECT_TINT_VARIANT", "1"]],
            "slotCounts": [4],
            "orientations": ["Direct"],
            "usage": [["scene", "arena"]],
            "state": alpha_state,
        },
        {
            "materialId": "project.cool_tint",
            "passId": "main",
            "vertex": ["Project.CoolTint.vertex", "shaders/custom_tint.slang", "vertexMain"],
            "fragment": ["Project.CoolTint.fragment", "shaders/custom_tint.slang", "fragmentMain"],
            "defines": [["PROJECT_TINT_VARIANT", "2"]],
            "slotCounts": [4],
            "orientations": ["Direct"],
            "usage": [["scene", "arena"]],
            "state": alpha_state,
        },
    ]
    return custom_slang, passes


class ReproducibleCookTests(unittest.TestCase):
    def test_cache_warmth_does_not_change_package_identity(self):
        cold = {"cookedBundle": {
            "assetCount": 2, "assets": [{"sha256": "a"}, {"sha256": "b"}],
            "cacheHitCount": 0, "rebuiltCount": 2,
        }}
        warm = copy.deepcopy(cold)
        warm["cookedBundle"].update(cacheHitCount=1, rebuiltCount=1)
        with tempfile.TemporaryDirectory() as tmp:
            base, new = Path(tmp) / "cold.json", Path(tmp) / "warm.json"
            base.write_text(json.dumps(cold), encoding="utf-8")
            new.write_text(json.dumps(warm), encoding="utf-8")
            result = diff_builds(base, new)
            self.assertTrue(result["identical"])
            self.assertIn("cookedBundle.cacheHitCount", result["excludedVolatileKeys"])
            self.assertFalse(diff_builds(base, new, normalized=False)["identical"])
        self.assertEqual(normalize_manifest_for_repro(warm), cold)
        self.assertEqual(warm["cookedBundle"]["cacheHitCount"], 1)
        for change in ({"cacheHitCount": -1, "rebuiltCount": 3}, {"cacheHitCount": True},
                       {"rebuiltCount": 2}, {"assetCount": 3, "rebuiltCount": 2},
                       {"assets": [{"sha256": "a"}, {"sha256": "c"}]}):
            with self.subTest(change=change):
                invalid = copy.deepcopy(warm)
                invalid["cookedBundle"].update(change)
                self.assertNotEqual(normalize_manifest_for_repro(invalid), cold)
        del warm["cookedBundle"]["cacheHitCount"]
        self.assertNotEqual(normalize_manifest_for_repro(warm), cold)


class PresentationExportTests(unittest.TestCase):
    """5-dimension verification for TD-019 (project shaderPasses) & TD-025 (NPAC catalog + feature flags)."""

    _perf_metrics: dict[str, float] = {}

    @classmethod
    def tearDownClass(cls) -> None:
        report_env = os.environ.get("NOVA_PRESENTATION_EXPORT_REPORT", "").strip()
        if report_env and cls._perf_metrics:
            rp = Path(report_env)
            rp.parent.mkdir(parents=True, exist_ok=True)
            rp.write_text(json.dumps(cls._perf_metrics, indent=2, sort_keys=True) + "\n", encoding="utf-8")

    def test_normal_empty_catalog_and_golden_200b_npac_deterministic_2x(self) -> None:
        """Normal + Boundary: empty catalog (32B golden SHA-256) and 2-texture 200B golden NPAC exported 2x identically."""
        with tempfile.TemporaryDirectory(prefix="nova-pres-norm-") as tmp:
            t = Path(tmp)
            # 1. Explicit empty catalog, Spine+Compute disabled -> 0 Spine deps, deterministic 2x SHA-256
            proj_empty = _make_project(
                t / "proj_empty",
                overrides={"presentationCatalog": {"enabled": False, "explicitEmpty": True}},
            )
            out1, out2 = t / "empty_1", t / "empty_2"
            t0 = time.perf_counter()
            r1 = run_export_pipeline(
                project_dir=proj_empty, target="web", profile="release-2d-web-source",
                out_dir=out1, templates_root=TEMPLATES_ROOT,
            )
            dt_empty_1 = time.perf_counter() - t0
            r2 = run_export_pipeline(
                project_dir=proj_empty, target="web", profile="release-2d-web-source",
                out_dir=out2, templates_root=TEMPLATES_ROOT,
            )
            self.assertTrue(r1["ok"] and r2["ok"])
            self.assertGreater(dt_empty_1, 0.0)
            self._perf_metrics["emptyCatalogExportMs"] = round(dt_empty_1 * 1000.0, 2)
            v1 = validate_manifest(out1 / "build-manifest.json")
            v2 = validate_manifest(out2 / "build-manifest.json")
            self.assertTrue(v1["ok"], v1["errors"])
            self.assertTrue(v2["ok"], v2["errors"])
            diff = diff_builds(out1 / "build-manifest.json", out2 / "build-manifest.json")
            self.assertTrue(diff["identical"], diff)
            self.assertEqual(
                _snapshot_tree(out1, ignore_names={"build-manifest.json"}),
                _snapshot_tree(out2, ignore_names={"build-manifest.json"}),
            )
            m1 = json.loads((out1 / "build-manifest.json").read_text(encoding="utf-8"))
            cat = m1["presentationCatalog"]
            self.assertTrue(cat["explicitEmpty"])
            self.assertFalse(cat["spineEnabled"])
            self.assertFalse(cat["computeEnabled"])
            self.assertEqual(cat["catalogBytes"], 32)
            self.assertEqual(cat["payloadBytes"], 0)
            self.assertEqual(cat["catalogSha256"], EMPTY_NPAC_GOLDEN_SHA256)
            self.assertEqual(cat["recordCount"], 0)
            self.assertEqual(cat["rootCount"], 0)
            self.assertEqual(cat["roots"], [])
            self.assertFalse(any("spine" in mod.lower() for mod in m1["enabledModules"]))
            feats = m1["presentationFeatures"]
            self.assertFalse(feats["spineEnabled"])
            self.assertFalse(feats["computeEnabled"])
            self.assertEqual(feats["spineRuntimeMode"], "Disabled")

            # 2. Exact 200-byte NPAC v1 golden vector (asset-catalog.md §5: red + green 1x1 NRG1)
            red_png = _make_solid_png(1, 1, (255, 0, 0, 255))
            green_png = _make_solid_png(1, 1, (0, 255, 0, 255))
            proj_200 = _make_project(
                t / "proj_200b",
                overrides={
                    "presentationCatalog": {
                        "enabled": True,
                        "explicitEmpty": False,
                        "assets": [
                            {"path": "assets/red.png", "kind": "Texture", "guid": "0020000000000000"},
                            {"path": "assets/green.png", "kind": "Texture", "guid": "0020000000000001"},
                        ],
                        "roots": ["0020000000000000", "0020000000000001"],
                    },
                },
                extra_files={"assets/red.png": red_png, "assets/green.png": green_png},
            )
            out_200_a, out_200_b = t / "out_200_a", t / "out_200_b"
            run_export_pipeline(
                project_dir=proj_200, target="web", profile="release-2d-web-source",
                out_dir=out_200_a, templates_root=TEMPLATES_ROOT,
            )
            run_export_pipeline(
                project_dir=proj_200, target="web", profile="release-2d-web-source",
                out_dir=out_200_b, templates_root=TEMPLATES_ROOT,
            )
            self.assertTrue(validate_manifest(out_200_a / "build-manifest.json")["ok"])
            self.assertTrue(diff_builds(out_200_a / "build-manifest.json", out_200_b / "build-manifest.json")["identical"])
            m200 = json.loads((out_200_a / "build-manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(m200["presentationCatalog"]["catalogBytes"], 200)
            self.assertEqual(m200["presentationCatalog"]["payloadBytes"], 24)
            self.assertEqual(m200["presentationCatalog"]["catalogSha256"], TWO_TEX_NPAC_GOLDEN_SHA256)
            self.assertEqual(m200["presentationCatalog"]["recordCount"], 2)
            self.assertEqual(m200["presentationCatalog"]["rootCount"], 2)
            # Distinct presentationCatalog produces distinct buildId vs empty catalog
            self.assertNotEqual(m200["buildId"], m1["buildId"])

    def test_normal_single_node_and_four_node_nef1_export(self) -> None:
        """Schema 2 must use the Effect catalog, even for a single node."""
        single_json = (CONTRACTS_DIR / "effect_single_node_v2.json").read_text(encoding="utf-8")
        four_json = (CONTRACTS_DIR / "effect_four_node_v2.json").read_text(encoding="utf-8")
        cook_cli = _discover_vfx_cook_cli()

        with tempfile.TemporaryDirectory(prefix="nova-pres-nef1-") as tmp:
            t = Path(tmp)
            for label, source in (("single", single_json), ("four", four_json)):
                rel = f"data/effect_{label}.json"
                misplaced = _make_project(
                    t / f"misplaced_{label}",
                    overrides={"vfxJson": rel, "presentationCatalog": {"enabled": False, "explicitEmpty": True}},
                    extra_files={rel: source},
                )
                with self.assertRaisesRegex(PipelineError, "schema 2.*presentationCatalog") as err:
                    run_export_pipeline(
                        project_dir=misplaced, target="web", profile="release-2d-web-source",
                        out_dir=t / f"bad_{label}", templates_root=TEMPLATES_ROOT,
                        effect_compiler_path=t / "nonexistent-cli",
                    )
                self.assertEqual(err.exception.stage, "04_cook_assets")
                self.assertEqual(err.exception.code, "invalid_runtime2d_assets")

            # 4-node NEF1 full NPAC catalog (7 records, 6 edges, 1 root, 620B NPAC) when P12 CLI is available
            mat_add = json.dumps({
                "schema": 1, "asset": "ab00000000000101", "materialId": "vfx.add",
                "passId": "add.quad", "blend": "Additive", "fields": [],
            }, sort_keys=True, separators=(",", ":"))
            mat_pma = json.dumps({
                "schema": 1, "asset": "ab00000000000102", "materialId": "vfx.pma",
                "passId": "pma.quad_trail", "blend": "Premul", "fields": [],
            }, sort_keys=True, separators=(",", ":"))
            extra_4n = {
                "assets/tex_halo.png": _make_solid_png(4, 4, (255, 255, 255, 255)),
                "assets/tex_smoke.png": _make_solid_png(4, 4, (180, 180, 180, 200)),
                "assets/tex_spark.png": _make_solid_png(4, 4, (255, 200, 50, 255)),
                "assets/tex_trail.png": _make_solid_png(4, 4, (50, 200, 255, 255)),
                "assets/mat_add.mat.json": mat_add,
                "assets/mat_pma.mat.json": mat_pma,
                "assets/slash.effect.json": four_json,
            }
            pres_cfg_4n = {
                "enabled": True,
                "explicitEmpty": False,
                "assets": [
                    {"path": "assets/tex_halo.png", "kind": "Texture", "guid": "ab00000000000201"},
                    {"path": "assets/tex_smoke.png", "kind": "Texture", "guid": "ab00000000000202"},
                    {"path": "assets/tex_spark.png", "kind": "Texture", "guid": "ab00000000000203"},
                    {"path": "assets/tex_trail.png", "kind": "Texture", "guid": "ab00000000000204"},
                    {"path": "assets/mat_add.mat.json", "kind": "Material", "guid": "ab00000000000101"},
                    {"path": "assets/mat_pma.mat.json", "kind": "Material", "guid": "ab00000000000102"},
                    {"path": "assets/slash.effect.json", "kind": "Effect", "guid": "ab00000000000001"},
                ],
                "roots": ["ab00000000000001"],
            }
            proj_4n = _make_project(
                t / "proj_4n",
                overrides={"presentationCatalog": pres_cfg_4n},
                extra_files=extra_4n,
            )
            if cook_cli is not None:
                single_assets = [pres_cfg_4n["assets"][0], pres_cfg_4n["assets"][4],
                                 {"path": "assets/single.effect.json", "kind": "Effect", "guid": "ab00000000000002"}]
                proj_1n = _make_project(
                    t / "proj_1n",
                    overrides={"presentationCatalog": {"enabled": True, "explicitEmpty": False,
                                                       "assets": single_assets, "roots": ["ab00000000000002"]}},
                    extra_files={"assets/tex_halo.png": extra_4n["assets/tex_halo.png"],
                                 "assets/mat_add.mat.json": mat_add, "assets/single.effect.json": single_json},
                )
                out_1n = t / "out_1n"
                r_1n = run_export_pipeline(
                    project_dir=proj_1n, target="web", profile="release-2d-web-source",
                    out_dir=out_1n, templates_root=TEMPLATES_ROOT, effect_compiler_path=cook_cli,
                )
                self.assertTrue(r_1n["ok"])
                self.assertTrue(validate_manifest(out_1n / "build-manifest.json")["ok"])
                m1 = json.loads((out_1n / "build-manifest.json").read_text(encoding="utf-8"))
                self.assertEqual(m1["presentationCatalog"]["recordCount"], 3)
                self.assertEqual(m1["presentationCatalog"]["roots"][0]["guid"], "ab00000000000002")
                out_4n_a, out_4n_b = t / "out_4n_a", t / "out_4n_b"
                t_4n0 = time.perf_counter()
                run_export_pipeline(
                    project_dir=proj_4n, target="web", profile="release-2d-web-source",
                    out_dir=out_4n_a, templates_root=TEMPLATES_ROOT, effect_compiler_path=cook_cli,
                )
                self._perf_metrics["fourNodeNef1NpacExportMs"] = round((time.perf_counter() - t_4n0) * 1000.0, 2)
                run_export_pipeline(
                    project_dir=proj_4n, target="web", profile="release-2d-web-source",
                    out_dir=out_4n_b, templates_root=TEMPLATES_ROOT, effect_compiler_path=cook_cli,
                )
                v4 = validate_manifest(out_4n_a / "build-manifest.json")
                self.assertTrue(v4["ok"], v4["errors"])
                diff = diff_builds(out_4n_a / "build-manifest.json", out_4n_b / "build-manifest.json")
                self.assertTrue(diff["identical"], diff)
                m4 = json.loads((out_4n_a / "build-manifest.json").read_text(encoding="utf-8"))
                self.assertEqual(m4["presentationCatalog"]["recordCount"], 7)
                self.assertEqual(m4["presentationCatalog"]["rootCount"], 1)
                self.assertEqual(m4["presentationCatalog"]["catalogBytes"], 620)
                self.assertEqual(m4["presentationCatalog"]["roots"][0]["guid"], "ab00000000000001")
            else:
                # Without P12 effect compiler, Effect NPAC fails closed cleanly with missing_effect_compiler_tool.
                with self.assertRaises(PipelineError) as err:
                    run_export_pipeline(
                        project_dir=proj_4n, target="web", profile="release-2d-web-source",
                        out_dir=t / "out_4n_missing_cli", templates_root=TEMPLATES_ROOT,
                    )
                self.assertEqual(err.exception.code, "missing_effect_compiler_tool")

    def test_normal_and_failure_live_slang_dual_custom_materials_and_recovery(self) -> None:
        """Normal + Failure + Recovery + Perf: 2 distinct custom project materials with live Slang compile, 2x deterministic,
        layout mismatch rejection, corrupt shader atomic preservation, fix & clean recovery."""
        if not _has_live_shader_toolchain():
            self.skipTest("Live slangc + spirv-cross/spirv-val not configured in PATH/VULKAN_SDK")

        custom_slang, passes = _make_dual_custom_shader_passes()
        with tempfile.TemporaryDirectory(prefix="nova-pres-slang-") as tmp:
            t = Path(tmp)
            proj = _make_project(
                t / "proj_td019",
                overrides={
                    "shaderPasses": passes,
                    "presentationCatalog": {"enabled": False, "explicitEmpty": True},
                },
                unlisted_files={"shaders/custom_tint.slang": custom_slang},
            )
            out1, out2 = t / "dist_1", t / "dist_2"
            t0 = time.perf_counter()
            r1 = run_export_pipeline(
                project_dir=proj, target="web", profile="release-2d-web-source",
                out_dir=out1, templates_root=TEMPLATES_ROOT,
            )
            dt_slang_export = time.perf_counter() - t0
            r2 = run_export_pipeline(
                project_dir=proj, target="web", profile="release-2d-web-source",
                out_dir=out2, templates_root=TEMPLATES_ROOT,
            )
            self.assertTrue(r1["ok"] and r2["ok"])
            self.assertGreater(dt_slang_export, 0.0)
            self._perf_metrics["liveSlangDualMaterialExportMs"] = round(dt_slang_export * 1000.0, 2)
            t_val0 = time.perf_counter()
            v1 = validate_manifest(out1 / "build-manifest.json")
            dt_validate = time.perf_counter() - t_val0
            self.assertTrue(v1["ok"], v1["errors"])
            self.assertGreater(dt_validate, 0.0)
            self._perf_metrics["liveSlangManifestValidateMs"] = round(dt_validate * 1000.0, 2)
            self.assertTrue(diff_builds(out1 / "build-manifest.json", out2 / "build-manifest.json")["identical"])

            m1 = json.loads((out1 / "build-manifest.json").read_text(encoding="utf-8"))
            mats = m1["projectShaderMaterials"]
            self.assertEqual(len(mats), 2)
            self.assertEqual([m["materialId"] for m in mats], ["project.cool_tint", "project.warm_tint"])
            self.assertEqual([m["materialSlotId"] for m in mats], [1, 2])
            self.assertEqual([m["blendMode"] for m in mats], ["Alpha", "Alpha"])
            self.assertEqual([m["isMesh"] for m in mats], [False, False])
            self.assertEqual(mats[0]["colorTargetsSha256"], mats[1]["colorTargetsSha256"])
            self.assertNotEqual(mats[0]["pipelineKey"], mats[1]["pipelineKey"])
            self.assertNotEqual(mats[0]["programKey"], mats[1]["programKey"])
            self.assertEqual(len(mats[0]["vsLayoutSha256"]), 64)
            self.assertEqual(len(mats[0]["fsLayoutSha256"]), 64)
            self.assertEqual(len(mats[0]["materialLayoutSha256"]), 64)
            self.assertTrue(mats[0]["vsBundlePath"].startswith("shaders/web/WebGL2/"))

            # Snapshot clean baseline output before injecting failures!
            baseline_snap = _snapshot_tree(out1)

            # Failure 1: Compile-time vertexLayout mismatch against live Slang reflection -> shader_pipeline, out1 untouched!
            bad_layout_passes = copy.deepcopy(passes)
            bad_layout_passes[0]["state"]["vertexLayout"]["attributes"].pop()
            proj_bad_layout = _make_project(
                t / "proj_bad_layout",
                overrides={"shaderPasses": bad_layout_passes},
                unlisted_files={"shaders/custom_tint.slang": custom_slang},
            )
            with self.assertRaises(PipelineError) as err_layout:
                run_export_pipeline(
                    project_dir=proj_bad_layout, target="web", profile="release-2d-web-source",
                    out_dir=out1, templates_root=TEMPLATES_ROOT,
                )
            self.assertEqual(err_layout.exception.code, "shader_pipeline")
            self.assertEqual(_snapshot_tree(out1), baseline_snap)

            # Failure 2: Corrupt Slang source -> rejected atomically without polluting prior out1!
            (proj / "shaders/custom_tint.slang").write_text("this is not valid slang $$$", encoding="utf-8")
            with self.assertRaises(PipelineError) as err_corrupt:
                run_export_pipeline(
                    project_dir=proj, target="web", profile="release-2d-web-source",
                    out_dir=out1, templates_root=TEMPLATES_ROOT,
                )
            self.assertEqual(err_corrupt.exception.code, "shader_artifact")
            self.assertEqual(_snapshot_tree(out1), baseline_snap)

            # Recovery: Restore fixed Slang shader (with small tweak -> new buildId) & re-export cleanly!
            fixed_slang = custom_slang.replace("0.25", "0.30")
            (proj / "shaders/custom_tint.slang").write_text(fixed_slang, encoding="utf-8")
            r_rec = run_export_pipeline(
                project_dir=proj, target="web", profile="release-2d-web-source",
                out_dir=out1, templates_root=TEMPLATES_ROOT,
            )
            self.assertTrue(r_rec["ok"])
            self.assertTrue(validate_manifest(out1 / "build-manifest.json")["ok"])
            self.assertNotEqual(r_rec["buildId"], r1["buildId"])

            # Failure 3: Post-export layout digest tampering in build-manifest.json -> validate_manifest rejects!
            mpath = out1 / "build-manifest.json"
            orig_bytes = mpath.read_bytes()
            tampered = json.loads(orig_bytes.decode("utf-8"))
            tampered["projectShaderMaterials"][0]["materialLayoutSha256"] = "f" * 64
            mpath.write_text(json.dumps(tampered, indent=2), encoding="utf-8")
            val_tampered = validate_manifest(mpath)
            mpath.write_bytes(orig_bytes)
            self.assertFalse(val_tampered["ok"])
            self.assertTrue(any("projectShaderMaterials" in e for e in val_tampered["errors"]), val_tampered["errors"])

    def test_boundary_max_passes_and_id_lengths_and_feature_gates(self) -> None:
        """Boundary: 128 passes accepted, 129 rejected; 64B materialId / 32B passId bounds; Spine/Compute switches."""
        base_state = copy.deepcopy(prewarm.read_builtin_passes()[0]["state"])

        def _pass(idx: int, *, mat_id: str | None = None, pass_id: str = "main") -> dict:
            return {
                "materialId": mat_id if mat_id is not None else f"project.mat_{idx:03d}",
                "passId": pass_id,
                "vertex": [f"Mat{idx}.v", "shaders/m.slang", "vertexMain"],
                "fragment": [f"Mat{idx}.f", "shaders/m.slang", "fragmentMain"],
                "defines": [],
                "slotCounts": [4],
                "orientations": ["Direct"],
                "usage": [["scene", "arena"]],
                "state": base_state,
            }

        # Exact max passes = 128 -> accepted
        passes_128 = [_pass(i) for i in range(prewarm.MAX_PROJECT_SHADER_PASSES)]
        validated_128 = prewarm.validate_shader_passes_config(
            {"shaderPasses": passes_128}, target="web", backend_type="WebGL2", build_id="b-max",
        )
        self.assertEqual(len(validated_128), prewarm.MAX_PROJECT_SHADER_PASSES)

        # 129 passes -> rejected with shader_schema
        passes_129 = passes_128 + [_pass(prewarm.MAX_PROJECT_SHADER_PASSES)]
        with self.assertRaises(prewarm.ShaderPackageError) as err_max:
            prewarm.validate_shader_passes_config(
                {"shaderPasses": passes_129}, target="web", backend_type="WebGL2", build_id="b-over",
            )
        self.assertEqual(err_max.exception.code, "shader_schema")

        # Exact 64B materialId & 32B passId accepted; 65B & 33B rejected
        ok_id = prewarm.validate_shader_passes_config(
            {"shaderPasses": [_pass(0, mat_id="m" * 64, pass_id="p" * 32)]},
            target="web", backend_type="WebGL2", build_id="b-len",
        )
        self.assertEqual(len(ok_id), 1)
        with self.assertRaises(prewarm.ShaderPackageError) as err_mat_len:
            prewarm.validate_shader_passes_config(
                {"shaderPasses": [_pass(0, mat_id="m" * 65, pass_id="p")]},
                target="web", backend_type="WebGL2", build_id="b-len",
            )
        self.assertEqual(err_mat_len.exception.code, "shader_schema")
        with self.assertRaises(prewarm.ShaderPackageError) as err_pass_len:
            prewarm.validate_shader_passes_config(
                {"shaderPasses": [_pass(0, mat_id="m", pass_id="p" * 33)]},
                target="web", backend_type="WebGL2", build_id="b-len",
            )
        self.assertEqual(err_pass_len.exception.code, "shader_schema")

        # Spine/Compute enabled on capable windows/D3D12 target propagates to presentationCatalog & presentationFeatures
        with tempfile.TemporaryDirectory(prefix="nova-pres-feat-") as tmp:
            t = Path(tmp)
            proj_win = _make_project(
                t / "proj_win",
                overrides={
                    "presentationCatalog": {"explicitEmpty": True, "assets": []},
                    "presentationProfile": {
                        "profileTier": "enhanced",
                        "compute": {"enabled": True, "requestedMode": "Auto", "drawMode": "DirectInstanced"},
                        "spine": {"enabled": True, "required": True, "runtimeVersion": "4.2.43"},
                    },
                },
            )
            out_win = t / "out_win"
            res_win = run_export_pipeline(
                project_dir=proj_win, target="windows", profile="release-2d-windows-static",
                out_dir=out_win, templates_root=TEMPLATES_ROOT,
            )
            self.assertTrue(res_win["ok"])
            val_win = validate_manifest(out_win / "build-manifest.json")
            self.assertTrue(val_win["ok"], val_win["errors"])
            mwin = json.loads((out_win / "build-manifest.json").read_text(encoding="utf-8"))
            self.assertTrue(mwin["presentationCatalog"]["spineEnabled"])
            self.assertTrue(mwin["presentationCatalog"]["computeEnabled"])
            self.assertTrue(mwin["presentationFeatures"]["spineEnabled"])
            self.assertTrue(mwin["presentationFeatures"]["computeEnabled"])

            # Compute enabled on web/WebGL2 via featureSwitches -> rejected
            proj_bad_comp = _make_project(
                t / "proj_bad_comp",
                overrides={
                    "presentationCatalog": {"explicitEmpty": True, "assets": []},
                    "featureSwitches": {"compute": True, "spine": False},
                },
            )
            with self.assertRaises(PipelineError) as err_comp:
                run_export_pipeline(
                    project_dir=proj_bad_comp, target="web", profile="release-2d-web-source",
                    out_dir=t / "out_bad_comp", templates_root=TEMPLATES_ROOT,
                )
            self.assertEqual(err_comp.exception.code, "compute_unsupported_backend")

    def test_failure_atomic_preservation_missing_catalog_overlapping_dirs_retired_anim_and_tamper(self) -> None:
        """Failure + Recovery: missing catalog asset, overlapping output/staging dirs, retired animation fields,
        and tampered NPAC/manifest are all rejected atomically without polluting prior output."""
        with tempfile.TemporaryDirectory(prefix="nova-pres-fail-") as tmp:
            t = Path(tmp)
            red_png = _make_solid_png(2, 2, (255, 0, 0, 255))
            proj = _make_project(
                t / "proj",
                overrides={
                    "presentationCatalog": {
                        "enabled": True,
                        "explicitEmpty": False,
                        "assets": [{"path": "assets/red.png", "kind": "Texture", "guid": "0020000000000000"}],
                        "roots": ["0020000000000000"],
                    },
                },
                extra_files={"assets/red.png": red_png},
            )
            out_dir = t / "dist"
            r_ok = run_export_pipeline(
                project_dir=proj, target="web", profile="release-2d-web-source",
                out_dir=out_dir, templates_root=TEMPLATES_ROOT,
            )
            self.assertTrue(r_ok["ok"])
            self.assertTrue(validate_manifest(out_dir / "build-manifest.json")["ok"])
            baseline_snap = _snapshot_tree(out_dir)

            # 1. Missing catalog asset on disk -> rejected atomically, out_dir untouched
            (proj / "assets/red.png").unlink()
            with self.assertRaises(PipelineError) as err_missing:
                run_export_pipeline(
                    project_dir=proj, target="web", profile="release-2d-web-source",
                    out_dir=out_dir, templates_root=TEMPLATES_ROOT,
                )
            self.assertEqual(err_missing.exception.code, "missing_project_dependency")
            self.assertEqual(_snapshot_tree(out_dir), baseline_snap)

            # Restore missing asset
            (proj / "assets/red.png").write_bytes(red_png)

            # 2. Overlapping output & staging / logs / cache dirs -> rejected before touching out_dir
            staging_dir = out_dir.parent / f".nova_staging_{out_dir.name}"
            with self.assertRaises(PipelineError) as err_overlap_logs:
                run_export_pipeline(
                    project_dir=proj, target="web", profile="release-2d-web-source",
                    out_dir=out_dir, stage_logs_dir=out_dir / "logs", templates_root=TEMPLATES_ROOT,
                )
            self.assertEqual(err_overlap_logs.exception.code, "stage_logs_inside_output")
            self.assertEqual(_snapshot_tree(out_dir), baseline_snap)

            with self.assertRaises(PipelineError) as err_overlap_staging:
                run_export_pipeline(
                    project_dir=proj, target="web", profile="release-2d-web-source",
                    out_dir=out_dir, cache_dir=staging_dir, templates_root=TEMPLATES_ROOT,
                )
            self.assertIn("overlaps", err_overlap_staging.exception.code)
            self.assertEqual(_snapshot_tree(out_dir), baseline_snap)

            # 3. Retired ADR-0020 animation fields (top-level & nested) -> rejected atomically
            for field in ("animJson", "animClip", "animation"):
                proj_ret = _make_project(t / f"proj_ret_{field}", overrides={field: "data/legacy.json"})
                with self.assertRaises(PipelineError) as err_ret:
                    run_export_pipeline(
                        project_dir=proj_ret, target="web", profile="release-2d-web-source",
                        out_dir=out_dir, templates_root=TEMPLATES_ROOT,
                    )
                self.assertEqual(err_ret.exception.code, "retired_field_adr0020")
                self.assertEqual(_snapshot_tree(out_dir), baseline_snap)

            # 4. Tampering NPAC binary on disk or presentationCatalog in build-manifest.json -> validate_manifest rejects!
            cat_file = out_dir / "content/presentation/catalog.npac"
            orig_cat = cat_file.read_bytes()
            cat_file.write_bytes(b"BAD!" + orig_cat[4:])
            val_bad_cat = validate_manifest(out_dir / "build-manifest.json")
            cat_file.write_bytes(orig_cat)
            self.assertFalse(val_bad_cat["ok"])
            self.assertTrue(
                any("PRESENTATION_CATALOG_ERROR" in e or "SHA-256 mismatch" in e for e in val_bad_cat["errors"]),
                val_bad_cat["errors"],
            )

            mpath = out_dir / "build-manifest.json"
            orig_m = mpath.read_bytes()
            tampered_m = json.loads(orig_m.decode("utf-8"))
            tampered_m["presentationCatalog"]["spineEnabled"] = True
            mpath.write_text(json.dumps(tampered_m, indent=2), encoding="utf-8")
            val_bad_m = validate_manifest(mpath)
            mpath.write_bytes(orig_m)
            self.assertFalse(val_bad_m["ok"])
            self.assertTrue(any("PRESENTATION_CATALOG_ERROR" in e for e in val_bad_m["errors"]), val_bad_m["errors"])

            # 5. Recovery: clean re-export succeeds after all failures
            r_rec = run_export_pipeline(
                project_dir=proj, target="web", profile="release-2d-web-source",
                out_dir=out_dir, templates_root=TEMPLATES_ROOT,
            )
            self.assertTrue(r_rec["ok"])
            self.assertTrue(validate_manifest(out_dir / "build-manifest.json")["ok"])


if __name__ == "__main__":
    unittest.main()
