"""N04 input checks without a device, SDK or private game project."""
from __future__ import annotations

import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import n04_evidence as n04


class EvidenceTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.targets = {
            label: {"buildId": label, "engineABI": 1, "schemaHash": "schema", "contentSha256": "same",
                    "toolchainLockSha256": None, "delivery": {"compiled": False}}
            for label in ("GLES3", "Vulkan", "WebGL2", "D3D12")
        }

    def test_scope_and_missing_evidence(self):
        report = n04.summarize(self.targets)
        self.assertEqual(report["notSupplied"], ["Metal"])
        self.assertFalse(report["releaseAccepted"])
        self.assertFalse(report["n04Accepted"])
        for term in ("device", "lock", "template"):
            self.assertTrue(any(term in line for line in report["gaps"]))
        args = [item for name in ("engine", "engine-inventory", "source", "inventory", "key")
                for item in ("--" + name, ".")]
        with patch.object(n04, "compare", return_value=report), patch("builtins.print"):
            self.assertEqual(n04.main(args), 2)
            self.assertEqual(n04.main(args + ["--packages-only"]), 0)

    def test_mixed_batch_or_duplicate_id(self):
        for key in ("engineABI", "schemaHash", "contentSha256", "buildId"):
            with self.subTest(key=key):
                rows = dict(self.targets)
                rows["D3D12"] = {**rows["D3D12"], key: "GLES3"}
                with self.assertRaises(ValueError):
                    n04.summarize(rows)

    def test_source_inventory_rejects_drift_and_duplicate_fields(self):
        game = self.root / "game"
        game.mkdir()
        script = game / "start.das"
        script.write_bytes(b"game")
        inventory = self.root / "files.json"
        inventory.write_text(json.dumps(n04.files(game)), encoding="utf-8")
        n04.freeze(game, inventory)
        script.write_bytes(b"other")
        with self.assertRaisesRegex(ValueError, "inventory"):
            n04.freeze(game, inventory)
        inventory.write_bytes(b'{"start.das":"a","start.das":"b"}')
        with self.assertRaisesRegex(ValueError, "duplicate"):
            n04.freeze(game, inventory)

    def test_both_trust_and_verification_are_required(self):
        key = self.root / "public.hex"
        key.write_bytes(b"af" * 32)
        checks = {"ok": True, "signatureVerified": True, "signingKeyTrusted": True}
        for field in checks:
            with self.subTest(field=field):
                result = {**checks, field: False, "errors": []}
                with patch.object(n04, "validate_manifest", return_value=result) as validate:
                    with self.assertRaisesRegex(ValueError, "signature"):
                        n04.verify_signature(self.root, key)
                    self.assertEqual(validate.call_args.kwargs["trusted_public_keys_hex"], {"af" * 32})

    def test_game_backend_and_program(self):
        runtime = dict(width=10, height=10, initialLevelId=0, initialSceneName="game",
                       initialLocale="en-US", atlasManifestJson="atlas")
        game = dict(gameId="demo", projectName="test", runtimeMode="runtime-2d")
        project = dict(**game, runtime2d=runtime, requiredProjectFiles=["start"], entryScript="start")
        common = dict(**game, profile="release-2d-mobile", buildId="first", apiSchemaSha256="api",
                      staticProgramManifest=dict(programId="demo:start", programHash="abc", apiSchemaSha256="api"))
        caps = dict(target="android", profile=common["profile"], gpuBackend="GLES3", abis=["arm64-v8a"])
        manifest = dict(**common, target="android", capabilityTable=caps, scriptBackend="dascript_nano_aot")
        source = {"start": "abc"}
        bootstrap = dict(**common, sources=source, bundleId="bootstrap", runtime2d=dict(
            **runtime, entryScript="start", scriptBackend=manifest["scriptBackend"],
            aotScriptSource=dict(path="start", sha256="abc")))
        n04.identity("GLES3", manifest, bootstrap, project, source, "api")
        with self.assertRaisesRegex(ValueError, "target"):
            n04.identity("Vulkan", manifest, bootstrap, project, source, "api")
        for field, message in (("gameId", "project"), ("staticProgramManifest", "program"),
                               ("sources", "source map"), ("buildId", "bootstrap")):
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, message):
                n04.identity("GLES3", manifest, {**bootstrap, field: "other"}, project, source, "api")

    def test_regenerated_native_metadata_cannot_swap_backend(self):
        code = self.root / "native_package.cpp"
        code.write_bytes(b"test")
        descriptor = self.root / "native_package.json"
        doc = dict(target="android", buildId="first", backend="GLES3", files=n04.files(self.root),
                   program="abc", prewarm="shader", nvsh="binary")
        descriptor.write_text(json.dumps(doc), encoding="utf-8")
        manifest = dict(target="android", buildId="first", nativePackageSha256=n04.digest(descriptor),
                        staticProgramManifest=dict(programHash="abc"), prewarmManifest=dict(sha256="shader"))
        artifacts = {"file.nvsh": "binary"}
        n04.generated(self.root, "GLES3", manifest, artifacts)
        with self.assertRaisesRegex(ValueError, "descriptor mismatch"):
            n04.generated(self.root, "Vulkan", manifest, artifacts)
        code.write_bytes(b"altered")
        with self.assertRaisesRegex(ValueError, "generated files"):
            n04.generated(self.root, "GLES3", manifest, artifacts)

    def test_subpackage_rehashed_but_from_another_build(self):
        path = self.root / "second.pak"
        path.write_bytes(b'{"buildId":"another","bundleId":"second","assets":["asset"]}')
        project = {"subpackages": [dict(name="second", dependencies=["bootstrap"], assets=["asset"])]}
        sha = n04.digest(path)
        manifest = {"buildId": "first", "subpackages": {
            "bootstrap": dict(root="content/bootstrap.pak"),
            "second": dict(root=path.name, sha256=sha, dependencies=["bootstrap"])}}
        with self.assertRaisesRegex(ValueError, "subpackage mismatch"):
            n04.subpackages(self.root, manifest, project, {path.name: sha})

    def test_swapped_locale(self):
        delivery = {"localeEnUs": dict(path="wrong", sha256="other")}
        with self.assertRaisesRegex(ValueError, "delivery mismatch"):
            n04.check_assets({}, {"deliveryAssets": delivery}, {"locales": {"en-US": "en.csv"}},
                             {"en.csv": "source"}, {"wrong": "other"})


if __name__ == "__main__":
    unittest.main()
