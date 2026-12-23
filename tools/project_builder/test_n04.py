"""N04 input checks without a device, SDK or private game project."""
from __future__ import annotations

import hashlib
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

    def spine_fixture(self):
        raw = b"SPN1sample"
        payload = b"NBL1" + raw
        guid = "0000000000000023"
        sha = hashlib.sha256(raw).hexdigest()
        sig = hashlib.sha256(payload).digest()
        binary = n04._NPAC_HEADER.pack(b"NPAC", 1, 0, 0, 1, 0, 1, 0, 0)
        binary += n04._NPAC_RECORD.pack(35, 0, 8, 1, 1, 0, len(payload), 0, 0, 0, sig) + bytes(4)
        for name, data in (("catalog", binary), ("payload", payload), ("raw", raw)):
            (self.root / name).write_bytes(data)
        source = dict(assets=[dict(guid=guid, kind="Spine", path="hero.spn1")])
        catalog = dict(spineEnabled=True, catalogPath="catalog", payloadPath="payload")
        record = dict(guid=guid, kind=8, variant=0, bodyVersion=1, contentVersion=1, dependencies=[],
                      payloadOffset=0, payloadBytes=len(payload), sha256=sig.hex())
        cooked = dict(sourcePath="hero.spn1", cookedPath="raw", sha256=sha, size=len(raw), type="Blob", format="RAW")
        return dict(root=self.root, source=source, catalog=catalog, info=dict(records=[record]),
                    expected={"hero.spn1": sha}, cooked=[cooked], artifacts={"raw": sha})

    def test_spine_requires_both_cooked_and_npac_source(self):
        data = self.spine_fixture()
        self.assertEqual(n04.spine_sources(**data), {"hero.spn1"})
        for name in ("payload", "raw"):
            data = self.spine_fixture()
            file = self.root / name
            file.write_bytes(file.read_bytes()[:-1] + b"X")
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "Spine payload"):
                n04.spine_sources(**data)
        for field, value in (("guid", "0000000000000033"), ("path", "other.spn1"), ("kind", "Effect"),
                             ("dependencies", ["0000000000000001"])):
            data = self.spine_fixture()
            data["source"]["assets"][0][field] = value
            with self.subTest(field=field), self.assertRaises(ValueError):
                n04.spine_sources(**data)

    def test_spine_records_cannot_be_missing_duplicated_or_redirected(self):
        for group in ("assets", "records", "cooked"):
            for n in (0, 2):
                data = self.spine_fixture()
                seq = {"assets": data["source"]["assets"], "records": data["info"]["records"],
                       "cooked": data["cooked"]}[group]
                seq *= n
                with self.subTest(group=group, n=n), self.assertRaises(ValueError):
                    n04.spine_sources(**data)
        data = self.spine_fixture()
        data["info"]["records"][0]["payloadOffset"] = 1
        with self.assertRaisesRegex(ValueError, "NPAC record mismatch"):
            n04.spine_sources(**data)
        with self.assertRaisesRegex(ValueError, "missing asset"):
            n04.check_assets({}, {"deliveryAssets": {}}, {"locales": {}},
                             {"missing.json": "x", **data["expected"]}, {}, {"hero.spn1"})

    def test_catalog_profile_identity_and_effect_content(self):
        def compare(backend, content, override=None):
            profile = "android_" + backend.lower()
            sidecar = dict(profile=override or profile, buildId="id", records=[dict(kind=6, sha256=content)])
            path = self.root / "manifest"
            path.write_text(json.dumps(sidecar), encoding="utf8")
            catalog = dict(profile=profile, buildId="id", manifestPath="manifest", manifestSha256=n04.digest(path),
                           catalogPath="catalog", catalogSha256="a", payloadPath="payload", payloadSha256="b")
            manifest = dict(target="android", capabilityTable=dict(gpuBackend=backend), presentationCatalog=catalog,
                            cookedBundle=dict(assets=[]))
            common, only = n04.common_presentation(
                self.root, manifest, {"presentationCatalog": catalog}, {"presentationCatalog": {"enabled": True}},
                {}, {"manifest": n04.digest(path), "catalog": "a", "payload": "b"}, self.root)
            self.assertFalse(only)
            self.targets[backend]["contentSha256"] = n04.fingerprint(common)
            return self.targets[backend]

        a = compare("GLES3", "first")
        b = compare("Vulkan", "first")
        self.assertEqual(a["contentSha256"], b["contentSha256"])
        with self.assertRaisesRegex(ValueError, "catalog identity"):
            compare("Vulkan", "first", "android_gles3")
        b = compare("Vulkan", "second")
        with self.assertRaisesRegex(ValueError, "cross-target mismatch: contentSha256"):
            n04.summarize({"GLES3": a, "Vulkan": b})

    def test_presentation_profile_recomputed_from_project(self):
        project = {"presentationProfile": {"profileTier": "common-subset"}}
        manifest = dict(target="android", profile="release-2d-mobile", capabilityTable=dict(gpuBackend="Vulkan"),
                        enabledModules=[], thirdPartyLicenses=[])
        profile = n04.resolve_presentation_profile(project, target="android", profile_name=manifest["profile"],
                                                   gpu_backend="Vulkan", enabled_modules=[], third_party_licenses=[],
                                                   engine_root=self.root)
        manifest["presentationProfile"] = profile
        bootstrap = dict(presentationProfile=profile)
        n04.common_presentation(self.root, manifest, bootstrap, project, {}, {}, self.root)
        profile["profileTier"] = "enhanced"
        with self.assertRaisesRegex(ValueError, "presentation profile mismatch"):
            n04.common_presentation(self.root, manifest, bootstrap, project, {}, {}, self.root)

    def test_project_catalog_and_template_must_reproduce_signed_build_id(self):
        # Preserve the original producer's canonical seed, independent of the helper.
        from copy import deepcopy

        root = self.root / "external templates"
        (root / "android").mkdir(parents=True)
        template = root / "android" / "loader"
        template.write_bytes(b"original")
        assets = [
            {"path": "page0.png", "kind": "Texture", "guid": "0000000000000021"},
            {"path": "page1.png", "kind": "Texture", "guid": "0000000000000022"},
            {"path": "effect.json", "kind": "Effect", "guid": "0000000000000033"},
        ]
        catalog = {"assets": assets, "roots": [assets[2]["guid"]]}
        source = {item["path"]: hashlib.sha256(item["path"].encode()).hexdigest() for item in assets}
        project = {"projectName": "G", "gameId": "game", "runtimeMode": "runtime-2d", "runtime2d": {},
                   "simulationMode": "script-driven", "requiredProjectFiles": list(source),
                   "presentationCatalog": catalog}
        manifest = {"target": "android", "profile": "release-2d-mobile", "delivery": {"compiled": False},
                    "capabilityTable": {"gpuBackend": "GLES3", "abis": ["arm64-v8a"], "policyVersion": "v1"},
                    "featureHash": "f", "apiSchemaSha256": "a", "nativePackageSha256": "n"}
        seed = {"projectName": "G", "gameId": "game", "target": "android", "profile": "release-2d-mobile",
                "backendType": "GLES3", "abis": ["arm64-v8a"], "compileNative": False,
                "nativeBuildInputs": True, "templateDigest": n04._compute_template_fingerprint(root, "android"),
                "presentationCatalog": catalog, "runtimeMode": "runtime-2d", "apiSchemaSha256": "a",
                "schemaHash": hashlib.sha256(n04.canonical_json_bytes({"assetSchema": 1})).hexdigest(),
                "featureHash": "f", "sources": source, "runtime2d": {}, "simulationMode": "script-driven",
                "policyVersion": "v1"}
        manifest["buildId"] = "nova-" + hashlib.sha256(n04.canonical_json_bytes(seed)).hexdigest()[:16]
        n04.verify_build_id(manifest, project, source, root)
        for mutation in ("roots", "row", "paths", "guid"):
            changed = deepcopy(catalog)
            rows = changed["assets"]
            if mutation == "roots":
                changed["roots"] = []
            if mutation == "row":
                rows.pop()
                changed["roots"] = []
            if mutation == "paths":
                rows[0]["path"], rows[1]["path"] = rows[1]["path"], rows[0]["path"]
            if mutation == "guid":
                rows[2]["guid"] = changed["roots"][0] = "0000000000000044"
            with self.subTest(mutation=mutation), self.assertRaisesRegex(ValueError, "build inputs mismatch"):
                n04.verify_build_id(manifest, {**project, "presentationCatalog": changed}, source, root)
        template.write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "build inputs mismatch"):
            n04.verify_build_id(manifest, project, source, root)
        with self.assertRaisesRegex(ValueError, "missing templates"):
            n04.verify_build_id(manifest, project, source, self.root / "absent")


    def test_swapped_locale(self):
        delivery = {"localeEnUs": dict(path="wrong", sha256="other")}
        with self.assertRaisesRegex(ValueError, "delivery mismatch"):
            n04.check_assets({}, {"deliveryAssets": delivery}, {"locales": {"en-US": "en.csv"}},
                             {"en.csv": "source"}, {"wrong": "other"})


if __name__ == "__main__":
    unittest.main()
