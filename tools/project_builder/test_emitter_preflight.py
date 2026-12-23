"""Contract tests for the runtime-2d single-emitter preflight."""
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import nova_build
from nova_builder.crypto import sha256_hex
from nova_builder.pipeline import PipelineError, _cook_runtime2d_assets, _validate_emitter_textures, _validate_vfx_emitter
from test_runtime2d_builder import _make_runtime2d_project, _pixel_png, _snapshot_tree


class EmitterPreflightTests(unittest.TestCase):
    def test_accept_frozen_bytes_and_explicit_path_over_env(self):
        source = b'{"schema":1}\n'

        def validate(argv, *, cwd, env, timeout):
            self.assertEqual(argv, [str(Path(__file__).resolve()), "validate-emitter", "emitter.json"])
            self.assertEqual((cwd / argv[2]).read_bytes(), source)
            self.assertGreater(timeout, 0)
            return 0, json.dumps(dict(ok=True, kind="vfx-emitter", sourceSha256=sha256_hex(source)))

        with patch("nova_builder.pipeline._run_tool_argv", side_effect=validate) as run:
            _validate_vfx_emitter("喷雾.json", source, Path(__file__), {"NOVA_VFX_COOK_CLI": "missing-tool"})
            _validate_vfx_emitter("spray.json", source, None, {"NOVA_VFX_COOK_CLI": __file__})
        self.assertEqual(run.call_count, 2)
        for call in run.call_args_list:
            self.assertFalse(call.kwargs["cwd"].exists())

    def test_missing_old_or_broken_tool_and_mixed_receipts(self):
        for env in ({}, {"NOVA_VFX_COOK_CLI": "missing-tool"}):
            with self.assertRaises(PipelineError) as failure:
                _validate_vfx_emitter("spray.json", b"{}", None, env)
            self.assertEqual(failure.exception.code, "missing_effect_compiler_tool")
        for result in ((2, "unknown command"), (0, "invalid JSON"), (0, "[]"),
                       (0, json.dumps(dict(ok=True, sourceSha256=sha256_hex(b"{}"), kind="material"))),
                       (0, json.dumps(dict(ok=True, sourceSha256=sha256_hex(b"other"), kind="vfx-emitter"))),
                       OSError("cannot start"), subprocess.TimeoutExpired("validate-emitter", 30)):
            with (self.subTest(result=result), patch("nova_builder.pipeline._run_tool_argv", side_effect=[result]),
                  self.assertRaises(PipelineError) as failure):
                _validate_vfx_emitter("spray.json", b"{}", Path(__file__), {})
            self.assertEqual(failure.exception.stage, "04_cook_assets")
            self.assertEqual(failure.exception.code, "vfx_emitter_tool_failed")

    def test_aliases_and_project_atlas_ambiguity(self):
        exact = "图" * 19 + "ok.png"
        self.assertEqual(len(exact.encode()), 63)
        atlas = {"textures": [{"path": exact, "textureAssetId": 7},
                              {"path": "shared.png", "textureAssetId": 8},
                              {"path": "shared.png", "textureAssetId": 9}]}
        for key in ("", "white", "particle", "trail", "sprite", "tex/white", "tex/particle",
                    "tex/trail", "tex/sprite", exact):
            _validate_emitter_textures("v.json", {"textureKey": key}, atlas)
            _validate_emitter_textures("v.json", {"outputs": [{"textureKey": key}]}, atlas)
        for key in (None, 1, "tex/Particle", "missing.png", "shared.png", "x" + exact, "tex/white\0"):
            with self.subTest(key=key), self.assertRaisesRegex(PipelineError, r"outputs\[1\].textureKey"):
                _validate_emitter_textures("v.json", {"outputs": [{}, {"textureKey": key}]}, atlas)
        with self.assertRaises(PipelineError):
            _validate_emitter_textures("v.json", {"textureKey": exact}, None)

    def test_only_declared_emitters_need_a_tool_and_only_referenced_paths_must_be_unique(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            project = _make_runtime2d_project(root / "project")
            config = json.loads((project / "nova.project.json").read_bytes())
            png = _pixel_png()
            (project / "shared.png").write_bytes(png)
            (project / "atlas.json").write_text(json.dumps({
                "schemaVersion": 1, "textures": [
                    dict(path="shared.png", width=1, height=1, textureAssetId=uid) for uid in (101, 102)
                ]}), encoding="utf-8")
            config.setdefault("runtime2d", {})["atlasManifestJson"] = "atlas.json"
            config["requiredProjectFiles"].extend(["shared.png", "atlas.json", "spray.json"])
            deps = {name: project / name for name in config["requiredProjectFiles"]}

            def cook():
                hashes = {name: sha256_hex(path.read_bytes()) for name, path in deps.items()}
                return _cook_runtime2d_assets(config, deps, hashes, root / "out" / "content",
                                              dynamic_script_allowed=True, env={})

            source = project / "spray.json"
            source.write_text('{"textureKey":"shared.png"}', encoding="utf-8")
            with patch("nova_builder.pipeline._run_tool_argv") as run:
                self.assertNotIn("vfxJson", cook()[1])
                config["vfxJson"] = "spray.json"
                with self.assertRaisesRegex(PipelineError, "multiple atlas IDs"):
                    cook()
                source.write_text('{"textureKey":"white"}', encoding="utf-8")
                with self.assertRaisesRegex(PipelineError, "missing_effect_compiler_tool"):
                    cook()
                source.write_bytes(b'{"schema":1}' + b" " * (256 * 1024))
                with self.assertRaisesRegex(PipelineError, "256 KiB"):
                    cook()
                run.assert_not_called()

    @unittest.skipUnless(os.environ.get("NOVA_VFX_COOK_CLI"), "requires the native P12 CLI")
    def test_live_loader_and_atomic_rejection(self):
        cli = Path(os.environ["NOVA_VFX_COOK_CLI"])
        original = dict(schema=1, name="modal_spark", emitterId=501, maxParticles=16)
        good = dict(original, lifetimeMin=0.25, lifetimeMax=0.5)
        _validate_vfx_emitter("modal.json", json.dumps(good).encode(), cli, {})
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            project = _make_runtime2d_project(root / "project")
            config = project / "nova.project.json"
            obj = json.loads(config.read_bytes())
            obj.setdefault("runtime2d", {})["vfxJson"] = "spray.json"
            obj["requiredProjectFiles"].append("spray.json")
            config.write_text(json.dumps(obj), encoding="utf-8")
            out = root / "out"
            args = ["export", "--project", str(project), "--target", "web",
                    "--profile", "release-2d-web-source", "--runtime-mode", "runtime-2d",
                    "--out", str(out), "--effect-compiler", str(cli)]
            source = project / "spray.json"
            valid = dict(good, initialSizeMin=[4, 4], initialSizeMax=[9, 9],
                         outputs=[dict(type="canvas_quad", textureKey="particle")])
            source.write_text(json.dumps(valid), encoding="utf-8")
            with patch("sys.stdout", io.StringIO()):
                self.assertEqual(nova_build.main(args), 0)
            self.assertEqual((out / "content/data/vfx_emitter.json").read_bytes(), source.read_bytes())
            before = _snapshot_tree(out)
            for invalid, marker in (
                (dict(valid, initialSizeMin=4, initialSizeMax=9), "expected '['"),
                (dict(valid, initialSizeMax=9), "expected '['"),
                (original, "lifetimeMin"),
                (dict(valid, materialKey="mat"), "specify either outputs"),
                (dict(valid, outputs=[dict(type="canvas_quad", textureKey="unlisted.png")]), "textureKey"),
            ):
                source.write_text(json.dumps(invalid), encoding="utf-8")
                with self.subTest(marker=marker), patch("sys.stderr", new_callable=io.StringIO) as stderr:
                    self.assertEqual(nova_build.main(args), 2)
                    error = json.loads(stderr.getvalue())
                    self.assertEqual(error["stage"], "04_cook_assets")
                    self.assertEqual(error["code"], "invalid_runtime2d_assets")
                    self.assertIn(marker, error["message"])
                    self.assertEqual(_snapshot_tree(out), before)
