"""PKG-03/04, EXPORT-03/05, REL-04: Manifest generation, compliance validation, diff-build, and release checklist."""
from __future__ import annotations

import copy
import json
from pathlib import Path
import re
import struct
from typing import Any

from .baker_bridge import BakerBridgeError, verify_cooked_bundle_dir, verify_presentation_catalog_dir
from .crypto import ed25519_verify, sha256_hex
from .enhanced_profile import validate_presentation_profile_manifest
from .spine_admission import check_web_spine_receipt
from .path_safety import PathTraversalError, safe_join
from .prewarm_v2 import ShaderPackageError, extract_project_material_bindings, validate_pso_prewarm_v2
from .profiles import (
    DEV_ONLY_MODULES,
    FEATURE_PROFILES,
    RETIRED_PROFILES,
    RETIRED_TARGETS,
    ResolveError,
    resolve_feature_profile,
    validate_runtime_config,
    validate_ui_config,
)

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


def _has_valid_cook_counts(bundle: Any) -> bool:
    if not isinstance(bundle, dict) or not isinstance(bundle.get("assets"), list):
        return False
    count, hits, rebuilt = (bundle.get(key) for key in ("assetCount", "cacheHitCount", "rebuiltCount"))
    return (
        all(type(value) is int and value >= 0 for value in (count, hits, rebuilt))
        and hits + rebuilt == count == len(bundle["assets"])
    )


def normalize_manifest_for_repro(manifest: dict[str, Any]) -> dict[str, Any]:
    """Strip explicitly explainable volatile fields for offline reproducibility comparison (PKG-04)."""
    cleaned = copy.deepcopy(manifest)
    for key in VOLATILE_NORMALIZE_KEYS:
        cleaned.pop(key, None)
    bundle = cleaned.get("cookedBundle")
    if _has_valid_cook_counts(bundle):
        # PKG-04: compare as a cold cook. Keep missing or inconsistent counters observable.
        bundle["cacheHitCount"] = 0
        bundle["rebuiltCount"] = bundle["assetCount"]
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
    if so_path.is_symlink():
        return f"{so_path.as_posix()} is a symlink (symlinks forbidden in package artifacts)"
    with so_path.open("rb") as fh:
        data = fh.read(64)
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


def _unique_fields(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    obj = {}
    for name, value in pairs:
        if name in obj:
            raise ValueError(f"duplicate JSON field '{name}'")
        obj[name] = value
    return obj


def _validate_target_identity(manifest: dict[str, Any], errors: list[str]) -> str | None:
    """Re-resolve the declared combination before using it to derive package paths."""
    target, profile = manifest["target"], manifest["profile"]
    caps = manifest["capabilityTable"]
    backend = caps.get("gpuBackend")
    if not isinstance(backend, str) or not backend:
        errors.append("TARGET_ERROR: capabilityTable.gpuBackend must identify the actual backend")
        return None
    try:
        resolved = resolve_feature_profile(target, profile, {}, backend=None if target == "headless" else backend)
    except ResolveError as exc:
        errors.append(f"TARGET_ERROR [{exc.code}]: {exc.message}")
        return None

    expected = resolved["capabilityTable"]
    for field in ("target", "profile", "gpuBackend", "abis", "isRelease", "scriptProfile",
                  "programRepresentation", "dynamicScriptAllowed", "jitAllowed"):
        value = caps.get(field)
        if type(value) is not type(expected[field]) or value != expected[field]:
            errors.append(f"TARGET_ERROR: capabilityTable.{field} disagrees with {target}/{backend} and {profile}")
    required = [m for m in resolved["enabledModules"] if m.startswith("rhi_")]
    enabled = [m for m in manifest["enabledModules"] if m.startswith("rhi_")]
    if enabled != required or any(m in manifest["strippedModules"] for m in required):
        errors.append(f"TARGET_ERROR: expected RHI modules {required}, got {enabled} for {target}/{backend}")

    delivery = manifest.get("delivery", {})
    if delivery.get("renderBackend") not in (None, backend):
        errors.append("TARGET_ERROR: delivery.renderBackend disagrees with capabilityTable.gpuBackend")
    # Pre-N00 Web builds remain readable. Native compiled deliveries must identify their exact lock.
    native = target in ("windows", "android", "ios")
    if native and type(delivery.get("compiled")) is not bool:
        errors.append("TARGET_ERROR: native delivery.compiled must be a boolean")
    if "nativeBuildInputs" in delivery or "nativePackageSha256" in manifest:
        digest = manifest.get("nativePackageSha256")
        if not isinstance(digest, str) or not re.fullmatch(r"[0-9a-f]{64}", digest):
            errors.append("TARGET_ERROR: native build inputs require a valid nativePackageSha256")
        status = "locked_candidate" if "toolchainLockSha256" in manifest else "unlocked_candidate"
        if not native or delivery.get("nativeBuildInputs") != status:
            errors.append("TARGET_ERROR: delivery.nativeBuildInputs disagrees with target or toolchain lock")
    if ("toolchainLockSha256" in manifest or "toolchainTarget" in manifest
            or (native and delivery.get("compiled") is True)):
        lock = manifest.get("toolchainLockSha256")
        identity = manifest.get("toolchainTarget")
        if not isinstance(lock, str) or not re.fullmatch(r"[0-9a-f]{64}", lock):
            errors.append("TARGET_ERROR: missing or invalid toolchainLockSha256")
        if len(expected["abis"]) != 1 or identity != {
            "target": target, "backendType": backend, "profile": profile,
            "abi": expected["abis"][0], "configuration": "Release",
        }:
            errors.append("TARGET_ERROR: toolchainTarget disagrees with resolved graphics profile, ABI or configuration")
    return expected["gpuBackend"]


def _validate_shader_package(
    manifest: dict[str, Any], root: Path, artifacts: dict[str, dict[str, Any]], backend: str, errors: list[str],
    *, expected_min_ios: int | None, expected_msl: int | None,
) -> None:
    """Check the selected shader subtree and bootstrap against the outer artifact registry."""
    target = manifest["target"]
    delivery = manifest.get("delivery", {})
    declared = {s for s in artifacts if s.lower().startswith("shaders/")
                or s.lower().endswith(".nvsh") or s.lower().split("/")[-1] == "pso_prewarm.json"}
    # Discover unregistered files for rejection only. Selection always uses the resolved pair.
    present = set()
    pending = [root / "shaders"] if (root / "shaders").exists() else []
    try:
        while pending:
            item = pending.pop()
            if item.is_symlink() or item.resolve() != item:
                errors.append(f"PREWARM_ERROR: shader path must not be a link: {item.relative_to(root)}")
                return
            if item.is_dir():
                pending.extend(item.iterdir())
            else:
                present.add(item.relative_to(root).as_posix())
    except (OSError, RuntimeError) as exc:
        errors.append(f"PREWARM_ERROR: cannot inspect shader files: {exc}")
        return
    if (root / "pso_prewarm.json").exists():
        present.add("pso_prewarm.json")
    if present - declared:
        errors.append(f"PREWARM_ERROR [shader_artifact]: unregistered shader files {sorted(present - declared)}")
    if backend == "None":
        if declared or "prewarmManifest" in manifest:
            errors.append("PREWARM_ERROR: headless packages cannot include graphics artifacts")
        return
    bootstrap_path = "content/bootstrap.pak"
    if artifacts.get(bootstrap_path, {}).get("role") != "logic_content":
        errors.append("PREWARM_ERROR: bootstrap must be registered as logic_content")
        return
    try:
        bootstrap = json.loads(safe_join(root, bootstrap_path).read_bytes(), object_pairs_hook=_unique_fields)
    except (OSError, ValueError) as exc:
        errors.append(f"PREWARM_ERROR: cannot read bootstrap identity: {exc}")
        return
    if (not isinstance(bootstrap, dict) or bootstrap.get("buildId") != manifest.get("buildId")
            or bootstrap.get("profile") != manifest["profile"]):
        errors.append("PREWARM_ERROR: bootstrap buildId or profile does not match manifest")
        return
    # Native build inputs also travel in uncompiled templates. Only plain templates can omit shaders.
    if (target in ("ios", "macos", "windows") and delivery.get("kind") == "template"
            and delivery.get("compiled") is False and delivery.get("entryPoint") is None
            and "nativeBuildInputs" not in delivery and "nativePackageSha256" not in manifest
            and not declared and not present and "prewarmManifest" not in manifest
            and "prewarmManifest" not in bootstrap):
        return

    path = f"shaders/{target}/{backend}/pso_prewarm.json"
    if "pso_prewarm.json" in declared:
        errors.append("PREWARM_ERROR: formal GPU package must not ship legacy v1 'pso_prewarm.json'")
    if path not in artifacts:
        errors.append(f"PREWARM_ERROR: formal GPU package missing required v2 prewarm manifest '{path}'")
        return
    # Metal deployment versions come from the trusted target lock, never the package itself.
    versions = {"expected_min_ios": expected_min_ios, "expected_msl": expected_msl} if backend == "Metal" else {}
    try:
        package = validate_pso_prewarm_v2(
            safe_join(root, path).read_bytes(), package_root=root,
            expected_target=target, expected_backend=backend, expected_build_id=manifest.get("buildId"),
            manifest_rel_path=path, **versions,
        )
    except ShaderPackageError as exc:
        errors.append(f"PREWARM_ERROR [{exc.code}]: {exc.message}")
        return
    except (OSError, PathTraversalError) as exc:
        errors.append(f"PREWARM_ERROR: cannot read prewarm manifest: {exc}")
        return
    expected = {
        "schemaVersion": 2, "path": path, "sha256": artifacts[path].get("sha256"),
        "target": target, "backendType": backend, "totalVariants": package["totalVariants"],
        "programCount": len(package["programs"]), "pipelineCount": len(package["pipelines"]),
    }
    for source, container in (("build manifest", manifest), ("bootstrap", bootstrap)):
        if canonical_json_bytes(container.get("prewarmManifest")) != canonical_json_bytes(expected):
            errors.append(f"PREWARM_ERROR: {source} prewarm summary does not match shader package")
    expected_project_materials = extract_project_material_bindings(package)
    if expected_project_materials or "projectShaderMaterials" in manifest or "projectShaderMaterials" in bootstrap:
        for source, container in (("build manifest", manifest), ("bootstrap", bootstrap)):
            if canonical_json_bytes(container.get("projectShaderMaterials")) != canonical_json_bytes(expected_project_materials):
                errors.append(
                    f"PREWARM_ERROR [shader_coverage]: {source} projectShaderMaterials does not match shader package"
                )
    # Both v1 stages and v2 Metal libraries are registered once per distinct bundle.
    required = {path} | {stage["bundlePath"] for stage in package["stages"]}
    for name in sorted(required):
        if artifacts.get(name, {}).get("role") != "derived":
            errors.append(f"PREWARM_ERROR [shader_artifact]: '{name}' must be registered as derived")
    if declared - required:
        errors.append(f"PREWARM_ERROR [shader_artifact]: unused or cross-target files {sorted(declared - required)}")


def _validate_presentation_catalog_manifest(
    manifest: dict[str, Any],
    bootstrap: dict[str, Any] | None,
    root_dir: Path,
    artifact_by_path: dict[str, dict[str, Any]],
    target: str,
    gpu_backend: str | None,
    errors: list[str],
) -> None:
    """Validate presentationCatalog metadata, bootstrap parity, NPAC v1 binary, and Spine/Compute switches (TD-025)."""
    m_cat = manifest.get("presentationCatalog")
    b_cat = bootstrap.get("presentationCatalog") if isinstance(bootstrap, dict) else None
    pres_artifacts = sorted(p for p in artifact_by_path if p.startswith("content/presentation/"))
    if m_cat is None and b_cat is None:
        if pres_artifacts:
            errors.append(
                f"PRESENTATION_CATALOG_ERROR: presentation catalog files present without manifest presentationCatalog: {pres_artifacts}"
            )
        return
    if not isinstance(m_cat, dict):
        errors.append("PRESENTATION_CATALOG_ERROR: manifest presentationCatalog must be a JSON object")
        return
    if bootstrap is not None and canonical_json_bytes(m_cat) != canonical_json_bytes(b_cat):
        errors.append("PRESENTATION_CATALOG_ERROR: build-manifest presentationCatalog disagrees with bootstrap.pak")

    if m_cat.get("protocolVersion") != 1:
        errors.append(f"PRESENTATION_CATALOG_ERROR: unsupported protocolVersion {m_cat.get('protocolVersion')!r}")
    for bkey in ("explicitEmpty", "spineEnabled", "computeEnabled"):
        if type(m_cat.get(bkey)) is not bool:
            errors.append(f"PRESENTATION_CATALOG_ERROR: {bkey} must be a boolean")
    for ikey in ("catalogBytes", "payloadBytes", "recordCount", "rootCount"):
        val = m_cat.get(ikey)
        if type(val) is not int or val < 0:
            errors.append(f"PRESENTATION_CATALOG_ERROR: {ikey} must be a non-negative integer")
    for hkey in ("manifestSha256", "catalogSha256", "payloadSha256"):
        hval = m_cat.get(hkey)
        if not isinstance(hval, str) or not re.fullmatch(r"[0-9a-f]{64}", hval):
            errors.append(f"PRESENTATION_CATALOG_ERROR: {hkey} must be a 64-hex lowercase SHA-256")

    if gpu_backend is not None:
        expected_profile = f"{target}_{gpu_backend.lower()}" if target in ("android", "windows", "ios") else "web_webgl2"
        if m_cat.get("profile") != expected_profile:
            errors.append(
                f"PRESENTATION_CATALOG_ERROR: profile '{m_cat.get('profile')}' != expected '{expected_profile}'"
            )

    if m_cat.get("spineEnabled") is False:
        spine_mods = [m for m in manifest.get("enabledModules", []) if "spine" in str(m).lower()]
        if spine_mods:
            errors.append(
                f"PRESENTATION_CATALOG_ERROR: spineEnabled=false but enabledModules includes Spine modules: {spine_mods}"
            )
    if m_cat.get("computeEnabled") is True and gpu_backend in ("WebGL2", "GLES3", "None", "Null"):
        errors.append(
            f"PRESENTATION_CATALOG_ERROR: computeEnabled=true is forbidden on backend '{gpu_backend}'"
        )

    m_prof = manifest.get("presentationProfile")
    if isinstance(m_prof, dict):
        prof_comp = (m_prof.get("compute") or {}).get("enabled") is True
        prof_spine = (m_prof.get("spine") or {}).get("enabled") is True
        if m_cat.get("computeEnabled") != prof_comp:
            errors.append(
                "PRESENTATION_CATALOG_ERROR: presentationCatalog.computeEnabled disagrees with presentationProfile.compute.enabled"
            )
        if m_cat.get("spineEnabled") is True and not prof_spine:
            errors.append(
                "PRESENTATION_CATALOG_ERROR: presentationCatalog.spineEnabled=true conflicts with presentationProfile.spine.enabled=false"
            )

    paths_ok = True
    for pkey, skey, bkey in (
        ("manifestPath", "manifestSha256", None),
        ("catalogPath", "catalogSha256", "catalogBytes"),
        ("payloadPath", "payloadSha256", "payloadBytes"),
    ):
        rel = m_cat.get(pkey)
        if not isinstance(rel, str) or rel not in artifact_by_path:
            errors.append(f"PRESENTATION_CATALOG_ERROR: {pkey} '{rel}' missing from manifest artifacts")
            paths_ok = False
            continue
        art = artifact_by_path[rel]
        if art.get("role") != "logic_content":
            errors.append(f"PRESENTATION_CATALOG_ERROR: '{rel}' must have role 'logic_content'")
        if art.get("sha256") != m_cat.get(skey):
            errors.append(f"PRESENTATION_CATALOG_ERROR: '{rel}' sha256 disagrees with presentationCatalog.{skey}")
        if bkey is not None and art.get("sizeBytes") != m_cat.get(bkey):
            errors.append(f"PRESENTATION_CATALOG_ERROR: '{rel}' sizeBytes disagrees with presentationCatalog.{bkey}")

    if paths_ok and isinstance(m_cat.get("manifestPath"), str):
        try:
            pm_disk = safe_join(root_dir, m_cat["manifestPath"], label="presentationCatalog.manifestPath")
            verify_presentation_catalog_dir(
                pm_disk.parent,
                expected_profile=m_cat.get("profile") if isinstance(m_cat.get("profile"), str) else None,
                expected_catalog_sha256=m_cat.get("catalogSha256") if isinstance(m_cat.get("catalogSha256"), str) else None,
                expected_payload_sha256=m_cat.get("payloadSha256") if isinstance(m_cat.get("payloadSha256"), str) else None,
                expected_explicit_empty=m_cat.get("explicitEmpty") if type(m_cat.get("explicitEmpty")) is bool else None,
                expected_spine_enabled=m_cat.get("spineEnabled") if type(m_cat.get("spineEnabled")) is bool else None,
                expected_record_count=m_cat.get("recordCount") if type(m_cat.get("recordCount")) is int else None,
                expected_root_count=m_cat.get("rootCount") if type(m_cat.get("rootCount")) is int else None,
            )
        except (PathTraversalError, BakerBridgeError) as exc:
            errors.append(f"PRESENTATION_CATALOG_ERROR [{getattr(exc, 'code', 'invalid')}]: {exc}")


def _validate_runtime_ui_manifest(
    manifest: dict[str, Any],
    bootstrap: dict[str, Any] | None,
    errors: list[str],
) -> None:
    """Validate optional project-level runtime (workerThreads) and ui (defaultTheme) blocks."""
    if "runtime" in manifest and manifest["runtime"] is not None:
        try:
            validate_runtime_config(manifest["runtime"])
        except ResolveError as exc:
            errors.append(f"RUNTIME_CONFIG_ERROR [{exc.code}]: {exc.message}")
        else:
            if (
                isinstance(bootstrap, dict)
                and "runtime" in bootstrap
                and canonical_json_bytes(manifest["runtime"]) != canonical_json_bytes(bootstrap["runtime"])
            ):
                errors.append("RUNTIME_CONFIG_ERROR: build-manifest runtime disagrees with bootstrap.pak")
    elif isinstance(bootstrap, dict) and "runtime" in bootstrap:
        errors.append("RUNTIME_CONFIG_ERROR: bootstrap.pak declares runtime block missing from build-manifest.json")

    if "ui" in manifest and manifest["ui"] is not None:
        try:
            validate_ui_config(manifest["ui"])
        except ResolveError as exc:
            errors.append(f"UI_CONFIG_ERROR [{exc.code}]: {exc.message}")
        else:
            if (
                isinstance(bootstrap, dict)
                and "ui" in bootstrap
                and canonical_json_bytes(manifest["ui"]) != canonical_json_bytes(bootstrap["ui"])
            ):
                errors.append("UI_CONFIG_ERROR: build-manifest ui disagrees with bootstrap.pak")
    elif isinstance(bootstrap, dict) and "ui" in bootstrap:
        errors.append("UI_CONFIG_ERROR: bootstrap.pak declares ui block missing from build-manifest.json")


def _validate_presentation_features_manifest(
    manifest: dict[str, Any],
    bootstrap: dict[str, Any] | None,
    gpu_backend: str | None,
    errors: list[str],
) -> None:
    """Validate optional presentationFeatures summary in build-manifest.json and bootstrap.pak (TD-025)."""
    m_feat = manifest.get("presentationFeatures")
    b_feat = bootstrap.get("presentationFeatures") if isinstance(bootstrap, dict) else None
    if m_feat is None and b_feat is None:
        return
    if not isinstance(m_feat, dict):
        errors.append("PRESENTATION_FEATURES_ERROR: manifest presentationFeatures must be a JSON object")
        return
    if bootstrap is not None and canonical_json_bytes(m_feat) != canonical_json_bytes(b_feat):
        errors.append("PRESENTATION_FEATURES_ERROR: build-manifest presentationFeatures disagrees with bootstrap.pak")
    for bkey in ("spineEnabled", "computeEnabled", "officialSpineVendorAdmitted"):
        if type(m_feat.get(bkey)) is not bool:
            errors.append(f"PRESENTATION_FEATURES_ERROR: {bkey} must be a boolean")
    if m_feat.get("spineEnabled") is False:
        if any("spine" in str(m).lower() for m in manifest.get("enabledModules", [])):
            errors.append("PRESENTATION_FEATURES_ERROR: spineEnabled=false but Spine module present in enabledModules")
    if m_feat.get("computeEnabled") is True and gpu_backend in ("WebGL2", "GLES3", "None", "Null"):
        errors.append(f"PRESENTATION_FEATURES_ERROR: computeEnabled=true unsupported on backend '{gpu_backend}'")
    m_cat = manifest.get("presentationCatalog")
    if isinstance(m_cat, dict):
        if m_cat.get("spineEnabled") != m_feat.get("spineEnabled"):
            errors.append("PRESENTATION_FEATURES_ERROR: spineEnabled disagrees with presentationCatalog.spineEnabled")
        if m_cat.get("computeEnabled") != m_feat.get("computeEnabled"):
            errors.append("PRESENTATION_FEATURES_ERROR: computeEnabled disagrees with presentationCatalog.computeEnabled")
    m_prof = manifest.get("presentationProfile")
    if isinstance(m_prof, dict):
        if ((m_prof.get("spine") or {}).get("enabled") is True) != m_feat.get("spineEnabled"):
            errors.append("PRESENTATION_FEATURES_ERROR: spineEnabled disagrees with presentationProfile.spine.enabled")
        if ((m_prof.get("compute") or {}).get("enabled") is True) != m_feat.get("computeEnabled"):
            errors.append("PRESENTATION_FEATURES_ERROR: computeEnabled disagrees with presentationProfile.compute.enabled")


def validate_manifest(
    manifest_path: Path,
    *,
    strict_licenses: bool = False,
    trusted_public_keys_hex: set[str] | list[str] | tuple[str, ...] | None = None,
    expected_min_ios: int | None = None,
    expected_msl: int | None = None,
) -> dict[str, Any]:
    """Validate build-manifest.json integrity, dev-tool leakage, ABI purity, licenses, and signature (PKG-03)."""
    manifest_path = manifest_path.resolve()
    root_dir = manifest_path.parent
    errors: list[str] = []
    warnings: list[str] = []

    if not manifest_path.is_file():
        return {"ok": False, "errors": [f"Manifest not found: {manifest_path}"], "warnings": []}

    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"), object_pairs_hook=_unique_fields)
    except (OSError, ValueError) as exc:
        return {"ok": False, "errors": [f"Malformed build-manifest.json: {exc}"], "warnings": []}
    if not isinstance(manifest, dict):
        return {"ok": False, "errors": ["Malformed build-manifest.json: root must be a JSON object"], "warnings": []}
    target = manifest.get("target", "")
    profile = manifest.get("profile", "")
    if (not isinstance(target, str) or not target or not isinstance(profile, str) or not profile
            or not isinstance(manifest.get("capabilityTable"), dict)
            or not isinstance(manifest.get("delivery", {}), dict)
            or any(not isinstance(manifest.get(key), list) or not all(isinstance(m, str) for m in manifest[key])
                   for key in ("enabledModules", "strippedModules"))):
        return {"ok": False, "errors": ["TARGET_ERROR: malformed target, profile, capabilities, modules or delivery"],
                "warnings": []}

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
    valid_artifacts_for_digest: list[dict[str, Any]] = []
    if not isinstance(artifacts, list) or not artifacts:
        errors.append("Manifest has empty artifacts list")
        artifacts = []
    else:
        seen_paths: set[str] = set()
        for art in artifacts:
            if not isinstance(art, dict):
                errors.append(f"Malformed artifact entry (expected object): {art!r}")
                continue
            rel_path = art.get("path", "")
            root_source = art.get("rootSource", "")
            if not isinstance(rel_path, str) or not rel_path or not isinstance(root_source, str) or not root_source:
                errors.append(f"Artifact missing path or rootSource traceability: {art}")
                continue
            try:
                disk_path = safe_join(root_dir, rel_path, label="manifest artifact path")
            except PathTraversalError as exc:
                errors.append(f"PATH_TRAVERSAL_ERROR: {exc}")
                continue
            norm_rel = disk_path.relative_to(root_dir).as_posix()
            if rel_path != norm_rel:
                errors.append(f"NON_CANONICAL_ARTIFACT_PATH: '{rel_path}' must be normalized POSIX '{norm_rel}'")
                continue
            if norm_rel in seen_paths:
                errors.append(f"DUPLICATE_ARTIFACT_PATH: duplicate artifact path '{rel_path}'")
                continue
            seen_paths.add(norm_rel)
            unres = root_dir.joinpath(*norm_rel.split("/"))
            if unres.is_symlink() or disk_path.is_symlink():
                errors.append(f"SYMLINK_ARTIFACT_REJECTED: '{rel_path}' must not be a symlink")
                continue
            if not disk_path.is_file():
                errors.append(f"Missing artifact on disk: {rel_path}")
                continue
            raw = disk_path.read_bytes()
            declared_size = art.get("sizeBytes")
            if isinstance(declared_size, bool) or not isinstance(declared_size, int):
                errors.append(f"Artifact sizeBytes must be integer for {rel_path}: got {declared_size!r}")
                continue
            if len(raw) != declared_size:
                errors.append(f"Artifact size mismatch for {rel_path}: expected {declared_size}, got {len(raw)}")
            declared_sha = art.get("sha256")
            actual_hash = sha256_hex(raw)
            if not isinstance(declared_sha, str) or actual_hash != declared_sha:
                errors.append(f"Artifact SHA-256 mismatch for {rel_path}: expected {declared_sha}, got {actual_hash}")
            if isinstance(declared_sha, str) and isinstance(art.get("role"), str):
                valid_artifacts_for_digest.append(art)
            else:
                errors.append(f"Malformed artifact hash or role: {rel_path}")

        recomputed = compute_separate_digests(valid_artifacts_for_digest)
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
        for art in valid_artifacts_for_digest:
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
    gpu_backend = _validate_target_identity(manifest, errors)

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
                    if abi_dir.name != "arm64-v8a":
                        errors.append(f"ANDROID_ABI_ERROR: unexpected ABI directory {abi_dir.name}")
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
                wasm_arts = [a for a in valid_artifacts_for_digest if str(a.get("path", "")).lower().endswith(".wasm")]
                if sum(int(a.get("sizeBytes", 0)) for a in wasm_arts) != vals["wasmRawBytes"]:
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

    # 7d. Shader prewarm manifest v2 consistency (G12 / SHADER_PACKAGE.md) & legacy v1 rejection on formal GPU packages
    artifact_by_path = {art["path"]: art for art in valid_artifacts_for_digest}
    if gpu_backend is not None:
        _validate_shader_package(
            manifest, root_dir, artifact_by_path, gpu_backend, errors,
            expected_min_ios=expected_min_ios, expected_msl=expected_msl,
        )

    # 7e. Optional P24 presentationProfile integrity & anti-spoofing validation
    bootstrap_for_pres: dict[str, Any] | None = None
    if "content/bootstrap.pak" in artifact_by_path:
        try:
            b_obj = json.loads(safe_join(root_dir, "content/bootstrap.pak").read_bytes(), object_pairs_hook=_unique_fields)
            if isinstance(b_obj, dict):
                bootstrap_for_pres = b_obj
        except (OSError, ValueError, PathTraversalError):
            bootstrap_for_pres = None
    validate_presentation_profile_manifest(manifest, bootstrap_for_pres, errors)
    _validate_presentation_catalog_manifest(
        manifest, bootstrap_for_pres, root_dir, artifact_by_path, target, gpu_backend, errors
    )
    _validate_presentation_features_manifest(manifest, bootstrap_for_pres, gpu_backend, errors)
    _validate_runtime_ui_manifest(manifest, bootstrap_for_pres, errors)
    try:
        check_web_spine_receipt(manifest, artifact_by_path)
    except ValueError as exc:
        errors.append(f"WEB_SPINE_ERROR: {exc}")

    # 7e. CookedBundle verification (WP-10 / nova_baker multi-asset bundle integrity)
    cooked_meta = manifest.get("cookedBundle")
    if cooked_meta is not None:
        if not isinstance(cooked_meta, dict):
            errors.append("COOKED_BUNDLE_ERROR: cookedBundle must be a JSON object")
        else:
            if target in ("web", "windows", "android", "ios") and gpu_backend is not None:
                expected_profile = f"{target}_{gpu_backend.lower()}"
                if cooked_meta.get("profile") != expected_profile:
                    errors.append(f"COOKED_BUNDLE_ERROR: expected target profile '{expected_profile}'")
            cm_path = cooked_meta.get("manifestPath")
            if not isinstance(cm_path, str) or cm_path not in artifact_by_path:
                errors.append(f"COOKED_BUNDLE_ERROR: cookedBundle.manifestPath '{cm_path}' missing from artifacts")
            else:
                if artifact_by_path[cm_path].get("role") != "logic_content":
                    errors.append(f"COOKED_BUNDLE_ERROR: '{cm_path}' must have role 'logic_content'")
                try:
                    cm_disk = safe_join(root_dir, cm_path, label="cookedBundle.manifestPath")
                    cm_data = verify_cooked_bundle_dir(
                        cm_disk.parent,
                        expected_profile=cooked_meta.get("profile"),
                        expected_tree=cooked_meta.get("tree"),
                    )
                    tree_sha = cm_data["tree"]
                    cooked_rel_dir = cm_path.rsplit("/", 1)[0]
                    for row in cm_data["assets"]:
                        blob_rel = f"{cooked_rel_dir}/versions/{tree_sha}/{row['guid']}.bin"
                        if blob_rel not in artifact_by_path:
                            errors.append(f"COOKED_BUNDLE_ERROR: cooked blob '{blob_rel}' missing from manifest artifacts")
                        elif artifact_by_path[blob_rel].get("sha256") != row["sha256"]:
                            errors.append(f"COOKED_BUNDLE_ERROR: cooked blob '{blob_rel}' digest disagrees with cooked_manifest.json")
                except (PathTraversalError, BakerBridgeError) as exc:
                    errors.append(f"COOKED_BUNDLE_ERROR: {exc}")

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
    signing_key_trusted = False
    trusted_set = (
        {str(k).strip().lower() for k in trusted_public_keys_hex}
        if trusted_public_keys_hex is not None
        else None
    )
    has_sig = bool(isinstance(signing, dict) and signing.get("signatureHex"))
    has_pub = bool(isinstance(signing, dict) and signing.get("publicKeyHex"))
    if isinstance(signing, dict) and signing.get("signed") and not (has_sig and has_pub):
        errors.append("Ed25519 manifest signing block declares signed=true but is missing signatureHex or publicKeyHex")
    elif has_sig != has_pub:
        errors.append("Ed25519 manifest signing block is incomplete (requires both signatureHex and publicKeyHex)")
    elif has_sig and has_pub:
        pub_hex_norm = str(signing["publicKeyHex"]).strip().lower()
        if trusted_set is not None and pub_hex_norm not in trusted_set:
            errors.append(f"UNTRUSTED_SIGNING_KEY: manifest publicKeyHex '{pub_hex_norm}' is not in trusted keyring")
        else:
            unsigned = copy.deepcopy(manifest)
            unsigned["signing"] = {k: v for k, v in signing.items() if k != "signatureHex"}
            payload = canonical_json_bytes(unsigned)
            try:
                pub = bytes.fromhex(pub_hex_norm)
                sig = bytes.fromhex(str(signing["signatureHex"]))
                if not ed25519_verify(pub, payload, sig):
                    errors.append("Ed25519 manifest signature verification FAILED")
                else:
                    signature_verified = True
                    signing_key_trusted = trusted_set is not None
            except ValueError as exc:
                errors.append(f"Invalid hex in signing block: {exc}")

    return {
        "ok": len(errors) == 0,
        "manifestPath": str(manifest_path),
        "target": target,
        "profile": profile,
        "artifactCount": len(artifacts) if isinstance(artifacts, list) else 0,
        "licensesComplete": licenses_complete,
        "signatureVerified": signature_verified,
        "signingKeyTrusted": signing_key_trusted,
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

    excluded = set(VOLATILE_NORMALIZE_KEYS) if normalized else set()
    if normalized and all(_has_valid_cook_counts(m.get("cookedBundle")) for m in (base_raw, new_raw)):
        excluded.update(("cookedBundle.cacheHitCount", "cookedBundle.rebuiltCount"))
    return {
        "identical": base_hash == new_hash and len(diffs) == 0,
        "normalized": normalized,
        "excludedVolatileKeys": sorted(excluded),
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
