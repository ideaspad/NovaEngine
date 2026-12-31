"""Unit and positive/negative tests for check_release_bundle_manifest.py (SPEC-010 LBAUDIT-01)."""
from __future__ import annotations

import contextlib
import copy
import hashlib
import io
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest

AUDIT_DIR = Path(__file__).resolve().parent
REPO_ROOT = AUDIT_DIR.parents[2]
if str(AUDIT_DIR) not in sys.path:
    sys.path.insert(0, str(AUDIT_DIR))

import check_release_bundle_manifest as agg


def _sha_hex(seed: str) -> str:
    return hashlib.sha256(seed.encode("utf-8")).hexdigest()


def _make_delivery_slot(platform: str, slot: str) -> dict:
    return {
        "schema": "nova.library.delivery.v1",
        "target": platform,
        "profile": "shipping",
        "abi": 3,
        "linked": False,
        "buildId": _sha_hex(f"{platform}-content-build"),
        "compatibility": _sha_hex(f"{platform}-compat"),
        "contentRevision": _sha_hex(f"{platform}-rev-{slot}"),
        "deliverySha256": _sha_hex(f"{platform}-delivery-{slot}"),
        "packs": {
            "startup": {"file": "startup.pack", "size": 1024, "sha256": _sha_hex(f"{platform}-{slot}-startup")},
            "onDemand": {"file": "onDemand.pack", "size": 2048, "sha256": _sha_hex(f"{platform}-{slot}-ondemand")},
        },
        "files": ["delivery.json", "catalog.json", "startup.pack", "onDemand.pack"],
    }


def _make_target_report(platform: str, *, include_isolation_report: bool = True) -> dict:
    spec = agg.PLATFORM_SPEC[platform]
    backend = spec["backends"][0]
    artifact_sha = _sha_hex(f"artifact-{platform}")

    dyn_libs_map = {
        "windows": ["KERNEL32.dll", "d3d12.dll", "dxgi.dll"],
        "web": [],
        "android": ["libandroid.so", "liblog.so", "libGLESv3.so", "libEGL.so"],
        "ios": ["/System/Library/Frameworks/Metal.framework/Metal", "/usr/lib/libSystem.B.dylib"],
    }
    archives_map = {
        "windows": ["graphics/ship/lib/nova_graphics.lib", "runtime/lib/nova_runtime.lib"],
        "web": ["graphics/ship/lib/libnova_graphics.a", "runtime/lib/libnova_runtime.a"],
        "android": ["graphics/gles3/ship/lib/libnova_graphics.a", "runtime/lib/libnova_runtime.a"],
        "ios": ["graphics/metal/ship/lib/libnova_graphics.a", "runtime/lib/libnova_runtime.a"],
    }

    link_isolation: dict = {
        "backend": backend,
        "archives": archives_map[platform],
        "dynamicLibs": dyn_libs_map[platform],
    }
    if platform == "ios":
        link_isolation["staticOnly"] = True

    leakage: dict = {
        "novaInspectPresent": False,
        "traceLinked": False,
        "sourcesJsonPresent": False,
        "privateHeadersPresent": False,
        "localPathsPresent": False,
        "devControlReachable": False,
    }
    if include_isolation_report:
        leakage["shippingIsolationReport"] = {
            "schema": agg.SCHEMA_SHIPPING_ISOLATION,
            "target": platform,
            "sha256": artifact_sha,
            "status": "PASSED",
            "findingCount": 0,
            "findings": [],
        }

    return {
        "schema": agg.SCHEMA_TARGET_REPORT,
        "target": platform,
        "profile": "shipping",
        "abi": 3,
        "language": "both",
        "buildId": _sha_hex(f"app-build-{platform}"),
        "sdkBuildId": _sha_hex(f"sdk-build-{platform}"),
        "linkIsolation": link_isolation,
        "symbolIsolation": {
            "exportedSymbols": list(spec["requiredSymbols"]),
            "importedSymbols": ["CreateFileW"] if platform == "windows" else [],
            "embeddedStrings": ["--play", "nova::graphics::Open"],
        },
        "assetDelivery": {
            "slots": {
                "p": _make_delivery_slot(platform, "p"),
                "q": _make_delivery_slot(platform, "q"),
            }
        },
        "entrypoints": {
            "entry": spec["entry"],
            "artifactSha256": artifact_sha,
            "artifactBytes": 1_048_576,
            "launchModes": ["--play"],
            "getTaskAllow": False,
            "androidDebuggable": False,
        },
        "leakageCheck": leakage,
        "evidence": {
            "signed": True,
            "deviceExecution": "passed",
            "isPhysicalDevice": True,
            "isSimulator": False,
            "isEmulated": False,
            "author": f"builder-{platform}",
            "independentReviewer": f"reviewer-{platform}",
            "receiptSha256": _sha_hex(f"receipt-{platform}"),
        },
    }


def _make_full_manifest() -> dict:
    """Original v1 four-report input. Its language summaries lack variant evidence."""
    return {
        "schema": agg.SCHEMA_MANIFEST,
        "targets": {p: _make_target_report(p) for p in agg.REQUIRED_PLATFORMS},
    }


def _make_variant_manifest() -> dict:
    targets = {}
    for platform in agg.REQUIRED_PLATFORMS:
        variants = []
        for backend in agg.PLATFORM_SPEC[platform]["backends"]:
            for language in ("native", "managed"):
                row = _make_target_report(platform)
                key = f"{platform}/{backend}/{language}"
                row["language"] = language
                row["buildId"] = _sha_hex("build-" + key)
                row["evidence"]["receiptSha256"] = _sha_hex("receipt-" + key)
                row["entrypoints"]["artifactSha256"] = _sha_hex("artifact-" + key)
                row["leakageCheck"]["shippingIsolationReport"]["sha256"] = _sha_hex("artifact-" + key)
                if backend == "vulkan":
                    link = row["linkIsolation"]
                    link["backend"] = "vulkan"
                    link["archives"][0] = "graphics/vulkan/ship/lib/libnova_graphics.a"
                    link["dynamicLibs"] = ["libandroid.so", "liblog.so", "libvulkan.so"]
                variants.append(row)
        targets[platform] = {"variants": variants}
    return {"schema": agg.SCHEMA_MANIFEST, "targets": targets}


class ReleaseBundleManifestTest(unittest.TestCase):
    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.root = Path(self._tmp.name).resolve()

    def _write_json(self, rel: str, obj: dict) -> tuple[Path, str]:
        path = self.root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        raw = json.dumps(obj, indent=2, sort_keys=True).encode("utf-8")
        path.write_bytes(raw)
        return path, hashlib.sha256(raw).hexdigest()

    def _with_mobile(self) -> dict:
        """Use synthetic LBSHIP-05 test sessions, never production evidence."""
        if not hasattr(self, "_mobile"):
            mobile_dir = str(AUDIT_DIR.parent / "platform" / "mobile_web")
            if mobile_dir not in sys.path:
                sys.path.insert(0, mobile_dir)
            from test_mobile_matrix import _build_full_8cell_fixture
            self._mobile = _build_full_8cell_fixture(self.root)
        fixture = self._mobile
        inputs = {"schema": "nova.platform.mobile_web.matrix_inputs.v1", "matrixPin": fixture["matrix_pin"]}
        for kind in ("sessions", "screenshots"):
            inputs[kind] = [{"file": path.relative_to(self.root).as_posix(), "sha256": pin}
                            for path, pin in fixture[kind]]
        _, pin = self._write_json("inputs.json", inputs)
        manifest = _make_variant_manifest()
        manifest["mobileWeb"] = {
            "matrix": {"path": "matrix.json", "sha256": fixture["matrix_pin"]},
            "inputs": {"path": "inputs.json", "sha256": pin},
        }
        for row in manifest["targets"]["web"]["variants"]:
            build = fixture["builds"]["web/shipping/" + row["language"]]
            row["sourceEvidence"] = {"matrixSha256": fixture["matrix_pin"]}
            row["buildId"] = build["buildId"]
            row["evidence"]["receiptSha256"] = build["receipt"]
            row["entrypoints"]["artifactSha256"] = build["files"]["index.html"]
            row["leakageCheck"]["shippingIsolationReport"]["sha256"] = build["files"]["index.html"]
            for name, slot in row["assetDelivery"]["slots"].items():
                content = build["content"][name]
                for field in ("buildId", "compatibility", "contentRevision"):
                    slot[field] = content[field]
                slot["deliverySha256"] = content["delivery"]
                for group, pack in slot["packs"].items():
                    pack["sha256"] = build["files"][f"{name}/{group}.pack"]
        return manifest

    # 1. All 4 platforms clean, signed, and physically verified -> PASSED
    def test_01_all_four_platforms_clean_and_signed_passes(self) -> None:
        manifest = self._with_mobile()
        report = agg.aggregate_release_bundle(manifest, base_dir=self.root)
        self.assertEqual(report["schema"], agg.SCHEMA_REPORT)
        self.assertEqual(len(report["requiredVariants"]), 10)
        self.assertEqual(report["missingVariants"], [])
        self.assertEqual(report["verdict"], "PASSED")
        self.assertTrue(report["lbaudit01Ready"])
        self.assertEqual(report["passedPlatforms"], ["windows", "web", "android", "ios"])
        self.assertEqual(report["blockedPlatforms"], [])
        self.assertEqual(report["failedPlatforms"], [])
        self.assertEqual(report["findingCount"], 0)
        self.assertEqual(report["blockerCount"], 0)

    # 2. Pinned external per-platform report files & pinned shippingIsolationReport -> PASSED
    def test_02_pinned_file_references_pass_and_tamper_rejected(self) -> None:
        targets_refs = self._pinned_targets()

        mpath, msha = self._write_json("bundle.json", {**self._with_mobile(), "targets": targets_refs})
        report = agg.load_and_aggregate_manifest(mpath, pin=msha)
        self.assertEqual(report["verdict"], "PASSED")
        self.assertEqual(report["manifestSha256"], msha)

        # Tampering with pinned iOS report triggers pin mismatch
        (self.root / "targets/ios-1.json").write_text('{"tampered":true}', encoding="utf-8")
        with self.assertRaisesRegex(agg.ReleaseBundleError, "sha256 pin mismatch"):
            agg.load_and_aggregate_manifest(mpath, pin=msha)

    # 3. Missing platform reports -> honestly BLOCKED (not PASSED, not FAILED)
    def test_03_missing_mobile_platforms_returns_honest_blocked(self) -> None:
        manifest = self._with_mobile()
        manifest["targets"]["ios"] = None
        del manifest["targets"]["android"]
        report = agg.aggregate_release_bundle(manifest, base_dir=self.root)
        self.assertEqual(report["verdict"], "BLOCKED")
        self.assertFalse(report["lbaudit01Ready"])
        self.assertEqual(report["passedPlatforms"], ["windows", "web"])
        self.assertEqual(report["blockedPlatforms"], ["android", "ios"])
        self.assertEqual(report["failedPlatforms"], [])
        self.assertEqual(report["findingCount"], 0)
        self.assertEqual(report["blockerCount"], 2)

    # 4. Unsigned mobile APK/IPA or not_run physical device execution -> BLOCKED
    def test_04_unsigned_or_unrun_device_evidence_blocks_release(self) -> None:
        manifest = self._with_mobile()
        manifest["targets"]["android"]["variants"][0]["evidence"]["signed"] = False
        manifest["targets"]["ios"]["variants"][0]["evidence"]["deviceExecution"] = "not_run"
        manifest["targets"]["web"]["variants"][0]["evidence"]["deviceExecution"] = "blocked"
        report = agg.aggregate_release_bundle(manifest, base_dir=self.root)
        self.assertEqual(report["verdict"], "BLOCKED")
        self.assertEqual(report["passedPlatforms"], ["windows"])
        self.assertEqual(report["blockedPlatforms"], ["web", "android", "ios"])
        codes = {b["code"] for b in report["blockers"]}
        self.assertIn("MISSING_SIGNATURE", codes)
        self.assertIn("MISSING_DEVICE_EXECUTION", codes)

    # 5. Simulator / emulator spoofing & self-review -> hard FAILED
    def test_05_rejects_simulator_spoofing_and_self_review(self) -> None:
        manifest = _make_full_manifest()
        manifest["targets"]["ios"]["evidence"]["isSimulator"] = True
        manifest["targets"]["android"]["evidence"]["isEmulated"] = True
        manifest["targets"]["windows"]["evidence"]["independentReviewer"] = (
            manifest["targets"]["windows"]["evidence"]["author"]
        )
        report = agg.aggregate_release_bundle(manifest)
        self.assertEqual(report["verdict"], "FAILED")
        rule_ids = {f["ruleId"] for f in report["findings"]}
        self.assertIn("SPOOFED_DEVICE_EVIDENCE", rule_ids)
        self.assertIn("SELF_REVIEW_REJECTED", rule_ids)

    # 6. Link isolation failures (dev/trace archive, Android GLES/Vulkan cross-link, iOS dynamic dylib)
    def test_06_rejects_link_isolation_violations(self) -> None:
        manifest = _make_full_manifest()
        manifest["targets"]["windows"]["linkIsolation"]["archives"].append("trace/dev/lib/nova_trace.lib")
        manifest["targets"]["android"]["linkIsolation"]["backend"] = "vulkan"
        manifest["targets"]["android"]["linkIsolation"]["dynamicLibs"] = ["libandroid.so", "libvulkan.so", "libGLESv3.so"]
        manifest["targets"]["ios"]["linkIsolation"]["dynamicLibs"].append("@rpath/libfoo.dylib")
        manifest["targets"]["ios"]["linkIsolation"]["staticOnly"] = False
        report = agg.aggregate_release_bundle(manifest)
        self.assertEqual(report["verdict"], "FAILED")
        rule_ids = {f["ruleId"] for f in report["findings"]}
        self.assertIn("FORBIDDEN_DEV_ARCHIVE", rule_ids)
        self.assertIn("ANDROID_BACKEND_CONTAMINATION", rule_ids)
        self.assertIn("IOS_STATIC_POLICY_VIOLATION", rule_ids)
        self.assertIn("IOS_STATIC_ONLY_REQUIRED", rule_ids)

    # 7. Symbol isolation failures (novaInspect, Nova::Trace, private headers, local workspace paths)
    def test_07_rejects_symbol_private_header_and_local_path_leaks(self) -> None:
        manifest = _make_full_manifest()
        manifest["targets"]["web"]["symbolIsolation"]["exportedSymbols"].append("__em_js__NovaWebObserve")
        manifest["targets"]["windows"]["symbolIsolation"]["exportedSymbols"].append("?Query@trace@nova@@YAXXZ")
        manifest["targets"]["android"]["symbolIsolation"]["embeddedStrings"].append("graphics_internal.hpp")
        manifest["targets"]["ios"]["symbolIsolation"]["embeddedStrings"].append("F:/NovaEngine/shells/ios/host.mm")
        report = agg.aggregate_release_bundle(manifest)
        self.assertEqual(report["verdict"], "FAILED")
        self.assertEqual(report["failedPlatforms"], ["windows", "web", "android", "ios"])
        rule_ids = {f["ruleId"] for f in report["findings"]}
        self.assertIn("FORBIDDEN_DEV_SYMBOL", rule_ids)
        self.assertIn("FORBIDDEN_PRIVATE_HEADER", rule_ids)
        self.assertIn("FORBIDDEN_LOCAL_PATH", rule_ids)

    # 8. Missing required shipping symbols -> FAILED
    def test_08_rejects_missing_required_shipping_symbols(self) -> None:
        manifest = _make_full_manifest()
        manifest["targets"]["web"]["symbolIsolation"]["exportedSymbols"] = ["NovaWebStart"]
        report = agg.aggregate_release_bundle(manifest)
        self.assertEqual(report["verdict"], "FAILED")
        self.assertIn("MISSING_REQUIRED_SHIPPING_SYMBOLS", {f["ruleId"] for f in report["findings"]})

    # 9. Asset delivery failures (sourceMap, sources.json, dev profile, bool ABI, identical p/q revisions)
    def test_09_rejects_asset_delivery_dev_leaks_and_inconsistent_slots(self) -> None:
        manifest = _make_full_manifest()
        manifest["targets"]["web"]["assetDelivery"]["slots"]["p"]["sourceMap"] = {
            "file": "sources.json",
            "sha256": _sha_hex("src"),
        }
        manifest["targets"]["web"]["assetDelivery"]["slots"]["p"]["files"].append("sources.json")
        manifest["targets"]["windows"]["assetDelivery"]["slots"]["p"]["abi"] = True
        manifest["targets"]["android"]["assetDelivery"]["slots"]["q"]["contentRevision"] = (
            manifest["targets"]["android"]["assetDelivery"]["slots"]["p"]["contentRevision"]
        )
        manifest["targets"]["ios"]["assetDelivery"]["slots"]["p"]["profile"] = "development"
        report = agg.aggregate_release_bundle(manifest)
        self.assertEqual(report["verdict"], "FAILED")
        rule_ids = {f["ruleId"] for f in report["findings"]}
        self.assertIn("DELIVERY_CONTAINS_SOURCEMAP", rule_ids)
        self.assertIn("FORBIDDEN_DEV_ASSET_FILE", rule_ids)
        self.assertIn("DELIVERY_INVALID_ABI", rule_ids)
        self.assertIn("DELIVERY_PAIR_IDENTICAL_REVISION", rule_ids)
        self.assertIn("DELIVERY_NON_SHIPPING_PROFILE", rule_ids)

    # 10. Entrypoint violations (wrong entry, --trace launch mode, get-task-allow, android:debuggable)
    def test_10_rejects_entrypoint_and_dev_mode_violations(self) -> None:
        manifest = _make_full_manifest()
        manifest["targets"]["windows"]["entrypoints"]["entry"] = "NovaDebug.exe"
        manifest["targets"]["web"]["entrypoints"]["launchModes"] = ["--trace", "--play"]
        manifest["targets"]["ios"]["entrypoints"]["getTaskAllow"] = True
        manifest["targets"]["android"]["entrypoints"]["androidDebuggable"] = True
        report = agg.aggregate_release_bundle(manifest)
        self.assertEqual(report["verdict"], "FAILED")
        rule_ids = {f["ruleId"] for f in report["findings"]}
        self.assertIn("ENTRYPOINT_MISMATCH", rule_ids)
        self.assertIn("FORBIDDEN_DEV_LAUNCH_MODE", rule_ids)
        self.assertIn("IOS_GET_TASK_ALLOW_ENABLED", rule_ids)
        self.assertIn("ANDROID_DEBUGGABLE_ENABLED", rule_ids)

    # 11. Leakage flags & failed/mismatched attached check_shipping_isolation report
    def test_11_rejects_leakage_flags_and_failed_isolation_report(self) -> None:
        manifest = _make_full_manifest()
        manifest["targets"]["web"]["leakageCheck"]["novaInspectPresent"] = True
        manifest["targets"]["windows"]["leakageCheck"]["shippingIsolationReport"]["status"] = "FAILED"
        manifest["targets"]["windows"]["leakageCheck"]["shippingIsolationReport"]["findingCount"] = 2
        manifest["targets"]["android"]["leakageCheck"]["shippingIsolationReport"]["sha256"] = _sha_hex("other")
        report = agg.aggregate_release_bundle(manifest)
        self.assertEqual(report["verdict"], "FAILED")
        rule_ids = {f["ruleId"] for f in report["findings"]}
        self.assertIn("LEAK_NOVA_INSPECT", rule_ids)
        self.assertIn("ISOLATION_REPORT_FAILED", rule_ids)
        self.assertIn("ISOLATION_REPORT_DIGEST_MISMATCH", rule_ids)

    # 12. Cross-platform artifact SHA-256 replay rejected
    def test_12_rejects_cross_platform_artifact_replay(self) -> None:
        manifest = _make_full_manifest()
        shared_sha = manifest["targets"]["android"]["entrypoints"]["artifactSha256"]
        manifest["targets"]["ios"]["entrypoints"]["artifactSha256"] = shared_sha
        manifest["targets"]["ios"]["leakageCheck"]["shippingIsolationReport"]["sha256"] = shared_sha
        report = agg.aggregate_release_bundle(manifest)
        self.assertEqual(report["verdict"], "FAILED")
        self.assertIn("CROSS_PLATFORM_ARTIFACT_REPLAY", {f["ruleId"] for f in report["findings"]})

    # 13. Strict JSON (duplicate keys, NaN/Infinity), path traversal, drive-relative, and symlinks
    def test_13_rejects_strict_json_and_path_security_violations(self) -> None:
        # Duplicate JSON key
        dup = self.root / "dup.json"
        dup.write_text('{"schema":"nova.library.audit.release_bundle_manifest.v1","schema":"x"}', encoding="utf-8")
        with self.assertRaisesRegex(agg.ReleaseBundleError, "duplicate JSON key"):
            agg.load_and_aggregate_manifest(dup)

        # Non-finite JSON constant (NaN)
        nan_file = self.root / "nan.json"
        nan_file.write_text('{"schema":"nova.library.audit.release_bundle_manifest.v1","x":NaN}', encoding="utf-8")
        with self.assertRaisesRegex(agg.ReleaseBundleError, "non-finite JSON constant"):
            agg.load_and_aggregate_manifest(nan_file)

        # Path traversal in child target reference
        trav_manifest, _ = self._write_json(
            "sub/bundle.json",
            {
                "schema": agg.SCHEMA_MANIFEST,
                "targets": {"windows": {"path": "../escape.json", "sha256": _sha_hex("e")}},
            },
        )
        with self.assertRaisesRegex(agg.ReleaseBundleError, "path traversal"):
            agg.load_and_aggregate_manifest(trav_manifest)

        # Windows drive-relative path rejected
        with self.assertRaisesRegex(agg.ReleaseBundleError, "drive-relative"):
            agg._check_plain_path(Path("C:relative.json"), "test")

        # Symlink target reference rejected before .resolve()
        outside = self.root / "outside.json"
        outside.write_text("{}", encoding="utf-8")
        link = self.root / "linked.json"
        try:
            os.symlink(outside, link)
        except OSError:
            pass
        else:
            with self.assertRaisesRegex(agg.ReleaseBundleError, "symlink"):
                agg.load_and_aggregate_manifest(link)

    # 14. Recovery proof: inject leakage -> FAILED, clear it -> PASSED
    def test_14_violation_recovery_transitions_failed_to_passed(self) -> None:
        manifest = self._with_mobile()
        broken = copy.deepcopy(manifest)
        broken["targets"]["ios"]["variants"][0]["leakageCheck"]["traceLinked"] = True
        self.assertEqual(agg.aggregate_release_bundle(broken, base_dir=self.root)["verdict"], "FAILED")
        broken["targets"]["ios"]["variants"][0]["leakageCheck"]["traceLinked"] = False
        self.assertEqual(agg.aggregate_release_bundle(broken, base_dir=self.root)["verdict"], "PASSED")

    # 15. Live repository readiness audit on actual repo root -> honest BLOCKED with 0 findings
    def test_15_live_repo_readiness_honestly_reports_blocked(self) -> None:
        report = agg.audit_repo_release_readiness(REPO_ROOT)
        self.assertEqual(report["schema"], agg.SCHEMA_REPORT)
        self.assertEqual(report["mode"], "repo_readiness")
        self.assertEqual(report["verdict"], "BLOCKED")
        self.assertFalse(report["lbaudit01Ready"])
        self.assertEqual(report["findingCount"], 0)
        self.assertGreater(report["blockerCount"], 0)
        self.assertEqual(report["preAuditScriptsPresent"], report["preAuditScriptsTotal"])
        self.assertIn("android", report["blockedPlatforms"])
        self.assertIn("ios", report["blockedPlatforms"])
        self.assertIn("web", report["blockedPlatforms"])

    # 16. CLI exit codes across PASSED (0), FAILED (1), BLOCKED (2 in bundle/strict mode; 0 in repo scan)
    def test_16_cli_exit_codes_and_json_output(self) -> None:
        # PASSED bundle -> exit 0
        pass_path, pass_pin = self._write_json("pass_bundle.json", self._with_mobile())
        out_pass = self.root / "out/pass.json"
        rc_pass = agg.main(["--manifest", str(pass_path), "--manifest-pin", pass_pin, "--out", str(out_pass), "--quiet"])
        self.assertEqual(rc_pass, 0)
        self.assertEqual(json.loads(out_pass.read_text(encoding="utf-8"))["verdict"], "PASSED")

        # BLOCKED bundle -> exit 2
        blocked_manifest = _make_full_manifest()
        blocked_manifest["targets"]["ios"] = None
        blk_path, _ = self._write_json("blocked_bundle.json", blocked_manifest)
        rc_blk = agg.main(["--manifest", str(blk_path), "--quiet"])
        self.assertEqual(rc_blk, 2)

        # FAILED bundle -> exit 1
        fail_manifest = _make_full_manifest()
        fail_manifest["targets"]["web"]["leakageCheck"]["novaInspectPresent"] = True
        fail_path, _ = self._write_json("fail_bundle.json", fail_manifest)
        rc_fail = agg.main(["--manifest", str(fail_path), "--quiet"])
        self.assertEqual(rc_fail, 1)

        # Live --repo-root scan -> exit 0 by default, exit 2 with --strict-release-gate
        stdout_buf = io.StringIO()
        with contextlib.redirect_stdout(stdout_buf):
            rc_live = agg.main(["--repo-root", str(REPO_ROOT), "--json"])
        self.assertEqual(rc_live, 0)
        self.assertEqual(json.loads(stdout_buf.getvalue())["verdict"], "BLOCKED")

        rc_strict = agg.main(["--repo-root", str(REPO_ROOT), "--strict-release-gate", "--quiet"])
        self.assertEqual(rc_strict, 2)

        # Missing manifest -> exit 1
        stderr_buf = io.StringIO()
        with contextlib.redirect_stderr(stderr_buf):
            rc_err = agg.main(["--manifest", str(self.root / "missing.json"), "--quiet"])
        self.assertEqual(rc_err, 1)
        self.assertIn("cannot stat", stderr_buf.getvalue())

    def test_cli_never_overwrites_a_report_or_its_input(self) -> None:
        path, pin = self._write_json("manifest.json", self._with_mobile())
        out = self.root / "审计 结果.json"
        args = ["--manifest", str(path), "--manifest-pin", pin, "--quiet", "--out"]
        self.assertEqual(agg.main([*args, str(out)]), 0)
        original = [p.read_bytes() for p in (path, out)]
        for target in (path, out):
            with self.subTest(target=target), contextlib.redirect_stderr(io.StringIO()) as err:
                self.assertEqual(agg.main([*args, str(target)]), 1)
                self.assertIn("cannot create release audit report", err.getvalue())
                self.assertEqual([p.read_bytes() for p in (path, out)], original)

    def _make_valid_runtime_provenance(self, platform: str = "windows") -> dict:
        if platform == "android":
            return {
                "schema": agg.SCHEMA_RUNTIME_PROVENANCE,
                "manifestSha256": _sha_hex("android-prov-manifest"),
                "runtimeName": "Microsoft.Android.Runtime.CoreCLR.36",
                "runtimeVersion": "36.1.2 / 10.0.14",
                "vendor": "Microsoft Corporation",
                "verifiedFiles": [
                    "lib/arm64-v8a/libmonodroid.so",
                    "lib/arm64-v8a/libassemblies.arm64-v8a.blob.so",
                ],
                "verifiedFindingCount": 2,
                "verifiedFindings": [
                    {
                        "ruleId": "LOCAL_WORKSPACE_PATH",
                        "category": "local_path",
                        "location": "lib/arm64-v8a/libmonodroid.so",
                        "match": "/Users/runner/work/1/s/android/src/native/clr/host/host.cc",
                        "detail": "forbidden local POSIX home directory path",
                        "encoding": "ascii",
                        "fileSha256": _sha_hex("libmonodroid.so"),
                        "runtimeName": "Microsoft.Android.Runtime.CoreCLR.36",
                        "runtimeVersion": "36.1.2 / 10.0.14",
                        "vendor": "Microsoft Corporation",
                    },
                    {
                        "ruleId": "LOCAL_WORKSPACE_PATH",
                        "category": "local_path",
                        "location": "lib/arm64-v8a/libassemblies.arm64-v8a.blob.so",
                        "match": "/Users/runner/work/1/s/android/src/Mono.Android/Foo.cs",
                        "detail": "forbidden local POSIX home directory path",
                        "encoding": "ascii",
                        "fileSha256": _sha_hex("libassemblies.blob.so"),
                        "runtimeName": "Microsoft.Android.Runtime.CoreCLR.36",
                        "runtimeVersion": "36.1.2 / 10.0.14",
                        "vendor": "Microsoft Corporation",
                    },
                ],
            }
        return {
            "schema": agg.SCHEMA_RUNTIME_PROVENANCE,
            "manifestSha256": _sha_hex("win-prov-manifest"),
            "runtimeName": "Microsoft.NETCore.App",
            "runtimeVersion": "10.0.14",
            "vendor": "Microsoft Corporation",
            "verifiedFiles": [
                "dotnet/host/fxr/10.0.14/hostfxr.dll",
                "dotnet/shared/Microsoft.NETCore.App/10.0.14/coreclr.dll",
            ],
            "verifiedFindingCount": 2,
            "verifiedFindings": [
                {
                    "ruleId": "LOCAL_WORKSPACE_PATH",
                    "category": "local_path",
                    "location": "dotnet/host/fxr/10.0.14/hostfxr.dll!pdb",
                    "match": "D:/a/_work/1/s/src/runtime/artifacts/obj/win-x64.Release/corehost/fxr/standalone/hostfxr.pdb",
                    "detail": "forbidden local Windows build path",
                    "encoding": "pe-codeview",
                    "fileSha256": _sha_hex("hostfxr.dll"),
                    "runtimeName": "Microsoft.NETCore.App",
                    "runtimeVersion": "10.0.14",
                    "vendor": "Microsoft Corporation",
                    "authenticodeSubject": "CN=.NET, O=Microsoft Corporation, L=Redmond, S=Washington, C=US",
                },
                {
                    "ruleId": "LOCAL_WORKSPACE_PATH",
                    "category": "local_path",
                    "location": "dotnet/shared/Microsoft.NETCore.App/10.0.14/coreclr.dll",
                    "match": "D:/a/_work/1/s/src/runtime/src/coreclr/vm/ceemain.cpp",
                    "detail": "forbidden local Windows build path",
                    "encoding": "ascii",
                    "fileSha256": _sha_hex("coreclr.dll"),
                    "runtimeName": "Microsoft.NETCore.App",
                    "runtimeVersion": "10.0.14",
                    "vendor": "Microsoft Corporation",
                    "authenticodeSubject": "CN=.NET, O=Microsoft Corporation, L=Redmond, S=Washington, C=US",
                },
            ],
        }

    # 17. Valid runtimeProvenance inside pinned external & inline shippingIsolationReport -> PASSED
    def _pinned_targets(self, *, provenance: bool = False) -> dict:
        targets = self._with_mobile()["targets"]
        for plat, entry in targets.items():
            for i, target in enumerate(entry["variants"]):
                iso = target["leakageCheck"]["shippingIsolationReport"]
                if provenance and plat in ("windows", "android") and target["language"] == "managed":
                    iso["runtimeProvenance"] = self._make_valid_runtime_provenance(plat)
                iso_path = f"iso/{plat}-{i}.json"
                _, iso_sha = self._write_json(iso_path, iso)
                target["leakageCheck"]["shippingIsolationReport"] = {"path": iso_path, "sha256": iso_sha}
                path = f"targets/{plat}-{i}.json"
                _, digest = self._write_json(path, target)
                entry["variants"][i] = {"path": path, "sha256": digest}
        return targets

    def test_17_valid_runtime_provenance_passes_cross_verification(self) -> None:
        targets_refs = self._pinned_targets(provenance=True)

        mpath, msha = self._write_json("prov_bundle.json", {**self._with_mobile(), "targets": targets_refs})
        report = agg.load_and_aggregate_manifest(mpath, pin=msha)
        self.assertEqual(report["verdict"], "PASSED")
        self.assertEqual(report["findingCount"], 0)
        self.assertEqual(report["blockerCount"], 0)

    # 18. Tampered verifiedFindingCount, schema, manifestSha256, and metadata -> FAILED
    def test_18_rejects_tampered_runtime_provenance_count_and_metadata(self) -> None:
        manifest = _make_full_manifest()
        win_prov = self._make_valid_runtime_provenance("windows")
        win_prov["verifiedFindingCount"] = 1  # actual len is 2
        manifest["targets"]["windows"]["leakageCheck"]["shippingIsolationReport"]["runtimeProvenance"] = win_prov

        and_prov = self._make_valid_runtime_provenance("android")
        and_prov["schema"] = "nova.library.runtime_provenance.v0"
        and_prov["manifestSha256"] = "not-a-sha256"
        and_prov["vendor"] = "   "
        and_prov["verifiedFindings"][0]["runtimeName"] = "Tampered.Runtime"
        manifest["targets"]["android"]["leakageCheck"]["shippingIsolationReport"]["runtimeProvenance"] = and_prov

        # Boolean count & null provenance must also fail closed
        web_prov = self._make_valid_runtime_provenance("windows")
        web_prov["verifiedFindingCount"] = True
        web_prov["verifiedFindings"] = [web_prov["verifiedFindings"][0]]
        manifest["targets"]["web"]["leakageCheck"]["shippingIsolationReport"]["runtimeProvenance"] = web_prov
        manifest["targets"]["ios"]["leakageCheck"]["shippingIsolationReport"]["runtimeProvenance"] = None

        report = agg.aggregate_release_bundle(manifest)
        self.assertEqual(report["verdict"], "FAILED")
        self.assertEqual(report["failedPlatforms"], ["windows", "web", "android", "ios"])
        rule_ids = {f["ruleId"] for f in report["findings"]}
        self.assertIn("RUNTIME_PROVENANCE_COUNT_MISMATCH", rule_ids)
        self.assertIn("RUNTIME_PROVENANCE_SCHEMA", rule_ids)
        self.assertIn("RUNTIME_PROVENANCE_INVALID_MANIFEST_SHA256", rule_ids)
        self.assertIn("RUNTIME_PROVENANCE_MISSING_METADATA", rule_ids)
        self.assertIn("RUNTIME_PROVENANCE_METADATA_MISMATCH", rule_ids)
        self.assertIn("INVALID_RUNTIME_PROVENANCE", rule_ids)

    # 19. Smuggled DEV_INSPECT_SYMBOL or other non-LOCAL_WORKSPACE_PATH rule -> FAILED
    def test_19_rejects_non_local_path_rule_in_runtime_provenance(self) -> None:
        manifest = _make_full_manifest()
        win_prov = self._make_valid_runtime_provenance("windows")
        win_prov["verifiedFindings"][0]["ruleId"] = "DEV_INSPECT_SYMBOL"
        win_prov["verifiedFindings"][0]["category"] = "dev_inspect"
        manifest["targets"]["windows"]["leakageCheck"]["shippingIsolationReport"]["runtimeProvenance"] = win_prov

        and_prov = self._make_valid_runtime_provenance("android")
        and_prov["verifiedFindings"][0]["ruleId"] = "NOVA_TRACE_SYMBOL"
        manifest["targets"]["android"]["leakageCheck"]["shippingIsolationReport"]["runtimeProvenance"] = and_prov

        report = agg.aggregate_release_bundle(manifest)
        self.assertEqual(report["verdict"], "FAILED")
        self.assertEqual(report["failedPlatforms"], ["windows", "android"])
        win_rules = {f["ruleId"] for f in report["platforms"]["windows"]["findings"]}
        and_rules = {f["ruleId"] for f in report["platforms"]["android"]["findings"]}
        self.assertIn("RUNTIME_PROVENANCE_FORBIDDEN_RULE", win_rules)
        self.assertIn("RUNTIME_PROVENANCE_FORBIDDEN_RULE", and_rules)

    # 20. Smuggled forbidden debug binaries in runtimeProvenance -> FAILED
    def test_20_rejects_forbidden_debug_binaries_in_runtime_provenance(self) -> None:
        for debug_rel in (
            "dotnet/shared/Microsoft.NETCore.App/10.0.14/createdump.exe",
            "dotnet/shared/Microsoft.NETCore.App/10.0.14/mscordbi.dll",
            "dotnet/shared/Microsoft.NETCore.App/10.0.14/mscordaccore_amd64_amd64_10.0.14.dll",
            "dotnet/shared/Microsoft.NETCore.App/10.0.14/Microsoft.DiaSymReader.Native.amd64.dll",
        ):
            with self.subTest(debug_rel=debug_rel):
                manifest = _make_full_manifest()
                prov = self._make_valid_runtime_provenance("windows")
                prov["verifiedFiles"].append(debug_rel)
                prov["verifiedFindings"][0]["location"] = f"{debug_rel}!pdb"
                manifest["targets"]["windows"]["leakageCheck"]["shippingIsolationReport"]["runtimeProvenance"] = prov
                report = agg.aggregate_release_bundle(manifest)
                self.assertEqual(report["verdict"], "FAILED")
                win_rules = {f["ruleId"] for f in report["platforms"]["windows"]["findings"]}
                self.assertIn("RUNTIME_PROVENANCE_FORBIDDEN_DEBUG_BINARY", win_rules)

    # 21. Smuggled first-party Nova/game binaries & local developer match in runtimeProvenance -> FAILED
    def test_21_rejects_first_party_binaries_and_local_workspace_match_in_provenance(self) -> None:
        for fp_rel in (
            "NovaGame.exe",
            "Game.dll",
            "NovaAndroid.dll",
            "lib/arm64-v8a/libassemblies.arm64-v8a.blob.so!NovaAndroid.dll",
            "lib/arm64-v8a/libnova_android_host.so",
            "nova.wasm",
        ):
            with self.subTest(first_party=fp_rel):
                manifest = _make_full_manifest()
                prov = self._make_valid_runtime_provenance("windows")
                prov["verifiedFiles"].append(fp_rel)
                prov["verifiedFindings"][0]["location"] = fp_rel
                manifest["targets"]["windows"]["leakageCheck"]["shippingIsolationReport"]["runtimeProvenance"] = prov
                report = agg.aggregate_release_bundle(manifest)
                self.assertEqual(report["verdict"], "FAILED")
                win_rules = {f["ruleId"] for f in report["platforms"]["windows"]["findings"]}
                self.assertIn("RUNTIME_PROVENANCE_FORBIDDEN_FIRST_PARTY_BINARY", win_rules)

        # Disallowed local workspace path or unlisted file smuggled via isolationReport alias
        manifest = _make_full_manifest()
        prov = self._make_valid_runtime_provenance("windows")
        prov["verifiedFindings"][0]["match"] = "F:/NovaEngine/engine/library/src/host.cpp"
        prov["verifiedFindings"][1]["location"] = "dotnet/shared/Microsoft.NETCore.App/10.0.14/unlisted.dll"
        iso_alias = manifest["targets"]["windows"]["leakageCheck"].pop("shippingIsolationReport")
        iso_alias["runtimeProvenance"] = prov
        manifest["targets"]["windows"]["leakageCheck"]["isolationReport"] = iso_alias
        report = agg.aggregate_release_bundle(manifest)
        self.assertEqual(report["verdict"], "FAILED")
        win_rules = {f["ruleId"] for f in report["platforms"]["windows"]["findings"]}
        self.assertIn("RUNTIME_PROVENANCE_FORBIDDEN_LOCAL_MATCH", win_rules)
        self.assertIn("RUNTIME_PROVENANCE_UNLISTED_FILE", win_rules)

    def test_22_original_v1_summaries_are_readable_but_do_not_cover_variants(self) -> None:
        original = _make_full_manifest()
        legacy = agg.aggregate_release_bundle(original)
        self.assertEqual(legacy["verdict"], "BLOCKED")
        self.assertFalse(legacy["lbaudit01Ready"])
        self.assertEqual(legacy["findingCount"], 0)
        self.assertEqual(legacy["missingVariants"], legacy["requiredVariants"])
        self.assertEqual(len(legacy["missingVariants"]), 10)
        self.assertIn("android/vulkan/managed", agg._format_text(legacy))
        row = original["targets"]["android"]
        row["language"] = "native"
        _, digest = self._write_json("old-android.json", row)
        original["targets"]["android"] = {"path": "old-android.json", "sha256": digest}
        path, pin = self._write_json("old-bundle.json", original)
        report = agg.load_and_aggregate_manifest(path, pin=pin)
        self.assertEqual(report["verdict"], "BLOCKED")
        self.assertEqual(report["platforms"]["android"]["missingVariants"],
                         ["android/gles3/managed", "android/vulkan/native", "android/vulkan/managed"])
        self.assertEqual(report["platforms"]["android"]["artifactSha256"], row["entrypoints"]["artifactSha256"])
        row["leakageCheck"]["traceLinked"] = True
        _, new_digest = self._write_json("old-android.json", row)
        original["targets"]["android"]["sha256"] = new_digest
        self.assertEqual(agg.aggregate_release_bundle(original, base_dir=self.root)["verdict"], "FAILED")

    def test_23_physical_flag_is_strict_even_when_all_variants_are_present(self) -> None:
        manifest = self._with_mobile()
        ev = manifest["targets"]["ios"]["variants"][1]["evidence"]
        del ev["isPhysicalDevice"]
        missing = agg.aggregate_release_bundle(manifest, base_dir=self.root)
        self.assertEqual(missing["verdict"], "BLOCKED")
        self.assertEqual(missing["blockers"][0]["code"], "MISSING_PHYSICAL_DEVICE")
        self.assertEqual(missing["blockers"][0]["variant"], "ios/metal/managed")
        for value in (None, 0, 1, "false", "true", [], {}):
            with self.subTest(value=value):
                ev["isPhysicalDevice"] = value
                report = agg.aggregate_release_bundle(manifest, base_dir=self.root)
                self.assertEqual(report["verdict"], "FAILED")
                self.assertIn("INVALID_PHYSICAL_DEVICE_FLAG", {f["ruleId"] for f in report["findings"]})
        ev["isPhysicalDevice"] = False
        self.assertIn("SPOOFED_DEVICE_EVIDENCE", {f["ruleId"] for f in agg.aggregate_release_bundle(manifest, base_dir=self.root)["findings"]})
        ev["deviceExecution"] = "not_run"
        del ev["isPhysicalDevice"]
        self.assertEqual(agg.aggregate_release_bundle(manifest, base_dir=self.root)["verdict"], "BLOCKED")
        ev.update(deviceExecution="passed", isPhysicalDevice=True)
        self.assertEqual(agg.aggregate_release_bundle(manifest, base_dir=self.root)["verdict"], "PASSED")

    def test_24_review_identity_requires_two_distinct_nonempty_strings(self) -> None:
        for field, code in (("author", "MISSING_AUTHOR"), ("independentReviewer", "MISSING_INDEPENDENT_REVIEW")):
            manifest = self._with_mobile()
            ev = manifest["targets"]["web"]["variants"][0]["evidence"]
            del ev[field]
            self.assertEqual(agg.aggregate_release_bundle(manifest, base_dir=self.root)["verdict"], "BLOCKED")
            for value in (None, False, 1, "  ", ["other"], " 待复核 ", "TBD", "n/A", "—"):
                with self.subTest(field=field, value=value):
                    ev[field] = value
                    report = agg.aggregate_release_bundle(manifest, base_dir=self.root)
                    self.assertEqual(report["verdict"], "BLOCKED")
                    self.assertIn(code, {b["code"] for b in report["blockers"]})
            for reviewer in ("builder", "BUILDER", "other/ Builder 、third", "BUILDER+other"):
                with self.subTest(reviewer=reviewer):
                    ev.update(author=" builder ", independentReviewer=reviewer)
                    report = agg.aggregate_release_bundle(manifest, base_dir=self.root)
                    self.assertEqual(report["verdict"], "FAILED")
                    self.assertIn("SELF_REVIEW_REJECTED", {f["ruleId"] for f in report["findings"]})
            ev["independentReviewer"] = "reviewer"
            self.assertEqual(agg.aggregate_release_bundle(manifest, base_dir=self.root)["verdict"], "PASSED")

    def test_25_one_absent_variant_blocks_and_replacement_by_duplicate_fails(self) -> None:
        for platform, entry in self._with_mobile()["targets"].items():
            for index, row in enumerate(entry["variants"]):
                key = f"{platform}/{row['linkIsolation']['backend']}/{row['language']}"
                with self.subTest(missing=key):
                    manifest = self._with_mobile()
                    cells = manifest["targets"][platform]["variants"]
                    cells.pop(index)
                    partial = agg.aggregate_release_bundle(manifest, base_dir=self.root)
                    self.assertEqual(partial["verdict"], "BLOCKED")
                    self.assertEqual(partial["missingVariants"], [key])
                    self.assertEqual(partial["blockedPlatforms"], [platform])
                    cells.append(copy.deepcopy(cells[0]))
                    duplicate = agg.aggregate_release_bundle(manifest, base_dir=self.root)
                    self.assertEqual(duplicate["verdict"], "FAILED")
                    self.assertIn("DUPLICATE_VARIANT", {f["ruleId"] for f in duplicate["findings"]})
                    self.assertEqual(duplicate["missingVariants"], [key])
                    cells[-1] = row
                    self.assertEqual(agg.aggregate_release_bundle(manifest, base_dir=self.root)["verdict"], "PASSED")

    def test_26_distinct_build_identity_content_and_backend_are_checked_per_variant(self) -> None:
        for field in ("receiptSha256", "buildId", "artifactSha256", "contentRevision", "archives"):
            with self.subTest(field=field):
                manifest = self._with_mobile()
                first, _, _, last = manifest["targets"]["android"]["variants"]
                reason = "VARIANT_IDENTITY_REPLAY"
                if field == "receiptSha256":
                    last["evidence"][field] = first["evidence"][field]
                elif field == "artifactSha256":
                    last["entrypoints"][field] = first["entrypoints"][field]
                    last["leakageCheck"]["shippingIsolationReport"]["sha256"] = first["entrypoints"][field]
                elif field == "buildId":
                    last[field] = first[field]
                elif field == "contentRevision":
                    last["assetDelivery"]["slots"]["q"][field] = _sha_hex("different cooked assets")
                    reason = "VARIANT_CONTENT_MISMATCH"
                else:
                    last["linkIsolation"][field] = first["linkIsolation"][field]
                    reason = "ANDROID_BACKEND_CONTAMINATION"
                report = agg.aggregate_release_bundle(manifest, base_dir=self.root)
                self.assertEqual(report["verdict"], "FAILED")
                self.assertIn((reason, "android/vulkan/managed"),
                              {(f["ruleId"], f["variant"]) for f in report["findings"]})

        # One index.html can bootstrap both Web packages. Receipts/builds must still differ.
        manifest = self._with_mobile()
        first, second = manifest["targets"]["web"]["variants"]
        second["entrypoints"]["artifactSha256"] = first["entrypoints"]["artifactSha256"]
        second["leakageCheck"]["shippingIsolationReport"]["sha256"] = first["entrypoints"]["artifactSha256"]
        self.assertEqual(agg.aggregate_release_bundle(manifest, base_dir=self.root)["verdict"], "PASSED")
        second["buildId"] = first["buildId"]
        self.assertEqual(agg.aggregate_release_bundle(manifest, base_dir=self.root)["verdict"], "FAILED")

    def test_27_reject_bad_variant_structure_unpinned_references_and_invalid_flags(self) -> None:
        manifest = self._with_mobile()
        original = manifest["targets"]["android"]
        for replacement in ({"variants": {}}, {"variants": [None]}, {"variants": [], "path": "fake.json"},
                            {"variants": [original]}, {"variants": [{"path": "file.json", "sha256": None}]}):
            with self.subTest(replacement=replacement), self.assertRaises(agg.ReleaseBundleError):
                manifest["targets"]["android"] = replacement
                agg.aggregate_release_bundle(manifest, base_dir=self.root)
        manifest["targets"]["android"] = original
        row = original["variants"][2]
        row["entrypoints"]["androidDebuggable"] = 1
        del row["assetDelivery"]["slots"]["q"]
        self._write_json("iso.json", row["leakageCheck"]["shippingIsolationReport"])
        row["leakageCheck"]["shippingIsolationReport"] = {"path": "iso.json", "sha256": None}
        report = agg.aggregate_release_bundle(manifest, base_dir=self.root)
        self.assertEqual(report["verdict"], "FAILED")
        self.assertEqual({f["ruleId"] for f in report["findings"]},
                         {"INVALID_DEBUG_FLAG", "MISSING_DELIVERY_PAIR", "INVALID_ISOLATION_REPORT_REF"})

    def test_28_all_done_is_still_only_repo_readiness(self) -> None:
        for rel in agg.REQUIRED_PREAUDIT_SCRIPTS:
            path = self.root / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.touch()
        specs = self.root / "specs/010-library"
        specs.mkdir(parents=True)
        items = ["LBAUDIT-01", *(item for spec in agg.PLATFORM_SPEC.values() for item in spec["workItems"])]
        (specs / "work.md").write_text("".join(f"|{item}|-|-|-|-|-|-|Done|\n" for item in items))
        (specs / "tasks.md").write_text("|TASK-010-14|-|-|-|-|Done|-|-|\n")
        result = agg.audit_repo_release_readiness(self.root)
        self.assertEqual(result["mode"], "repo_readiness")
        self.assertEqual((result["task01014Status"], result["lbaudit01Status"]), ("Done", "Done"))
        self.assertEqual(result["verdict"], "BLOCKED")
        self.assertFalse(result["lbaudit01Ready"])
        self.assertEqual(result["passedPlatforms"], [])
        self.assertEqual(result["blockedPlatforms"], list(agg.REQUIRED_PLATFORMS))
        self.assertEqual({b["code"] for b in result["blockers"]}, {"RELEASE_BUNDLE_NOT_PINNED"})
        self.assertEqual(agg.main(["--repo-root", str(self.root), "--strict-release-gate", "--quiet"]), 2)
        path.unlink()
        self.assertEqual(agg.audit_repo_release_readiness(self.root)["verdict"], "FAILED")

    def test_29_one_physical_flag_or_one_browser_never_covers_both(self) -> None:
        report = agg.aggregate_release_bundle(_make_variant_manifest())
        self.assertEqual(report["verdict"], "BLOCKED")
        self.assertEqual(report["blockedPlatforms"], ["web"])
        self.assertEqual({b["code"] for b in report["blockers"]}, {"MISSING_MOBILE_WEB_MATRIX"})
        manifest = self._with_mobile()
        inputs = json.loads((self.root / "inputs.json").read_bytes())
        for browser in ("android-chrome", "ios-safari"):
            with self.subTest(missing=browser):
                partial = copy.deepcopy(inputs)
                for kind in ("sessions", "screenshots"):
                    partial[kind] = [row for row in partial[kind] if browser not in row["file"]]
                _, pin = self._write_json("inputs.json", partial)
                manifest["mobileWeb"]["inputs"]["sha256"] = pin
                report = agg.aggregate_release_bundle(manifest, base_dir=self.root)
                self.assertEqual(report["verdict"], "BLOCKED")
                self.assertFalse(report["lbaudit01Ready"])
                self.assertEqual({b["code"] for b in report["blockers"]}, {"INCOMPLETE_MOBILE_WEB_MATRIX"})
                mobile = report["platforms"]["web"]["mobileWeb"]
                self.assertEqual((mobile["passedCells"], mobile["totalCells"]), (4, 8))
                self.assertEqual(list(mobile["missing"]), [browser])
        report = agg.aggregate_release_bundle(self._with_mobile(), base_dir=self.root)
        self.assertEqual(report["verdict"], "PASSED")
        self.assertEqual(report["platforms"]["web"]["mobileWeb"]["passedCells"], 8)

    def test_30_replay_rejects_mixed_batches_and_substituted_web_packages(self) -> None:
        manifest = self._with_mobile()
        row = manifest["targets"]["web"]["variants"][1]
        row.pop("sourceEvidence")
        missing = agg.aggregate_release_bundle(manifest, base_dir=self.root)
        self.assertEqual(missing["verdict"], "BLOCKED")
        self.assertEqual({b["code"] for b in missing["blockers"]}, {"MISSING_WEB_MATRIX_PIN"})
        files = self._mobile["builds"]["web/shipping/managed"]["files"]
        directory = _sha_hex("".join(f"{name}:{files[name]}\n" for name in sorted(files)))
        row["sourceEvidence"] = {"artifactScope": "app-directory", "matrixSha256": self._mobile["matrix_pin"]}
        row["entrypoints"]["artifactSha256"] = directory
        row["leakageCheck"]["shippingIsolationReport"]["sha256"] = directory
        self.assertEqual(agg.aggregate_release_bundle(manifest, base_dir=self.root)["verdict"], "PASSED")
        for field in ("buildId", "evidence.receiptSha256", "sourceEvidence.matrixSha256",
                      "assetDelivery.slots.q.packs.startup.sha256", "entrypoints.artifactSha256"):
            with self.subTest(field=field):
                broken = copy.deepcopy(manifest)
                target = broken["targets"]["web"]["variants"][1]
                obj = target
                *parents, key = field.split(".")
                for name in parents:
                    obj = obj[name]
                obj[key] = _sha_hex("other batch")
                if field == "entrypoints.artifactSha256":
                    target["leakageCheck"]["shippingIsolationReport"]["sha256"] = obj[key]
                result = agg.aggregate_release_bundle(broken, base_dir=self.root)
                self.assertEqual(result["verdict"], "FAILED")
                self.assertIn(("MOBILE_WEB_BUILD_MISMATCH", "web/webgl2/managed"),
                              {(f["ruleId"], f["variant"]) for f in result["findings"]})

    def test_31_recheck_pinned_inputs_even_after_repinning_simulated_session(self) -> None:
        manifest = self._with_mobile()
        refs = manifest["mobileWeb"]
        for replacement in ({"verdict": "PASSED"}, {"matrix": refs["matrix"], "inputs": {"path": "inputs.json"}},
                            {**refs, "matrix": {"path": "matrix.json", "sha256": _sha_hex("stale")}}):
            with self.subTest(refs=replacement), self.assertRaises(agg.ReleaseBundleError):
                agg.aggregate_release_bundle({**manifest, "mobileWeb": replacement}, base_dir=self.root)
        inputs = json.loads((self.root / "inputs.json").read_bytes())
        session = inputs["sessions"][0]
        record = json.loads((self.root / session["file"]).read_bytes())
        record["environment"]["emulated"] = True
        _, pin = self._write_json(session["file"], record)
        with self.assertRaisesRegex(agg.ReleaseBundleError, "digest mismatch"):
            agg.aggregate_release_bundle(manifest, base_dir=self.root)
        session["sha256"] = pin
        _, inputs_pin = self._write_json("inputs.json", inputs)
        refs["inputs"]["sha256"] = inputs_pin
        with self.assertRaisesRegex(agg.ReleaseBundleError, "emulated"):
            agg.aggregate_release_bundle(manifest, base_dir=self.root)


if __name__ == "__main__":
    unittest.main()
