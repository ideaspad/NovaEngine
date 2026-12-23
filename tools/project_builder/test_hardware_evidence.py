"""Synthetic P24 archive contract tests. These never produce product evidence."""
from hashlib import sha256
import json
import os
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
import zipfile

from nova_builder.crypto import ed25519_public_key, ed25519_sign
from nova_builder.manifest import canonical_json_bytes
from nova_builder.enhanced_profile import (EnhancedProfileError, resolve_presentation_profile,
                                           validate_presentation_profile_manifest)
from nova_builder.hardware_evidence import verify_hardware_archive

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))
from tests.presentation.P24.enhanced_routing import validate_v01_compute_evidence
from tests.presentation.P24.fixtures import make_valid_v01_compute_evidence
from tests.presentation.P24.verify import _review_capture


class HardwareArchiveTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.manifest = dict(gameId="test", buildId="sample", target="windows",
                             toolchainLockSha256="1" * 64, capabilityTable=dict(gpuBackend="D3D12"),
                             presentationProfile=dict(profileTier="enhanced", compute=dict(enabled=True,
                                 requestedMode="Auto", liveComputeHardwareVerified=False, drawMode="IndirectIndexed")))
        self.seed = os.urandom(32)
        self.sign()
        self.row = dict(schemaVersion=1, scope="runtime-2d-game", revision="a" * 64, batch_id="test",
                        device="fixture", driver="fixture", worldPlayDeviceGeneration="w1:p1:d1",
                        resourceId="particles-1", frame=42, submitId=32, backend="D3D12",
                        target="windows", gameId="test", buildId="sample", toolchainLockSha256="1" * 64,
                        manifestSha256=self.write("manifest.json", self.manifest),
                        binarySha256=self.write("game.bin", b"test-only"), stateSha256=self.write("state.bin", b"xyz"),
                        pixelsSha256=self.write("pixels.rgba", bytes(4)))
        self.n04 = dict(gameId="test", packageInputsMatch=True,
                        targets=dict(D3D12=dict(buildId="sample", toolchainLockSha256="1" * 64,
                                                manifestSha256=self.row["manifestSha256"], signatureVerified=True)))
        self.n04["targets"]["D3D12"]["trustedKeySha256"] = sha256(ed25519_public_key(self.seed)).hexdigest()
        self.native = dict(self.row, nativeInputsVerified=True, sourceSha256=self.row["revision"])
        self.ev = {**make_valid_v01_compute_evidence(), **self.row}
        self.frame = dict(self.row, width=1, height=1, events=[
            dict(op=op, resourceId="particles-1")
            for op in ["dispatch"] * 4 + ["storageBarrier", "drawIndexedIndirect"]])

    def sign(self):
        signing = dict(signed=True, algorithm="Ed25519", publicKeyHex=ed25519_public_key(self.seed).hex())
        self.manifest["signing"] = signing
        signing["signatureHex"] = ed25519_sign(self.seed, canonical_json_bytes(self.manifest)).hex()

    def write(self, name, obj):
        data = obj if isinstance(obj, bytes) else json.dumps(obj, sort_keys=True).encode()
        (self.root / name).write_bytes(data)
        return sha256(data).hexdigest()

    def seal(self):
        self.row.update(n04Sha256=self.write("n04.json", self.n04),
                        nativeBuildSha256=self.write("native_build.json", self.native),
                        frameSha256=self.write("frame.json", self.frame),
                        hardwareCaptureSha256=self.write("v01.json", self.ev))
        return self.write("archive.json", self.row)

    def verify(self, pin):
        return verify_hardware_archive(self.root / "archive.json", pin, self.root / "v01.json",
                                       self.root / "manifest.json", validate_v01_compute_evidence)

    def test_reviewed_frame_only_not_release(self):
        result = self.verify(self.seal())
        self.assertTrue(result["ok"])
        self.assertFalse(result["releaseAccepted"])
        self.assertFalse(result["n04Accepted"])
        args = SimpleNamespace(v01_evidence=self.root / "v01.json", v01_archive=None,
                               v01_reviewed_sha256=None, v01_game_manifest=None)
        self.assertIsNone(_review_capture(args))
        args.v01_archive = self.root / "archive.json"
        self.assertFalse(_review_capture(args)["ok"])
        args.v01_reviewed_sha256, args.v01_game_manifest = self.seal(), self.root / "manifest.json"
        self.assertEqual(_review_capture(args), result)

    def test_independent_digest_and_readbacks_then_recovery(self):
        pin = self.seal()
        with self.assertRaisesRegex(ValueError, "Digest mismatch"):
            self.verify("0" * 64)
        for name in ("game.bin", "state.bin", "pixels.rgba", "frame.json", "v01.json",
                     "manifest.json", "native_build.json", "n04.json"):
            path = self.root / name
            original = path.read_bytes()
            with self.subTest(name=name):
                path.write_bytes(b"drift")
                with self.assertRaisesRegex(ValueError, "Digest mismatch"):
                    self.verify(pin)
                path.write_bytes(original)
                self.assertTrue(self.verify(pin)["ok"])

    def test_recomputed_receipt_hash_does_not_replace_game_signature(self):
        self.manifest["presentationProfile"]["compute"]["requestedMode"] = "ForceGpu"
        changed = self.write("manifest.json", self.manifest)
        for row in (self.row, self.n04["targets"]["D3D12"], self.native, self.frame, self.ev):
            row["manifestSha256"] = changed
        with self.assertRaisesRegex(ValueError, "Signed game manifest"):
            self.verify(self.seal())

    def test_rehashed_cross_artifact_and_disconnected_draw_rejected(self):
        for obj, key, bad in ((self.frame, "frame", 43), (self.frame, "submitId", True),
                              (self.ev, "worldPlayDeviceGeneration", "w1:p2:d1"),
                              (self.ev, "actualBackend", "GLES3"), (self.ev, "selectedPath", "CpuSoa"),
                              (self.ev, "batch_id", "other"), (self.ev, "revision", "b" * 64),
                              (self.frame["events"][-1], "resourceId", "other"),
                              (self.frame["events"][-2], "op", "readback"),
                              (self.native, "nativeInputsVerified", False),
                              (self.native, "binarySha256", "f" * 64),
                              (self.n04["targets"]["D3D12"], "signatureVerified", False),
                              (self.n04["targets"]["D3D12"], "toolchainLockSha256", "2" * 64)):
            with self.subTest(key=key):
                old = obj[key]
                obj[key] = bad
                with self.assertRaises(ValueError):
                    self.verify(self.seal())
                obj[key] = old
        self.assertTrue(self.verify(self.seal())["ok"])

    def test_project_cannot_award_hardware_verification(self):
        for extra in (dict(liveComputeHardwareVerified=True, hardwareCaptureSha256="1" * 64),
                      dict(liveComputeHardwareVerified="false"), dict(hardwareCaptureSha256="1" * 64)):
            profile = dict(profileTier="enhanced", compute=dict(enabled=True, **extra))
            with self.assertRaises(EnhancedProfileError):
                resolve_presentation_profile(dict(presentationProfile=profile), target="windows",
                                             profile_name="release-2d-windows-static", gpu_backend="D3D12",
                                             enabled_modules=[], third_party_licenses=[], engine_root=ROOT)

    def test_official_spine_admission_needs_activation_license_and_catalog(self):
        def resolve(licenses, **switches):
            profile = dict(profileTier="enhanced", spine=dict(runtimeVersion="4.2.121", **switches))
            return resolve_presentation_profile(dict(presentationProfile=profile), target="windows",
                                                profile_name="release-2d-windows-static", gpu_backend="D3D12",
                                                enabled_modules=[], third_party_licenses=licenses, engine_root=ROOT)
        for flags in (dict(enabled=False, required=True), dict(enabled=False, officialVendorAdmitted=True),
                      dict(enabled=True, officialVendorAdmitted=True), dict(enabled="false", required=True)):
            with self.assertRaises(EnhancedProfileError):
                resolve([], **flags)
        profile = resolve([dict(name="Spine Runtime 4.2", license="test fixture")],
                          enabled=True, officialVendorAdmitted=True)
        manifest = dict(self.manifest, presentationProfile=profile, profile="release-2d-windows-static",
                        delivery=dict(nativeBuildInputs="locked_candidate"))
        for cat in (None, dict(explicitEmpty=True, spineEnabled=True), dict(explicitEmpty=False, spineEnabled=False)):
            errors = []
            validate_presentation_profile_manifest(dict(manifest, presentationCatalog=cat), None, errors)
            self.assertTrue(any("nonempty" in message for message in errors))
        errors = []
        manifest["presentationCatalog"] = dict(explicitEmpty=False, spineEnabled=True)
        validate_presentation_profile_manifest(manifest, None, errors)
        self.assertEqual(errors, [])

    def test_android_stripped_library_correlated_to_apk(self):
        self.manifest.update(target="android", capabilityTable={"gpuBackend": "Vulkan"})
        self.sign()
        manifest_sha = self.write("manifest.json", self.manifest)
        source = self.n04["targets"].pop("D3D12")
        source["manifestSha256"] = manifest_sha
        self.n04["targets"]["Vulkan"] = source
        self.ev.update(declaredBackend="Vulkan", actualBackend="Vulkan")
        for item in (self.ev, self.row, self.native, self.frame):
            item.update(target="android", backend="Vulkan", manifestSha256=manifest_sha)
        self.native["binarySha256"] = sha256(b"pre-strip").hexdigest()
        self.seal()
        for payload in (b"different game", b"test-only"):
            with zipfile.ZipFile(self.root / "game.apk", "w") as apk:
                apk.writestr("lib/arm64-v8a/libnova_android_shell.so", payload)
            apk_sha = sha256((self.root / "game.apk").read_bytes()).hexdigest()
            audit = dict(self.native, nativeBuildSha256=self.row["nativeBuildSha256"],
                         shellSha256=self.row["binarySha256"], archives={"game.apk": apk_sha})
            self.row.update(apk="game.apk", apkSha256=apk_sha, androidAuditSha256=self.write("audit.json", audit))
            if payload == b"different game":
                with self.assertRaisesRegex(ValueError, "APK library"):
                    self.verify(self.seal())
            else:
                self.assertTrue(self.verify(self.seal())["ok"])
