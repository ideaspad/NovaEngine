"""PKG-03/04, EXPORT-03/05, REL-04: Manifest generation, compliance validation, diff-build, and release checklist."""
from __future__ import annotations

import copy
import json
from pathlib import Path
import re
import struct
from typing import Any

from .crypto import ed25519_verify, sha256_hex
from .path_safety import PathTraversalError, safe_join
from .profiles import DEV_ONLY_MODULES, FEATURE_PROFILES, PLATFORM_POLICIES, RETIRED_PROFILES, RETIRED_TARGETS

DEV_LEAK_TOKENS = (
    "ai_probe",
    "aiprobe",
    "debug_draw",
    "debugdraw",
    "scopedcpuzone",
    "scoped_cpu_zone",
    "validation_layer",
    "validationlayer",
    "mock_platform_sdk",
    "mockplatformsdk",
)

HEX64_RE = re.compile(r"^[0-9a-fA-F]{64}$")


def is_valid_build_id(value: Any) -> bool:
    """Validate buildId matches C23-01 contract: 1..63 UTF-8 bytes, no NUL/CR/LF."""
    if not isinstance(value, str) or not value:
        return False
    if "\x00" in value or "\r" in value or "\n" in value:
        return False
    raw = value.encode("utf-8")
    return 1 <= len(raw) <= 63

# ELF e_machine values per Android ABI (little-endian uint16 at offset 18 in ELF header).
ELF_MACHINE_BY_ABI: dict[str, int] = {
    "arm64-v8a": 0xB7,    # EM_AARCH64 (183)
    "armeabi-v7a": 0x28,  # EM_ARM (40)
    "x86_64": 0x3E,       # EM_X86_64 (62)
    "x86": 0x03,          # EM_386 (3)
}

VOLATILE_NORMALIZE_KEYS = frozenset({
    "timestampUtc",
    "buildDir",
    "durationMs",
    "stageTimingsMs",
    "signature",
})


def canonical_json_bytes(obj: Any) -> bytes:
    return json.dumps(obj, sort_keys=True, separators=(",", ":"), ensure_ascii=True).encode("utf-8")


def normalize_manifest_for_repro(manifest: dict[str, Any]) -> dict[str, Any]:
    """Strip explicitly explainable volatile fields for offline reproducibility comparison (PKG-04)."""
    cleaned = copy.deepcopy(manifest)
    for key in VOLATILE_NORMALIZE_KEYS:
        cleaned.pop(key, None)
    if "signing" in cleaned and isinstance(cleaned["signing"], dict):
        cleaned["signing"] = {
            k: v for k, v in cleaned["signing"].items() if k not in ("signatureHex", "signedAtUtc")
        }
    return cleaned


def compute_separate_digests(artifacts: list[dict[str, Any]]) -> dict[str, str]:
    """Compute separate shellDigest, logicContentDigest, and derivedDigest (docs/packaging.md §2.2)."""
    buckets: dict[str, list[dict[str, Any]]] = {"shell": [], "logic_content": [], "derived": []}
    for art in sorted(artifacts, key=lambda a: a["path"]):
        role = art.get("role", "derived")
        if role not in buckets:
            role = "derived"
        buckets[role].append({"path": art["path"], "sha256": art["sha256"], "sizeBytes": art["sizeBytes"]})
    return {
        "shellDigest": sha256_hex(canonical_json_bytes(buckets["shell"])),
        "logicContentDigest": sha256_hex(canonical_json_bytes(buckets["logic_content"])),
        "derivedDigest": sha256_hex(canonical_json_bytes(buckets["derived"])),
    }


def _check_elf_abi(so_path: Path, expected_abi: str) -> str | None:
    """Verify an Android .so file carries the ELF e_machine matching expected_abi."""
    expected_machine = ELF_MACHINE_BY_ABI.get(expected_abi)
    if expected_machine is None:
        return f"unsupported ABI directory '{expected_abi}'"
    data = so_path.read_bytes()
    if len(data) < 20 or data[:4] != b"\x7fELF":
        return f"{so_path.as_posix()} is not a valid ELF binary"
    ei_data = data[5]
    if ei_data not in (1, 2):
        return f"{so_path.as_posix()} has invalid ELF endianness ({ei_data})"
    endian = "<" if ei_data == 1 else ">"
    e_machine = struct.unpack(endian + "H", data[18:20])[0]
    if e_machine != expected_machine:
        return (
            f"ABI mismatch in {so_path.as_posix()}: directory expects '{expected_abi}' "
            f"(e_machine=0x{expected_machine:x}) but ELF has e_machine=0x{e_machine:x}"
        )
    return None


def validate_manifest(manifest_path: Path, *, strict_licenses: bool = False) -> dict[str, Any]:
    """Validate build-manifest.json integrity, dev-tool leakage, ABI purity, licenses, and signature (PKG-03)."""
    manifest_path = manifest_path.resolve()
    root_dir = manifest_path.parent
    errors: list[str] = []
    warnings: list[str] = []

    if not manifest_path.is_file():
        return {"ok": False, "errors": [f"Manifest not found: {manifest_path}"], "warnings": []}

    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    target = manifest.get("target", "")
    profile = manifest.get("profile", "")
    is_release = bool(FEATURE_PROFILES.get(profile, {}).get("isRelease", True))

    # 1. Required top-level fields & separate digests
    required_fields = (
        "schemaVersion", "buildId", "projectName", "target", "profile", "engineABI",
        "shellDigest", "logicContentDigest", "derivedDigest", "capabilityTable",
        "artifacts", "enabledModules", "strippedModules", "thirdPartyLicenses",
        "fontLicenses", "privacyManifest", "toolchainVersions", "environmentGaps",
    )
    for field in required_fields:
        if field not in manifest:
            errors.append(f"Missing required manifest field: {field}")
    if "schemaVersion" in manifest and manifest.get("schemaVersion") != 1:
        errors.append(f"Unsupported manifest schemaVersion: {manifest.get('schemaVersion')}")
    if "engineABI" in manifest and manifest.get("engineABI") != 1:
        errors.append(f"Unsupported manifest engineABI: {manifest.get('engineABI')}")
    if "buildId" in manifest and not is_valid_build_id(manifest.get("buildId")):
        errors.append(f"INVALID_BUILD_ID: buildId must be 1..63 UTF-8 bytes with no NUL/CR/LF")
    if "apiSchemaSha256" in manifest:
        api_sha = manifest.get("apiSchemaSha256")
        if not isinstance(api_sha, str) or not HEX64_RE.fullmatch(api_sha):
            errors.append("INVALID_API_SCHEMA_SHA256: apiSchemaSha256 must be a 64-hex SHA-256 string")

    # 2. Verify every artifact on disk + root traceability + duplicate path check + digest recomputation
    artifacts = manifest.get("artifacts", [])
    if not isinstance(artifacts, list) or not artifacts:
        errors.append("Manifest has empty artifacts list")
    else:
        seen_paths: set[str] = set()
        for art in artifacts:
            rel_path = art.get("path", "")
            root_source = art.get("rootSource", "")
            if not rel_path or not root_source:
                errors.append(f"Artifact missing path or rootSource traceability: {art}")
                continue
            if rel_path in seen_paths:
                errors.append(f"DUPLICATE_ARTIFACT_PATH: duplicate artifact path '{rel_path}'")
                continue
            seen_paths.add(rel_path)
            try:
                disk_path = safe_join(root_dir, rel_path, label="manifest artifact path")
            except PathTraversalError as exc:
                errors.append(f"PATH_TRAVERSAL_ERROR: {exc}")
                continue
            if not disk_path.is_file():
                errors.append(f"Missing artifact on disk: {rel_path}")
                continue
            raw = disk_path.read_bytes()
            if len(raw) != int(art.get("sizeBytes", -1)):
                errors.append(f"Artifact size mismatch for {rel_path}: expected {art.get('sizeBytes')}, got {len(raw)}")
            actual_hash = sha256_hex(raw)
            if actual_hash != art.get("sha256"):
                errors.append(f"Artifact SHA-256 mismatch for {rel_path}: expected {art.get('sha256')}, got {actual_hash}")

        recomputed = compute_separate_digests(artifacts)
        for key, expected_val in recomputed.items():
            if manifest.get(key) != expected_val:
                errors.append(f"Digest mismatch for {key}: manifest={manifest.get(key)} vs recomputed={expected_val}")

    # 3. PKG-03 Dev-Tool Leakage Gate for release-* and headless profiles!
    if is_release:
        for mod in manifest.get("enabledModules", []):
            if mod in DEV_ONLY_MODULES:
                errors.append(f"DEV_TOOL_LEAK: dev-only module '{mod}' enabled in release profile '{profile}'")
        caps = manifest.get("capabilityTable", {})
        for cap_flag in ("hasDebugDraw", "hasAiProbe", "hasValidationLayer", "hasMockPlatformSdk"):
            if caps.get(cap_flag):
                errors.append(f"DEV_TOOL_LEAK: capabilityTable.{cap_flag}=true in release profile '{profile}'")
        for sym in manifest.get("linkMapSymbols", []):
            low = str(sym).lower()
            for tok in DEV_LEAK_TOKENS:
                if tok in low:
                    errors.append(f"DEV_TOOL_LEAK: link map symbol '{sym}' matches forbidden dev token '{tok}'")
                    break
        for art in artifacts:
            low_path = str(art.get("path", "")).lower()
            low_src = str(art.get("rootSource", "")).lower()
            for tok in DEV_LEAK_TOKENS:
                if tok in low_path or tok in low_src:
                    errors.append(
                        f"DEV_TOOL_LEAK: release artifact '{art.get('path')}' (root='{art.get('rootSource')}') "
                        f"matches forbidden dev token '{tok}'"
                    )
                    break
        if (root_dir / ".build_stages").exists():
            errors.append(
                "UNDECLARED_BUILD_METADATA: '.build_stages' must not be packaged inside release output directory"
            )

    # 4. Capability consistency with profile & policy
    caps = manifest.get("capabilityTable", {})
    prof_spec = FEATURE_PROFILES.get(profile)
    pol_spec = PLATFORM_POLICIES.get(target)
    if prof_spec:
        if caps.get("scriptProfile") != prof_spec["scriptProfile"]:
            errors.append(
                f"Capability mismatch: scriptProfile={caps.get('scriptProfile')} != profile {prof_spec['scriptProfile']}"
            )
        if bool(caps.get("dynamicScriptAllowed")) != bool(prof_spec["dynamicScriptAllowed"]):
            errors.append("Capability mismatch: dynamicScriptAllowed disagrees with FeatureProfile")
    if pol_spec and pol_spec.get("strictlyNoJit") and caps.get("jitAllowed"):
        errors.append(f"Policy violation: target '{target}' strictly forbids JIT")

    # 5. EXPORT-03 Subpackage closure check
    subpackages = manifest.get("subpackages", {})
    if subpackages:
        boot = subpackages.get("bootstrap")
        if not boot:
            errors.append("Subpackage table missing 'bootstrap' cold-start group")
        else:
            ext_deps = [d for d in boot.get("dependencies", []) if d != "bootstrap"]
            if ext_deps:
                errors.append(f"Bootstrap subpackage implicitly references unloaded subpackages: {ext_deps}")

    # 6. EXPORT-05 Android per-ABI ELF dependency audit
    if target == "android":
        libs_root = root_dir / "libs"
        if libs_root.is_dir():
            for abi_dir in sorted(p for p in libs_root.iterdir() if p.is_dir()):
                for so_file in sorted(abi_dir.glob("*.so")):
                    abi_err = _check_elf_abi(so_file, abi_dir.name)
                    if abi_err:
                        errors.append(f"ANDROID_ABI_ERROR: {abi_err}")

    # 7. ADR-0020 retired target / profile rejection & Web Brotli package budget check
    if target in RETIRED_TARGETS:
        errors.append(
            f"RETIRED_TARGET_ADR0020: target '{target}' retired under ADR-0020; migrate to 'web'"
        )
    if profile in RETIRED_PROFILES or profile.startswith("release-2d-minigame-"):
        errors.append(
            f"RETIRED_PROFILE_ADR0020: profile '{profile}' retired under ADR-0020; "
            f"migrate to 'release-2d-web-static' or 'release-2d-web-source'"
        )

    # 7b. Web Brotli package budget consistency check
    if target == "web" and "webBudget" in manifest:
        wb = manifest.get("webBudget")
        if not isinstance(wb, dict):
            errors.append("WEB_BUDGET_ERROR: webBudget must be an object")
        else:
            budget_keys = (
                "wasmRawBytes",
                "wasmBrotliBytes",
                "jsGlueBrotliBytes",
                "assetsBrotliBytes",
                "firstLoadTotalBrotliBytes",
            )
            vals: dict[str, int] = {}
            for k in budget_keys:
                v = wb.get(k)
                top_v = manifest.get(k)
                if type(v) is not int or v < 0:
                    errors.append(f"WEB_BUDGET_ERROR: webBudget.{k} must be a non-negative integer")
                elif top_v != v:
                    errors.append(f"WEB_BUDGET_ERROR: top-level {k} ({top_v}) != webBudget.{k} ({v})")
                else:
                    vals[k] = v
            if len(vals) == len(budget_keys):
                expected_total = vals["wasmBrotliBytes"] + vals["jsGlueBrotliBytes"] + vals["assetsBrotliBytes"]
                if vals["firstLoadTotalBrotliBytes"] != expected_total:
                    errors.append(
                        f"WEB_BUDGET_ERROR: firstLoadTotalBrotliBytes ({vals['firstLoadTotalBrotliBytes']}) != "
                        f"wasmBrotliBytes + jsGlueBrotliBytes + assetsBrotliBytes ({expected_total})"
                    )
                wasm_arts = [a for a in artifacts if str(a.get("path", "")).lower().endswith(".wasm")]
                if wasm_arts and sum(int(a.get("sizeBytes", 0)) for a in wasm_arts) != vals["wasmRawBytes"]:
                    errors.append("WEB_BUDGET_ERROR: wasmRawBytes disagrees with .wasm artifact sizeBytes")

    # 7c. Web explicit driver & static program identity verification (C22-01 + C20-01 + C19-01)
    if target == "web" and manifest.get("runtimeMode") == "runtime-2d":
        delivery = manifest.get("delivery")
        if isinstance(delivery, dict):
            if delivery.get("simulationMode") != "script-driven":
                errors.append(
                    f"SIMULATION_MODE_ERROR: Web runtime-2d delivery.simulationMode must be 'script-driven' "
                    f"(got {delivery.get('simulationMode')!r})"
                )
        static_prog = manifest.get("staticProgramManifest")
        if manifest.get("webScriptProfile") == "nano-aot" and static_prog is not None:
            if not isinstance(static_prog, dict):
                errors.append("STATIC_PROGRAM_ERROR: staticProgramManifest must be an object")
            else:
                pid = static_prog.get("programId")
                psha = static_prog.get("apiSchemaSha256")
                phash = static_prog.get("programHash")
                if not isinstance(pid, str) or not pid.strip():
                    errors.append("STATIC_PROGRAM_ERROR: staticProgramManifest.programId must be non-empty")
                if not isinstance(psha, str) or not HEX64_RE.fullmatch(psha):
                    errors.append("STATIC_PROGRAM_ERROR: staticProgramManifest.apiSchemaSha256 invalid")
                elif "apiSchemaSha256" in manifest and psha != manifest.get("apiSchemaSha256"):
                    errors.append("STATIC_PROGRAM_ERROR: staticProgramManifest.apiSchemaSha256 disagrees with manifest.apiSchemaSha256")
                if not isinstance(phash, str) or not HEX64_RE.fullmatch(phash):
                    errors.append("STATIC_PROGRAM_ERROR: staticProgramManifest.programHash invalid")

    # 7d. Shader prewarm manifest consistency (C08-01 §5.3)
    prewarm_path = root_dir / "pso_prewarm.json"
    if isinstance(artifacts, list) and any(a.get("path") == "pso_prewarm.json" for a in artifacts) and prewarm_path.is_file():
        try:
            pw = json.loads(prewarm_path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as exc:
            errors.append(f"PREWARM_ERROR: malformed pso_prewarm.json: {exc}")
        else:
            if not isinstance(pw, dict) or pw.get("schemaVersion") != 1:
                errors.append("PREWARM_ERROR: pso_prewarm.json requires schemaVersion == 1")
            else:
                tiers = pw.get("tiers")
                if not isinstance(tiers, dict):
                    errors.append("PREWARM_ERROR: pso_prewarm.json missing tiers object")
                else:
                    seen_vkeys: set[str] = set()
                    actual_total = 0
                    for tier_name, entries in tiers.items():
                        if not isinstance(entries, list):
                            errors.append(f"PREWARM_ERROR: tier '{tier_name}' must be a list")
                            continue
                        for item in entries:
                            actual_total += 1
                            vkey = item.get("variantKey") if isinstance(item, dict) else None
                            bhash = item.get("binaryHash") if isinstance(item, dict) else None
                            if not isinstance(vkey, str) or not vkey:
                                errors.append("PREWARM_ERROR: variant entry missing variantKey")
                            elif vkey in seen_vkeys:
                                errors.append(f"PREWARM_ERROR: duplicate variantKey '{vkey}' across tiers")
                            else:
                                seen_vkeys.add(vkey)
                            if not isinstance(bhash, str) or not HEX64_RE.fullmatch(bhash) or bhash == ("0" * 64):
                                errors.append(f"PREWARM_ERROR: variant '{vkey}' has invalid binaryHash")
                    if pw.get("totalVariants") != actual_total:
                        errors.append(
                            f"PREWARM_ERROR: totalVariants ({pw.get('totalVariants')}) != actual ({actual_total})"
                        )
                    req_vars = pw.get("requiredVariants")
                    if isinstance(req_vars, list):
                        for rk in req_vars:
                            if rk not in seen_vkeys:
                                errors.append(f"PREWARM_ERROR: required variant '{rk}' missing from pso_prewarm.json")
                    if pw.get("backendType") != "None" and "builtinPipelinesRequired" in pw:
                        if pw.get("builtinPipelinesRequired") != 4:
                            errors.append(
                                f"PREWARM_ERROR: builtinPipelinesRequired must be 4 for GPU backend "
                                f"(got {pw.get('builtinPipelinesRequired')!r})"
                            )

    # 8. License & privacy checks
    licenses_complete = True
    third_party_list = manifest.get("thirdPartyLicenses", [])
    if not isinstance(third_party_list, list) or not third_party_list:
        licenses_complete = False
        msg = "Missing thirdPartyLicenses entries"
        if strict_licenses:
            errors.append(msg)
        else:
            warnings.append(msg)
    for lic in (third_party_list if isinstance(third_party_list, list) else []) + manifest.get("fontLicenses", []):
        if not lic.get("license") or lic.get("license") in ("UNKNOWN", "MISSING"):
            licenses_complete = False
            msg = f"Missing/unknown license for '{lic.get('name', '<unnamed>')}'"
            if strict_licenses:
                errors.append(msg)
            else:
                warnings.append(msg)
        elif str(lic.get("name", "")).lower() == "nova_foundation" and lic.get("license") == "Apache-2.0":
            licenses_complete = False
            msg = "Mislabeled license for 'nova_foundation': expected 'MIT (Godot Engine)', got 'Apache-2.0'"
            if strict_licenses:
                errors.append(msg)
            else:
                warnings.append(msg)

    # 9. Verify optional Ed25519 signature over canonical unsigned payload
    signing = manifest.get("signing", {})
    signature_verified = False
    has_sig = bool(signing and signing.get("signatureHex"))
    has_pub = bool(signing and signing.get("publicKeyHex"))
    if signing and signing.get("signed") and not (has_sig and has_pub):
        errors.append("Ed25519 manifest signing block declares signed=true but is missing signatureHex or publicKeyHex")
    elif has_sig != has_pub:
        errors.append("Ed25519 manifest signing block is incomplete (requires both signatureHex and publicKeyHex)")
    elif has_sig and has_pub:
        unsigned = copy.deepcopy(manifest)
        unsigned["signing"] = {k: v for k, v in signing.items() if k != "signatureHex"}
        payload = canonical_json_bytes(unsigned)
        try:
            pub = bytes.fromhex(signing["publicKeyHex"])
            sig = bytes.fromhex(signing["signatureHex"])
            if not ed25519_verify(pub, payload, sig):
                errors.append("Ed25519 manifest signature verification FAILED")
            else:
                signature_verified = True
        except ValueError as exc:
            errors.append(f"Invalid hex in signing block: {exc}")

    return {
        "ok": len(errors) == 0,
        "manifestPath": str(manifest_path),
        "target": target,
        "profile": profile,
        "artifactCount": len(artifacts),
        "licensesComplete": licenses_complete,
        "signatureVerified": signature_verified,
        "errors": errors,
        "warnings": warnings,
    }


def diff_builds(base_path: Path, new_path: Path, *, normalized: bool = True) -> dict[str, Any]:
    """Compare two build-manifest.json files for offline reproducibility (PKG-04)."""
    base_raw = json.loads(base_path.read_text(encoding="utf-8"))
    new_raw = json.loads(new_path.read_text(encoding="utf-8"))

    base = normalize_manifest_for_repro(base_raw) if normalized else base_raw
    new = normalize_manifest_for_repro(new_raw) if normalized else new_raw

    base_hash = sha256_hex(canonical_json_bytes(base))
    new_hash = sha256_hex(canonical_json_bytes(new))

    diffs: list[dict[str, Any]] = []
    for digest_key in ("shellDigest", "logicContentDigest", "derivedDigest"):
        if base.get(digest_key) != new.get(digest_key):
            diffs.append({"field": digest_key, "base": base.get(digest_key), "new": new.get(digest_key)})

    base_arts = {a["path"]: a["sha256"] for a in base.get("artifacts", [])}
    new_arts = {a["path"]: a["sha256"] for a in new.get("artifacts", [])}
    for path in sorted(set(base_arts) | set(new_arts)):
        if base_arts.get(path) != new_arts.get(path):
            diffs.append({"artifact": path, "baseSha256": base_arts.get(path), "newSha256": new_arts.get(path)})

    if base != new and not diffs:
        # Find top-level differing keys.
        for key in sorted(set(base) | set(new)):
            if base.get(key) != new.get(key):
                diffs.append({"field": key, "base": base.get(key), "new": new.get(key)})

    return {
        "identical": base_hash == new_hash and len(diffs) == 0,
        "normalized": normalized,
        "excludedVolatileKeys": sorted(VOLATILE_NORMALIZE_KEYS) if normalized else [],
        "baseNormalizedSha256": base_hash,
        "newNormalizedSha256": new_hash,
        "differenceCount": len(diffs),
        "differences": diffs,
    }


def generate_release_checklist(manifest_paths: list[Path]) -> dict[str, Any]:
    """Generate per-target release readiness checklist separating technical vs channel review status (REL-04)."""
    entries: list[dict[str, Any]] = []
    for mp in manifest_paths:
        validation = validate_manifest(mp, strict_licenses=False)
        manifest = json.loads(mp.read_text(encoding="utf-8"))
        target = manifest.get("target", "")
        profile = manifest.get("profile", "")
        gaps = list(manifest.get("environmentGaps", []))
        has_mock = bool(manifest.get("capabilityTable", {}).get("hasMockPlatformSdk", False))
        licenses_ok = bool(validation.get("licensesComplete", False))
        signing_complete = bool(validation.get("signatureVerified", False))
        channel_review = manifest.get("channelReview", {})
        channel_status = channel_review.get("status", "pending_manual_review")
        smoke = manifest.get("smokeResult", {})
        delivery = manifest.get("delivery", {})
        if not isinstance(delivery, dict):
            delivery = {}
        physical_device_tested = (smoke.get("physicalDeviceExecuted") is True and
                                  delivery.get("physicalDeviceExecuted") is True)

        blockers: list[str] = []
        if not validation["ok"]:
            blockers.append("technical_validation_failed")
        # A valid signed template can be useful to an author. It cannot be
        # approved as a playable game, even with a completed channel review.
        entry = delivery.get("entryPoint")
        actual_kind = delivery.get("kind")
        expected = {
            "web": ("web_wasm", {"node_wasm", "browser_webgl2"}, "passed_node_wasm"),
        }.get(target)
        if (not expected or actual_kind != expected[0] or delivery.get("compiled") is not True or
                not isinstance(entry, str) or not entry or delivery.get("templatePayload") is not None or
                not any(a.get("path") == entry for a in manifest.get("artifacts", []))):
            blockers.append("runnable_artifact_missing")
        elif delivery.get("execution") not in expected[1] or smoke.get("status") != expected[2]:
            blockers.append("runtime_not_verified")
        if target == "web" and delivery.get("browserExecuted") is not True:
            blockers.append("browser_not_run")
        if manifest.get("linkMapEvidence") in (None, "", "not_collected", "injected_test_symbols"):
            blockers.append("link_map_not_verified")
        if not licenses_ok:
            blockers.append("missing_license")
        if has_mock:
            blockers.append("mock_sdk_present")
        if not signing_complete:
            blockers.append("missing_release_signing")
        if not physical_device_tested:
            blockers.append("physical_device_not_run")
        if channel_status != "approved":
            blockers.append("channel_review_not_approved")
        if gaps:
            blockers.append("external_environment_gaps")

        # Hard rule (REL-04): missing license or missing channel approval MUST NEVER be marked approved!
        if not blockers:
            verdict = "approved"
        elif any(b in blockers for b in ("technical_validation_failed", "missing_license", "mock_sdk_present")):
            verdict = "blocked"
        else:
            verdict = "uncertified"

        entries.append({
            "target": target,
            "profile": profile,
            "buildId": manifest.get("buildId", ""),
            "manifestPath": str(mp),
            "technicalEvidence": {
                "deliveryKind": actual_kind,
                "entryPoint": entry,
                "validationPassed": validation["ok"],
                "validationErrors": validation["errors"],
                "smokeStatus": manifest.get("smokeResult", {}).get("status", "not_run"),
                "physicalDeviceExecuted": physical_device_tested,
                "licensesComplete": licenses_ok,
                "signingVerified": signing_complete,
                "hasMockSdk": has_mock,
                "environmentGaps": gaps,
            },
            "channelReview": {
                "status": channel_status,
                "reviewer": channel_review.get("reviewer"),
                "policyDate": channel_review.get("policyDate"),
            },
            "verdict": verdict,
            "approved": verdict == "approved",
            "blockers": blockers,
        })

    return {
        "schemaVersion": 1,
        "targetCount": len(entries),
        "approvedCount": sum(1 for e in entries if e["approved"]),
        "uncertifiedCount": sum(1 for e in entries if e["verdict"] == "uncertified"),
        "blockedCount": sum(1 for e in entries if e["verdict"] == "blocked"),
        "targets": entries,
    }
