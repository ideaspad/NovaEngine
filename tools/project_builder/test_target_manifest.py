"""N00 package identity and artifact closure checks. Uses no device or compiler."""
from __future__ import annotations

import copy
from pathlib import Path
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from nova_builder.crypto import sha256_hex
from nova_builder.manifest import canonical_json_bytes, compute_separate_digests, validate_manifest
from nova_builder.prewarm_v2 import build_default_builtin_prewarm_v2, canonical_json_v2_bytes
from nova_builder.profiles import resolve_feature_profile
from test_native_prewarm import LOCK, METAL_PATH, metal_manifest, metal_wire


class TargetManifestTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.path = self.root / "build-manifest.json"

    def package(self, target, backend, profile="release-2d-mobile", *, shaders=False):
        resolved = resolve_feature_profile(target, profile, {}, backend=backend)
        self.manifest = {
            "schemaVersion": 1, "engineABI": 1, "buildId": "nova-n00-test", "projectName": "test",
            "target": target, "profile": profile, "capabilityTable": resolved["capabilityTable"],
            "enabledModules": resolved["enabledModules"], "strippedModules": resolved["strippedModules"],
            "delivery": {"kind": "template", "compiled": False, "entryPoint": None},
            "thirdPartyLicenses": [], "fontLicenses": [], "privacyManifest": {},
            "toolchainVersions": {}, "environmentGaps": [],
        }
        self.bootstrap = {"buildId": self.manifest["buildId"], "profile": profile}
        self.files = {}
        if shaders:
            package, self.files = build_default_builtin_prewarm_v2(
                target=target, backend_type=backend, build_id=self.manifest["buildId"],
            )
            self.attach_prewarm(package)

    def attach_prewarm(self, package):
        target, backend = package["target"], package["backendType"]
        path = f"shaders/{target}/{backend}/pso_prewarm.json"
        self.files[path] = canonical_json_v2_bytes(package)
        self.manifest["buildId"] = self.bootstrap["buildId"] = package["buildId"]
        self.manifest["prewarmManifest"] = {
            "schemaVersion": 2, "target": target, "backendType": backend, "path": path,
            "sha256": sha256_hex(self.files[path]), "totalVariants": package["totalVariants"],
            "programCount": len(package["programs"]), "pipelineCount": len(package["pipelines"]),
        }
        self.bootstrap["prewarmManifest"] = copy.deepcopy(self.manifest["prewarmManifest"])

    def validate(self, *, skip=None, wrong_role=None, **target_versions):
        # Rehash all modified artifacts so rejection cannot rely on a stale outer digest.
        self.files["content/bootstrap.pak"] = canonical_json_bytes(self.bootstrap)
        rows = []
        for name, data in self.files.items():
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
            if name != skip:
                role = "logic_content" if name.startswith("content/") else "derived"
                rows.append({"path": name, "rootSource": "test", "role": "shell" if name == wrong_role else role,
                             "sizeBytes": len(data), "sha256": sha256_hex(data)})
        self.manifest.update(artifacts=rows, **compute_separate_digests(rows))
        self.path.write_bytes(canonical_json_bytes(self.manifest))
        return validate_manifest(self.path, **target_versions)["errors"]

    def assert_rejected(self, reason, **kwargs):
        errors = self.validate(**kwargs)
        self.assertTrue(any(reason in error for error in errors), errors)

    def test_android_variants_have_distinct_native_identity(self):
        root = self.root
        for backend, rhi in (("GLES3", "rhi_gles3"), ("Vulkan", "rhi_vulkan")):
            with self.subTest(backend=backend):
                self.root = root / backend
                self.path = self.root / "build-manifest.json"
                self.package("android", backend, shaders=True)
                self.assertIn(rhi, self.manifest["enabledModules"])
                self.assertEqual([], self.validate())
                self.manifest["capabilityTable"]["gpuBackend"] = "WebGL2"
                self.assert_rejected("TARGET_ERROR")

    def test_web_same_essl_family_does_not_authorize_android(self):
        self.package("web", "WebGL2", "release-2d-web-source", shaders=True)
        self.assertEqual([], self.validate())
        self.manifest["capabilityTable"]["gpuBackend"] = "GLES3"
        self.assert_rejected("TARGET_ERROR")

    def test_duplicate_graphics_identity_is_not_last_writer_wins(self):
        self.package("android", "Vulkan", shaders=True)
        self.assertEqual([], self.validate())
        raw = self.path.read_bytes()
        self.path.write_bytes(raw.replace(b'"gpuBackend":"Vulkan"', b'"gpuBackend":"GLES3","gpuBackend":"Vulkan"'))
        self.assertIn("duplicate JSON field 'gpuBackend'", validate_manifest(self.path)["errors"][0])

    def test_unknown_profile_backend_and_malformed_identity_are_rejected(self):
        self.package("windows", "D3D12", "release-2d-windows-static")
        self.assertEqual([], self.validate())
        original = copy.deepcopy(self.manifest)
        for field, value in (("target", "Windows"), ("target", []), ("profile", "unknown"),
                             ("profile", "release-2d-web-static"), ("capabilityTable", None),
                             ("enabledModules", ["rhi_vulkan"]), ("strippedModules", ["rhi_d3d12"])):
            with self.subTest(field=field, value=value):
                self.manifest = copy.deepcopy(original)
                self.manifest[field] = value
                self.assert_rejected("TARGET_ERROR")
        for field, value in (("target", "android"), ("profile", "release-2d-mobile"), ("abis", ["arm64"]),
                             ("gpuBackend", "None"), ("gpuBackend", "Vulkan"), ("gpuBackend", ""),
                             ("gpuBackend", None), ("gpuBackend", "d3d12"), ("isRelease", 1)):
            with self.subTest(field=field, value=value):
                self.manifest = copy.deepcopy(original)
                self.manifest["capabilityTable"][field] = value
                self.assert_rejected("TARGET_ERROR")

    def test_abi_and_rhi_must_be_exclusive(self):
        self.package("android", "Vulkan", shaders=True)
        self.manifest["capabilityTable"]["abis"].append("armeabi-v7a")
        self.assert_rejected("capabilityTable.abis")
        self.manifest["capabilityTable"]["abis"].pop()
        self.manifest["enabledModules"].append("rhi_gles3")
        self.assert_rejected("RHI modules")
        self.manifest["enabledModules"].pop()
        self.manifest["delivery"]["renderBackend"] = "GLES3"
        self.assert_rejected("renderBackend")

    def test_native_lock_tuple_is_atomic_and_profile_specific(self):
        self.package("ios", "Metal")
        self.manifest["toolchainLockSha256"] = "a" * 64
        self.assert_rejected("toolchainTarget")
        lock = dict(target="ios", backendType="Metal", profile="release-2d-mobile", abi="arm64", configuration="Release")
        self.manifest["toolchainTarget"] = lock
        self.assertEqual([], self.validate())
        for field, value in (("abi", "x86_64"), ("backendType", "Vulkan"), ("configuration", "Debug"),
                             ("target", "macos"), ("profile", "headless")):
            with self.subTest(field=field):
                self.manifest["toolchainTarget"] = {**lock, field: value}
                self.assert_rejected("toolchainTarget")
        self.manifest["toolchainTarget"] = lock
        self.manifest["toolchainLockSha256"] = "X" * 64
        self.assert_rejected("toolchainLockSha256")
        del self.manifest["toolchainLockSha256"], self.manifest["toolchainTarget"]
        self.manifest["delivery"].update(kind="ipa", compiled=True)
        self.assert_rejected("toolchainLockSha256")
        self.assert_rejected("missing required v2")
        self.manifest["delivery"]["compiled"] = 1
        self.assert_rejected("compiled must be a boolean")

    def test_only_empty_uncompiled_templates_can_omit_native_libraries(self):
        for target in ("ios", "macos"):
            with self.subTest(target=target):
                self.package(target, "Metal")
                self.assertEqual([], self.validate())
                self.bootstrap["prewarmManifest"] = None
                self.assert_rejected("missing required v2")
                del self.bootstrap["prewarmManifest"]
                self.manifest["delivery"]["entryPoint"] = "stale-binary"
                self.assert_rejected("missing required v2")
        self.package("android", "Vulkan")
        self.assert_rejected("missing required v2")

    def test_native_build_inputs_require_matching_digest_and_lock_state(self):
        self.package("android", "GLES3", shaders=True)
        delivery = self.manifest["delivery"]
        delivery["nativeBuildInputs"] = "unlocked_candidate"
        self.assert_rejected("nativePackageSha256")
        self.manifest["nativePackageSha256"] = "A" * 64
        self.assert_rejected("nativePackageSha256")
        self.manifest["nativePackageSha256"] = "a" * 64
        self.assertEqual([], self.validate())
        del delivery["nativeBuildInputs"]
        self.assert_rejected("nativeBuildInputs")
        delivery["nativeBuildInputs"] = "locked_candidate"
        self.assert_rejected("nativeBuildInputs")
        self.manifest["toolchainLockSha256"] = "b" * 64
        self.manifest["toolchainTarget"] = {
            "target": "android", "backendType": "GLES3", "profile": "release-2d-mobile",
            "abi": "arm64-v8a", "configuration": "Release",
        }
        self.assertEqual([], self.validate())
        delivery["nativeBuildInputs"] = "unlocked_candidate"
        self.assert_rejected("nativeBuildInputs")
        self.package("web", "WebGL2", "release-2d-web-static", shaders=True)
        self.manifest["nativePackageSha256"] = "a" * 64
        self.manifest["delivery"]["nativeBuildInputs"] = "unlocked_candidate"
        self.assert_rejected("nativeBuildInputs")

    def test_native_build_inputs_cannot_claim_empty_template_shader_exemption(self):
        for target, backend, profile, abi in (
            ("ios", "Metal", "release-2d-mobile", "arm64"),
            ("windows", "D3D12", "release-2d-windows-static", "x64"),
            ("android", "GLES3", "release-2d-mobile", "arm64-v8a"),
            ("android", "Vulkan", "release-2d-mobile", "arm64-v8a"),
        ):
            for locked in (False, True):
                with self.subTest(target=target, backend=backend, locked=locked):
                    self.package(target, backend, profile)
                    if locked:
                        self.manifest["toolchainLockSha256"] = "2" * 64
                        self.manifest["toolchainTarget"] = dict(
                            target=target, backendType=backend, profile=profile, abi=abi, configuration="Release")
                    if target in ("ios", "windows"):
                        self.assertEqual([], self.validate(**LOCK))
                    self.manifest["nativePackageSha256"] = "1" * 64
                    self.manifest["delivery"]["nativeBuildInputs"] = (
                        "locked_candidate" if locked else "unlocked_candidate")
                    self.assert_rejected("missing required v2", **LOCK)

    def test_foreign_or_unregistered_payloads_never_select_a_backend(self):
        self.package("android", "GLES3", shaders=True)
        path = "shaders/android/Vulkan/other.nvsh"
        self.files[path] = b"foreign"
        self.assert_rejected("cross-target")
        self.assert_rejected("unregistered shader", skip=path)
        self.assertEqual("GLES3", self.manifest["capabilityTable"]["gpuBackend"])

    def test_unregistered_legacy_file_does_not_bypass_template_rules(self):
        self.package("windows", "D3D12", "release-2d-windows-static")
        (self.root / "pso_prewarm.json").write_bytes(b"{}")
        self.assert_rejected("unregistered shader")

    def test_bootstrap_and_stage_registry_match_even_after_rehash(self):
        self.package("web", "WebGL2", "release-2d-web-static", shaders=True)
        bundle = next(name for name in self.files if name.endswith(".nvsh"))
        self.assert_rejected("registered as derived", wrong_role=bundle)
        self.assert_rejected("bootstrap must be registered", skip="content/bootstrap.pak")
        self.bootstrap["prewarmManifest"]["backendType"] = "GLES3"
        self.assert_rejected("bootstrap prewarm summary")
        self.bootstrap["profile"] = "release-2d-mobile"
        self.assert_rejected("bootstrap buildId or profile")

    def test_metal_v2_requires_outer_bundle_registration(self):
        # Structural fixture only. No Metal compiler or hardware involved.
        self.package("ios", "Metal")
        package = metal_manifest()
        self.attach_prewarm(package)
        self.files[METAL_PATH] = metal_wire(package["stages"])
        self.assertEqual([], self.validate(**LOCK))
        self.assert_rejected("shader_target")
        for field in LOCK:
            with self.subTest(field=field):
                self.assert_rejected("PREWARM_ERROR", **{**LOCK, field: LOCK[field] + 1})
        self.assert_rejected("registered as derived", skip=METAL_PATH, **LOCK)
        self.assert_rejected("registered as derived", wrong_role=METAL_PATH, **LOCK)

    def test_headless_cannot_smuggle_shader_files(self):
        self.package("headless", None, "headless")
        self.assertEqual([], self.validate())
        self.files["pso_prewarm.json"] = b"{}"
        self.assert_rejected("headless packages")

    def test_prewarm_manifest_rejects_nan_dup_keys_and_bad_versions_in_package(self):
        self.package("web", "WebGL2", "release-2d-web-static", shaders=True)
        self.assertEqual([], self.validate())
        prewarm_path = "shaders/web/WebGL2/pso_prewarm.json"
        orig = self.files[prewarm_path]
        for label, mutated in (
            ("dup_key", orig.replace(b'"schemaVersion":2', b'"schemaVersion":2,"schemaVersion":2', 1)),
            ("nan_val", orig.replace(b'"totalVariants":4', b'"totalVariants":NaN', 1)),
            ("bad_schema_ver", orig.replace(b'"schemaVersion":2', b'"schemaVersion":3', 1)),
            ("bad_cache_ver", orig.replace(b'"engineCacheVersion":1', b'"engineCacheVersion":2', 1)),
        ):
            with self.subTest(case=label):
                self.files[prewarm_path] = mutated
                self.manifest["prewarmManifest"]["sha256"] = sha256_hex(mutated)
                self.bootstrap["prewarmManifest"]["sha256"] = sha256_hex(mutated)
                self.assert_rejected("PREWARM_ERROR")


if __name__ == "__main__":
    unittest.main()
