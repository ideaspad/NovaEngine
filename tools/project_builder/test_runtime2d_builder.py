"""Runtime2D Web export, project isolation, and PKG-05 negative guards."""
from __future__ import annotations

import io
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import nova_build
from nova_builder.crypto import sha256_hex
from nova_builder.manifest import diff_builds, validate_manifest
from nova_builder.pipeline import (
    PipelineError,
    _default_toolchain_env,
    _frozen_locale_template_vars,
    _resolve_runtime2d_deps,
    _run_tool_argv,
    build_frozen_field_schema_template_vars,
    extract_runtime2d_script_field_schema,
    run_export_pipeline,
)
from nova_builder.web_runtime import (
    FORBIDDEN_NANO_AOT_COMPILER_SYMBOLS,
    audit_web_runtime2d_linker_map,
    generate_runtime2d_nano_aot_cpp,
    render_runtime2d_cpp_templates,
    toolchain_env,
)

SAMPLE_REF_RE = re.compile(r"\b(?:examples|tests)[/\\]", re.IGNORECASE)
STL_FORBIDDEN_RE = re.compile(
    r"(?:#\s*include\s*<\s*(?:vector|string|string_view|map|unordered_map|set|unordered_set|"
    r"list|deque|queue|stack|memory|functional|algorithm|iterator|iostream|sstream|fstream|"
    r"regex|filesystem|optional|variant|any|tuple|array)\s*>|"
    r"\bstd::(?:vector|basic_string|string|string_view|map|unordered_map|set|unordered_set|"
    r"list|deque|queue|stack|unique_ptr|shared_ptr|weak_ptr|function|optional|variant|any|tuple)\b)"
)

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
    if (primary_pressed(ctx) || ui_action_clicked(ctx)) {
        add_score(ctx, 15)
        add_progress(ctx, 5)
    }
}
"""

MINIMAL_RML = """<rml>
<head>
  <title>Starfield Runner</title>
  <link type="text/rcss" href="default_hud.rcss"/>
</head>
<body data-model="hud">
  <div id="hud_bar">
    <div id="hud_title">{{ title_text }}</div>
    <div id="hud_level">{{ level_text }}</div>
    <div id="hud_score">{{ score_text }}</div>
    <div id="hud_status">{{ status_text }}</div>
    <button id="action_btn" data-event-click="ui_action(1)">{{ action_label }}</button>
    <button id="locale_btn" data-event-click="ui_locale(1)">{{ locale_label }}</button>
    <button id="restart_btn" data-event-click="ui_restart(1)">{{ restart_label }}</button>
  </div>
</body>
</rml>
"""

MINIMAL_RCSS = """body { font-family: "Microsoft YaHei"; font-size: 16px; width: 100%; height: 100%; color: #f8fafc; }
#hud_bar { display: block; position: absolute; left: 8px; top: 8px; width: 624px; height: 80px; background-color: #101c2e; }
#hud_title { display: block; position: absolute; left: 12px; top: 8px; width: 240px; height: 24px; }
#hud_level { display: block; position: absolute; left: 256px; top: 8px; width: 120px; height: 24px; }
#hud_score { display: block; position: absolute; left: 12px; top: 42px; width: 160px; height: 24px; }
#hud_status { display: block; position: absolute; left: 176px; top: 42px; width: 196px; height: 24px; }
button { display: block; position: absolute; top: 16px; width: 76px; height: 36px; color: #ffffff; }
#action_btn { left: 382px; background-color: #2563eb; }
#locale_btn { left: 464px; background-color: #0d9488; }
#restart_btn { left: 546px; background-color: #dc2626; }
"""

MINIMAL_ZH_HANS_CSV = (
    "key,text,args,note\n"
    "hud.title,星海独立测试,,HUD\n"
    "hud.level,\"关卡 {level}\",level:number,HUD\n"
    "hud.score,\"得分: {score}\",score:number,HUD\n"
    "hud.status.running,运行中,,HUD\n"
    "hud.status.paused,已暂停,,HUD\n"
    "hud.status.focus_lost,已失焦,,HUD\n"
    "hud.btn.action,加速,,HUD\n"
    "hud.btn.locale,EN,,HUD\n"
    "hud.btn.restart,重置,,HUD\n"
)

MINIMAL_EN_US_CSV = (
    "key,text,args,note\n"
    "hud.title,Starfield Indie,,HUD\n"
    "hud.level,\"Stage {level}\",level:number,HUD\n"
    "hud.score,\"Score: {score}\",score:number,HUD\n"
    "hud.status.running,Running,,HUD\n"
    "hud.status.paused,Paused,,HUD\n"
    "hud.status.focus_lost,Focus Lost,,HUD\n"
    "hud.btn.action,Boost,,HUD\n"
    "hud.btn.locale,中文,,HUD\n"
    "hud.btn.restart,Reset,,HUD\n"
)


def _pixel_png(*, indexed: bool = False) -> bytes:
    """A complete PNG, generated independently of the engine and sample assets."""
    def chunk(kind: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    header = struct.pack(">IIBBBBB", 1, 1, 8, 3 if indexed else 6, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
    if indexed:
        png += chunk(b"PLTE", b"\x40\x80\xff") + chunk(b"tRNS", b"\x80")
    pixel = b"\0" if indexed else b"\xff\x80\x40\xff"
    return png + chunk(b"IDAT", zlib.compress(b"\0" + pixel)) + chunk(b"IEND", b"")


def _snapshot_tree(root: Path) -> dict[str, str]:
    return {
        p.relative_to(root).as_posix(): sha256_hex(p.read_bytes())
        for p in sorted(root.rglob("*"))
        if p.is_file()
    }


def _make_runtime2d_project(root: Path, *, include_script: bool = True, include_locales: bool = True,
                            overrides: dict | None = None) -> Path:
    root.mkdir(parents=True, exist_ok=True)
    (root / "ui").mkdir(exist_ok=True)
    (root / "ui" / "hud.rml").write_text(MINIMAL_RML, encoding="utf-8", newline="\n")
    (root / "ui" / "hud.rcss").write_text(MINIMAL_RCSS, encoding="utf-8", newline="\n")
    (root / "data").mkdir(exist_ok=True)
    (root / "data" / "stages.json").write_text(
        json.dumps({"stages": [{"id": 1, "name": "nebula_01"}, {"id": 2, "name": "nebula_02"}]}),
        encoding="utf-8", newline="\n",
    )
    req_files = ["ui/hud.rml", "ui/hud.rcss", "data/stages.json"]
    cfg: dict = {
        "projectName": "StarfieldIndie",
        "gameId": "com.indie.starfield",
        "runtimeMode": "runtime-2d",
        "simulationMode": "script-driven",
        "channel": "local-test",
        "uiRml": "ui/hud.rml",
        "uiRcss": "ui/hud.rcss",
        "runtime2d": {
            "initialLevelId": 1,
            "initialSceneName": "nebula_01",
            "initialLocale": "zh-Hans",
            "width": 640,
            "height": 384,
        },
        "requiredProjectFiles": req_files,
        "thirdPartyLicenses": [{"name": "nova_foundation", "license": "MIT (Godot Engine)"}],
        "fontLicenses": [{"name": "SystemCJK", "license": "OS-Provided"}],
    }
    if include_script:
        (root / "scripts").mkdir(exist_ok=True)
        (root / "scripts" / "rules.das").write_text(MINIMAL_DAS, encoding="utf-8", newline="\n")
        req_files.append("scripts/rules.das")
        cfg["entryScript"] = "scripts/rules.das"
    if include_locales:
        (root / "locales").mkdir(exist_ok=True)
        (root / "locales" / "zh-Hans.csv").write_text(MINIMAL_ZH_HANS_CSV, encoding="utf-8", newline="\n")
        (root / "locales" / "en-US.csv").write_text(MINIMAL_EN_US_CSV, encoding="utf-8", newline="\n")
        req_files.extend(["locales/zh-Hans.csv", "locales/en-US.csv"])
        cfg["locales"] = {"zh-Hans": "locales/zh-Hans.csv", "en-US": "locales/en-US.csv"}
    if overrides:
        cfg.update(overrides)
    (root / "nova.project.json").write_text(json.dumps(cfg, indent=2), encoding="utf-8", newline="\n")
    return root


class Runtime2DBuilderTests(unittest.TestCase):
    def test_compiled_web_rejects_incompatible_runtime_inputs_before_publish(self):
        from nova_builder.prewarm_v2 import read_builtin_passes

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            out = root / "dist"
            out.mkdir()
            (out / "previous").write_bytes(b"keep")
            before = _snapshot_tree(out)
            row = read_builtin_passes()[0]
            row["materialId"] = "project.tint"
            row["vertex"] = ["tint.v", "shaders/tint.slang", "vertexMain"]
            row["fragment"] = ["tint.f", "shaders/tint.slang", "fragmentMain"]
            for i, (game_id, passes, code) in enumerate((
                ("com.indie.starfield", [], "invalid_project_config"),
                ("x" * 48, [], "invalid_project_config"),
                ("x" * 47, [row], "shader_artifact"),
            )):
                with self.subTest(game_id=game_id):
                    project = _make_runtime2d_project(
                        root / str(i), overrides={"gameId": game_id, "shaderPasses": passes})
                    (project / "shaders").mkdir(exist_ok=True)
                    (project / "shaders/tint.slang").write_text("// input only", encoding="utf-8")
                    with self.assertRaises(PipelineError) as error:
                        run_export_pipeline(
                            project_dir=project, target="web", profile="release-2d-web-source",
                            web_script_profile="interpreter", runtime_mode="runtime-2d", compile_native=True,
                            out_dir=out, templates_root=REPO_ROOT / "templates",
                        )
                    self.assertEqual(error.exception.code, code, str(error.exception))
                    self.assertEqual(_snapshot_tree(out), before)

    def test_runtime2d_templates_zero_sample_refs_zero_anim_zero_stl_and_webgl2_recovery_hooks(self):
        self.assertFalse((REPO_ROOT / "templates/web/host_windows.cpp.tmpl").exists())
        tpl_files = [
            REPO_ROOT / "templates/web/template.json",
            REPO_ROOT / "templates/web/runtime2d_CMakeLists.txt.tmpl",
            REPO_ROOT / "templates/web/runtime2d_main.cpp.tmpl",
            REPO_ROOT / "templates/web/runtime2d_host.js.tmpl",
            REPO_ROOT / "templates/web/runtime2d_index.html.tmpl",
            REPO_ROOT / "templates/web/runtime2d_nano_aot_module.das",
            REPO_ROOT / "templates/web/runtime2d_nano_aot_host.hpp.tmpl",
            REPO_ROOT / "templates/web/runtime2d_nano_aot_host.cpp.tmpl",
        ]
        retired_anim_re = re.compile(
            r"nova_animation|animClockTick|animConfirmedMarkers|animClipHash|"
            r"nova_r2d_load_anim_json|loadAnimJsonUrl|animJsonPath|ANIM_JSON_"
        )
        for path in tpl_files:
            self.assertTrue(path.is_file(), f"Missing template: {path}")
            text = path.read_text(encoding="utf-8")
            self.assertIsNone(
                SAMPLE_REF_RE.search(text),
                f"Runtime-2D template {path.name} references sample or test code",
            )
            self.assertIsNone(
                retired_anim_re.search(text),
                f"Runtime-2D template {path.name} must contain zero retired animation references (ADR-0020)",
            )
            if path.name.endswith((".cpp.tmpl", ".hpp.tmpl")):
                self.assertIsNone(
                    STL_FORBIDDEN_RE.search(text),
                    f"Runtime-2D C++ template {path.name} violated ADR-0012 zero-STL rule",
                )

        # Verify WebGL2 context loss/recovery hooks (WIRE-04 / REC-13) are wired in C++ + JS + CMake
        cmake_txt = (REPO_ROOT / "templates/web/runtime2d_CMakeLists.txt.tmpl").read_text(encoding="utf-8")
        self.assertIn("_nova_r2d_context_lost", cmake_txt)
        self.assertIn("_nova_r2d_context_restored", cmake_txt)
        cpp_txt = (REPO_ROOT / "templates/web/runtime2d_main.cpp.tmpl").read_text(encoding="utf-8")
        self.assertIn("nova_r2d_context_lost", cpp_txt)
        self.assertIn("nova_r2d_context_restored", cpp_txt)
        self.assertIn("gApp.OnDeviceLost()", cpp_txt)
        self.assertIn("gApp.RebindDevice(", cpp_txt)
        # The retry path must release all borrowed state before a local owner is destroyed.
        lost, restored = cpp_txt.split("int nova_r2d_context_lost()", 1)[1].split("int nova_r2d_context_restored()", 1)
        restored = restored.split("EMSCRIPTEN_KEEPALIVE", 1)[0]
        self.assertLess(lost.index("gApp.OnDeviceLost()"), lost.index("gDevice.Reset()"))
        self.assertLess(lost.index("gApp.SetReadbackProvider(nullptr)"), lost.index("gReadbackProvider.Reset()"))
        self.assertLess(restored.index("if (!gContextLost)"), restored.index("WebGL2Device::Create("))
        self.assertLess(restored.index("nextDevice->AcquireDefaultFramebuffer()"), restored.index("gApp.RebindDevice("))
        rejected = restored.split("if (rebindRes.IsErr())", 1)[1].split("return 0;", 1)[0]
        self.assertIn("gApp.SetReadbackProvider(nullptr)", rejected)
        materials = restored.split("if (!RebindRegisteredHostMaterials(", 1)[1].split("return 0;", 1)[0]
        self.assertIn("gApp.OnDeviceLost()", materials)
        self.assertIn("gApp.SetReadbackProvider(nullptr)", materials)
        js_txt = (REPO_ROOT / "templates/web/runtime2d_host.js.tmpl").read_text(encoding="utf-8")
        for token in (
            "webglcontextlost",
            "webglcontextrestored",
            "WEBGL_lose_context",
            "_nova_r2d_context_lost",
            "_nova_r2d_context_restored",
            "triggerContextLoss",
            "triggerContextRestore",
            "contextRecoveryState",
        ):
            self.assertIn(token, js_txt, f"Missing WebGL2 recovery hook token '{token}' in runtime2d_host.js.tmpl")

        web_root = REPO_ROOT / "templates/web"
        for retired in ("template.full2d.json", "full2d_game.cpp", "game.cpp"):
            self.assertFalse((web_root / retired).exists(), retired)
        for template in web_root.iterdir():
            if template.is_file():
                text = template.read_text(encoding="utf-8")
                self.assertIsNone(SAMPLE_REF_RE.search(text), template)
                self.assertIsNone(retired_anim_re.search(text), template)

    def test_runtime2d_export_web_zero_sample_refs_and_honest_manifest(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            proj = _make_runtime2d_project(root / "starfield")
            key = root / "key.json"
            key.write_text(json.dumps({"seedHex": bytes(range(32)).hex()}), encoding="utf-8")

            out_dir = root / "dist_web"
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
                res = run_export_pipeline(
                    project_dir=proj,
                    target="web",
                    profile="release-2d-web-source",
                    out_dir=out_dir,
                    templates_root=REPO_ROOT / "templates",
                    signing_key_path=key,
                    runtime_mode="runtime-2d",
                )
            self.assertTrue(res["ok"])
            manifest_path = Path(res["manifestPath"])
            val = validate_manifest(manifest_path, strict_licenses=True)
            self.assertTrue(val["ok"], val["errors"])
            self.assertTrue(val["signatureVerified"])

            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            self.assertEqual(manifest["runtimeMode"], "runtime-2d")
            self.assertEqual(manifest["gameId"], "com.indie.starfield")
            self.assertEqual(manifest["scriptBackend"], "dascript")
            self.assertEqual(manifest["delivery"]["runtimeMode"], "runtime-2d")
            self.assertEqual(manifest["delivery"]["scriptBackend"], "dascript")
            self.assertEqual(manifest["capabilityTable"]["scriptProfile"], "source-hosted")

            for rel in (
                "index.html", "nova_web_host.js", "headers.json",
                "shaders/web/WebGL2/pso_prewarm.json", "shaders/web/WebGL2/builtin_runtime2d.nvsh",
                "content/cooked/cooked_manifest.json",
                "content/scripts/main.das", "content/ui/hud.rml", "content/ui/hud.rcss",
                "content/locales/zh-Hans.csv", "content/locales/en-US.csv",
            ):
                self.assertTrue((out_dir / rel).is_file(), f"Missing expected artifact: {rel}")
            self.assertFalse((out_dir / "starfieldindie.wasm").exists(), "Template-only export must not emit fake stub .wasm")

            # The entire output must be independent of the sample and test trees.
            for fpath in out_dir.rglob("*"):
                if not fpath.is_file() or fpath.suffix == ".wasm":
                    continue
                content = fpath.read_text(encoding="utf-8", errors="ignore")
                self.assertIsNone(
                    SAMPLE_REF_RE.search(content),
                    f"Generated file {fpath.relative_to(out_dir)} leaked a sample or test reference",
                )

    def test_runtime2d_web_static_requires_explicit_script_driven_and_nano_aot(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # Scriptless static project without nano-aot MUST be rejected (no silent default-sandbox fallback!).
            proj_no_script = _make_runtime2d_project(root / "slim_web", include_script=False)
            out_dir = root / "dist_web_slim"
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
                with self.assertRaises(PipelineError) as ctx:
                    run_export_pipeline(
                        project_dir=proj_no_script,
                        target="web",
                        profile="release-2d-web-static",
                        out_dir=out_dir,
                        templates_root=REPO_ROOT / "templates",
                        runtime_mode="runtime-2d",
                    )
            self.assertEqual(ctx.exception.code, "missing_or_empty_script")
            self.assertFalse(out_dir.exists())

            # Explicit script-driven + entryScript + nano-aot succeeds cleanly with staticProgramManifest.
            proj_aot = _make_runtime2d_project(root / "aot_web", include_script=True)
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
                res = run_export_pipeline(
                    project_dir=proj_aot,
                    target="web",
                    profile="release-2d-web-static",
                    out_dir=out_dir,
                    templates_root=REPO_ROOT / "templates",
                    runtime_mode="runtime-2d",
                    web_script_profile="nano-aot",
                )
            self.assertTrue(res["ok"])
            manifest = json.loads(Path(res["manifestPath"]).read_text(encoding="utf-8"))
            self.assertEqual(manifest["runtimeMode"], "runtime-2d")
            self.assertEqual(manifest["scriptBackend"], "dascript_nano_aot")
            self.assertEqual(manifest["delivery"]["scriptBackend"], "dascript_nano_aot")
            self.assertEqual(manifest["delivery"]["simulationMode"], "script-driven")
            self.assertEqual(manifest["capabilityTable"]["scriptProfile"], "standalone-aot-static")
            self.assertIn("staticProgramManifest", manifest)
            self.assertEqual(manifest["staticProgramManifest"]["apiSchemaSha256"], manifest["apiSchemaSha256"])
            self.assertFalse((out_dir / "content/scripts/main.das").exists())
            self.assertTrue(validate_manifest(Path(res["manifestPath"]))["ok"])

    def test_pkg05_negative_guards_fail_loudly_and_preserve_previous_output_intact(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            good_proj = _make_runtime2d_project(root / "good_proj")
            out_dir = root / "published_dist"

            # 1. Establish a valid previously published Web output directory.
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
                res = run_export_pipeline(
                    project_dir=good_proj,
                    target="web",
                    profile="release-2d-web-source",
                    out_dir=out_dir,
                    templates_root=REPO_ROOT / "templates",
                    runtime_mode="runtime-2d",
                )
            self.assertTrue(res["ok"])
            baseline_tree = _snapshot_tree(out_dir)
            self.assertGreater(len(baseline_tree), 5)

            # 2. Build PKG-05 + ADR-0020 negative cases: empty/missing script, empty/missing layout,
            #    corrupt manifest JSON, empty data JSON, retired targets/profiles, unsupported targets.
            cases: list[tuple[str, str, str, str, Path, str]] = []

            p_empty_script = _make_runtime2d_project(root / "bad_empty_script")
            (p_empty_script / "scripts/rules.das").write_text("   \n\t\n", encoding="utf-8")
            cases.append(("empty_script", "web", "release-2d-web-source", "missing_or_empty_script", p_empty_script, "runtime-2d"))

            p_comment_script = _make_runtime2d_project(root / "bad_comment_script")
            (p_comment_script / "scripts/rules.das").write_text("// no functions here\n", encoding="utf-8")
            cases.append(("comment_only_script", "web", "release-2d-web-source", "missing_or_empty_script", p_comment_script, "runtime-2d"))

            p_missing_script = _make_runtime2d_project(root / "bad_missing_script", include_script=False)
            cases.append(("missing_script", "web", "release-2d-web-source", "missing_or_empty_script", p_missing_script, "runtime-2d"))

            p_empty_rml = _make_runtime2d_project(root / "bad_empty_rml")
            (p_empty_rml / "ui/hud.rml").write_text("", encoding="utf-8")
            cases.append(("empty_rml_layout", "web", "release-2d-web-source", "missing_or_empty_layout", p_empty_rml, "runtime-2d"))

            p_malformed_rml = _make_runtime2d_project(root / "bad_malformed_rml")
            (p_malformed_rml / "ui/hud.rml").write_text("not xml layout at all", encoding="utf-8")
            cases.append(("malformed_rml_layout", "web", "release-2d-web-source", "missing_or_empty_layout", p_malformed_rml, "runtime-2d"))

            p_empty_rcss = _make_runtime2d_project(root / "bad_empty_rcss")
            (p_empty_rcss / "ui/hud.rcss").write_text("   \n", encoding="utf-8")
            cases.append(("empty_rcss_layout", "web", "release-2d-web-source", "missing_or_empty_layout", p_empty_rcss, "runtime-2d"))

            p_missing_layout = _make_runtime2d_project(
                root / "bad_missing_layout",
                overrides={"uiRml": None, "requiredProjectFiles": ["scripts/rules.das"]},
            )
            cases.append(("missing_layout", "web", "release-2d-web-source", "missing_or_empty_layout", p_missing_layout, "runtime-2d"))

            p_empty_json_asset = _make_runtime2d_project(root / "bad_empty_json_asset")
            (p_empty_json_asset / "data/stages.json").write_text("{}", encoding="utf-8")
            cases.append(("empty_json_layout", "web", "release-2d-web-source", "missing_or_empty_layout", p_empty_json_asset, "runtime-2d"))

            p_corrupt_cfg = root / "bad_corrupt_cfg"
            p_corrupt_cfg.mkdir()
            (p_corrupt_cfg / "nova.project.json").write_text("{broken json", encoding="utf-8")
            cases.append(("corrupt_project_json", "web", "release-2d-web-source", "invalid_project_config", p_corrupt_cfg, "runtime-2d"))

            cases.append(("windows_with_web_profile", "windows", "release-2d-web-source", "empty_target_profile_intersection", good_proj, "runtime-2d"))
            cases.append(("retired_target_minigame_wx", "minigame_wx", "release-2d-web-source", "retired_target_adr0020", good_proj, "runtime-2d"))
            cases.append(("retired_target_minigame_tt", "minigame_tt", "release-2d-web-source", "retired_target_adr0020", good_proj, "runtime-2d"))
            cases.append(("retired_target_ohos", "ohos", "release-2d-web-source", "retired_target_adr0020", good_proj, "runtime-2d"))
            cases.append(("retired_profile_minigame", "web", "release-2d-minigame-source", "retired_profile_adr0020", good_proj, "runtime-2d"))
            cases.append(("android_missing_backend", "android", "release-2d-web-static", "missing_backend", good_proj, "runtime-2d"))
            cases.append(("unsupported_target_headless", "headless", "headless", "unsupported_runtime2d_target", good_proj, "runtime-2d"))

            for name, target, prof, expected_code, proj_dir, rmode in cases:
                with self.subTest(case=name):
                    stderr_buf = io.StringIO()
                    with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                          patch("nova_builder.pipeline._default_toolchain_env", return_value={}),
                          patch("sys.stderr", stderr_buf)):
                        rc = nova_build.main([
                            "export",
                            "--project", str(proj_dir),
                            "--target", target,
                            "--profile", prof,
                            "--runtime-mode", rmode,
                            "--out", str(out_dir),
                        ])
                    self.assertEqual(rc, 2, f"Case {name} MUST fail with exit code 2")
                    err_payload = json.loads(stderr_buf.getvalue())
                    self.assertFalse(err_payload["ok"])
                    self.assertEqual(err_payload["code"], expected_code)
                    # Previous published output directory MUST remain 100% intact!
                    self.assertEqual(_snapshot_tree(out_dir), baseline_tree, f"Case {name} corrupted previous out_dir")

    def test_web_mixed_lto_keeps_virtual_interfaces_together(self):
        # Emscripten 3.1.41 otherwise links a null CreatePipelineLayout slot.
        cmake = (REPO_ROOT / "templates/web/runtime2d_CMakeLists.txt.tmpl").read_text(encoding="utf-8")
        objects = set(re.search(r"set\(_nova_object_targets\s+([^)]+)\)", cmake).group(1).split())
        bitcode = set(re.search(r"set\(_nova_lto_targets\s+([^)]+)\)", cmake).group(1).split())
        self.assertTrue(objects.isdisjoint(bitcode))
        self.assertTrue({"nova_rhi", "nova_rhi_webgl2", "nova_ui", "rmlui_core"} <= objects)
        self.assertIn("-Wl,--fatal-warnings", cmake)

    def test_web_runtime2d_linker_map_rejects_retired_animation_sample_and_dev_libs(self):
        with tempfile.TemporaryDirectory() as tmp:
            m = Path(tmp) / "nova_web_runtime2d.map"
            clean_map = "\n".join([
                "libnova_runtime_2d.a", "libnova_rhi_webgl2.a", "libnova_ui.a",
                "libnova_kernel.a", "libnova_input.a",
                "libnova_localization.a", "libnova_runtime_2d_script_das.a",
            ])
            m.write_text(clean_map, encoding="utf-8")
            audit_web_runtime2d_linker_map(m, is_release=True, enable_dascript=True)

            # A merged LTO object does not establish which required module was linked.
            for lib in clean_map.splitlines():
                with self.subTest(missing=lib):
                    m.write_text(clean_map.replace(lib, "lto.tmp"), encoding="utf-8")
                    with self.assertRaisesRegex(RuntimeError, "missing required library"):
                        audit_web_runtime2d_linker_map(m, is_release=True, enable_dascript=True)

            m.write_text(clean_map + "\nlibnova_animation.a\n", encoding="utf-8")
            with self.assertRaisesRegex(RuntimeError, "nova_animation"):
                audit_web_runtime2d_linker_map(m, is_release=True, enable_dascript=True)

            for leaked in ("examples/demo/runtime_2d/libgame.a", r"tests\fixtures\demo\game_app.o"):
                with self.subTest(leaked=leaked):
                    m.write_text(clean_map + "\n" + leaked + "\n", encoding="utf-8")
                    with self.assertRaisesRegex(RuntimeError, "forbidden sample coupling"):
                        audit_web_runtime2d_linker_map(m, is_release=True, enable_dascript=True)

            m.write_text(clean_map + "\nlibnova_ai_probe.a\n", encoding="utf-8")
            with self.assertRaisesRegex(RuntimeError, "ai_probe"):
                audit_web_runtime2d_linker_map(m, is_release=True, enable_dascript=True)

    def test_runtime2d_sprite_png_cooking_and_invalid_png_rejection(self):
        sample_png = _pixel_png()
        alt_png = _pixel_png(indexed=True)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            proj = _make_runtime2d_project(root / "sprite_proj")
            (proj / "assets").mkdir(exist_ok=True)
            (proj / "assets/hero.png").write_bytes(sample_png)
            (proj / "assets/foe.png").write_bytes(alt_png)
            cfg_path = proj / "nova.project.json"
            cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
            cfg["spritePng"] = "assets/hero.png"
            cfg["requiredProjectFiles"].extend(["assets/hero.png", "assets/foe.png"])
            cfg_path.write_text(json.dumps(cfg, indent=2), encoding="utf-8")

            out_dir = root / "dist_web"
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
                res = run_export_pipeline(
                    project_dir=proj,
                    target="web",
                    profile="release-2d-web-source",
                    out_dir=out_dir,
                    templates_root=REPO_ROOT / "templates",
                    runtime_mode="runtime-2d",
                )
            self.assertTrue(res["ok"])
            self.assertTrue((out_dir / "content/sprites/sprite_atlas.png").is_file())
            self.assertEqual((out_dir / "content/assets/foe.png").read_bytes(), alt_png)
            boot = json.loads((out_dir / "content/bootstrap.pak").read_text(encoding="utf-8"))
            self.assertEqual(boot["deliveryAssets"]["spritePng"]["path"], "content/sprites/sprite_atlas.png")
            self.assertEqual(boot["deliveryAssets"]["spritePng"]["sha256"], sha256_hex(sample_png))
            self.assertTrue(validate_manifest(Path(res["manifestPath"]), strict_licenses=True)["ok"])

            # Invalid PNG payload MUST be rejected loudly during 04_cook_assets.
            (proj / "assets/hero.png").write_bytes(b"NOT_A_PNG_AT_ALL_1234567890")
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
                with self.assertRaises(PipelineError) as ctx:
                    run_export_pipeline(
                        project_dir=proj,
                        target="web",
                        profile="release-2d-web-source",
                        out_dir=root / "dist_bad_png",
                        templates_root=REPO_ROOT / "templates",
                        runtime_mode="runtime-2d",
                    )
            self.assertEqual(ctx.exception.code, "invalid_runtime2d_assets")

    def test_nano_locale_key_union_uses_cooked_digests_and_never_truncates(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            assets = {}

            def add(name, text):
                path = root / (name.replace(":", "-") + ".csv")
                data = text.encode("utf-8")
                path.write_bytes(data)
                assets[name] = {"path": path.name, "sha256": sha256_hex(data)}

            self.assertEqual(_frozen_locale_template_vars(root, assets), {
                "FROZEN_LOCALE_KEYS_INIT": "", "FROZEN_LOCALE_BUFFER_BYTES": "1",
            })
            add("localeZhHans", '\ufeff\nkey,text,args,note\r\nz,"a,\r\nb",,\r\n\u754c,x,,\r\n')
            add("localeEnUs", "a,alpha\nz,zed\n")
            add("localeZhHant", "key,text\nb,beta\n")
            add("locale:fr", "c,texte\na,bonjour\n")
            table = _frozen_locale_template_vars(root, assets)
            self.assertEqual(table["FROZEN_LOCALE_KEYS_INIT"], r'"\x61","\x62","\x63","\x7A","\xE7\x95\x8C",')
            self.assertEqual(table["FROZEN_LOCALE_BUFFER_BYTES"], "40")
            (root / "locale-fr.csv").write_bytes(b"tampered,changed")
            with self.assertRaises(PipelineError) as error:
                _frozen_locale_template_vars(root, assets)
            self.assertEqual(error.exception.code, "source_changed")
            del assets["locale:fr"]
            (root / "localeEnUs.csv").write_bytes(b"tampered,changed")
            with self.assertRaises(PipelineError) as error:
                _frozen_locale_template_vars(root, assets)
            self.assertEqual(error.exception.code, "source_changed")
            assets.clear()
            full = "".join(f"key{i},word\n" for i in range(256))
            add("localeZhHans", full)
            self.assertEqual(_frozen_locale_template_vars(root, assets)["FROZEN_LOCALE_KEYS_INIT"].count('",'), 256)
            add("localeEnUs", "key256,overflow\n")
            with self.assertRaisesRegex(PipelineError, "256"):
                _frozen_locale_template_vars(root, assets)

    def test_web_script_levels_sparse_bindings_and_transaction(self):
        from nova_builder.manifest import canonical_json_bytes
        from nova_builder.pipeline import _script_level_code

        with (tempfile.TemporaryDirectory() as tmp,
              patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
              patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
            root = Path(tmp)
            project = _make_runtime2d_project(root / "game")
            out = root / "out"
            config = project / "nova.project.json"
            cfg = json.loads(config.read_bytes())
            meta = cfg["runtime2d"]
            level_map = "data/stages.json"
            intro = "data/intro.json"
            game = "data/play.json"
            rows = [
                dict(levelId=1, sceneName="nebula_01", definitionPath=intro, subpackage="bootstrap"),
                dict(levelId=725, sceneName="星域", definitionPath=game, subpackage="deep"),
            ]
            cfg["requiredProjectFiles"].extend([intro, game])
            cfg["subpackages"] = [dict(name="deep", assets=[game])]
            meta["levelManifestJson"] = level_map
            for row in rows:
                (project / row["definitionPath"]).write_bytes(canonical_json_bytes(dict(
                    schemaVersion=1, levelId=row["levelId"], sceneName=row["sceneName"])))

            def export(table, profile="interpreter"):
                (project / level_map).write_bytes(canonical_json_bytes(dict(schemaVersion=1, levels=table)))
                config.write_bytes(canonical_json_bytes(cfg))
                run_export_pipeline(
                    project_dir=project, target="web", out_dir=out, templates_root=REPO_ROOT / "templates",
                    profile="release-2d-web-source" if profile == "interpreter" else "release-2d-web-static",
                    web_script_profile=profile,
                )
                return json.loads((out / "content/bootstrap.pak").read_bytes())

            for value in (None, False):
                if value is False:
                    meta["asyncLevelLoading"] = value
                self.assertNotIn("scriptLevelAssets", export([])["runtime2d"])
            meta["asyncLevelLoading"] = True
            for profile in ("interpreter", "nano-aot"):
                boot = export(rows, profile)
                runtime = boot["runtime2d"]
                actual = runtime["scriptLevelAssets"]
                self.assertEqual(actual, [dict(levelId=r["levelId"], sceneName=r["sceneName"],
                                               path="content/" + r["definitionPath"], subpackage=r["subpackage"])
                                          for r in rows])
                digest = sha256_hex(canonical_json_bytes(actual))
                self.assertEqual(runtime["scriptLevelAssetsSha256"], digest)
                self.assertIn(digest, (out / "nova_web_host.js").read_text(encoding="utf-8"))
                assets = boot["deliveryAssets"]
                code = _script_level_code(out, runtime, assets, REPO_ROOT / "templates", enabled=True)
                self.assertIn("725u", code)
                self.assertIn("cfg.scriptLevelAssets = {projectLevels, 2u};", code)
                self.assertIn(", ".join(f"0x{x:02x}" for x in bytes.fromhex(sha256_hex((project / game).read_bytes()))), code)
                index = json.loads((out / "subpackages/deep/deep.pak").read_bytes())
                self.assertEqual(index, {"assets": [game], "bundleId": "deep", "buildId": boot["buildId"]})
                for missing in ({}, {"scriptLevelAssets": []}, {"scriptLevelAssets": None},
                                {**runtime, "scriptLevelAssetsSha256": "0" * 64}):
                    with self.assertRaises(ValueError):
                        _script_level_code(out, missing, assets, REPO_ROOT / "templates", enabled=True)
                with self.assertRaises(ValueError):
                    _script_level_code(out, runtime, assets, REPO_ROOT / "templates", enabled=False)

            # The optional authoring envelope and the shipped JSON have distinct digests.
            source_pak = "data/deep.pak"
            cfg["subpackages"][0]["assets"].append(source_pak)
            spec = json.loads((project / game).read_bytes())
            wrapper = dict(bundleFormat="nova-g16-level-v1", levelId=725, sceneName="星域",
                           definition=spec, subpackage="deep")
            payload = canonical_json_bytes(wrapper)
            (project / source_pak).write_bytes(payload)
            rows[1].update(bundlePath=source_pak, bundleSizeBytes=len(payload), expectedSha256=sha256_hex(payload))
            export(rows)
            old = _snapshot_tree(out)
            (project / source_pak).write_bytes(payload + b" ")
            with self.assertRaisesRegex(PipelineError, "bundle size"):
                export(rows)
            self.assertEqual(_snapshot_tree(out), old)
            (project / source_pak).write_bytes(payload)
            for table in ([], [rows[1]], [*rows, rows[0]], [rows[0], dict(rows[1], levelId=False)],
                          [rows[0], dict(rows[1], levelId=2)], [rows[0], dict(rows[1], sceneName="other")],
                          [rows[0], dict(rows[1], definitionPath="../play.json")],
                          [rows[0], dict(rows[1], subpackage="absent")],
                          [rows[0], dict(rows[1], expectedSha256="0" * 64)],
                          [rows[0], dict(rows[1], expectFailure="NotFound404")]):
                with self.subTest(table=table), self.assertRaises(PipelineError):
                    export(table)
                self.assertEqual(_snapshot_tree(out), old)
            for value in (1, "true", None):
                meta["asyncLevelLoading"] = value
                with self.assertRaises(PipelineError):
                    export(rows)
                self.assertEqual(_snapshot_tree(out), old)


    def test_locale_bootstrap_single_seven_and_invalid_replacement(self):
        with (tempfile.TemporaryDirectory() as tmp,
              patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
              patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
            root = Path(tmp)
            project = _make_runtime2d_project(root / "game", include_locales=False)
            config = project / "nova.project.json"
            cfg = json.loads(config.read_bytes())
            meta = cfg["runtime2d"]
            cfg["locales"] = {}
            graph = "data/locale_graph.json"
            out = root / "dist"

            def add(tag):
                path = "data/" + tag + ".csv"
                cfg["locales"][tag] = path
                cfg["requiredProjectFiles"].append(path)
                (project / path).write_text("key,text\ngreeting," + tag + "\n", encoding="utf-8", newline="\n")

            def export(edges=None, profile="interpreter"):
                config.write_text(json.dumps(cfg), encoding="utf-8")
                if edges is not None:
                    (project / graph).write_text(json.dumps({
                        "schemaVersion": 1, "defaultLocale": "de-DE",
                        "locales": cfg["locales"], "fallbackEdges": edges,
                    }), encoding="utf-8")
                run_export_pipeline(
                    project_dir=project, target="web", out_dir=out, templates_root=REPO_ROOT / "templates",
                    profile="release-2d-web-source" if profile == "interpreter" else "release-2d-web-static",
                    web_script_profile=profile,
                )
                boot = json.loads((out / "content/bootstrap.pak").read_bytes())
                for tag, path in cfg["locales"].items():
                    key = {"en-US": "localeEnUs", "zh-Hans": "localeZhHans",
                           "zh-Hant": "localeZhHant"}.get(tag, "locale:" + tag)
                    record = boot["deliveryAssets"][key]
                    self.assertEqual(record["path"], "content/locales/" + tag + ".csv")
                    self.assertEqual(record["sha256"], sha256_hex((project / path).read_bytes()))
                return boot["runtime2d"]

            add("de-DE")
            meta["initialLocale"] = "de-DE"
            single = export()
            self.assertEqual(single["initialLocale"], "de-DE")
            self.assertFalse(single.get("localeFallbacks"))
            for tag in ("zh-Hans", "en-US", "zh-Hant", "ja-JP", "fr-FR", "ko-KR"):
                add(tag)
            meta["localeFallbackGraphJson"] = graph
            cfg["requiredProjectFiles"].append(graph)
            edges = [{"from": tag, "to": "en-US"} for tag in cfg["locales"] if tag != "en-US"]
            del meta["initialLocale"]
            self.assertEqual(export(edges)["initialLocale"], "de-DE")
            meta["initialLocale"] = "ja-JP"
            for profile in ("interpreter", "nano-aot"):
                with self.subTest(profile=profile):
                    seven = export(edges, profile)
                    self.assertEqual(seven["localeFallbacks"], edges)
                    self.assertEqual(seven["initialLocale"], "ja-JP")
            previous = (out / "build-manifest.json").read_bytes()
            for bad in (edges + [edges[0]], edges + [{"from": "en-US", "to": "de-DE"}],
                        [{"from": "en-US", "to": "it-IT"}]):
                with self.subTest(bad=bad), self.assertRaises(PipelineError) as error:
                    export(bad)
                self.assertEqual(error.exception.code, "invalid_runtime2d_assets")
                self.assertEqual((out / "build-manifest.json").read_bytes(), previous)
            meta["initialLocale"] = "es"
            with self.assertRaises(PipelineError) as error:
                export(edges)
            self.assertEqual(error.exception.code, "invalid_runtime2d_assets")
            self.assertEqual((out / "build-manifest.json").read_bytes(), previous)

    def test_project_atlas_bootstrap_refs_and_rejected_replacements(self):
        with (tempfile.TemporaryDirectory() as tmp,
              patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
              patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
            root = Path(tmp)
            proj = _make_runtime2d_project(root / "atlas")
            cfg_file = proj / "nova.project.json"
            cfg = json.loads(cfg_file.read_text(encoding="utf-8"))
            atlas = "data/sprites.json"
            png = "data/icon.png"
            (proj / png).write_bytes(_pixel_png())
            cfg["requiredProjectFiles"].extend([atlas, png])
            for alias in ("data/icon#alt.png", "data/icon%20.png"):
                (proj / alias).write_bytes(_pixel_png())
                cfg["requiredProjectFiles"].append(alias)
            for index in range(4):
                for ext, text in (("rml", MINIMAL_RML), ("rcss", MINIMAL_RCSS)):
                    rel = f"ui/panel{index}.{ext}"
                    (proj / rel).write_text(text, encoding="utf-8", newline="\n")
                    cfg["requiredProjectFiles"].append(rel)
            texture = {"path": png, "width": 1, "height": 1, "textureAssetId": 42}
            valid = {"schemaVersion": 1, "textures": [texture]}

            def export(out, declaration, document, script="interpreter"):
                cfg["runtime2d"]["atlasManifestJson"] = declaration
                cfg_file.write_text(json.dumps(cfg), encoding="utf-8")
                (proj / atlas).write_text(json.dumps(document), encoding="utf-8")
                return run_export_pipeline(
                    project_dir=proj, target="web", out_dir=out, templates_root=REPO_ROOT / "templates",
                    profile="release-2d-web-source" if script == "interpreter" else "release-2d-web-static",
                    web_script_profile=script,
                )

            for script in ("interpreter", "nano-aot"):
                out = root / script
                self.assertTrue(export(out, atlas, valid, script)["ok"])
                boot = json.loads((out / "content/bootstrap.pak").read_bytes())
                self.assertEqual(boot["runtime2d"]["atlasManifestJson"], atlas)
                manifest = json.loads((out / "build-manifest.json").read_bytes())
                entries = {entry["path"]: entry for entry in manifest["artifacts"]}
                for kind, rel in (("json", atlas), ("png", png), ("json", "data/stages.json")):
                    record = boot["deliveryAssets"][kind + ":" + rel]
                    self.assertEqual(record["path"], "content/" + rel)
                    self.assertEqual(record["sha256"], sha256_hex((proj / rel).read_bytes()))
                    self.assertEqual(entries[record["path"]]["sha256"], record["sha256"])
                    self.assertEqual(entries[record["path"]]["bundleId"], "bootstrap")
                self._verify_project_asset_readers(out)

            out = root / "interpreter"
            previous = (out / "build-manifest.json").read_bytes()
            tile = dict(index=0, x=0, y=0, w=1, h=1, u0=0, v0=0, u1=1, v1=1)
            sparse = [dict(tile, index=4294967295), tile]
            tiled = root / "tiled"
            document = {**valid, "textures": [dict(texture, tiles=sparse)]}
            self.assertTrue(export(tiled, atlas, document)["ok"])
            self.assertEqual(json.loads((tiled / "content" / atlas).read_bytes()), document)
            self._verify_project_asset_readers(tiled)
            for tiles in (None, {}, [tile, tile], [dict(tile, index=True)], [dict(tile, index=1 << 32)],
                          [dict(tile, x=-1)], [dict(tile, y=0.0)], [dict(tile, w=0)], [dict(tile, h=2)],
                          [dict(tile, u0=0.000002)], [dict(tile, v1=1.0000001)],
                          [{k: v for k, v in tile.items() if k != "u1"}]):
                with self.subTest(tiles=tiles):
                    with self.assertRaises(PipelineError) as exc:
                        export(out, atlas, {**valid, "textures": [dict(texture, tiles=tiles)]})
                    self.assertEqual(exc.exception.code, "invalid_runtime2d_assets")
                    self.assertIn("textures[0].tiles", str(exc.exception))
                    self.assertEqual((out / "build-manifest.json").read_bytes(), previous)
            for field, doc in (
                (None, valid), ("data/undeclared.json", valid), (png, valid),
                (atlas, {**valid, "schemaVersion": True}),
                (atlas, {**valid, "extra": float("nan")}),
                (atlas, {**valid, "extra": float("inf")}),
                (atlas, {**valid, "textures": [{**texture, "path": "data/icon#alt.png"}]}),
                (atlas, {**valid, "textures": [{**texture, "path": "data/icon%20.png"}]}),
                (atlas, {**valid, "textures": []}),
                (atlas, {**valid, "textures": [texture, texture]}),
                (atlas, {**valid, "textures": [{**texture, "path": "../icon.png"}]}),
                (atlas, {**valid, "textures": [{**texture, "width": 2}]}),
                (atlas, {**valid, "textures": [{**texture, "premultiplied": 1}]}),
                (atlas, {**valid, "textures": [{**texture, "textureAssetId": 1 << 53}]}),
            ):
                with self.subTest(field=field, document=doc):
                    with self.assertRaises(PipelineError) as exc:
                        export(out, field, doc)
                    self.assertEqual(exc.exception.code, "invalid_runtime2d_assets")
                    self.assertEqual((out / "build-manifest.json").read_bytes(), previous)

            for extra, body in (
                ("ui/bad.RCSS", b"body{}"),
                ("ui/not#literal.rcss", b"body{}"),
                ("ui/bad.rcss", b"body{}\x00"),
                ("ui/too_big.rcss", b" " * (16 * 1024 * 1024) + b"body{}"),
            ):
                with self.subTest(extra=extra):
                    (proj / extra).write_bytes(body)
                    cfg["requiredProjectFiles"].append(extra)
                    with self.assertRaises(PipelineError) as exc:
                        export(out, atlas, valid)
                    self.assertEqual(exc.exception.code, "invalid_runtime2d_assets")
                    self.assertEqual((out / "build-manifest.json").read_bytes(), previous)
                    cfg["requiredProjectFiles"].pop()

    def _verify_project_asset_readers(self, out: Path) -> None:
        # Exercise the production readers without adding a test API to the shipped host.
        script = r"""
const fs = require("node:fs");
const assert = require("node:assert/strict");
const base = require("node:url").pathToFileURL(process.cwd() + "/");
const source = fs.readFileSync("nova_web_host.js", "utf8");
const readers = new Function("fetch", source + "\nreturn {readProjectUiFiles, readProjectAtlas, checkedBytes};")(
  async url => new Response(fs.readFileSync(url))
);
const boot = JSON.parse(fs.readFileSync("content/bootstrap.pak"));
const manifest = JSON.parse(fs.readFileSync("build-manifest.json"));
const ui = (m = manifest, b = boot) => readers.readProjectUiFiles(base, m, b);
const atlas = (m = manifest, b = boot) => readers.readProjectAtlas(base, m, b);
(async () => {
  const files = await ui();
  assert.equal(files.length, 8);
  for (const file of files) assert.equal(file.source, fs.readFileSync("content/" + file.path, "utf8"));
  const [texture] = await atlas();
  assert.equal(texture.id, 42);
  assert.equal(texture.entry.path, "content/data/icon.png");
  const tiles = JSON.parse(fs.readFileSync("content/data/sprites.json")).textures[0].tiles;
  if (tiles) {
    assert.equal(texture.tileBytes.length, 40);
    const view = new DataView(texture.tileBytes.buffer, texture.tileBytes.byteOffset, texture.tileBytes.byteLength);
    assert.deepEqual(Array.from({length: 10}, (_, i) => view.getUint32(4 * i, true)),
                     [0, 0, 0, 1, 1, 4294967295, 0, 0, 1, 1]);
  } else {
    assert.equal(texture.tileBytes, null);
  }
  await readers.checkedBytes(base, texture.entry);
  assert.deepEqual(await ui(manifest, {}), []);
  assert.deepEqual(await atlas(manifest, {}), []);
  for (const path of ["../bad.rml", "ui/%2e%2e/bad.rml", "ui/a.rml?b.rml", "/bad.rml", "ui/a.rcss"]) {
    const deliveryAssets = {["rml:" + path]: {path: "content/" + path}};
    await assert.rejects(ui(manifest, {deliveryAssets}), {reason: "invalid_ui_path"});
  }
  for (const path of ["../bad.json", "data/./a.json", "data/%23.json", "data/a#b.json"]) {
    await assert.rejects(atlas(manifest, {runtime2d: {atlasManifestJson: path}}),
                         {reason: "invalid_project_asset_path"});
  }
  for (const [read, key, reason] of [
    [ui, "rml:ui/panel0.rml", "asset_manifest_mismatch"],
    [atlas, "json:data/sprites.json", "project_asset_mismatch"],
    [atlas, "png:data/icon.png", "project_asset_mismatch"],
  ]) {
    const spec = boot.deliveryAssets[key];
    const missing = manifest.artifacts.filter(a => a.path !== spec.path);
    await assert.rejects(read({artifacts: missing}), {reason: "invalid_artifact_record"});
    const drift = {...spec, sha256: "a".repeat(64)};
    const changed = {...boot, deliveryAssets: {...boot.deliveryAssets, [key]: drift}};
    await assert.rejects(read(manifest, changed), {reason});
    const bad = {artifacts: [...missing, {...drift, bundleId: "bootstrap"}]};
    if (key.startsWith("png:")) {
      const [asset] = await read(bad, changed);
      await assert.rejects(readers.checkedBytes(base, asset.entry), {reason: "hash_mismatch"});
    } else {
      await assert.rejects(read(bad, changed), {reason: "hash_mismatch"});
    }
  }
})().catch(err => { console.error(err); process.exitCode = 1; });
"""
        result = subprocess.run(["node", "-e", script], cwd=out, capture_output=True,
                                text=True, encoding="utf-8", timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_web_script_profile_validation_manifest_budget_and_zero_sample_refs(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            proj = _make_runtime2d_project(root / "aot_game")
            sample_png = _pixel_png()
            (proj / "assets").mkdir(exist_ok=True)
            (proj / "assets/hero.png").write_bytes(sample_png)
            cfg_path = proj / "nova.project.json"
            cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
            cfg["spritePng"] = "assets/hero.png"
            cfg["requiredProjectFiles"].append("assets/hero.png")
            cfg_path.write_text(json.dumps(cfg, indent=2), encoding="utf-8")

            key = root / "key.json"
            key.write_text(json.dumps({"seedHex": bytes(range(32)).hex()}), encoding="utf-8")

            # 1. Positive export: --target web --runtime-mode runtime-2d --web-script-profile nano-aot
            out_a = root / "dist_aot_a"
            out_b = root / "dist_aot_b"
            for out_dir in (out_a, out_b):
                with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                      patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
                    rc = nova_build.main([
                        "export",
                        "--project", str(proj),
                        "--target", "web",
                        "--profile", "release-2d-web-static",
                        "--runtime-mode", "runtime-2d",
                        "--web-script-profile", "nano-aot",
                        "--signing-key", str(key),
                        "--out", str(out_dir),
                    ])
                self.assertEqual(rc, 0)

            manifest_path = out_a / "build-manifest.json"
            val = validate_manifest(manifest_path, strict_licenses=True)
            self.assertTrue(val["ok"], val["errors"])
            self.assertTrue(val["signatureVerified"])

            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            self.assertEqual(manifest["webScriptProfile"], "nano-aot")
            self.assertEqual(manifest["scriptBackend"], "dascript_nano_aot")
            self.assertEqual(manifest["delivery"]["webScriptProfile"], "nano-aot")
            self.assertEqual(manifest["delivery"]["scriptBackend"], "dascript_nano_aot")
            self.assertFalse(manifest["delivery"]["dynamicScriptSupported"])
            self.assertFalse((out_a / "content/scripts/main.das").exists())
            self.assertIn("webScriptProfile: 'nano-aot'", (out_a / "nova_web_host.js").read_text(encoding="utf-8"))

            # Honest Brotli (q=11, lgwin=22) budget fields must be present and sum cleanly.
            wb = manifest["webBudget"]
            self.assertEqual(wb["brotliParams"]["quality"], 11)
            self.assertEqual(wb["brotliParams"]["lgwin"], 22)
            for key_name in (
                "wasmRawBytes", "wasmBrotliBytes", "jsGlueBrotliBytes",
                "assetsBrotliBytes", "firstLoadTotalBrotliBytes",
            ):
                self.assertIn(key_name, manifest)
                self.assertEqual(manifest[key_name], wb[key_name])
                if key_name in ("wasmRawBytes", "wasmBrotliBytes"):
                    self.assertEqual(wb[key_name], 0)
                else:
                    self.assertGreater(wb[key_name], 0)
            self.assertEqual(
                wb["firstLoadTotalBrotliBytes"],
                wb["wasmBrotliBytes"] + wb["jsGlueBrotliBytes"] + wb["assetsBrotliBytes"],
            )
            # PNG + UI + locales must be honestly included in assetsBrotliBytes.
            asset_paths = {f["path"] for f in wb["files"] if f["category"] == "asset"}
            self.assertIn("content/sprites/sprite_atlas.png", asset_paths)
            self.assertIn("content/ui/hud.rml", asset_paths)
            self.assertIn("content/ui/hud.rcss", asset_paths)

            # Reproducibility check across two clean exports.
            self.assertTrue(diff_builds(out_a / "build-manifest.json", out_b / "build-manifest.json")["identical"])

            # Check sample isolation in the AOT build as well.
            for fpath in out_a.rglob("*"):
                if not fpath.is_file() or fpath.suffix in (".wasm", ".png"):
                    continue
                self.assertIsNone(
                    SAMPLE_REF_RE.search(fpath.read_text(encoding="utf-8", errors="ignore")),
                    f"Generated file {fpath.relative_to(out_a)} leaked a sample or test reference",
                )

            # Tampering with firstLoadTotalBrotliBytes must fail validate_manifest().
            tampered = json.loads(manifest_path.read_text(encoding="utf-8"))
            tampered["firstLoadTotalBrotliBytes"] = 1
            tampered["webBudget"]["firstLoadTotalBrotliBytes"] = 1
            tampered_path = root / "dist_aot_b" / "build-manifest.json"
            tampered_path.write_text(json.dumps(tampered, indent=2), encoding="utf-8")
            bad_val = validate_manifest(tampered_path)
            self.assertFalse(bad_val["ok"])
            self.assertTrue(any("WEB_BUDGET_ERROR" in e for e in bad_val["errors"]))

            # 2. Parameter validation rejects unsupported combinations & preserves previous output intact.
            baseline_tree = _snapshot_tree(out_a)
            invalid_combos = [
                ("windows", "runtime-2d", "nano-aot", "unsupported_web_script_profile"),
                ("android", "runtime-2d", "nano-aot", "unsupported_web_script_profile"),
                ("android", None, "nano-aot", "unsupported_web_script_profile"),
                ("web", "static", "nano-aot", "retired_runtime_mode"),
                ("web", "full-2d", "nano-aot", "retired_runtime_mode"),
                ("web", "runtime-2d", "bogus-profile", "unknown_web_script_profile"),
            ]
            for target, rmode, wsp, expected_code in invalid_combos:
                with self.subTest(target=target, runtime_mode=rmode, web_script_profile=wsp):
                    with self.assertRaises(PipelineError) as ctx:
                        run_export_pipeline(
                            project_dir=proj,
                            target=target,
                            profile={"android": "release-2d-mobile", "windows": "release-2d-windows-static"}.get(
                                target, "release-2d-web-static"),
                            backend="GLES3" if target == "android" else None,
                            out_dir=out_a,
                            templates_root=REPO_ROOT / "templates",
                            runtime_mode=rmode,
                            web_script_profile=wsp,
                        )
                    self.assertEqual(ctx.exception.stage, "01_validate_config")
                    self.assertEqual(ctx.exception.code, expected_code)
                    self.assertEqual(_snapshot_tree(out_a), baseline_tree)

    def test_web_nano_aot_linker_map_audit_and_broken_script_preserves_old_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # 1. Linker map audit enforces 0 compiler frontend symbols in nano-aot mode.
            m = root / "nova_web_runtime2d.map"
            clean_map = "\n".join([
                "libnova_runtime_2d.a", "libnova_rhi_webgl2.a", "libnova_ui.a",
                "libnova_kernel.a", "libnova_input.a", "libnova_localization.a",
                "libnova_das_nano.a", "libnova_web_runtime2d_nano_aot.a",
            ])
            m.write_text(clean_map, encoding="utf-8")
            audit = audit_web_runtime2d_linker_map(
                m, is_release=True, enable_dascript=False, web_script_profile="nano-aot"
            )
            self.assertEqual(audit["compilerFrontendSymbolTotalHits"], 0)

            for lib in clean_map.splitlines():
                with self.subTest(missing=lib):
                    m.write_text(clean_map.replace(lib, "lto.tmp"), encoding="utf-8")
                    with self.assertRaisesRegex(RuntimeError, "missing required library"):
                        audit_web_runtime2d_linker_map(
                            m, is_release=True, enable_dascript=False, web_script_profile="nano-aot"
                        )

            for sym in FORBIDDEN_NANO_AOT_COMPILER_SYMBOLS:
                with self.subTest(forbidden_symbol=sym):
                    m.write_text(clean_map + f"\n0x1000 {sym}\n", encoding="utf-8")
                    with self.assertRaisesRegex(RuntimeError, "compiler frontend symbols"):
                        audit_web_runtime2d_linker_map(
                            m, is_release=True, enable_dascript=False, web_script_profile="nano-aot"
                        )

            m.write_text(clean_map + "\nlibnova_das_full.a\n", encoding="utf-8")
            with self.assertRaisesRegex(RuntimeError, "forbidden compiler library"):
                audit_web_runtime2d_linker_map(
                    m, is_release=True, enable_dascript=False, web_script_profile="nano-aot"
                )

            # 2. Failed AOT script compilation MUST NOT overwrite previously published out_dir!
            good_proj = _make_runtime2d_project(root / "good_proj")
            out_dir = root / "published_web"
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
                res = run_export_pipeline(
                    project_dir=good_proj,
                    target="web",
                    profile="release-2d-web-static",
                    out_dir=out_dir,
                    templates_root=REPO_ROOT / "templates",
                    runtime_mode="runtime-2d",
                    web_script_profile="nano-aot",
                )
            self.assertTrue(res["ok"])
            baseline_tree = _snapshot_tree(out_dir)

            bad_proj = _make_runtime2d_project(root / "bad_aot_proj", overrides={"gameId": "bad_aot_proj"})
            (bad_proj / "scripts/rules.das").write_text(
                "options gen2\nrequire nova_runtime2d\n[export]\ndef on_step(var ctx: Runtime2DStepCtx) { BROKEN SYNTAX @@@ }\n",
                encoding="utf-8",
            )
            fake_deps = {
                "rmlui": root,
                "dascript": root,
                "das_host_exe": root / "nova_daslang_host.exe",
                "das_nano_archive": root / "libnova_das_nano.a",
            }
            fake_deps["das_host_exe"].write_bytes(b"stub")
            fake_deps["das_nano_archive"].write_bytes(b"stub")
            (root / "utils/aot").mkdir(parents=True)
            (root / "utils/aot/main.das").write_text("// stub", encoding="utf-8")

            stderr_buf = io.StringIO()
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={"PATH": ""}),
                  patch("nova_builder.pipeline._resolve_runtime2d_deps", return_value=fake_deps),
                  patch("nova_builder.pipeline._run_tool_argv", return_value=(1, "error[30101]: syntax error")),
                  patch("sys.stderr", stderr_buf)):
                rc = nova_build.main([
                    "export",
                    "--project", str(bad_proj),
                    "--target", "web",
                    "--profile", "release-2d-web-static",
                    "--runtime-mode", "runtime-2d",
                    "--web-script-profile", "nano-aot",
                    "--compile-native",
                    "--out", str(out_dir),
                ])
            self.assertEqual(rc, 2)
            err = json.loads(stderr_buf.getvalue())
            self.assertFalse(err["ok"])
            self.assertEqual(err["stage"], "06_compile_link")
            self.assertEqual(err["code"], "web_aot_compile_failed")
            self.assertEqual(_snapshot_tree(out_dir), baseline_tree)

    def test_script_driven_mode_vfx_ui_modal_cooking_and_retired_anim_field_migration_errors(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            proj = _make_runtime2d_project(root / "modal_effects")
            (proj / "data/vfx_spark.json").write_text(
                json.dumps({"schema": 1, "name": "modal_spark", "emitterId": 501, "maxParticles": 16,
                            "lifetimeMin": 0.25, "lifetimeMax": 0.5}),
                encoding="utf-8",
                newline="\n",
            )
            (proj / "ui/confirm_modal.rml").write_text(
                "<rml><head><title>Confirm</title></head><body><div id=\"dlg\">Confirm</div></body></rml>\n",
                encoding="utf-8",
                newline="\n",
            )
            (proj / "ui/confirm_modal.rcss").write_text(
                "#dlg { display: block; width: 200px; height: 80px; }\n",
                encoding="utf-8",
                newline="\n",
            )
            cfg_path = proj / "nova.project.json"
            cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
            cfg["simulationMode"] = "script-driven"
            cfg["vfxJson"] = "data/vfx_spark.json"
            cfg["requiredProjectFiles"].extend([
                "data/vfx_spark.json",
                "ui/confirm_modal.rml",
                "ui/confirm_modal.rcss",
            ])
            cfg_path.write_text(json.dumps(cfg, indent=2), encoding="utf-8", newline="\n")

            receipt = json.dumps({"ok": True, "kind": "vfx-emitter",
                                  "sourceSha256": sha256_hex((proj / "data/vfx_spark.json").read_bytes())})
            for profile, wsp in (
                ("release-2d-web-source", "interpreter"),
                ("release-2d-web-static", "nano-aot"),
            ):
                with self.subTest(profile=profile, web_script_profile=wsp):
                    out_dir = root / f"dist_web_{wsp}"
                    with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                          patch("nova_builder.pipeline._default_toolchain_env", return_value={}),
                          patch("nova_builder.pipeline._run_tool_argv", return_value=(0, receipt))):
                        res = run_export_pipeline(
                            project_dir=proj,
                            effect_compiler_path=Path(__file__),
                            target="web",
                            profile=profile,
                            out_dir=out_dir,
                            templates_root=REPO_ROOT / "templates",
                            runtime_mode="runtime-2d",
                            web_script_profile=wsp,
                        )
                    self.assertTrue(res["ok"])
                    manifest = json.loads(Path(res["manifestPath"]).read_text(encoding="utf-8"))
                    self.assertEqual(manifest["delivery"]["simulationMode"], "script-driven")
                    boot = json.loads((out_dir / "content/bootstrap.pak").read_text(encoding="utf-8"))
                    self.assertEqual(boot["runtime2d"]["simulationMode"], "script-driven")
                    self.assertNotIn("animJson", boot["deliveryAssets"])
                    self.assertEqual(boot["deliveryAssets"]["vfxJson"]["path"], "content/data/vfx_emitter.json")
                    self.assertTrue((out_dir / "content/data/vfx_emitter.json").is_file())
                    self.assertTrue((out_dir / "content/ui/confirm_modal.rml").is_file())
                    self.assertTrue((out_dir / "content/ui/confirm_modal.rcss").is_file())
                    host_txt = (out_dir / "nova_web_host.js").read_text(encoding="utf-8")
                    self.assertIn("simulationMode: 'script-driven'", host_txt)
                    self.assertNotIn("animJsonPath", host_txt)
                    self.assertIn("vfxJsonPath: 'content/data/vfx_emitter.json'", host_txt)
                    self.assertTrue(validate_manifest(Path(res["manifestPath"]), strict_licenses=True)["ok"])

            # ADR-0020 field-level migration errors for legacy animJson / animClip / animation
            # MUST return rc=2 with clear migration hint and preserve previous output intact!
            baseline_out = root / "dist_web_interpreter"
            baseline_tree = _snapshot_tree(baseline_out)

            legacy_field_cases = (
                ("top_animJson", {"animJson": "data/anim_pulse.json"}, "animJson"),
                ("top_animClip", {"animClip": "data/anim_pulse.json"}, "animClip"),
                ("top_animation", {"animation": {"clip": "pulse"}}, "animation"),
                ("nested_animJson", {"runtime2d": {"initialLevelId": 1, "animJson": "data/anim_pulse.json"}}, "runtime2d.animJson"),
            )
            for label, override_map, expected_field in legacy_field_cases:
                with self.subTest(legacy_anim=label):
                    p_legacy = _make_runtime2d_project(root / f"legacy_{label}", overrides=override_map)
                    stderr_buf = io.StringIO()
                    with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                          patch("nova_builder.pipeline._default_toolchain_env", return_value={}),
                          patch("sys.stderr", stderr_buf)):
                        rc = nova_build.main([
                            "export",
                            "--project", str(p_legacy),
                            "--target", "web",
                            "--profile", "release-2d-web-source",
                            "--runtime-mode", "runtime-2d",
                            "--out", str(baseline_out),
                        ])
                    self.assertEqual(rc, 2)
                    err = json.loads(stderr_buf.getvalue())
                    self.assertFalse(err["ok"])
                    self.assertEqual(err["code"], "retired_field_adr0020")
                    self.assertEqual(err["details"]["field"], expected_field)
                    self.assertIn(
                        "animJson retired under ADR-0020; migrate animation markers to fixed-step script events",
                        err["message"],
                    )
                    self.assertEqual(_snapshot_tree(baseline_out), baseline_tree)

            # WIRE-01 negative guards: script-driven MUST refuse missing script, missing on_step,
            # scriptless static profile, and invalid simulationMode without touching previous out_dir.

            # 1) Static profile without nano-aot -> scriptBackend == none -> refused!
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
                with self.assertRaises(PipelineError) as ctx:
                    run_export_pipeline(
                        project_dir=proj,
                        target="web",
                        profile="release-2d-web-static",
                        out_dir=baseline_out,
                        templates_root=REPO_ROOT / "templates",
                        runtime_mode="runtime-2d",
                        web_script_profile="interpreter",
                    )
            self.assertEqual(ctx.exception.code, "script_driven_requires_script_backend")
            self.assertEqual(_snapshot_tree(baseline_out), baseline_tree)

            # 2) Missing script in script-driven mode -> refused!
            p_no_script = _make_runtime2d_project(
                root / "sd_no_script", include_script=False, overrides={"simulationMode": "script-driven"}
            )
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
                with self.assertRaises(PipelineError) as ctx2:
                    run_export_pipeline(
                        project_dir=p_no_script,
                        target="web",
                        profile="release-2d-web-source",
                        out_dir=baseline_out,
                        templates_root=REPO_ROOT / "templates",
                        runtime_mode="runtime-2d",
                    )
            self.assertEqual(ctx2.exception.code, "missing_or_empty_script")
            self.assertEqual(_snapshot_tree(baseline_out), baseline_tree)

            # 3) Script without on_step export in script-driven mode -> refused!
            p_no_step = _make_runtime2d_project(
                root / "sd_no_on_step", overrides={"simulationMode": "script-driven"}
            )
            (p_no_step / "scripts/rules.das").write_text("options gen2\ndef helper() : int { return 1 }\n", encoding="utf-8")
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
                with self.assertRaises(PipelineError) as ctx3:
                    run_export_pipeline(
                        project_dir=p_no_step,
                        target="web",
                        profile="release-2d-web-source",
                        out_dir=baseline_out,
                        templates_root=REPO_ROOT / "templates",
                        runtime_mode="runtime-2d",
                    )
            self.assertEqual(ctx3.exception.code, "missing_or_empty_script")
            self.assertEqual(_snapshot_tree(baseline_out), baseline_tree)

            # 4) Bad simulationMode value -> refused!
            p_bad_mode = _make_runtime2d_project(
                root / "sd_bad_mode", overrides={"simulationMode": "mystery-mode"}
            )
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
                with self.assertRaises(PipelineError) as ctx4:
                    run_export_pipeline(
                        project_dir=p_bad_mode,
                        target="web",
                        profile="release-2d-web-source",
                        out_dir=baseline_out,
                        templates_root=REPO_ROOT / "templates",
                        runtime_mode="runtime-2d",
                    )
            self.assertEqual(ctx4.exception.code, "invalid_simulation_mode")
            self.assertEqual(_snapshot_tree(baseline_out), baseline_tree)

    def test_c22_explicit_driver_negatives_preserve_previous_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            good = _make_runtime2d_project(root / "good")
            out_dir = root / "published"
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
                res = run_export_pipeline(
                    project_dir=good,
                    target="web",
                    profile="release-2d-web-source",
                    out_dir=out_dir,
                    templates_root=REPO_ROOT / "templates",
                )
            self.assertTrue(res["ok"])
            baseline = _snapshot_tree(out_dir)

            def make_bad(name: str, mut):
                p = _make_runtime2d_project(root / name)
                cfg_p = p / "nova.project.json"
                cfg = json.loads(cfg_p.read_text(encoding="utf-8"))
                mut(cfg)
                cfg_p.write_text(json.dumps(cfg, indent=2), encoding="utf-8")
                return p

            bad_cases = [
                ("missing_sim_mode", lambda c: c.pop("simulationMode", None), "missing_simulation_mode", "release-2d-web-source", "interpreter"),
                ("empty_sim_mode", lambda c: c.__setitem__("simulationMode", ""), "invalid_simulation_mode", "release-2d-web-source", "interpreter"),
                ("default_sandbox_forbidden", lambda c: c.__setitem__("simulationMode", "default-sandbox"), "legacy_sandbox_forbidden", "release-2d-web-source", "interpreter"),
                ("conflicting_sim_mode", lambda c: c["runtime2d"].__setitem__("simulationMode", "default-sandbox"), "conflicting_simulation_mode", "release-2d-web-source", "interpreter"),
                ("missing_entry_script_no_lex_fallback", lambda c: c.pop("entryScript", None), "missing_or_empty_script", "release-2d-web-source", "interpreter"),
                ("source_profile_with_nano_aot", lambda c: None, "incompatible_web_script_profile", "release-2d-web-source", "nano-aot"),
            ]
            for label, mut, expected_code, prof, wsp in bad_cases:
                with self.subTest(case=label):
                    p = make_bad(label, mut)
                    with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                          patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
                        with self.assertRaises(PipelineError) as ctx:
                            run_export_pipeline(
                                project_dir=p,
                                target="web",
                                profile=prof,
                                web_script_profile=wsp,
                                out_dir=out_dir,
                                templates_root=REPO_ROOT / "templates",
                            )
                    self.assertEqual(ctx.exception.code, expected_code)
                    self.assertEqual(_snapshot_tree(out_dir), baseline)

    def test_c12_full_png_decode_rejects_24b_truncated_and_missing_iend_png(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            good = _make_runtime2d_project(root / "good_png")
            (good / "assets").mkdir(exist_ok=True)
            bunny_src = REPO_ROOT / "tests/fixtures/pixijs/bunny_saturated.png"
            valid_png = bunny_src.read_bytes() if bunny_src.is_file() else _pixel_png()
            (good / "assets/hero.png").write_bytes(valid_png)
            cfg_p = good / "nova.project.json"
            cfg = json.loads(cfg_p.read_text(encoding="utf-8"))
            cfg["spritePng"] = "assets/hero.png"
            cfg["requiredProjectFiles"].append("assets/hero.png")
            cfg_p.write_text(json.dumps(cfg, indent=2), encoding="utf-8")

            out_dir = root / "published_png"
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
                res = run_export_pipeline(
                    project_dir=good,
                    target="web",
                    profile="release-2d-web-source",
                    out_dir=out_dir,
                    templates_root=REPO_ROOT / "templates",
                )
            self.assertTrue(res["ok"])
            baseline = _snapshot_tree(out_dir)

            # Mutate PNG with 24B truncated header, missing 12B IEND (bunny_saturated.png[:-12]), bad CRC-32, bad IDAT zlib.
            bad_crc = bytearray(valid_png)
            bad_crc[30] ^= 0xFF
            png_negatives = [
                ("truncated_24b", valid_png[:24]),
                ("missing_iend_minus_12", valid_png[:-12]),
                ("corrupt_crc32", bytes(bad_crc)),
                ("bad_signature", b"NOT_PNG" + valid_png[7:]),
            ]
            for label, payload in png_negatives:
                with self.subTest(png_case=label):
                    (good / "assets/hero.png").write_bytes(payload)
                    with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                          patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
                        with self.assertRaises(PipelineError) as ctx:
                            run_export_pipeline(
                                project_dir=good,
                                target="web",
                                profile="release-2d-web-source",
                                out_dir=out_dir,
                                templates_root=REPO_ROOT / "templates",
                            )
                    self.assertEqual(ctx.exception.stage, "04_cook_assets")
                    self.assertEqual(ctx.exception.code, "invalid_runtime2d_assets")
                    self.assertEqual(_snapshot_tree(out_dir), baseline)

    def test_web_spine_selection(self):
        main = (REPO_ROOT / "templates/web/runtime2d_main.cpp.tmpl").read_text(encoding="utf-8")
        for flag in ("ENABLED", "REQUIRED", "OFFICIAL"):
            self.assertIn("{{PRESENTATION_SPINE_" + flag + "}}", main)
        self.assertIn("opts.requireOfficialSpineVendor = kRequireOfficialSpine;", main)
        self.assertIn("kRequireOfficialSpine && !gPresProfile.catalogMounted", main)
        check = REPO_ROOT / "tests/web_host/spine.cjs"
        result = subprocess.run(["node", str(check)], capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_c23_c20_c22_web_template_contracts_and_node_host_guards(self):
        # 1. CMake SHIPPING profile mapping BEFORE add_subdirectory(engine/runtime_2d) & C22-03 export cutover
        cmake_txt = (REPO_ROOT / "templates/web/runtime2d_CMakeLists.txt.tmpl").read_text(encoding="utf-8")
        ship_pos = cmake_txt.find('NOVA_DIAG_PROFILE_MODE "SHIPPING"')
        sub_pos = cmake_txt.find('add_subdirectory("${NOVA_ENGINE_ROOT}/engine/runtime_2d"')
        self.assertGreater(ship_pos, 0)
        self.assertGreater(sub_pos, ship_pos, "NOVA_DIAG_PROFILE_MODE SHIPPING must be set BEFORE add_subdirectory(runtime_2d)")
        self.assertIn('release-2d-web-static', cmake_txt)
        self.assertIn('release-2d-web-source', cmake_txt)
        self.assertIn('NOVA_DIAG_PROFILE_MODE "DEVELOPMENT"', cmake_txt)
        self.assertNotIn("_nova_r2d_click_button", cmake_txt)
        for exp in (
            "_nova_r2d_feed_pointer_cancel", "_nova_r2d_set_suspend_reason", "_nova_r2d_update_surface",
            "_nova_r2d_register_project_png", "_nova_r2d_submit_level_read",
            "_nova_r2d_text_state", "_nova_r2d_text_edit",
        ):
            self.assertIn(exp, cmake_txt)

        # 2. Nano AOT static host C20-01 transaction guards
        nano_cpp = (REPO_ROOT / "templates/web/runtime2d_nano_aot_host.cpp.tmpl").read_text(encoding="utf-8")
        for token in (
            "ErrorCode::AlreadyExists",
            "ErrorCode::OutOfCapacity",
            "ErrorCode::InvalidState",
            "ErrorCode::UnsupportedPlatform",
            "VerifyStaticProgramIdentity",
            "m_impl->fieldCount > kMaxScriptFields",
            "ScriptFieldKV candidate[kMaxScriptFields]",
        ):
            self.assertIn(token, nano_cpp)

        # 3. Main C++ template C22-01 + C22-03 + C23-01 + C20-01 wiring & zero retired click_button
        main_cpp = (REPO_ROOT / "templates/web/runtime2d_main.cpp.tmpl").read_text(encoding="utf-8")
        self.assertNotIn("nova_r2d_click_button", main_cpp)
        input_slot = "{{APPLY_PROJECT_INPUT_MAP}}"
        self.assertEqual(main_cpp.count(input_slot), 1)
        self.assertLess(main_cpp.index("ProjectConfig cfg{}"), main_cpp.index(input_slot))
        self.assertLess(main_cpp.index(input_slot), main_cpp.index("gApp.InitializeWithPackage(cfg,"))
        for token in (
            "DriverSelectionPolicy::ExplicitRequired",
            "SimulationMode::ScriptDriven",
            "cfg.simulationModeExplicit = true",
            "cfg.buildId = StringView(gBuildId)",
            "cfg.sessionId = gSessionId",
            "cfg.requireExplicitSessionIdentity = true",
            "gApp.InitializeWithPackage(cfg, mount, nullptr)",
            "NovaJsMountInitialPackage()",
            "gApp.LastSubmissionToken()",
            "gApp.LastSubmittedUiLayout()",
            "stamp.layoutRevision, stamp.documentVersion",
            r'\"uiLayoutRevision\":\"%" PRIu64',
            r'\"uiDocumentVersion\":\"%" PRIu64',
            "FeedKeyHiLo",
            "FeedPointerMoveHiLo",
            "FeedPointerButtonHiLo",
            "FeedPointerCancelHiLo",
            "SetSuspendReasonHiLo",
            "gApp.UpdateSurface(",
            "CombineSessionId64",
            "ValidateSessionIdentity",
            "PrepareReload",
            "CommitPreparedReload",
            "gApp.ExecuteStepBoundaryReload(ops)",
            "ops.abort =",
            "gNanoAotHost.TryReload",
        ):
            self.assertIn(token, main_cpp)

        # 3b. Host JS template generic pointer/lifecycle/surface cutover (no clickButton / hudTarget / stillTap)
        host_js = (REPO_ROOT / "templates/web/runtime2d_host.js.tmpl").read_text(encoding="utf-8")
        for retired in ("clickButton", "_nova_r2d_click_button", "hudTarget", "stillTap"):
            self.assertNotIn(retired, host_js)
        for token in (
            "SUSPEND_REASON",
            "splitHostTimestampUs",
            "_nova_r2d_feed_pointer_cancel",
            "_nova_r2d_set_suspend_reason",
            "_nova_r2d_update_surface",
        ):
            self.assertIn(token, host_js)

        # 4. Node.js runtime verification of rendered nova_web_host.js (C23-01 + C22-01 + C20-01)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            proj = _make_runtime2d_project(root / "host_check")
            out_dir = root / "dist_web"
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
                res = run_export_pipeline(
                    project_dir=proj,
                    target="web",
                    profile="release-2d-web-static",
                    web_script_profile="nano-aot",
                    out_dir=out_dir,
                    templates_root=REPO_ROOT / "templates",
                )
            self.assertTrue(res["ok"])
            node_script = r"""
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const out = process.argv[1];
const host = require(path.join(out, 'nova_web_host.js'));
const manifest = JSON.parse(fs.readFileSync(path.join(out, 'build-manifest.json'), 'utf8'));

// 1. BuildId validation negatives (C23-01)
assert.equal(host.isValidBuildId('nova-1234567890abcdef'), true);
assert.equal(host.isValidBuildId('a'.repeat(63)), true);
assert.equal(host.isValidBuildId(''), false);
assert.equal(host.isValidBuildId('a'.repeat(64)), false);
assert.equal(host.isValidBuildId('bad\0id'), false);
assert.equal(host.isValidBuildId('bad\nid'), false);
assert.equal(host.isValidBuildId('bad\rid'), false);

// Manifest buildId invalid vs mismatch
const badLenM = structuredClone(manifest); badLenM.buildId = 'x'.repeat(64);
assert.equal(host.verifyCapabilityAgreement(badLenM).reason, 'invalid_build_id');
const nulM = structuredClone(manifest); nulM.buildId = 'nova-\0bad';
assert.equal(host.verifyCapabilityAgreement(nulM).reason, 'invalid_build_id');
const misM = structuredClone(manifest); misM.buildId = manifest.buildId + 'z';
assert.equal(host.verifyCapabilityAgreement(misM).reason, 'build_mismatch');

// 2. Three-way simulationMode & staticProgramManifest checks (C22-01 + C20-01)
const badSim = structuredClone(manifest); badSim.delivery.simulationMode = 'default-sandbox';
assert.equal(host.verifyCapabilityAgreement(badSim).reason, 'simulation_mode_mismatch');
const badProg = structuredClone(manifest); badProg.staticProgramManifest.programHash = '0'.repeat(64);
assert.equal(host.verifyCapabilityAgreement(badProg).reason, 'static_program_manifest_mismatch');

// 3. Lossless 64-bit sessionId > 2^53 & zero rejection (C23-01)
const bigSid = 0xF123456789ABCDEFn;
const parts = host.splitSessionId64(bigSid);
const rebuilt = (BigInt(parts.hi >>> 0) << 32n) | BigInt(parts.lo >>> 0);
assert.equal(rebuilt, bigSid);
assert.throws(() => host.splitSessionId64(0n));
const gen1 = host.generateSessionId64(new Set());
const gen2 = host.generateSessionId64(new Set([gen1.toString(10)]));
assert.notEqual(gen1, 0n);
assert.notEqual(gen1, gen2);

// 3b. Lossless 64-bit host timestamp split (C14-01 / C22-03) & SUSPEND_REASON bits (C05-01)
const tsBig = host.splitHostTimestampUs(0x212345678n);
assert.deepEqual(tsBig, { hi: 2, lo: 0x12345678 });
const tsNum = host.splitHostTimestampUs(2 * 4294967296 + 0x12345678);
assert.deepEqual(tsNum, { hi: 2, lo: 0x12345678 });
assert.equal(host.SUSPEND_REASON.BLUR, 1);
assert.equal(host.SUSPEND_REASON.HIDDEN, 2);
assert.equal(host.SUSPEND_REASON.PAGE_SUSPEND, 4);
assert.equal(host.SUSPEND_REASON.HOST_SUSPEND, 8);

// 4. JS error redaction (no secrets/paths, bounded <= 511B)
const red = host.redactJsErrorSummary(
  'js_uncaught_error',
  'Bearer secret_tok_999 eyJhbGciOiJIUzI1NiJ9.payload123.sig456 C:\\Users\\Alice\\secret.txt password=hunter2 ' + 'A'.repeat(600)
);
assert.equal(red.code, 'js_uncaught_error');
assert.ok(!red.summary.includes('secret_tok_999'));
assert.ok(!red.summary.includes('payload123'));
assert.ok(!red.summary.includes('Alice'));
assert.ok(!red.summary.includes('hunter2'));
assert.ok(Buffer.byteLength(red.summary, 'utf8') <= 511);

// 5. Crash store with disabled IndexedDB fallback + mock IndexedDB single-attribution & parallel tabs
(async () => {
  const memStore = host.createSessionCrashStore({
    gameId: manifest.gameId,
    buildId: manifest.buildId,
    artifactDigest: 'digest_v1',
    indexedDBImpl: null,
  });
  const r0 = await memStore.reconcileAndBeginSession('1001');
  assert.equal(r0.crossRestartAttributionAvailable, false);
  assert.equal(r0.unavailableReason, 'storage_unavailable');

  // A late open after cancellation must not keep a connection or emit a report.
  const request = {};
  const blocked = host.createSessionCrashStore({
    gameId: manifest.gameId, buildId: 'nova-v1', artifactDigest: 'art_v1',
    indexedDBImpl: { open: () => request },
  });
  const ctrl = new AbortController();
  const opening = blocked.reconcileAndBeginSession('1002', { signal: ctrl.signal });
  ctrl.abort();
  await assert.rejects(opening, error => error.reason === 'load_timeout');
  let closed = false;
  request.result = { close: () => { closed = true; } };
  request.onsuccess();
  assert.equal(closed, true);

  // Minimal in-memory IndexedDB mock supporting transaction(['markers','dedup'],'readwrite')
  const tables = { markers: new Map(), dedup: new Map() };
  let abortReconciliation = false;
  function makeMockIdb() {
    return {
      open() {
        const req = {};
        queueMicrotask(() => {
          req.result = {
            objectStoreNames: { contains: () => true },
            transaction(names) {
              const tx = {};
              // IndexedDB publishes all writes together only on completion.
              const staged = structuredClone(tables);
              const makeStore = name => ({
                getAll() {
                  const r = {};
                  queueMicrotask(() => { r.result = Array.from(staged[name].values()); r.onsuccess?.(); });
                  return r;
                },
                get(key) {
                  const r = {};
                  queueMicrotask(() => { r.result = staged[name].get(key) || null; r.onsuccess?.(); });
                  return r;
                },
                put(val) { staged[name].set(val.key, structuredClone(val)); },
                delete(key) { staged[name].delete(key); },
              });
              tx.objectStore = name => makeStore(name);
              setTimeout(() => {
                if (abortReconciliation && names.includes('dedup')) {
                  assert.ok(staged.dedup.size > tables.dedup.size);
                  tx.onabort();
                  return;
                }
                for (const name of names) tables[name] = staged[name];
                tx.oncomplete();
              }, 0);
              return tx;
            },
          };
          req.onsuccess?.();
        });
        return req;
      },
    };
  }
  const idb = makeMockIdb();
  const s1 = host.createSessionCrashStore({ gameId: manifest.gameId, buildId: 'nova-v1', artifactDigest: 'art_v1', indexedDBImpl: idb });
  const boot1 = await s1.reconcileAndBeginSession('101');
  assert.equal(boot1.crossRestartAttributionAvailable, true);
  assert.equal(boot1.attributed.length, 0);
  await s1.recordConfirmedError('101', 'js_uncaught_error', 'fatal Bearer leaked_secret');
  // Confirmed crash must NOT be erased by endSessionCleanly
  await s1.endSessionCleanly('101');

  // Inject a corrupted marker & a live sibling tab marker
  tables.markers.set('corrupt_key', { key: 'corrupt_key', v: 1, gameId: manifest.gameId, buildId: 'nova-v1', artifactDigest: 'art_v1', sessionId: '999', active: true, confirmedCrash: false, cleanShutdown: true, checksum: 'deadbeef' });
  const sSibling = host.createSessionCrashStore({ gameId: manifest.gameId, buildId: 'nova-v2', artifactDigest: 'art_v2', indexedDBImpl: idb });
  const sharedMemoryStore = { markers: new Map(), dedup: new Set() };
  const interrupted = host.createSessionCrashStore({
    gameId: manifest.gameId, buildId: 'nova-v2', artifactDigest: 'art_v2', indexedDBImpl: idb, sharedMemoryStore,
  });
  abortReconciliation = true;
  const failed = await interrupted.reconcileAndBeginSession('201');
  assert.equal(failed.crossRestartAttributionAvailable, false);
  assert.equal(failed.unavailableReason, 'storage_transaction_failed');
  assert.deepEqual(failed.attributed, []);
  assert.equal(failed.corruptedCount, 0);
  assert.equal(failed.duplicateSuppressed, 0);
  assert.equal(tables.dedup.size, 0);
  assert.equal(tables.markers.size, 2);
  await interrupted.recordConfirmedError('201', 'js_uncaught_error', 'first error');
  await interrupted.endSessionCleanly('201');
  assert.equal([...sharedMemoryStore.markers.values()][0].confirmedCrash, true);
  abortReconciliation = false;
  // Cross-version restart attributes s1 crash ONCE, segregates corrupt marker, and ignores sibling
  const boot2 = await sSibling.reconcileAndBeginSession('202', { activeSiblingSessions: new Set(['303']) });
  assert.equal(boot2.attributed.length, 1);
  assert.equal(boot2.attributed[0].kind, 'confirmed_crash');
  assert.equal(boot2.attributed[0].sessionId, '101');
  assert.equal(boot2.attributed[0].crossVersion, true);
  assert.ok(!boot2.attributed[0].firstError.summary.includes('leaked_secret'));
  assert.equal(boot2.corruptedCount, 1);
  await sSibling.endSessionCleanly('202');

  // Restart 3: clean shutdown -> 0 attributions
  const boot3 = await sSibling.reconcileAndBeginSession('203');
  assert.equal(boot3.attributed.length, 0);
  console.log('NODE_HOST_C23_C22_C20_OK');
})().catch(err => { console.error(err); process.exit(1); });
"""
            proc = subprocess.run(
                ["node", "-e", node_script, str(out_dir)],
                capture_output=True, text=True, encoding="utf-8", check=False, timeout=30,
            )
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            self.assertIn("NODE_HOST_C23_C22_C20_OK", proc.stdout)

    def test_p1_01_async_url_stale_order_close_world_and_shutdown_guards(self):
        """P1-01: Out-of-order A->B / B->A sprite & window URL loads, close, world-change & shutdown discard stale A."""
        self._run_runtime_host_case("async")

    def test_gpu_backpressure_keeps_raf_running_and_coalesces_events(self):
        self._run_runtime_host_case("backpressure")

    def test_boot_failure_rollback_and_retired_level_ticket(self):
        self._run_runtime_host_case("rollback")

    def test_dpr_only_change_without_resize_event(self):
        self._run_runtime_host_case("dpr")

    def _run_runtime_host_case(self, case):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            proj = _make_runtime2d_project(root / "p1_01_proj")
            out_dir = root / "dist_web"
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
                res = run_export_pipeline(
                    project_dir=proj,
                    target="web",
                    profile="release-2d-web-static",
                    web_script_profile="nano-aot",
                    out_dir=out_dir,
                    templates_root=REPO_ROOT / "templates",
                )
            self.assertTrue(res["ok"])
            node_script = r"""
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const out = process.argv[1];
const host = require(path.join(out, 'nova_web_host.js'));
const manifest = JSON.parse(fs.readFileSync(path.join(out, 'build-manifest.json'), 'utf8'));
const bundle = JSON.parse(fs.readFileSync(path.join(out, 'content/bootstrap.pak'), 'utf8'));

function makeDeferred() {
  let resolve, reject;
  const promise = new Promise((res, rej) => { resolve = res; reject = rej; });
  return { promise, resolve, reject };
}

function makeFakeHostEnv() {
  const heap = new Uint8Array(65536);
  let nextPtr = 64;
  const allocatedStrings = new Map();
  const spriteCalls = [];
  const windowCalls = [];
  const closeCalls = [];

  function alloc(n) {
    const p = nextPtr;
    nextPtr += Math.max(8, (n + 7) & ~7);
    return p;
  }

  const snapObj = {
    initialized: true,
    hudLevelUtf8: 'L1',
    hudScoreUtf8: '0',
    hudStatusUtf8: 'ok',
    simTick: 1,
    paused: false,
    webgl2: { isWebGL2: true, contextLost: false },
  };
  const snapStrPtr = 16;
  const errStrPtr = 32;
  const shutStrPtr = 48;
  allocatedStrings.set(snapStrPtr, JSON.stringify(snapObj));
  allocatedStrings.set(errStrPtr, '');
  allocatedStrings.set(shutStrPtr, JSON.stringify({ deviceClean: true }));

  const mod = {
    HEAPU8: heap,
    lengthBytesUTF8(s) { return Buffer.byteLength(String(s), 'utf8'); },
    stringToUTF8(s, ptr, maxBytes) {
      const buf = Buffer.from(String(s), 'utf8');
      const n = Math.min(buf.length, maxBytes - 1);
      heap.set(buf.subarray(0, n), ptr);
      heap[ptr + n] = 0;
      allocatedStrings.set(ptr, String(s));
    },
    UTF8ToString(ptr) {
      if (allocatedStrings.has(ptr)) return allocatedStrings.get(ptr);
      let end = ptr;
      while (end < heap.length && heap[end] !== 0) ++end;
      return Buffer.from(heap.subarray(ptr, end)).toString('utf8');
    },
    _malloc(n) { return alloc(n); },
    _free() {},
    _nova_r2d_verify_runtime_abi() { return 1; },
    _nova_r2d_init() { return 1; },
    _nova_r2d_render() { return 1; },
    _nova_r2d_snapshot_json() { return snapStrPtr; },
    _nova_r2d_last_error() { return errStrPtr; },
    _nova_r2d_set_suspend_reason() { return 1; },
    _nova_r2d_load_level() { return 1; },
    _nova_r2d_restart() { return 1; },
    _nova_r2d_shutdown() { return shutStrPtr; },
    _nova_r2d_load_sprite_png(ptr, len) {
      spriteCalls.push(Buffer.from(heap.subarray(ptr, ptr + len)).toString('utf8'));
      return 1;
    },
    _nova_r2d_push_ui_window(idPtr, rmlPtr, rmlLen, rcssPtr, rcssLen, modeCode) {
      windowCalls.push({
        id: mod.UTF8ToString(idPtr),
        rml: mod.UTF8ToString(rmlPtr),
        rcss: rcssPtr ? mod.UTF8ToString(rcssPtr) : '',
        modeCode,
      });
      return 1;
    },
    _nova_r2d_close_ui_window(idPtr) {
      closeCalls.push(mod.UTF8ToString(idPtr));
      return 1;
    },
    _nova_r2d_pop_ui_window() { return 1; },
    _nova_r2d_feed_pointer_cancel() { return 1; },
  };

  function makeEventTarget() {
    return { addEventListener() {}, removeEventListener() {} };
  }
  const canvas = Object.assign(makeEventTarget(), {
    width: 640,
    height: 384,
    getContext() { assert.equal(this, canvas); return null; },
    getBoundingClientRect() { return { left: 0, top: 0, width: 640, height: 384 }; },
  });
  const statusEl = { dataset: {}, textContent: '' };
  globalThis.document = Object.assign(makeEventTarget(), {
    hidden: false,
    documentElement: {},
    getElementById(id) {
      if (id === 'nova-canvas') return canvas;
      if (id === 'nova-status') return statusEl;
      return null;
    },
  });
  globalThis.window = makeEventTarget();
  globalThis.requestAnimationFrame = () => 1;
  globalThis.cancelAnimationFrame = () => {};
  globalThis.createNovaRuntime2D = async () => mod;

  return { mod, spriteCalls, windowCalls, closeCalls };
}

(async () => {
  const env = makeFakeHostEnv();
  const pendingFrames = new Map();
  let nextId = 0;
  globalThis.requestAnimationFrame = cb => {
    pendingFrames.set(++nextId, cb);
    return nextId;
  };
  globalThis.cancelAnimationFrame = id => pendingFrames.delete(id);
  const pendingFetches = new Map();
  const fetchImpl = url => {
    const key = path.posix.basename(new URL(url).pathname);
    const d = makeDeferred();
    pendingFetches.set(key, d);
    return d.promise;
  };
  const sharedLeases = new Map();
  const reg = host.createActiveSessionRegistry({
    gameId: manifest.gameId,
    storageImpl: null,
    broadcastChannelImpl: null,
    sharedMemoryLeases: sharedLeases,
  });
  const crashStore = host.createSessionCrashStore({
    gameId: manifest.gameId,
    buildId: manifest.buildId,
    artifactDigest: 'p1_01_digest',
    indexedDBImpl: null,
  });
  const ctrl = new AbortController();
  const options = {
    base: 'https://example.invalid/app/',
    manifest,
    bundle,
    wasmBytes: new Uint8Array([0, 97, 115, 109]),
    scriptUtf8: '',
    rmlUtf8: '<rml><body></body></rml>',
    rcssUtf8: 'body{}',
    zhHansUtf8: '',
    enUsUtf8: '',
    zhHantUtf8: '',
    spritePngBytes: null,
    vfxJsonUtf8: '',
    signal: ctrl.signal,
    activeSessionRegistry: reg,
    crashStore,
    fetchImpl,
  };
  if (process.argv[2] === 'rollback') {
    const bytes = Buffer.from('asset');
    const entry = { path: 'content/stage.json', sizeBytes: bytes.length,
      sha256: require('node:crypto').createHash('sha256').update(bytes).digest('hex') };
    const de = { ...entry, path: 'content/locales/de-DE.csv', bundleId: 'bootstrap' };
    const tables = (record = de, count = 3, override = record) =>
      host.projectLocaleEntries({ artifacts: [record] },
        { deliveryAssets: { localeZhHans: {}, 'locale:de-DE': override } }, count);
    assert.deepEqual(tables(), [{ tag: 'de-DE', entry: de }]);
    assert.throws(() => tables({ ...de, path: 'content/locales/fr-FR.csv' }),
                  e => e.reason === 'invalid_locale_path');
    assert.throws(() => tables({ ...de, bundleId: 'optional' }), e => e.reason === 'invalid_artifact_record');
    assert.throws(() => tables(de, 3, { ...de, sha256: '0'.repeat(64) }),
                  e => e.reason === 'asset_manifest_mismatch');
    assert.throws(() => tables(de, 3, { ...de, sizeBytes: 4 }), e => e.reason === 'asset_manifest_mismatch');
    assert.throws(() => tables({ ...de, sizeBytes: 16 * 1024 * 1024 + 1 }), e => e.reason === 'size_limit_exceeded');
    assert.equal(tables(de, 15).length, 1);
    assert.throws(() => tables(de, 16), e => e.reason === 'size_limit_exceeded');
    assert.deepEqual(host.projectLocaleFallbacks({}), []);
    const localeFallbacks = [{ from: 'de-DE', to: 'en-US' }, { from: 'de-DE', to: 'zh-Hans' }];
    assert.deepEqual(host.projectLocaleFallbacks({ localeFallbacks }), localeFallbacks);
    for (const invalid of [null, {}, [{}], [{ from: '../x', to: 'en-US' }], Array(129).fill(localeFallbacks[0])]) {
      assert.throws(() => host.projectLocaleFallbacks({ localeFallbacks: invalid }),
                    e => e.reason === 'invalid_locale_fallbacks');
    }
    const originalFetch = globalThis.fetch;
    globalThis.fetch = async () => new Response(bytes);
    // A synchronous callback is the only publication path for startup resources.
    // Defensive probes deliberately retain the callback beyond Initialize.
    for (const [mode, reason, expected] of [
      ['config', 'presentation_config_failed', ['config']],
      ['catalog', 'presentation_catalog_mount_failed', ['config', 'catalog']],
      ['throw', 'presentation_catalog_mount_failed', ['config', 'catalog']],
      ['oom', 'wasm_oom', ['config']],
      ['material', 'project_material_register_failed', ['config', 'catalog', 'material']],
      ['missing', 'presentation_config_failed', []],
      ['twice', 'presentation_config_failed', ['config', 'catalog', 'material']],
      ['ok', 'render_failed', ['config', 'catalog', 'material', 'reset', 'render']],
    ]) {
      const { mod } = makeFakeHostEnv();
      const calls = [], live = new Set();
      const originalMalloc = mod._malloc;
      let hook, shutdowns = 0;
      mod._malloc = n => {
        if (mode === 'oom' && calls.length && n === 8) return 0;
        const ptr = originalMalloc(n);
        live.add(ptr);
        return ptr;
      };
      mod._free = ptr => { assert.ok(live.delete(ptr)); };
      mod._nova_r2d_shutdown = () => { ++shutdowns; return 0; };
      mod._nova_r2d_configure_presentation = () => {
        calls.push('config');
        return Number(mode !== 'config');
      };
      mod._nova_r2d_mount_presentation_catalog = (ptr, n, pay, size) => {
        calls.push('catalog');
        assert.ok(live.has(ptr) && live.has(pay) && n === 5 && size === 8);
        if (mode === 'throw') throw Error('catalog threw');
        return Number(mode !== 'catalog');
      };
      mod._nova_r2d_register_project_material = (slot, blend, mesh, id) => {
        calls.push('material');
        assert.equal(slot, 9);
        assert.equal(mod.UTF8ToString(id), 'fx');
        return Number(mode !== 'material');
      };
      mod._nova_r2d_init = () => {
        hook = mod.novaMountInitialPackage;
        if (mode === 'missing') return 1;
        const ready = hook();
        if (mode === 'twice') return hook();
        if (ready) calls.push('reset');
        return ready;
      };
      mod._nova_r2d_render = () => {
        assert.equal(mod.novaMountInitialPackage, undefined);
        calls.push('render');
        return 0;
      };
      const result = await host.startRuntime2D({ ...options,
        presentationCatalog: { catalogBytes: bytes, payloadBytes: new Uint8Array(8) },
        projectShaderMaterials: [{ materialSlotId: 9, materialId: 'fx', passId: 'main' }],
      }).catch(error => {
        if (mode !== 'ok' || !error.message.startsWith('render_failed:')) throw error;
        return { reason: 'render_failed' };
      });
      assert.equal(result.reason, reason, mode);
      if (mode === 'throw') assert.equal(result.detail, 'catalog threw');
      assert.equal(mod.novaMountInitialPackage, undefined);
      assert.equal(hook(), 0);
      assert.deepEqual(calls, expected);
      assert.equal(live.size, 0);
      assert.equal(shutdowns, Number(['ok', 'missing'].includes(mode)));
      assert.equal(sharedLeases.size, 0);
      assert.equal(globalThis.__novaRuntime2D, undefined);
    }
    for (const scenario of ['ui_oom', 'sprite', 'vfx', 'digest_abort', 'png_oom', 'png_path_oom', 'png_init',
                            'png_render', 'png_tiles', 'render', 'busy_abort', 'locale_oom', 'locale_init']) {
      const { mod } = makeFakeHostEnv();
      const canvas = document.getElementById('nova-canvas');
      const getContext = canvas.getContext;
      const pending = new Set();
      const borrowedPathPtrs = [];
      let releases = 0, shutdowns = 0, registrations = 0, listenerSignal;
      const ctrl = new AbortController();
      const args = { ...options, signal: ctrl.signal,
        projectUiFiles: [{path: 'ui/test.rml', source: '<rml/>'}],
        crashStore: { ...crashStore, async recordConfirmedError() { ++releases; } } };
      const originalMalloc = mod._malloc;
      let pngRequests = 0, initCalls = 0;
      globalThis.fetch = async () => { ++pngRequests; return new Response(bytes); };
      mod._malloc = n => {
        if (scenario === 'ui_oom' && n === Buffer.byteLength('ui/test.rml') + 1) return 0;
        if (scenario === 'png_oom' && pngRequests === 2) return 0;
        if (scenario === 'png_path_oom' && pngRequests === 2 && n === Buffer.byteLength('图/other.png') + 1) return 0;
        if (scenario === 'locale_oom' && pngRequests === 1 && mod.localeTagAllocated) return 0;
        if (scenario === 'locale_oom' && pngRequests === 1) mod.localeTagAllocated = true;
        const ptr = originalMalloc(n); pending.add(ptr); return ptr;
      };
      mod._free = ptr => { assert.ok(pending.delete(ptr)); };
      mod._nova_r2d_shutdown = () => { ++shutdowns; return 0; };
      mod._nova_r2d_register_project_png = () => { ++registrations; return 1; };
      canvas.addEventListener = (name, cb, opts) => { listenerSignal = opts.signal; };
      if (scenario === 'sprite') {
        args.spritePngBytes = bytes;
        mod._nova_r2d_load_sprite_png = () => 0;
      } else if (scenario === 'vfx') {
        args.vfxJsonUtf8 = '{}';
        mod._nova_r2d_load_vfx_json = () => 0;
      } else if (scenario === 'render') {
        mod._nova_r2d_render = () => 0;
      } else if (scenario === 'busy_abort') {
        mod._nova_r2d_render = () => { queueMicrotask(() => ctrl.abort()); return 2; };
      } else if (scenario === 'digest_abort') {
        args.projectAtlas = [{ id: 1, width: 1, height: 1, assetPath: 'atlas.png', entry }];
        const realDigest = crypto.subtle.digest.bind(crypto.subtle);
        crypto.subtle.digest = async (...a) => { ctrl.abort(); return realDigest(...a); };
      } else if (scenario.startsWith('locale_')) {
        args.projectLocales = tables();
        args.bundle = { ...bundle, runtime2d: { ...bundle.runtime2d, localeFallbacks } };
        mod._nova_r2d_init = () => {
          ++initCalls;
          assert.equal(mod.novaProjectLocales.length, 1);
          const [tag, tagLen, csv, csvLen] = mod.novaProjectLocales[0];
          assert.ok(pending.has(tag) && pending.has(csv));
          assert.equal(Buffer.from(mod.HEAPU8.subarray(tag, tag + tagLen)).toString(), 'de-DE');
          assert.deepEqual(Buffer.from(mod.HEAPU8.subarray(csv, csv + csvLen)), bytes);
          const edges = mod.novaLocaleFallbacks;
          assert.equal(edges.length, 2);
          for (let i = 0; i < edges.length; ++i) {
            const [from, fromLen, to, toLen] = edges[i];
            assert.deepEqual([from, fromLen], [tag, tagLen]);
            assert.ok(pending.has(to));
            assert.equal(Buffer.from(mod.HEAPU8.subarray(to, to + toLen)).toString(), localeFallbacks[i].to);
          }
          return 0;
        };
      } else if (scenario.startsWith('png_')) {
        args.projectAtlas = [
          { id: 0x100000002, width: 7, height: 9, premultiplied: true, assetPath: 'atlas.png', entry },
          { id: 2, width: 7, height: 9, assetPath: 'atlas.png', entry },
          { id: 3, width: 7, height: 9, assetPath: '图/other.png', entry: { ...entry, path: 'content/图/other.png' } },
        ];
        if (scenario === 'png_tiles') {
          const data = new Uint8Array(20);
          [4294967295, 2, 3, 5, 6].forEach((v, i) => new DataView(data.buffer).setUint32(4 * i, v, true));
          args.projectAtlas[1].tileBytes = data;
        }
        mod._nova_r2d_init = () => {
          ++initCalls;
          const rows = mod.novaProjectTextures;
          assert.equal(rows.length, 3);
          assert.deepEqual(rows[0].slice(0, 5), [1, 2, 7, 9, 1]);
          assert.deepEqual(rows[1].slice(0, 5), [0, 2, 7, 9, 0]);
          assert.equal(rows[0][5], rows[1][5]);
          assert.notEqual(rows[0][5], rows[2][5]);
          for (const [i, row] of rows.entries()) {
            if (scenario === 'png_tiles' && i === 1) {
              assert.equal(row.length, 12);
              assert.equal(row[9], 0);
              assert.ok(pending.has(row[10]));
              assert.equal(row[11], 1);
              assert.deepEqual(mod.HEAPU8.slice(row[10], row[10] + 20), args.projectAtlas[i].tileBytes);
            } else {
              assert.equal(row.length, 9);
            }
            assert.ok(pending.has(row[5]));
            assert.equal(row[6], bytes.length);
            assert.deepEqual(Buffer.from(mod.HEAPU8.subarray(row[5], row[5] + row[6])), bytes);
            const path = Buffer.from(args.projectAtlas[i].assetPath);
            assert.ok(pending.has(row[7]));
            assert.equal(row[8], path.length);
            assert.deepEqual(Buffer.from(mod.HEAPU8.subarray(row[7], row[7] + row[8])), path);
            borrowedPathPtrs.push(row[7]);
          }
          return scenario === 'png_init' ? 0 : 1;
        };
        mod._nova_r2d_render = () => { assert.equal(mod.novaProjectTextures, undefined); return 0; };
      }
      const result = await host.startRuntime2D(args).catch(err => ({reason: err.message}));
      if (scenario === 'digest_abort') delete crypto.subtle.digest;
      assert.match(result.reason, new RegExp(({ ui_oom: 'wasm_oom', sprite: 'sprite_png_load_failed',
        png_oom: 'wasm_oom', png_path_oom: 'wasm_oom', png_init: 'game_init_failed', png_render: 'render_failed',
        png_tiles: 'render_failed',
        locale_oom: 'wasm_oom', locale_init: 'game_init_failed',
        vfx: 'vfx_json_load_failed', digest_abort: 'load_timeout', render: 'render_failed',
        busy_abort: 'load_timeout' })[scenario]));
      assert.equal(releases, 1);
      assert.equal(pending.size, 0);
      assert.equal(sharedLeases.size, 0);
      assert.equal(canvas.getContext, getContext);
      assert.equal(shutdowns, ['ui_oom', 'digest_abort', 'png_oom', 'png_path_oom', 'png_init',
                              'locale_oom', 'locale_init'].includes(scenario) ? 0 : 1);
      assert.equal(mod.novaProjectLocales, undefined);
      assert.equal(mod.novaLocaleFallbacks, undefined);
      if (scenario.startsWith('locale_')) {
        assert.equal(pngRequests, 1);
        assert.equal(initCalls, scenario === 'locale_oom' ? 0 : 1);
      }
      assert.equal(mod.novaProjectTextures, undefined);
      assert.equal(mod.novaProjectUiFiles, undefined);
      if (scenario.startsWith('png_')) {
        assert.equal(pngRequests, 2);
        assert.equal(initCalls, scenario.endsWith('_oom') ? 0 : 1);
        assert.equal(borrowedPathPtrs.length, initCalls * 3);
        for (const ptr of borrowedPathPtrs) assert.equal(pending.has(ptr), false);
      }
      assert.equal(registrations, 0);
      assert.equal(pendingFrames.size, 0);
      assert.equal(globalThis.__novaRuntime2D, undefined);
      if (scenario === 'render') assert.equal(listenerSignal.aborted, true);
    }
    const { mod } = makeFakeHostEnv();
    mod._nova_r2d_submit_level_read = (ptr, n) =>
      mod.novaOnAsyncReadSubmit(0, 1, 0, 2, 0, 3, 0, 4, mod.UTF8ToString(ptr), 0, n);
    let retired = 0;
    mod._nova_r2d_async_vfs_begin_write = () => 0;
    mod._nova_r2d_async_vfs_fail = () => { ++retired; return 0; };
    const retry = await host.startRuntime2D({ ...options, manifest: { artifacts: [entry] },
      fetchImpl: globalThis.fetch });
    assert.equal(retry.ok, true);
    const api = globalThis.__novaRuntime2D;
    assert.equal(api.contextRecoveryState().hasLoseContextExtension, false);
    const result = await Promise.race([
      api.loadLevelAsync({path: 'res://' + entry.path}),
      new Promise((_, reject) => setTimeout(() => reject(Error('retired ticket hung')), 1500).unref()),
    ]);
    assert.equal(result.staleDropped, true);
    assert.equal(retired, 1);
    mod._malloc = () => 0;
    assert.equal((await api.loadLevelAsync({path: 'res://' + entry.path})).reason, 'wasm_oom');
    api.shutdown();
    globalThis.fetch = originalFetch;
    console.log('NODE_HOST_ROLLBACK_OK');
    return;
  }
  if (process.argv[2] === 'dpr') {
    const canvas = document.getElementById('nova-canvas');
    let reads = 0, advances = 0, renders = 0, observer, cssWidth = 640;
    Object.defineProperties(canvas, {
      clientWidth: { get() { ++reads; return cssWidth; } },
      clientHeight: { get() { ++reads; return 384; } },
    });
    globalThis.getComputedStyle = () => { ++reads; return { getPropertyValue() { return '0px'; } }; };
    globalThis.ResizeObserver = class {
      constructor(cb) { observer = cb; }
      observe() {}
      disconnect() {}
    };
    globalThis.devicePixelRatio = 2;
    const surfaces = [];
    let failOnce = false;
    env.mod._nova_r2d_update_surface = (w, h, scale) => {
      surfaces.push([w, h, scale]);
      if (failOnce) { failOnce = false; return 0; }
      return 1;
    };
    env.mod._nova_r2d_advance_frame = () => { ++advances; return 1; };
    env.mod._nova_r2d_render = () => { ++renders; return 1; };
    const boot = await host.startRuntime2D(options);
    assert.equal(boot.ok, true);
    const api = globalThis.__novaRuntime2D;
    function tick() {
      assert.equal(pendingFrames.size, 1);
      const [id, cb] = pendingFrames.entries().next().value;
      pendingFrames.delete(id);
      cb(id * 16);
    }
    assert.deepEqual([canvas.width, canvas.height], [1280, 768]);
    const initialReads = reads;
    tick(); tick();
    assert.equal(reads, initialReads);
    globalThis.devicePixelRatio = 1;
    tick();
    assert.deepEqual(surfaces, [[640, 384, 1]]);
    assert.equal(renders, 2);
    assert.equal(advances, 2);
    // An explicit render scale must survive both steady polling and a delayed observer.
    api.updateSurface(960, 576, 1.5);
    observer([{ contentRect: { width: cssWidth, height: 384 } }]);
    const explicitReads = reads;
    tick(); tick();
    assert.equal(reads, explicitReads);
    assert.deepEqual([canvas.width, canvas.height], [960, 576]);
    assert.equal(surfaces.length, 2);
    // A failed automatic resize preserves the old drawing buffer and retries before simulation.
    failOnce = true;
    globalThis.devicePixelRatio = 2;
    tick();
    assert.deepEqual([canvas.width, canvas.height], [960, 576]);
    assert.equal(api.snapshot().awaitingFirstFrame, true);
    tick();
    assert.deepEqual(surfaces.slice(-2), [[1280, 768, 2], [1280, 768, 2]]);
    assert.equal(advances, 3);
    assert.equal(api.snapshot().awaitingFirstFrame, false);
    cssWidth = 768;
    observer([{ contentRect: { width: cssWidth, height: 384 } }]);
    tick();
    assert.deepEqual(surfaces.at(-1), [1536, 768, 2]);
    api.shutdown();
    console.log('NODE_HOST_DPR_OK');
    return;
  }
  const bootRes = await host.startRuntime2D(options);
  assert.equal(bootRes.ok, true);
  const api = globalThis.__novaRuntime2D;

  if (process.argv[2] === 'backpressure') {
    const deltas = [];
    const results = [2, 1, 1, 0];
    const redrawResults = [1, 2, 1, 1]; // resize, still busy, submitted, post-fault recovery
    let renders = 0;
    env.mod._nova_r2d_render = () => { ++renders; return redrawResults.shift(); };
    env.mod._nova_r2d_set_locale = env.mod._nova_r2d_update_surface = () => 1;
    env.mod._nova_r2d_advance_frame = dt => { deltas.push(dt); return results.shift(); };
    function tick(now) {
      assert.equal(pendingFrames.size, 1);
      const [id, cb] = pendingFrames.entries().next().value;
      pendingFrames.delete(id);
      cb(now);
    }
    // G15 requires a complete redraw of the committed frame after resize,
    // before the next simulation advance. Resize still must not render inline.
    api.resize(800, 480);
    assert.equal(api.snapshot().awaitingFirstFrame, true);
    assert.equal(renders, 0);
    tick(80);
    assert.equal(renders, 1);
    assert.deepEqual(deltas, []);
    assert.equal(api.snapshot().awaitingFirstFrame, false);
    renders = 0;
    api.setLocale('en-US');
    api.loadLevel(2);
    api.restart();
    assert.equal(renders, 0);
    tick(100);
    assert.equal(api.snapshot().gpuBackpressureFrames, 1);
    assert.deepEqual(deltas, [0]);
    tick(116);
    assert.equal(api.snapshot().gpuBackpressureFrames, 2);
    assert.equal(renders, 1);
    tick(135);
    assert.equal(renders, 2);
    assert.deepEqual(deltas, [0], 'redraw must not advance a possibly committed tick');
    tick(151);
    tick(170);
    assert.deepEqual(deltas, [0, 0.051, 0.019], 'the next advance receives wall time since the last advance once');
    assert.equal(api.snapshot().gpuBackpressureFrames, 2);
    assert.equal(renders, 2);
    renders = 0;
    // A hard failure must stop the loop even with identical diagnostic text.
    const originalRead = env.mod.UTF8ToString;
    env.mod.UTF8ToString = () => 'all frame slots in flight';
    const errors = [];
    const logError = console.error;
    console.error = (...args) => errors.push(args.join(' '));
    tick(186);
    env.mod.UTF8ToString = originalRead;
    console.error = logError;
    assert.equal(pendingFrames.size, 0);
    assert.match(errors[0], /advance_failed:all frame slots in flight/);
    assert.equal(api.snapshot().awaitingFirstFrame, true);
    assert.equal(api.contextRecoveryState().loopFaulted, true);
    results.push(1, 1);
    api.startLoop();
    api.startLoop();
    tick(500);
    assert.equal(renders, 1, 'first redraw uses committed state');
    assert.deepEqual(redrawResults, []);
    assert.equal(deltas.length, 4, 'failed advance is not replayed');
    tick(516);
    tick(532);
    assert.deepEqual(deltas.slice(-2), [0, 0.016]);
    assert.equal(api.contextRecoveryState().loopFaulted, false);
    api.stopLoop();
    assert.equal(pendingFrames.size, 0);
    console.log('NODE_HOST_BACKPRESSURE_OK');
    return;
  }

  // 1. Sprite out-of-order: issue A -> B, resolve B -> A. Only B reaches downstream!
  const pSprA = api.loadSpritePngUrl('sprite_a.png');
  const pSprB = api.loadSpritePngUrl('sprite_b.png');
  pendingFetches.get('sprite_b.png').resolve({
    ok: true,
    status: 200,
    async arrayBuffer() { return Uint8Array.from(Buffer.from('PNG_B')).buffer; },
  });
  const resSprB = await pSprB;
  assert.equal(resSprB.ok, true);
  assert.equal(resSprB.stale, false);
  assert.deepEqual(env.spriteCalls, ['PNG_B']);

  pendingFetches.get('sprite_a.png').resolve({
    ok: true,
    status: 200,
    async arrayBuffer() { return Uint8Array.from(Buffer.from('PNG_A_STALE')).buffer; },
  });
  const resSprA = await pSprA;
  assert.equal(resSprA.ok, false);
  assert.equal(resSprA.stale, true);
  assert.equal(resSprA.reason, 'stale_superseded');
  assert.deepEqual(env.spriteCalls, ['PNG_B']);

  // 2. Window out-of-order: issue A -> B for same windowId, resolve B -> A. Only B reaches downstream!
  const pWinA = api.pushUiWindowUrl('pause_menu', 'win_a.rml', 'modal');
  const pWinB = api.pushUiWindowUrl('pause_menu', 'win_b.rml', 'modal');
  pendingFetches.get('win_b.rml').resolve({
    ok: true,
    status: 200,
    async text() { return '<rml><body>WIN_B</body></rml>'; },
  });
  const resWinB = await pWinB;
  assert.equal(resWinB.ok, true);
  assert.equal(resWinB.stale, false);
  assert.equal(env.windowCalls.length, 1);
  assert.equal(env.windowCalls[0].rml, '<rml><body>WIN_B</body></rml>');

  pendingFetches.get('win_a.rml').resolve({
    ok: true,
    status: 200,
    async text() { return '<rml><body>WIN_A_STALE</body></rml>'; },
  });
  const resWinA = await pWinA;
  assert.equal(resWinA.ok, false);
  assert.equal(resWinA.stale, true);
  assert.equal(resWinA.reason, 'stale_superseded');
  assert.equal(env.windowCalls.length, 1);

  // 3. Closed window while async load is in flight: late response MUST NOT reopen closed window!
  const pWinClosed = api.pushUiWindowUrl('confirm_dlg', 'win_closed.rml', 'modal');
  api.closeUiWindow('confirm_dlg');
  pendingFetches.get('win_closed.rml').resolve({
    ok: true,
    status: 200,
    async text() { return '<rml><body>SHOULD_NOT_OPEN</body></rml>'; },
  });
  const resWinClosed = await pWinClosed;
  assert.equal(resWinClosed.ok, false);
  assert.equal(resWinClosed.stale, true);
  assert.equal(resWinClosed.reason, 'stale_target_closed');
  assert.equal(env.windowCalls.length, 1);

  // 4. World change (loadLevel / restart) invalidates in-flight sprite & window requests!
  const pSprOldWorld = api.loadSpritePngUrl('sprite_old_world.png');
  const pWinOldWorld = api.pushUiWindowUrl('hud_tip', 'win_old_world.rml', 'overlay');
  api.loadLevel(2, 'stage_02');
  pendingFetches.get('sprite_old_world.png').resolve({
    ok: true,
    status: 200,
    async arrayBuffer() { return Uint8Array.from(Buffer.from('PNG_OLD_WORLD')).buffer; },
  });
  pendingFetches.get('win_old_world.rml').resolve({
    ok: true,
    status: 200,
    async text() { return '<rml><body>OLD_WORLD</body></rml>'; },
  });
  const rSprOld = await pSprOldWorld;
  const rWinOld = await pWinOldWorld;
  assert.equal(rSprOld.stale, true);
  assert.equal(rSprOld.reason, 'stale_world_changed');
  assert.equal(rWinOld.stale, true);
  assert.equal(rWinOld.reason, 'stale_world_changed');
  assert.deepEqual(env.spriteCalls, ['PNG_B']);
  assert.equal(env.windowCalls.length, 1);

  // 5. Session shutdown invalidates in-flight requests and never touches downstream!
  const pSprAfterShut = api.loadSpritePngUrl('sprite_after_shut.png');
  const pWinAfterShut = api.pushUiWindowUrl('after_shut', 'win_after_shut.rml', 'modal');
  api.shutdown();
  pendingFetches.get('sprite_after_shut.png').resolve({
    ok: true,
    status: 200,
    async arrayBuffer() { return Uint8Array.from(Buffer.from('PNG_AFTER_SHUT')).buffer; },
  });
  pendingFetches.get('win_after_shut.rml').resolve({
    ok: true,
    status: 200,
    async text() { return '<rml><body>AFTER_SHUT</body></rml>'; },
  });
  const rSprShut = await pSprAfterShut;
  const rWinShut = await pWinAfterShut;
  assert.equal(rSprShut.ok, false);
  assert.equal(rSprShut.stale, true);
  assert.equal(rSprShut.reason, 'stale_session_closed');
  assert.equal(rWinShut.ok, false);
  assert.equal(rWinShut.stale, true);
  assert.equal(rWinShut.reason, 'stale_session_closed');
  assert.deepEqual(env.spriteCalls, ['PNG_B']);
  assert.equal(env.windowCalls.length, 1);

  console.log('NODE_HOST_P1_01_OK');
})().catch(err => { console.error(err); process.exit(1); });
"""
            proc = subprocess.run(
                ["node", "-e", node_script, str(out_dir), case],
                capture_output=True, text=True, encoding="utf-8", check=False, timeout=30,
            )
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            self.assertIn({"async": "NODE_HOST_P1_01_OK", "rollback": "NODE_HOST_ROLLBACK_OK",
                           "backpressure": "NODE_HOST_BACKPRESSURE_OK", "dpr": "NODE_HOST_DPR_OK"}[case], proc.stdout)

    def test_p1_05_concurrent_tabs_and_memory_fallback_crash_attribution(self):
        """P1-05: Concurrent live tabs produce 0 false crash attributions; dead/expired sessions attribute once."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            proj = _make_runtime2d_project(root / "p1_05_proj")
            out_dir = root / "dist_web"
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
                res = run_export_pipeline(
                    project_dir=proj,
                    target="web",
                    profile="release-2d-web-static",
                    web_script_profile="nano-aot",
                    out_dir=out_dir,
                    templates_root=REPO_ROOT / "templates",
                )
            self.assertTrue(res["ok"])
            node_script = r"""
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const out = process.argv[1];
const host = require(path.join(out, 'nova_web_host.js'));
const manifest = JSON.parse(fs.readFileSync(path.join(out, 'build-manifest.json'), 'utf8'));
const bundle = JSON.parse(fs.readFileSync(path.join(out, 'content/bootstrap.pak'), 'utf8'));

function makeMockStorage() {
  const map = new Map();
  return {
    get length() { return map.size; },
    key(i) { return Array.from(map.keys())[i] ?? null; },
    getItem(k) { return map.has(k) ? map.get(k) : null; },
    setItem(k, v) { map.set(String(k), String(v)); },
    removeItem(k) { map.delete(String(k)); },
    _map: map,
  };
}

function makeMockBroadcastChannelClass() {
  const channelsByName = new Map();
  return class MockBroadcastChannel {
    constructor(name) {
      this.name = name;
      this.onmessage = null;
      this._closed = false;
      if (!channelsByName.has(name)) channelsByName.set(name, new Set());
      channelsByName.get(name).add(this);
    }
    postMessage(data) {
      if (this._closed) return;
      const peers = channelsByName.get(this.name);
      if (!peers) return;
      for (const peer of peers) {
        if (peer !== this && !peer._closed && typeof peer.onmessage === 'function') {
          queueMicrotask(() => peer.onmessage({ data: structuredClone(data) }));
        }
      }
    }
    close() {
      this._closed = true;
      channelsByName.get(this.name)?.delete(this);
    }
  };
}

function makeMockIdb() {
  const tables = { markers: new Map(), dedup: new Map() };
  return {
    open() {
      const req = {};
      queueMicrotask(() => {
        req.result = {
          objectStoreNames: { contains: () => true },
          transaction() {
            const tx = {};
            tx.objectStore = name => ({
              getAll() {
                const r = {};
                queueMicrotask(() => { r.result = Array.from(tables[name].values()); r.onsuccess?.(); });
                return r;
              },
              get(key) {
                const r = {};
                queueMicrotask(() => { r.result = tables[name].get(key) || null; r.onsuccess?.(); });
                return r;
              },
              put(val) { tables[name].set(val.key, structuredClone(val)); },
              delete(key) { tables[name].delete(key); },
            });
            setTimeout(() => tx.oncomplete?.(), 0);
            return tx;
          },
        };
        req.onsuccess?.();
      });
      return req;
    },
  };
}

(async () => {
  // Part A: Memory fallback (no IndexedDB, no localStorage, no BroadcastChannel) with shared in-memory lease registry.
  let memNow = 10000;
  const memLeases = new Map();
  const memStoreBacking = { markers: new Map(), dedup: new Set() };
  const memReg1 = host.createActiveSessionRegistry({
    gameId: manifest.gameId,
    storageImpl: null,
    broadcastChannelImpl: null,
    sharedMemoryLeases: memLeases,
    leaseTtlMs: 10000,
    heartbeatMs: 60000,
    nowFn: () => memNow,
  });
  const memReg2 = host.createActiveSessionRegistry({
    gameId: manifest.gameId,
    storageImpl: null,
    broadcastChannelImpl: null,
    sharedMemoryLeases: memLeases,
    leaseTtlMs: 10000,
    heartbeatMs: 60000,
    nowFn: () => memNow,
  });
  const memReg3 = host.createActiveSessionRegistry({
    gameId: manifest.gameId,
    storageImpl: null,
    broadcastChannelImpl: null,
    sharedMemoryLeases: memLeases,
    leaseTtlMs: 10000,
    heartbeatMs: 60000,
    nowFn: () => memNow,
  });

  const memCrash1 = host.createSessionCrashStore({
    gameId: manifest.gameId,
    buildId: manifest.buildId,
    artifactDigest: 'mem_art',
    indexedDBImpl: null,
    sharedMemoryStore: memStoreBacking,
    activeSessionRegistry: memReg1,
  });
  memReg1.acquireLease('1001');
  const r1 = await memCrash1.reconcileAndBeginSession('1001');
  assert.equal(r1.attributed.length, 0);

  // Session 1 stays active while Session 2 boots -> ZERO false crash attribution!
  const memCrash2 = host.createSessionCrashStore({
    gameId: manifest.gameId,
    buildId: manifest.buildId,
    artifactDigest: 'mem_art',
    indexedDBImpl: null,
    sharedMemoryStore: memStoreBacking,
    activeSessionRegistry: memReg2,
  });
  memReg2.acquireLease('1002');
  const r2 = await memCrash2.reconcileAndBeginSession('1002');
  assert.equal(r2.attributed.length, 0, 'Active session 1 must NOT be misattributed when session 2 starts');

  // Session 1 dies abnormally (no endSessionCleanly, lease expires); Session 2 refreshes heartbeat and stays alive.
  memNow += 12000;
  memReg2.heartbeat('1002');
  const memCrash3 = host.createSessionCrashStore({
    gameId: manifest.gameId,
    buildId: manifest.buildId,
    artifactDigest: 'mem_art',
    indexedDBImpl: null,
    sharedMemoryStore: memStoreBacking,
    activeSessionRegistry: memReg3,
  });
  memReg3.acquireLease('1003');
  const r3 = await memCrash3.reconcileAndBeginSession('1003');
  assert.equal(r3.attributed.length, 1, 'Abnormal dead session 1 must be attributed exactly once');
  assert.equal(r3.attributed[0].kind, 'unclean_exit');
  assert.equal(r3.attributed[0].sessionId, '1001');

  // Session 4 boots while 2 & 3 remain alive -> 0 attributions (no duplicate for 1001, no false positives for 1002/1003).
  const memReg4 = host.createActiveSessionRegistry({
    gameId: manifest.gameId,
    storageImpl: null,
    broadcastChannelImpl: null,
    sharedMemoryLeases: memLeases,
    leaseTtlMs: 10000,
    heartbeatMs: 60000,
    nowFn: () => memNow,
  });
  const memCrash4 = host.createSessionCrashStore({
    gameId: manifest.gameId,
    buildId: manifest.buildId,
    artifactDigest: 'mem_art',
    indexedDBImpl: null,
    sharedMemoryStore: memStoreBacking,
    activeSessionRegistry: memReg4,
  });
  memReg4.acquireLease('1004');
  const r4 = await memCrash4.reconcileAndBeginSession('1004');
  assert.equal(r4.attributed.length, 0);

  memReg1.releaseLease('1001');
  memReg2.releaseLease('1002');
  memReg3.releaseLease('1003');
  memReg4.releaseLease('1004');

  // Part B: Full startRuntime2D multi-tab simulation (shared localStorage + BroadcastChannel + IndexedDB + pagehide/shutdown).
  let tabNow = 50000;
  const sharedStorage = makeMockStorage();
  const MockBC = makeMockBroadcastChannelClass();
  const sharedIdb = makeMockIdb();

  function makeTabDom() {
    const winListeners = new Map();
    const docListeners = new Map();
    const bind = map => ({
      addEventListener(type, fn, opts) {
        if (!map.has(type)) map.set(type, new Set());
        map.get(type).add(fn);
        opts?.signal?.addEventListener?.('abort', () => map.get(type)?.delete(fn), { once: true });
      },
      dispatch(type, ev = {}) {
        for (const fn of Array.from(map.get(type) || [])) fn(ev);
      },
    });
    const canvas = Object.assign(bind(new Map()), {
      width: 640,
      height: 384,
      getContext() { return null; },
      getBoundingClientRect() { return { left: 0, top: 0, width: 640, height: 384 }; },
    });
    const statusEl = { dataset: {}, textContent: '' };
    const win = bind(winListeners);
    const doc = Object.assign(bind(docListeners), {
      hidden: false,
      documentElement: {},
      getElementById(id) { return id === 'nova-canvas' ? canvas : (id === 'nova-status' ? statusEl : null); },
    });
    return { win, doc };
  }

  function makeTinyMod() {
    const strings = new Map([[16, JSON.stringify({ initialized: true, hudLevelUtf8: 'L1', hudScoreUtf8: '0', hudStatusUtf8: 'ok', simTick: 1, paused: false, webgl2: { isWebGL2: true } })], [32, ''], [48, JSON.stringify({ deviceClean: true })]]);
    return {
      HEAPU8: new Uint8Array(4096),
      lengthBytesUTF8(s) { return Buffer.byteLength(String(s), 'utf8'); },
      stringToUTF8() {},
      UTF8ToString(ptr) { return strings.get(ptr) || ''; },
      _malloc() { return 64; },
      _free() {},
      _nova_r2d_verify_runtime_abi() { return 1; },
      _nova_r2d_init() { return 1; },
      _nova_r2d_render() { return 1; },
      _nova_r2d_snapshot_json() { return 16; },
      _nova_r2d_last_error() { return 32; },
      _nova_r2d_set_suspend_reason() { return 1; },
      _nova_r2d_shutdown() { return 48; },
      _nova_r2d_feed_pointer_cancel() { return 1; },
    };
  }

  globalThis.requestAnimationFrame = () => 1;
  globalThis.cancelAnimationFrame = () => {};
  globalThis.createNovaRuntime2D = async () => makeTinyMod();

  async function bootSimulatedTab(nowGetter) {
    // Distinct tabs have independent module-level listener controllers.
    const hostFile = require.resolve(path.join(out, 'nova_web_host.js'));
    delete require.cache[hostFile];
    const host = require(hostFile);
    const dom = makeTabDom();
    globalThis.window = dom.win;
    globalThis.document = dom.doc;
    const reg = host.createActiveSessionRegistry({
      gameId: manifest.gameId,
      storageImpl: sharedStorage,
      broadcastChannelImpl: MockBC,
      sharedMemoryLeases: new Map(), // Separate per-tab JS heap!
      leaseTtlMs: 10000,
      heartbeatMs: 60000,
      probeTimeoutMs: 15,
      nowFn: nowGetter,
    });
    const store = host.createSessionCrashStore({
      gameId: manifest.gameId,
      buildId: manifest.buildId,
      artifactDigest: 'tab_art_v1',
      indexedDBImpl: sharedIdb,
    });
    const boot = await host.startRuntime2D({
      base: 'https://example.invalid/app/',
      manifest,
      bundle,
      wasmBytes: new Uint8Array([0, 97, 115, 109]),
      scriptUtf8: '',
      rmlUtf8: '<rml><body></body></rml>',
      rcssUtf8: 'body{}',
      zhHansUtf8: '',
      enUsUtf8: '',
      zhHantUtf8: '',
      spritePngBytes: null,
      vfxJsonUtf8: '',
      signal: new AbortController().signal,
      activeSessionRegistry: reg,
      crashStore: store,
    });
    assert.equal(boot.ok, true);
    return { api: globalThis.__novaRuntime2D, reg, dom };
  }

  // Tab 1 starts.
  const tab1 = await bootSimulatedTab(() => tabNow);
  assert.equal(tab1.api.crashAttribution.attributed.length, 0);

  // Tab 2 starts while Tab 1 is still active -> Tab 2 sees Tab 1 as active sibling, 0 false crash!
  const tab2 = await bootSimulatedTab(() => tabNow);
  assert.ok(tab2.api.activeSiblingSessions.includes(tab1.api.sessionId), 'Tab 2 must discover live Tab 1');
  assert.equal(tab2.api.crashAttribution.attributed.length, 0, 'Live Tab 1 must not be misattributed as crash');

  // Even if Tab 1's storage lease momentarily lags, BroadcastChannel ping/pong still discovers Tab 1!
  tabNow += 12000; // Storage lease expired for both, but Tab 1 & Tab 2 channels still reply pong!
  const tab2b = await bootSimulatedTab(() => tabNow);
  assert.ok(tab2b.api.activeSiblingSessions.includes(tab1.api.sessionId));
  assert.ok(tab2b.api.activeSiblingSessions.includes(tab2.api.sessionId));
  assert.equal(tab2b.api.crashAttribution.attributed.length, 0);
  tab2b.api.shutdown();

  // Now simulate Tab 1 crashing abnormally (no endSessionCleanly, no BroadcastChannel response, lease expired)
  // while Tab 2 stays alive.
  tab1.reg.releaseLease(tab1.api.sessionId);
  tab2.reg.heartbeat(tab2.api.sessionId);
  const tab3 = await bootSimulatedTab(() => tabNow);
  assert.equal(tab3.api.crashAttribution.attributed.length, 1, 'Crashed Tab 1 must be attributed once');
  assert.equal(tab3.api.crashAttribution.attributed[0].kind, 'unclean_exit');
  assert.equal(tab3.api.crashAttribution.attributed[0].sessionId, tab1.api.sessionId);
  assert.ok(tab3.api.activeSiblingSessions.includes(tab2.api.sessionId));

  // Tab 4 starts -> Tab 1 already deduplicated, Tab 2 & Tab 3 still active -> 0 attributions!
  const tab4 = await bootSimulatedTab(() => tabNow);
  assert.equal(tab4.api.crashAttribution.attributed.length, 0);

  // Clean shutdown releases leases and clears markers.
  tab2.api.shutdown();
  tab3.api.shutdown();
  tab4.api.shutdown();
  await new Promise(r => setTimeout(r, 20));
  const tab5 = await bootSimulatedTab(() => tabNow);
  assert.equal(tab5.api.crashAttribution.attributed.length, 0);
  tab5.api.shutdown();

  // Part C: A frozen page cannot answer pings or renew a timed lease. Reuse the
  // original session on restore without consuming another tab's crash evidence.
  const cached = await bootSimulatedTab(() => tabNow);
  const sid = cached.api.sessionId;
  for (let i = 0; i < 2; ++i) {
    cached.dom.win.dispatch('pagehide', { persisted: true });
    tabNow += 60000;
    const peer = await bootSimulatedTab(() => tabNow);
    assert.deepEqual(peer.api.crashAttribution.attributed, [], 'bfcache is not an unclean exit');
    cached.dom.win.dispatch('pageshow', { persisted: true });
    assert.equal(cached.reg.ownedSessionId, sid);
    assert.ok(peer.reg.listActiveSessions().has(sid), 'lease must be renewed on restore');
    const observer = await bootSimulatedTab(() => tabNow);
    assert.deepEqual(observer.api.crashAttribution.attributed, []);
    observer.api.shutdown();
    peer.api.shutdown();
  }
  // A genuine crash after resume must still have its original marker.
  cached.reg.releaseLease(sid);
  const recovered = await bootSimulatedTab(() => tabNow);
  assert.deepEqual(recovered.api.crashAttribution.attributed.map(r => [r.kind, r.sessionId]),
                   [['unclean_exit', sid]]);
  recovered.dom.win.dispatch('pagehide', { persisted: false });
  assert.equal(recovered.reg.ownedSessionId, null);
  const clean = await bootSimulatedTab(() => tabNow);
  assert.deepEqual(clean.api.crashAttribution.attributed, [], 'normal close must not leave an active marker');
  clean.dom.win.dispatch('error', { message: 'confirmed before navigation' });
  clean.dom.win.dispatch('pagehide', { persisted: true });
  clean.dom.win.dispatch('pageshow', { persisted: true });
  clean.dom.win.dispatch('pagehide', { persisted: false });
  const finalTab = await bootSimulatedTab(() => tabNow);
  assert.deepEqual(finalTab.api.crashAttribution.attributed.map(r => [r.kind, r.sessionId]),
                   [['confirmed_crash', clean.api.sessionId]]);
  finalTab.api.shutdown();

  console.log('NODE_HOST_P1_05_OK');
})().catch(err => { console.error(err); process.exit(1); });
"""
            proc = subprocess.run(
                ["node", "-e", node_script, str(out_dir)],
                capture_output=True, text=True, encoding="utf-8", check=False, timeout=30,
            )
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            self.assertIn("NODE_HOST_P1_05_OK", proc.stdout)

    def test_p1_04_frozen_field_schema_codegen_interpreter_and_nano_aot(self):
        """P1-04: Both interpreter & nano-aot templates emit frozen ScriptFieldSchemaDesc & real BindFieldSchema calls."""
        api_schema = {
            "schemaVersion": 1,
            "abi": {"major": 1, "minor": 0},
            "enums": [],
            "types": [
                {
                    "guid": "40961",
                    "name": "PlayerState",
                    "schemaVersion": 1,
                    "size": 24,
                    "alignment": 8,
                    "triviallyRelocatable": True,
                    "properties": [
                        {
                            "name": "step_counter",
                            "stableFieldId": "1",
                            "type": "Int64",
                            "exactTypeGuid": "101",
                            "flags": ["Readable", "Writable", "Save", "Observe"],
                            "defaultValue": {"type": "Int64", "value": "5"},
                        },
                        {
                            "name": "max_hp",
                            "stableFieldId": "2",
                            "type": "Int64",
                            "exactTypeGuid": "101",
                            "flags": ["Readable", "Observe"],
                            "defaultValue": {"type": "Int64", "value": "100"},
                        },
                    ],
                    "methods": [],
                    "signals": [],
                    "tombstoneFieldIds": ["99"],
                }
            ],
        }
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            proj = _make_runtime2d_project(root / "schema_proj", overrides={"apiSchema": api_schema})
            for profile, wsp in (
                ("release-2d-web-source", "interpreter"),
                ("release-2d-web-static", "nano-aot"),
            ):
                with self.subTest(profile=profile, web_script_profile=wsp):
                    out_dir = root / f"dist_{wsp}"
                    with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                          patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
                        res = run_export_pipeline(
                            project_dir=proj,
                            target="web",
                            profile=profile,
                            web_script_profile=wsp,
                            out_dir=out_dir,
                            templates_root=REPO_ROOT / "templates",
                        )
                    self.assertTrue(res["ok"])
                    boot = json.loads((out_dir / "content/bootstrap.pak").read_text(encoding="utf-8"))
                    sfs = boot["scriptFieldSchema"]
                    self.assertTrue(sfs["hasSchema"])
                    self.assertEqual(sfs["typeGuid"], 40961)
                    self.assertEqual(sfs["tombstoneFieldIds"], [99])
                    self.assertEqual(len(sfs["fields"]), 2)
                    self.assertFalse(sfs["fields"][0]["readOnly"])
                    self.assertTrue(sfs["fields"][1]["readOnly"])
                    self.assertEqual(sfs["fields"][1]["flags"] & (1 << 1), 0)

                    # Render actual C++ template files using the frozen schema template variables.
                    tpl_vars = {
                        "BUILD_ID": res["buildId"],
                        "GAME_ID": "com.indie.starfield",
                        "PROFILE": profile,
                        "SIMULATION_MODE_ENUM": "SimulationMode::ScriptDriven",
                        "API_SCHEMA_SHA256": res["apiSchemaSha256"],
                        "AOT_PROGRAM_ID": "com.indie.starfield:scripts/rules.das",
                        "AOT_PROGRAM_HASH": "a" * 64,
                        "APPLY_SCRIPT_LEVEL_ASSETS": "",
                        "APPLY_PROJECT_INPUT_MAP": "",
                        "PRESENTATION_SPINE_ENABLED": "0",
                        "PRESENTATION_SPINE_REQUIRED": "0",
                        "PRESENTATION_SPINE_OFFICIAL": "0",
                        **_frozen_locale_template_vars(out_dir, boot["deliveryAssets"]),
                        **build_frozen_field_schema_template_vars(sfs),
                    }
                    src_dir = root / f"cpp_{wsp}"
                    render_runtime2d_cpp_templates(
                        REPO_ROOT / "templates/web", src_dir, tpl_vars, web_script_profile=wsp
                    )
                    main_cpp = (src_dir / "main.cpp").read_text(encoding="utf-8")
                    self.assertIsNone(STL_FORBIDDEN_RE.search(main_cpp))
                    self.assertIn("kHasFrozenFieldSchema = true;", main_cpp)
                    self.assertIn("kFrozenFieldSchemaTypeGuid = 40961ULL;", main_cpp)
                    self.assertIn("kFrozenFieldSchemaFieldCount = 2u;", main_cpp)
                    self.assertIn("kFrozenFieldSchemaTombstoneCount = 1u;", main_cpp)
                    self.assertIn("{1ULL, 101ULL, 5LL, 43u}", main_cpp)
                    self.assertIn("{2ULL, 101ULL, 100LL, 9u}", main_cpp)
                    self.assertIn("99ULL", main_cpp)
                    self.assertIn("host.BindFieldSchema(frozenSchema)", main_cpp)
                    self.assertIn("host.BindFieldSchema(frozenSchema, StringView(kFrozenApiSchemaSha256))", main_cpp)
                    self.assertIn("BindFrozenFieldSchemaToHost(gScriptHost)", main_cpp)
                    self.assertIn("BindFrozenFieldSchemaToHost(gNanoAotHost)", main_cpp)
                    if wsp == "nano-aot":
                        nano_cpp = (src_dir / "runtime2d_nano_aot_host.cpp").read_text(encoding="utf-8")
                        nano_hpp = (src_dir / "runtime2d_nano_aot_host.hpp").read_text(encoding="utf-8")
                        self.assertIsNone(STL_FORBIDDEN_RE.search(nano_cpp))
                        self.assertIsNone(STL_FORBIDDEN_RE.search(nano_hpp))
                        self.assertIn("NanoAotScriptHost2D::BindFieldSchema(const ScriptFieldSchemaDesc&", nano_cpp)
                        self.assertIn("read-only script fieldId write rejected in Step", nano_cpp)
                        self.assertIn("tombstoned script fieldId rejected in Step", nano_cpp)

            # Incompatible field type (String cannot map to ScriptFieldKV[16]) must fail at Stage 3 & keep old output!
            baseline_dir = root / "dist_nano-aot"
            baseline_tree = _snapshot_tree(baseline_dir)
            bad_schema = json.loads(json.dumps(api_schema))
            bad_schema["types"][0]["properties"].append({
                "name": "nickname",
                "stableFieldId": "3",
                "type": "String",
                "exactTypeGuid": "201",
                "flags": ["Readable", "Writable"],
                "defaultValue": {"type": "String", "value": "hero"},
            })
            bad_proj = _make_runtime2d_project(root / "bad_type_proj", overrides={"apiSchema": bad_schema})
            with (patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"),
                  patch("nova_builder.pipeline._default_toolchain_env", return_value={})):
                with self.assertRaises(PipelineError) as ctx:
                    run_export_pipeline(
                        project_dir=bad_proj,
                        target="web",
                        profile="release-2d-web-static",
                        web_script_profile="nano-aot",
                        out_dir=baseline_dir,
                        templates_root=REPO_ROOT / "templates",
                    )
            self.assertEqual(ctx.exception.stage, "03_freeze_ids")
            self.assertEqual(ctx.exception.code, "incompatible_script_field_type")
            self.assertEqual(_snapshot_tree(baseline_dir), baseline_tree)

    def test_p1_04_nano_aot_host_emscripten_wasm_schema_contract(self):
        """P1-04: Isolated em++ compile + Nano AOT WASM real run proving tombstone/read-only/undeclared/incompatible rejection."""
        aot_das = b"""options gen2
require nova_runtime2d

[export]
def on_reset(var ctx: Runtime2DStepCtx) {
    set_field(ctx, 1l, 5l)
}

[export]
def on_step(var ctx: Runtime2DStepCtx) {
    if (secondary_pressed(ctx)) {
        set_field(ctx, 99l, 123l)
        return
    }
    if (jump_pressed(ctx)) {
        set_field(ctx, 2l, 999l)
        return
    }
    if (ui_action_clicked(ctx)) {
        set_field(ctx, 55l, 777l)
        return
    }
    let cur = get_field(ctx, 1l, 0l)
    let ro = get_field(ctx, 2l, 0l)
    if ("score {int(cur)}" == "score -1") {
        return
    }
    set_field(ctx, 1l, cur + 10l)
    add_score(ctx, int(ro))
}
"""
        harness_cpp = r"""
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "memory/allocator.hpp"
#include "runtime2d_nano_aot_host.hpp"

using namespace nova;
using namespace nova::runtime2d;
using namespace nova::web_r2d;

static bool FindField(const ScriptFieldKV* arr, uint32_t count, uint64_t id, int64_t& outVal) noexcept {
    for (uint32_t i = 0u; i < count; ++i) {
        if (arr[i].fieldId == id) {
            outVal = arr[i].value;
            return true;
        }
    }
    return false;
}

int main() {
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        NanoAotScriptHost2D host;
        if (host.Initialize(alloc).IsErr()) { printf("FAIL init\n"); return 1; }
        if (host.VerifyStaticProgramIdentity(StringView("PROG_ID"), StringView("API_SHA"), StringView("PROG_HASH")).IsErr()) {
            printf("FAIL identity\n"); return 2;
        }

        ScriptFieldSchemaDesc schema{};
        schema.typeGuid = 0xA001ULL;
        schema.fieldCount = 2u;
        schema.fields[0] = ScriptFieldDesc{1ULL, 0x101ULL, 5LL,
                                           ScriptFieldReadable | ScriptFieldWritable | ScriptFieldSave | ScriptFieldObserve};
        schema.fields[1] = ScriptFieldDesc{2ULL, 0x101ULL, 100LL,
                                           ScriptFieldReadable | ScriptFieldObserve}; // read-only
        schema.tombstoneCount = 1u;
        schema.tombstoneFieldIds[0] = 99ULL;

        // 1. Mismatched apiSchemaSha256 rejected
        if (host.BindFieldSchema(schema, StringView("0000000000000000000000000000000000000000000000000000000000000000")).Code() !=
            ErrorCode::IncompatibleContent) {
            printf("FAIL bad_api_sha\n"); return 3;
        }
        // 2. Valid schema binds cleanly
        if (host.BindFieldSchema(schema, StringView("API_SHA")).IsErr()) {
            printf("FAIL bind_ok\n"); return 4;
        }
        if (!host.HasBoundFieldSchema() || host.BoundTypeGuid() != 0xA001ULL) {
            printf("FAIL bound_meta\n"); return 5;
        }

        // 3. Normal Step reads schema defaults (field 1=5 -> 15, read-only field 2=100 -> scoreDelta=100)
        ScriptTickInput in{};
        ScriptTickOutput out{};
        in.simTick = 1u;
        if (host.Step(in, out).IsErr() || out.scoreDelta != 100) {
            printf("FAIL step1 score=%d\n", out.scoreDelta); return 6;
        }
        ScriptFieldKV exported[kMaxScriptFields]{};
        uint32_t count = 0u;
        int64_t val = 0;
        if (host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsErr() ||
            count != 1u || !FindField(exported, count, 1ULL, val) || val != 15LL) {
            printf("FAIL export1 count=%u val=%lld\n", count, static_cast<long long>(val)); return 7;
        }

        // 4. Tombstone write in Step rejected, state preserved
        in.simTick = 2u;
        in.secondaryPressed = true;
        if (host.Step(in, out).Code() != ErrorCode::IncompatibleContent || out.scoreDelta != 0) {
            printf("FAIL step_tombstone\n"); return 8;
        }
        in.secondaryPressed = false;
        char failure[256]{};
        const StringView diagnostic = host.LastDiagnostic();
        if (diagnostic.IsEmpty() || diagnostic.Size() >= sizeof(failure) || strcmp(diagnostic.Data(), "ok") == 0) {
            printf("FAIL missing step diagnostic\n"); return 31;
        }
        memcpy(failure, diagnostic.Data(), diagnostic.Size());
        if (host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsErr() ||
            count != 1u || !FindField(exported, count, 1ULL, val) || val != 15LL) {
            printf("FAIL state changed before rollback\n"); return 34;
        }
        if (host.ImportState(Span<const ScriptFieldKV>(exported, count)).IsErr() ||
            strcmp(host.LastDiagnostic().Data(), failure) != 0) {
            printf("FAIL lost step diagnostic on rollback\n"); return 32;
        }

        // 5. Read-only write in Step rejected, state preserved
        in.simTick = 3u;
        in.jumpPressed = true;
        if (host.Step(in, out).Code() != ErrorCode::IncompatibleContent || out.scoreDelta != 0) {
            printf("FAIL step_readonly\n"); return 9;
        }
        in.jumpPressed = false;

        // 6. Undeclared/old-version field write in Step rejected, state preserved
        in.simTick = 4u;
        in.uiActionClicked = true;
        if (host.Step(in, out).Code() != ErrorCode::IncompatibleContent || out.scoreDelta != 0) {
            printf("FAIL step_undeclared\n"); return 10;
        }
        in.uiActionClicked = false;

        // 7. ImportState rejects tombstone, read-only, and undeclared fields while keeping field 1 == 15
        const ScriptFieldKV badTomb[1] = {{99ULL, 1LL}};
        const ScriptFieldKV badRo[1] = {{2ULL, 999LL}};
        const ScriptFieldKV badOld[1] = {{55ULL, 1LL}};
        if (host.ImportState(Span<const ScriptFieldKV>(badTomb, 1u)).Code() != ErrorCode::IncompatibleContent) {
            printf("FAIL import_tomb\n"); return 11;
        }
        if (strstr(host.LastDiagnostic().Data(), "tombstoned script fieldId rejected in ImportState") == nullptr) {
            printf("FAIL missing import diagnostic\n"); return 33;
        }
        if (host.ImportState(Span<const ScriptFieldKV>(badRo, 1u)).Code() != ErrorCode::IncompatibleContent) {
            printf("FAIL import_ro\n"); return 12;
        }
        if (host.ImportState(Span<const ScriptFieldKV>(badOld, 1u)).Code() != ErrorCode::IncompatibleContent) {
            printf("FAIL import_old\n"); return 13;
        }
        if (host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsErr() ||
            count != 1u || !FindField(exported, count, 1ULL, val) || val != 15LL) {
            printf("FAIL preserved_state\n"); return 14;
        }

        // 8. Incompatible schema transitions rejected (exactTypeGuid change, TypeGUID change, tombstone reuse/drop, Save loss)
        ScriptFieldSchemaDesc badExact = schema;
        badExact.fields[0].exactTypeGuid = 0x102ULL;
        if (host.ValidateSchemaCompatibility(badExact).Code() != ErrorCode::IncompatibleContent) {
            printf("FAIL compat_exact\n"); return 15;
        }
        ScriptFieldSchemaDesc badType = schema;
        badType.typeGuid = 0xB002ULL;
        if (host.ValidateSchemaCompatibility(badType).Code() != ErrorCode::IncompatibleContent) {
            printf("FAIL compat_type\n"); return 16;
        }
        ScriptFieldSchemaDesc badReuse = schema;
        badReuse.fieldCount = 3u;
        badReuse.fields[2] = ScriptFieldDesc{99ULL, 0x101ULL, 0LL, ScriptFieldReadable | ScriptFieldWritable};
        if (host.ValidateSchemaCompatibility(badReuse).Code() != ErrorCode::IncompatibleContent) {
            printf("FAIL compat_reuse\n"); return 17;
        }
        ScriptFieldSchemaDesc badDrop = schema;
        badDrop.tombstoneCount = 0u;
        if (host.ValidateSchemaCompatibility(badDrop).Code() != ErrorCode::IncompatibleContent) {
            printf("FAIL compat_drop\n"); return 18;
        }
        ScriptFieldSchemaDesc badLoseSave = schema;
        badLoseSave.fields[0].flags = ScriptFieldReadable | ScriptFieldWritable | ScriptFieldObserve;
        if (host.ValidateSchemaCompatibility(badLoseSave).Code() != ErrorCode::IncompatibleContent) {
            printf("FAIL compat_save\n"); return 19;
        }

        // 9. Active host remains healthy after all rejections
        in.simTick = 5u;
        if (host.Step(in, out).IsErr() || out.scoreDelta != 100) {
            printf("FAIL recovery_step\n"); return 20;
        }
        if (host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsErr() ||
            count != 1u || !FindField(exported, count, 1ULL, val) || val != 25LL) {
            printf("FAIL recovery_val\n"); return 21;
        }
        // Interpolation writes to the vendor string allocator, outside HeapAllocator.
        // Keep this host alive across enough steps to overflow its initial chunk.
        const auto baseline = mallinfo().uordblks;
        for (uint32_t tick = 6u; tick < 16390u; ++tick) {
            in.simTick = tick;
            if (host.Step(in, out).IsErr() || out.scoreDelta != 100) {
                printf("FAIL temporary_step %u\n", tick); return 22;
            }
        }
        const auto live = mallinfo().uordblks;
        if (live > baseline + 4096) {
            printf("FAIL temporary_heap %u -> %u\n", unsigned(baseline), unsigned(live)); return 23;
        }
        if (host.ExportState(Span<ScriptFieldKV>(exported, kMaxScriptFields), count).IsErr() ||
            count != 1u || !FindField(exported, count, 1ULL, val) || val != 25LL + 16384LL * 10LL) {
            printf("FAIL temporary_state\n"); return 24;
        }
        host.Shutdown();
    }
    if (heap.ActiveCount() != 0u || heap.ActiveBytes() != 0u || heap.InvalidDeallocationCount() != 0u) {
        printf("FAIL leak\n"); return 22;
    }
    printf("NANO_AOT_SCHEMA_WASM_OK\n");
    return 0;
}
"""
        self._run_nano_schema_wasm(aot_das, harness_cpp)

    def test_nano_aot_wasm_schema_defaults_and_capacity(self):
        aot_das = b"""options gen2
require nova_runtime2d

[export]
def on_reset(var ctx: Runtime2DStepCtx) {
    set_field(ctx, 1l, get_field(ctx, 3l, 7l))
}

[export]
def on_step(var ctx: Runtime2DStepCtx) {
    if (jump_pressed(ctx)) {
        set_field(ctx, 2l, 9l)
        return
    }
    if (secondary_pressed(ctx)) {
        set_field(ctx, 2l, 0l)
        return
    }
    if (primary_pressed(ctx)) {
        set_field(ctx, 1l, 17l)
        return
    }
    if (ui_action_clicked(ctx)) {
        set_field(ctx, 17l, 23l)
    } else {
        add_score(ctx, int(get_field(ctx, 2l, 7l)))
        add_progress(ctx, int(get_field(ctx, 3l, 7l)))
        set_speed_mult(ctx, float(get_field(ctx, 99l, 7l)))
        if (get_field(ctx, 4l, 7l) == 0l) {
            request_next_level(ctx)
        }
    }
}
"""
        harness_cpp = r"""
#include <stdio.h>
#include "memory/allocator.hpp"
#include "runtime2d_nano_aot_host.hpp"

using namespace nova;
using namespace nova::runtime2d;
using namespace nova::web_r2d;

int main() {
    HeapAllocator heap;
    NanoAotScriptHost2D host;
    if (host.Initialize(heap.Context()).IsErr()) { return 1; }
    ScriptFieldSchemaDesc schema{};
    schema.typeGuid = 0xA001ULL;
    schema.fieldCount = kMaxScriptFields;
    for (uint32_t i = 0; i < kMaxScriptFields; ++i) {
        schema.fields[i] = ScriptFieldDesc{i + 1u, 0x101ULL, 0LL, ScriptFieldReadable | ScriptFieldWritable};
    }
    schema.fields[1].flags = ScriptFieldReadable;
    schema.fields[2].flags = ScriptFieldReadable;
    schema.fields[2].defaultValue = 42LL;
    if (host.BindFieldSchema(schema, StringView("API_SHA")).IsErr()) { return 2; }
    ScriptTickInput in{};
    ScriptTickOutput out{};
    if (host.Step(in, out).IsErr()) { return 3; }
    printf("ro0=%d ro42=%d writableZero=%d missing=%g\n", out.scoreDelta, out.progressDelta,
           out.requestLevelAdvance, static_cast<double>(out.speedMultiplier));
    if (out.scoreDelta != 0 || out.progressDelta != 42 || !out.requestLevelAdvance || out.speedMultiplier != 7.0f) {
        return 4;
    }
    ScriptFieldKV fields[kMaxScriptFields]{};
    uint32_t count = 0u;
    const auto snapshot = Span<ScriptFieldKV>(fields, kMaxScriptFields);
    if (host.ExportState(snapshot, count).IsErr() || count != 0u) { return 5; }
    in.jumpPressed = true;
    if (host.Step(in, out).Code() != ErrorCode::IncompatibleContent) { return 6; }
    in.jumpPressed = false;
    in.secondaryPressed = true;
    if (host.Step(in, out).Code() != ErrorCode::IncompatibleContent) { return 7; }
    if (host.ExportState(snapshot, count).IsErr() || count != 0u) { return 8; }
    if (host.Reset().IsErr() || host.ExportState(snapshot, count).IsErr() ||
        count != 1u || fields[0].fieldId != 1u || fields[0].value != 42) { return 9; }
    host.Shutdown();

    // Unbound state can fill all 16 slots. Reject the 17th, then overwrite an existing slot.
    NanoAotScriptHost2D full;
    if (full.Initialize(heap.Context()).IsErr()) { return 10; }
    for (uint32_t i = 0; i < kMaxScriptFields; ++i) {
        fields[i] = ScriptFieldKV{i + 1u, 1LL};
    }
    if (full.ImportState(Span<const ScriptFieldKV>(fields, kMaxScriptFields)).IsErr()) { return 11; }
    in = ScriptTickInput{};
    in.uiActionClicked = true;
    if (full.Step(in, out).Code() != ErrorCode::OutOfCapacity ||
        full.ExportState(snapshot, count).IsErr() || count != kMaxScriptFields || fields[0].value != 1) { return 12; }
    in.uiActionClicked = false;
    in.primaryPressed = true;
    if (full.Step(in, out).IsErr() || full.ExportState(snapshot, count).IsErr() ||
        count != kMaxScriptFields || fields[0].value != 17) { return 13; }
    full.Shutdown();
    printf("NANO_AOT_SCHEMA_WASM_OK\n");
    return 0;
}
"""
        self._run_nano_schema_wasm(aot_das, harness_cpp)

    def _run_nano_schema_wasm(self, aot_das: bytes, harness_cpp: str):
        env = toolchain_env(_default_toolchain_env())
        emxx = shutil.which("em++", path=env.get("PATH", ""))
        node = shutil.which("node", path=env.get("PATH", ""))
        if not emxx or not node:
            self.skipTest("em++ or node not available in environment")
        try:
            deps = _resolve_runtime2d_deps("web", env, enable_dascript=False, web_script_profile="nano-aot")
        except PipelineError as exc:
            self.skipTest(f"nano-aot dependencies unavailable: {exc}")

        api_sha = "11" * 32
        prog_id = "com.indie.schema:scripts/rules.das"
        prog_hash = sha256_hex(aot_das)

        harness_cpp = (
            harness_cpp.replace("PROG_ID", prog_id)
            .replace("API_SHA", api_sha)
            .replace("PROG_HASH", prog_hash)
        )

        with tempfile.TemporaryDirectory(prefix="nova_p1_04_wasm_") as tmp:
            root = Path(tmp)
            logs: list[str] = []
            aot_info = generate_runtime2d_nano_aot_cpp(
                root, aot_das, deps, REPO_ROOT / "templates", env, _run_tool_argv, logs
            )
            src_dir = root / "src"
            render_runtime2d_cpp_templates(
                REPO_ROOT / "templates/web",
                src_dir,
                {
                    "BUILD_ID": "nova-schema-test",
                    "GAME_ID": "com.indie.schema",
                    "PROFILE": "release-2d-web-static",
                    "SIMULATION_MODE_ENUM": "SimulationMode::ScriptDriven",
                    "API_SCHEMA_SHA256": api_sha,
                    "AOT_PROGRAM_ID": prog_id,
                    "AOT_PROGRAM_HASH": prog_hash,
                    "FROZEN_LOCALE_KEYS_INIT": "",
                    "FROZEN_LOCALE_BUFFER_BYTES": "1",
                    "APPLY_SCRIPT_LEVEL_ASSETS": "",
                    "APPLY_PROJECT_INPUT_MAP": "",
                    "PRESENTATION_SPINE_ENABLED": "0",
                    "PRESENTATION_SPINE_REQUIRED": "0",
                    "PRESENTATION_SPINE_OFFICIAL": "0",
                    **build_frozen_field_schema_template_vars({"hasSchema": False}),
                },
                web_script_profile="nano-aot",
            )
            harness_path = src_dir / "test_nano_aot_schema.cpp"
            harness_path.write_text(harness_cpp, encoding="utf-8", newline="\n")

            build_env = dict(env)
            if not build_env.get("EM_CACHE"):
                em_cache = root / "em_cache"
                em_cache.mkdir(parents=True, exist_ok=True)
                seed_cache = Path(emxx).resolve().parent / "cache"
                if seed_cache.is_dir():
                    shutil.copytree(seed_cache, em_cache, dirs_exist_ok=True, ignore=shutil.ignore_patterns("*.lock"))
                build_env["EM_CACHE"] = str(em_cache)

            inc_args = [
                f"-I{src_dir.as_posix()}",
                f"-I{(REPO_ROOT / 'engine/runtime_2d').as_posix()}",
                f"-I{(REPO_ROOT / 'engine/foundation').as_posix()}",
                f"-I{(REPO_ROOT / 'engine/camera').as_posix()}",
                f"-I{(REPO_ROOT / 'engine/camera/2d').as_posix()}",
                f"-I{(REPO_ROOT / 'engine/input').as_posix()}",
                f"-I{(REPO_ROOT / 'engine/rendering/rhi').as_posix()}",
            ]
            nano_sys_inc = [
                "-isystem", (deps["dascript"] / "nano/include").as_posix(),
                "-isystem", (deps["dascript"] / "include").as_posix(),
                "-isystem", aot_info["genDir"].as_posix(),
            ]
            obj_host = root / "nano_host.o"
            obj_gen = root / "rules_gen.o"
            obj_harness = root / "harness.o"
            out_js = root / "test_nano_aot_schema.js"

            compile_cmds = [
                [
                    emxx, "-std=c++20", "-Oz", "-Wall", "-Wextra", "-Werror",
                    "-fno-exceptions", "-fno-rtti", "-fno-strict-aliasing", "-fwrapv",
                    "-msimd128", "-mnontrapping-fptoint",
                    "-DDAS_NO_ASSERTIONS=1", "-DSIZE_OF_VOID_P=4", "-D_EMSCRIPTEN_VER=1",
                    *inc_args, *nano_sys_inc,
                    "-c", (src_dir / "runtime2d_nano_aot_host.cpp").as_posix(), "-o", obj_host.as_posix(),
                ],
                [
                    emxx, "-std=c++20", "-Oz", "-w",
                    "-fno-exceptions", "-fno-rtti", "-fno-strict-aliasing", "-fwrapv",
                    "-msimd128", "-mnontrapping-fptoint",
                    "-DDAS_NO_ASSERTIONS=1", "-DSIZE_OF_VOID_P=4", "-D_EMSCRIPTEN_VER=1",
                    *nano_sys_inc,
                    "-c", (aot_info["genDir"] / "nova_project_rules.das.cpp").as_posix(), "-o", obj_gen.as_posix(),
                ],
                [
                    emxx, "-std=c++20", "-Oz", "-Wall", "-Wextra", "-Werror",
                    "-fno-exceptions", "-fno-rtti",
                    *inc_args,
                    "-c", harness_path.as_posix(), "-o", obj_harness.as_posix(),
                ],
                [
                    emxx, "-Oz", "-sENVIRONMENT=node", "-sALLOW_MEMORY_GROWTH=1",
                    obj_host.as_posix(), obj_gen.as_posix(), obj_harness.as_posix(),
                    deps["das_nano_archive"].as_posix(),
                    "-o", out_js.as_posix(),
                ],
            ]
            for argv in compile_cmds:
                if argv[0].lower().endswith((".bat", ".cmd")):
                    argv = ["cmd", "/c", *argv]
                rc, text = _run_tool_argv(argv, cwd=root, env=build_env, timeout=180)
                self.assertEqual(rc, 0, f"Command failed: {argv}\n{text}")

            rc, text = _run_tool_argv([node, out_js.as_posix()], cwd=root, env=build_env, timeout=30)
            self.assertEqual(rc, 0, text)
            self.assertIn("NANO_AOT_SCHEMA_WASM_OK", text)


class Core01BuilderPipelineTests(unittest.TestCase):
    """CORE-01 end-to-end builder pipeline counterexample & fail-closed validation tests."""

    def test_core01_starter_2d_dual_export_012_vs_032_produces_distinct_deterministic_artifacts(self):
        from nova_builder.action_map import project_input_code
        from nova_builder.scaffold import scaffold_project

        with tempfile.TemporaryDirectory(prefix="nova_core01_builder_") as tmp:
            root = Path(tmp).resolve()
            self.assertFalse(root.is_relative_to(REPO_ROOT.resolve()))

            proj_012 = root / "game_dz012"
            proj_032 = root / "game_dz032"
            scaffold_project(proj_012, game_id="game_dz012", template="starter-2d")
            scaffold_project(proj_032, game_id="game_dz032", template="starter-2d")

            # Mutate ONLY move.analogCalibration.innerDeadzone from 0.12 to 0.32 in proj_032.
            actions_032_path = proj_032 / "input/actions.json"
            actions_032 = json.loads(actions_032_path.read_text(encoding="utf-8"))
            self.assertEqual(actions_032["contexts"][0]["actions"][0]["name"], "move")
            self.assertEqual(actions_032["contexts"][0]["actions"][0]["analogCalibration"]["innerDeadzone"], 0.12)
            actions_032["contexts"][0]["actions"][0]["analogCalibration"]["innerDeadzone"] = 0.32
            actions_032_path.write_text(json.dumps(actions_032, indent=2) + "\n", encoding="utf-8", newline="\n")

            dist_012_a = root / "dist_012_a"
            dist_012_b = root / "dist_012_b"
            dist_032 = root / "dist_032"

            def export_web(proj: Path, out_dir: Path) -> dict:
                with patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"):
                    return run_export_pipeline(
                        project_dir=proj,
                        target="web",
                        profile="release-2d-web-source",
                        out_dir=out_dir,
                        templates_root=REPO_ROOT / "templates",
                    )

            res_012_a = export_web(proj_012, dist_012_a)
            res_012_b = export_web(proj_012, dist_012_b)
            res_032 = export_web(proj_032, dist_032)

            self.assertTrue(res_012_a["ok"])
            self.assertTrue(res_012_b["ok"])
            self.assertTrue(res_032["ok"])

            # Validate manifests on disk.
            for out_dir in (dist_012_a, dist_012_b, dist_032):
                val = validate_manifest(out_dir / "build-manifest.json", strict_licenses=False)
                self.assertTrue(val["ok"], val["errors"])

            boot_012_a = json.loads((dist_012_a / "content/bootstrap.pak").read_text(encoding="utf-8"))
            boot_012_b = json.loads((dist_012_b / "content/bootstrap.pak").read_text(encoding="utf-8"))
            boot_032 = json.loads((dist_032 / "content/bootstrap.pak").read_text(encoding="utf-8"))
            man_012 = json.loads((dist_012_a / "build-manifest.json").read_text(encoding="utf-8"))
            man_032 = json.loads((dist_032 / "build-manifest.json").read_text(encoding="utf-8"))

            # Determinism: exporting 0.12 twice produces identical inputConfig & compiled C++ digest.
            self.assertEqual(boot_012_a["runtime2d"]["inputConfig"], boot_012_b["runtime2d"]["inputConfig"])
            self.assertEqual(
                boot_012_a["runtime2d"]["actionMapCompiledSha256"],
                boot_012_b["runtime2d"]["actionMapCompiledSha256"],
            )

            # Distinctness: 0.12 vs 0.32 MUST differ across bootstrap.pak, build-manifest.json, and digests.
            ic_012 = boot_012_a["runtime2d"]["inputConfig"]
            ic_032 = boot_032["runtime2d"]["inputConfig"]
            self.assertEqual(ic_012["actionAnalogCalibrations"][0]["config"]["innerDeadzone"], 0.12)
            self.assertEqual(ic_032["actionAnalogCalibrations"][0]["config"]["innerDeadzone"], 0.32)
            self.assertNotEqual(ic_012["compiledCppSha256"], ic_032["compiledCppSha256"])
            self.assertEqual(boot_012_a["runtime2d"]["actionMapCompiledSha256"], ic_012["compiledCppSha256"])
            self.assertEqual(boot_032["runtime2d"]["actionMapCompiledSha256"], ic_032["compiledCppSha256"])
            self.assertEqual(man_012["inputConfig"], ic_012)
            self.assertEqual(man_032["inputConfig"], ic_032)
            self.assertNotEqual(man_012["logicContentDigest"], man_032["logicContentDigest"])
            self.assertNotEqual(man_012["shellDigest"], man_032["shellDigest"])

            # Verify full profiles, global analogCalibration, and 64-bit dash_strike combo are exported losslessly.
            self.assertEqual([p["name"] for p in ic_012["profiles"]], ["default", "gamepad"])
            self.assertEqual(ic_012["analogCalibration"]["innerDeadzone"], 0.15)
            self.assertEqual(ic_012["combos"][0]["name"], "dash_strike")
            self.assertEqual(ic_012["combos"][0]["comboId"], "9337575035492887576")
            self.assertEqual(ic_012["combos"][0]["comboIdHex"], "0x8195bb05ae1bec18")
            self.assertTrue(ic_012["combos"][0]["consumeOnTrigger"])
            self.assertEqual(ic_012["combos"][0]["maxStepGapMs"], 120)

            # Render main.cpp for both exported packages and confirm 0.12f vs 0.32f land in C++ without silent drops.
            def render_main_cpp(out_dir: Path, boot: dict, manifest: dict, tag: str) -> str:
                assets = {
                    f"json:{boot['runtime2d']['actionMapJson']}": next(
                        a for a in manifest["artifacts"] if a["path"] == f"content/{boot['runtime2d']['actionMapJson']}"
                    )
                }
                input_cpp = project_input_code(out_dir, assets, boot["runtime2d"], "cfg")
                src_dir = root / f"cpp_{tag}"
                tpl_vars = {
                    "BUILD_ID": manifest["buildId"],
                    "GAME_ID": manifest["gameId"],
                    "PROFILE": manifest["profile"],
                    "SIMULATION_MODE_ENUM": "SimulationMode::ScriptDriven",
                    "API_SCHEMA_SHA256": manifest["apiSchemaSha256"],
                    "AOT_PROGRAM_ID": "",
                    "AOT_PROGRAM_HASH": "",
                    "APPLY_SCRIPT_LEVEL_ASSETS": "",
                    "APPLY_PROJECT_INPUT_MAP": input_cpp,
                    "PROJECT_INPUT_MAP_SHA256": boot["runtime2d"]["actionMapSha256"],
                    "PRESENTATION_SPINE_ENABLED": "0",
                    "PRESENTATION_SPINE_REQUIRED": "0",
                    "PRESENTATION_SPINE_OFFICIAL": "0",
                    **build_frozen_field_schema_template_vars({"hasSchema": False}),
                }
                render_runtime2d_cpp_templates(
                    REPO_ROOT / "templates/web", src_dir, tpl_vars, web_script_profile="interpreter"
                )
                return (src_dir / "main.cpp").read_text(encoding="utf-8")

            main_012 = render_main_cpp(dist_012_a, boot_012_a, man_012, "012")
            main_032 = render_main_cpp(dist_032, boot_032, man_032, "032")
            self.assertNotEqual(main_012, main_032)
            self.assertIn("{1ull, {0.12f, 0.94f, 0.0f, 1.5f, false, true}}", main_012)
            self.assertIn("{1ull, {0.32f, 0.94f, 0.0f, 1.5f, false, true}}", main_032)
            self.assertIn("9337575035492887576ull", main_012)
            self.assertIn("ProjectInputConfigDef projectInputConfig", main_012)
            self.assertNotIn("(void)projectAnalogCalibration;", main_012)

            # Guard: web_runtime.render_runtime2d_cpp_templates fails closed if input map code is dropped.
            with self.assertRaisesRegex(RuntimeError, "APPLY_PROJECT_INPUT_MAP"):
                render_runtime2d_cpp_templates(
                    REPO_ROOT / "templates/web",
                    root / "cpp_dropped",
                    {
                        "BUILD_ID": man_012["buildId"],
                        "GAME_ID": man_012["gameId"],
                        "PROFILE": man_012["profile"],
                        "SIMULATION_MODE_ENUM": "SimulationMode::ScriptDriven",
                        "API_SCHEMA_SHA256": man_012["apiSchemaSha256"],
                        "APPLY_SCRIPT_LEVEL_ASSETS": "",
                        "APPLY_PROJECT_INPUT_MAP": "",
                        "PROJECT_INPUT_MAP_SHA256": boot_012_a["runtime2d"]["actionMapSha256"],
                        "PRESENTATION_SPINE_ENABLED": "0",
                        "PRESENTATION_SPINE_REQUIRED": "0",
                        "PRESENTATION_SPINE_OFFICIAL": "0",
                        **build_frozen_field_schema_template_vars({"hasSchema": False}),
                    },
                    web_script_profile="interpreter",
                )

    def test_core01_invalid_deadzone_and_combo_fail_closed_in_check_and_export(self):
        from nova_builder.pipeline import run_project_check
        from nova_builder.scaffold import scaffold_project

        with tempfile.TemporaryDirectory(prefix="nova_core01_neg_") as tmp:
            root = Path(tmp).resolve()
            proj = root / "neg_input_game"
            scaffold_project(proj, game_id="neg_input_game", template="starter-2d")
            actions_path = proj / "input/actions.json"
            orig_text = actions_path.read_text(encoding="utf-8")

            bad_cases = [
                ("inner_ge_outer", lambda d: d["contexts"][0]["actions"][0]["analogCalibration"].update(innerDeadzone=0.96), "outerThreshold"),
                ("bad_outer_deadzone", lambda d: (
                    d["contexts"][0]["actions"][0]["analogCalibration"].pop("outerThreshold"),
                    d["contexts"][0]["actions"][0]["analogCalibration"].update(outerDeadzone=1.25),
                ), "outerDeadzone"),
                ("combo_gap_exceeds_total", lambda d: d["combos"][0].update(maxStepGapMs=500, maxTotalWindowMs=180), "maxStepGapMs"),
                ("combo_consume_non_bool", lambda d: d["combos"][0].update(consumeOnTrigger="yes"), "consumeOnTrigger"),
            ]

            for label, mutate, expected_hint in bad_cases:
                with self.subTest(case=label):
                    doc = json.loads(orig_text)
                    mutate(doc)
                    actions_path.write_text(json.dumps(doc, indent=2) + "\n", encoding="utf-8", newline="\n")

                    chk = run_project_check(proj)
                    self.assertFalse(chk["ok"])
                    diags = [d for d in chk["diagnostics"] if d["code"] == "invalid_action_map"]
                    self.assertEqual(len(diags), 1, chk["diagnostics"])
                    self.assertEqual(diags[0]["file"], "input/actions.json")
                    self.assertGreater(diags[0]["line"], 1)
                    self.assertIn(expected_hint, diags[0]["message"])

                    with self.assertRaises(PipelineError) as exc:
                        with patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"):
                            run_export_pipeline(
                                project_dir=proj,
                                target="web",
                                profile="release-2d-web-source",
                                out_dir=root / f"dist_{label}",
                                templates_root=REPO_ROOT / "templates",
                            )
                    self.assertEqual(exc.exception.stage, "04_cook_assets")
                    self.assertEqual(exc.exception.code, "invalid_runtime2d_assets")
                    self.assertIn(expected_hint, exc.exception.message)

            # Restoring valid actions.json recovers both check and export cleanly.
            actions_path.write_text(orig_text, encoding="utf-8", newline="\n")
            self.assertTrue(run_project_check(proj)["ok"])
            with patch("nova_builder.pipeline._probe_compiler_version", return_value="mocked"):
                ok_res = run_export_pipeline(
                    project_dir=proj,
                    target="web",
                    profile="release-2d-web-source",
                    out_dir=root / "dist_recovered",
                    templates_root=REPO_ROOT / "templates",
                )
            self.assertTrue(ok_res["ok"])


if __name__ == "__main__":
    unittest.main()
