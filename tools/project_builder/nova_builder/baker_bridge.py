"""Bridge invoking tools/asset_baker/baker.py to emit a verified multi-asset CookedBundle."""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
from typing import Any

from .crypto import sha256_hex
from .path_safety import PathTraversalError, safe_join

REPO_ROOT = Path(__file__).resolve().parents[3]
BAKER_CLI = REPO_ROOT / "tools" / "asset_baker" / "baker.py"

BAKER_VALID_KINDS = frozenset({
    "Texture", "Atlas", "Material", "Prefab", "Scene",
    "Font", "UIDocument", "UIStyle", "Script", "Blob",
})

_FONT_EXTENSIONS = (".ttf", ".otf", ".woff2", ".woff")


class BakerBridgeError(RuntimeError):
    def __init__(self, code: str, message: str, details: dict[str, Any] | None = None):
        super().__init__(message)
        self.code = code
        self.message = message
        self.details = details or {}


def _tree_hash(directory: Path) -> str:
    """Exact match with tools/asset_baker/nova_baker/cook.py::tree_hash()."""
    h = hashlib.sha256()
    for path in sorted(directory.rglob("*")):
        if path.is_file():
            h.update(path.relative_to(directory).as_posix().encode("utf-8") + b"\0")
            h.update(path.stat().st_size.to_bytes(8, "little"))
            with path.open("rb") as stream:
                while block := stream.read(65536):
                    h.update(block)
    return h.hexdigest()


def _infer_baker_kind(rel_path: str, raw_bytes: bytes) -> str:
    low = rel_path.lower()
    if low.endswith(".png"):
        return "Texture"
    if low.endswith(".rml"):
        return "UIDocument"
    if low.endswith(".rcss"):
        return "UIStyle"
    if low.endswith(".das"):
        return "Script"
    if low.endswith(_FONT_EXTENSIONS):
        return "Font"
    if low.endswith(".json"):
        try:
            obj = json.loads(raw_bytes.decode("utf-8-sig"))
            if isinstance(obj, dict):
                return "Scene"
        except (UnicodeDecodeError, json.JSONDecodeError):
            pass
        return "Blob"
    return "Blob"


def _run_baker_cli(argv: list[str], *, cwd: Path, env: dict[str, str], timeout: int = 120) -> tuple[int, str, str]:
    """Invoke tools/asset_baker/baker.py with shell=False and python -B."""
    completed = subprocess.run(
        [sys.executable, "-B", str(BAKER_CLI), *argv],
        cwd=str(cwd),
        env=env,
        shell=False,
        stdin=subprocess.DEVNULL,
        timeout=timeout,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        check=False,
    )
    return (
        completed.returncode,
        completed.stdout.decode("utf-8", errors="replace"),
        completed.stderr.decode("utf-8", errors="replace"),
    )


def verify_cooked_bundle_dir(
    cooked_dir: Path,
    *,
    expected_profile: str | None = None,
    expected_tree: str | None = None,
) -> dict[str, Any]:
    """Independently verify cooked_manifest.json + every versions/<tree>/<guid>.bin on disk."""
    manifest_path = cooked_dir / "cooked_manifest.json"
    if not manifest_path.is_file():
        raise BakerBridgeError("missing_cooked_manifest", f"Missing cooked_manifest.json in {cooked_dir}")
    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise BakerBridgeError("invalid_cooked_manifest", f"Malformed cooked_manifest.json: {exc}") from exc

    if not isinstance(manifest, dict) or manifest.get("schema") != 1:
        raise BakerBridgeError("invalid_cooked_manifest", f"Unsupported CookedBundle schema: {manifest.get('schema')!r}")
    profile = manifest.get("profile")
    if expected_profile is not None and profile != expected_profile:
        raise BakerBridgeError(
            "cooked_bundle_profile_mismatch",
            f"CookedBundle profile '{profile}' != expected '{expected_profile}'",
            {"expected": expected_profile, "actual": profile},
        )
    tree = manifest.get("tree")
    if not isinstance(tree, str) or len(tree) != 64:
        raise BakerBridgeError("invalid_cooked_manifest", f"Invalid CookedBundle tree hash: {tree!r}")
    if expected_tree is not None and tree != expected_tree:
        raise BakerBridgeError(
            "cooked_bundle_tree_mismatch",
            f"CookedBundle tree '{tree}' != expected '{expected_tree}'",
            {"expected": expected_tree, "actual": tree},
        )
    assets = manifest.get("assets")
    if not isinstance(assets, list) or not assets:
        raise BakerBridgeError("empty_cooked_bundle", "CookedBundle manifest contains zero assets")

    ver_dir = cooked_dir / "versions" / tree
    if not ver_dir.is_dir():
        raise BakerBridgeError("missing_cooked_version_dir", f"Missing CookedBundle version dir versions/{tree}")

    actual_tree = _tree_hash(ver_dir)
    if actual_tree != tree:
        raise BakerBridgeError(
            "cooked_bundle_tree_mismatch",
            f"CookedBundle tree hash mismatch: manifest={tree} vs recomputed={actual_tree}",
            {"expected": tree, "actual": actual_tree},
        )

    seen_guids: set[str] = set()
    for row in assets:
        if not isinstance(row, dict):
            raise BakerBridgeError("invalid_cooked_manifest", "CookedBundle asset row must be an object")
        guid = row.get("guid")
        atype = row.get("type")
        size = row.get("size")
        sha = row.get("sha256")
        if not isinstance(guid, str) or not re.fullmatch(r"[0-9a-f]{16}", guid) or guid in seen_guids:
            raise BakerBridgeError("invalid_cooked_manifest", f"Invalid or duplicate CookedBundle guid '{guid}'")
        if not isinstance(atype, str) or atype not in BAKER_VALID_KINDS:
            raise BakerBridgeError("invalid_cooked_manifest", f"Unsupported CookedBundle asset type '{atype}'")
        seen_guids.add(guid)
        blob = ver_dir / f"{guid}.bin"
        if not blob.is_file():
            raise BakerBridgeError("missing_cooked_artifact", f"Missing CookedBundle blob versions/{tree}/{guid}.bin")
        raw = blob.read_bytes()
        if len(raw) != int(size):
            raise BakerBridgeError(
                "cooked_artifact_size_mismatch",
                f"CookedBundle blob {guid}.bin size mismatch: expected {size}, got {len(raw)}",
            )
        actual_sha = sha256_hex(raw)
        if actual_sha != sha:
            raise BakerBridgeError(
                "cooked_artifact_digest_mismatch",
                f"CookedBundle blob {guid}.bin SHA-256 mismatch: expected {sha}, got {actual_sha}",
            )
    return manifest


def cook_project_bundle_with_nova_baker(
    *,
    project_cfg: dict[str, Any],
    validated_dep_paths: dict[str, Path],
    source_fingerprints: dict[str, str],
    staging_parent: Path,
    package_stage: Path,
    baker_profile: str = "web_webgl2",
    exclude_paths: set[str] | None = None,
    cache_dir: Path | None = None,
) -> dict[str, Any] | None:
    """Stage project assets cleanly and invoke tools/asset_baker/baker.py to emit content/cooked/ CookedBundle."""
    if not BAKER_CLI.is_file():
        raise BakerBridgeError("missing_nova_baker", f"Missing nova_baker CLI: {BAKER_CLI}")

    excluded = set(exclude_paths or ())
    explicit_entries = project_cfg.get("cookedAssets")
    asset_specs: list[dict[str, Any]] = []
    seen_paths: set[str] = set()

    if explicit_entries is not None:
        if not isinstance(explicit_entries, list):
            raise BakerBridgeError("invalid_cooked_assets", "'cookedAssets' must be a JSON array")
        for idx, item in enumerate(explicit_entries):
            if not isinstance(item, dict):
                raise BakerBridgeError("invalid_cooked_assets", f"cookedAssets[{idx}] must be an object")
            rel = item.get("path")
            kind = item.get("kind")
            if not isinstance(rel, str) or rel not in validated_dep_paths:
                raise BakerBridgeError(
                    "invalid_cooked_assets",
                    f"cookedAssets[{idx}].path '{rel}' must be listed in requiredProjectFiles",
                )
            if not isinstance(kind, str) or kind not in BAKER_VALID_KINDS:
                raise BakerBridgeError("invalid_cooked_assets", f"Unsupported cookedAssets[{idx}].kind '{kind}'")
            if rel in seen_paths:
                raise BakerBridgeError("invalid_cooked_assets", f"Duplicate cookedAssets[{idx}].path '{rel}'")
            seen_paths.add(rel)
            if rel in excluded:
                continue
            asset_specs.append({
                "path": rel,
                "kind": kind,
                "guid": item.get("guid"),
                "dependencies": item.get("dependencies", []),
                "params": item.get("params"),
            })

    # Include all remaining bakeable requiredProjectFiles so multi-asset CookedBundle covers project content.
    for rel in sorted(validated_dep_paths):
        if rel in excluded or rel in seen_paths:
            continue
        raw = validated_dep_paths[rel].read_bytes()
        if sha256_hex(raw) != source_fingerprints[rel]:
            raise BakerBridgeError("source_changed", f"Source '{rel}' changed during baking")
        if not raw:
            continue
        kind = _infer_baker_kind(rel, raw)
        seen_paths.add(rel)
        asset_specs.append({
            "path": rel,
            "kind": kind,
            "guid": None,
            "dependencies": [],
            "params": None,
        })

    if not asset_specs:
        return None

    work_dir = staging_parent / "baker_work"
    if work_dir.exists():
        shutil.rmtree(work_dir)
    src_dir = work_dir / "src"
    out_dir = work_dir / "out"
    baker_cache = (cache_dir / "baker_cache") if cache_dir is not None else (work_dir / "cache")
    src_dir.mkdir(parents=True, exist_ok=True)
    out_dir.mkdir(parents=True, exist_ok=True)
    baker_cache.mkdir(parents=True, exist_ok=True)

    # Clean env without leaking test-only fail-last unless explicitly passed.
    baker_env = {k: v for k, v in os.environ.items() if k != "NOVA_BAKER_TEST_FAIL_LAST"}
    baker_env["PYTHONDONTWRITEBYTECODE"] = "1"
    baker_env["PYTHONUTF8"] = "1"

    # Stage source files (never mutating project_dir!).
    for spec in asset_specs:
        rel = spec["path"]
        try:
            staged_file = safe_join(src_dir, rel, label="baker staged asset")
        except PathTraversalError as exc:
            raise BakerBridgeError("path_traversal_rejected", str(exc)) from exc
        staged_file.parent.mkdir(parents=True, exist_ok=True)
        raw = validated_dep_paths[rel].read_bytes()
        if sha256_hex(raw) != source_fingerprints[rel]:
            raise BakerBridgeError("source_changed", f"Source '{rel}' changed during baking")
        staged_file.write_bytes(raw)

    # Keep the baker isolated. A single registration request also permits forward references.
    spec_file = work_dir / "register.json"
    spec_file.write_bytes(json.dumps(asset_specs, sort_keys=True, separators=(",", ":")).encode("utf-8"))
    rc, out_txt, err_txt = _run_baker_cli(
        ["register-batch", str(src_dir), str(spec_file)], cwd=work_dir, env=baker_env,
    )
    if rc:
        raise BakerBridgeError(
            "asset_bake_failed", f"nova_baker register-batch failed (rc={rc}): {err_txt.strip() or out_txt.strip()}",
            {"stderr": err_txt.strip()},
        )
    try:
        guid_by_path = json.loads(out_txt)["guids"]
        if (not isinstance(guid_by_path, dict)
                or set(guid_by_path) != {spec["path"] for spec in asset_specs}
                or not all(isinstance(guid, str) and re.fullmatch(r"[0-9a-f]{16}", guid) for guid in guid_by_path.values())
                or len(set(guid_by_path.values())) != len(asset_specs)):
            raise ValueError("baker returned incomplete or duplicate IDs")
        expected_types = {}
        for spec in asset_specs:
            rel = spec["path"]
            guid = guid_by_path[rel]
            metadata = json.loads(safe_join(src_dir, rel + ".meta").read_bytes())
            if (metadata["guid"] != guid or metadata["type"] != spec["kind"]
                    or (spec["guid"] is not None and int(spec["guid"], 16) != int(guid, 16))):
                raise ValueError(f"registration disagrees with source metadata for {rel}")
            expected_types[guid] = spec["kind"]
    except (ValueError, KeyError, TypeError, OSError, PathTraversalError) as exc:
        raise BakerBridgeError("asset_bake_failed", f"Malformed nova_baker batch reply: {out_txt}") from exc

    # Run nova_baker cook!
    rc, cook_out, cook_err = _run_baker_cli(
        [
            "cook",
            str(src_dir),
            "--output",
            str(out_dir),
            "--cache",
            str(baker_cache),
            "--profile",
            baker_profile,
        ],
        cwd=work_dir,
        env=baker_env,
    )
    if rc != 0:
        raise BakerBridgeError(
            "asset_bake_failed",
            f"nova_baker cook failed (rc={rc}): {cook_err.strip() or cook_out.strip()}",
            {"profile": baker_profile, "stderr": cook_err.strip()},
        )
    try:
        cook_reply = json.loads(cook_out)
        tree_sha = str(cook_reply["tree"])
    except (ValueError, KeyError) as exc:
        raise BakerBridgeError("asset_bake_failed", f"Malformed nova_baker cook reply: {cook_out}") from exc

    # Verify freshly cooked bundle before copying into package_stage/content/cooked/.
    cooked_manifest = verify_cooked_bundle_dir(out_dir, expected_profile=baker_profile, expected_tree=tree_sha)
    if {row["guid"]: row["type"] for row in cooked_manifest["assets"]} != expected_types:
        raise BakerBridgeError("invalid_cooked_manifest", "Cooked asset GUIDs or kinds differ from registration")

    dst_cooked = package_stage / "content" / "cooked"
    if dst_cooked.exists():
        shutil.rmtree(dst_cooked)
    dst_ver = dst_cooked / "versions" / tree_sha
    dst_ver.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(out_dir / "cooked_manifest.json", dst_cooked / "cooked_manifest.json")
    for row in cooked_manifest["assets"]:
        g = row["guid"]
        shutil.copyfile(out_dir / "versions" / tree_sha / f"{g}.bin", dst_ver / f"{g}.bin")

    # Re-verify staged copy.
    verify_cooked_bundle_dir(dst_cooked, expected_profile=baker_profile, expected_tree=tree_sha)

    path_by_guid = {g: p for p, g in guid_by_path.items()}
    manifest_bytes = (dst_cooked / "cooked_manifest.json").read_bytes()
    return {
        "schema": int(cooked_manifest["schema"]),
        "profile": baker_profile,
        "manifestPath": "content/cooked/cooked_manifest.json",
        "manifestSha256": sha256_hex(manifest_bytes),
        "tree": tree_sha,
        "assetCount": len(cooked_manifest["assets"]),
        "rebuiltCount": len(cook_reply.get("rebuilt", [])),
        "cacheHitCount": len(cook_reply.get("hits", [])),
        "assets": [
            {
                "guid": row["guid"],
                "sourcePath": path_by_guid[row["guid"]],
                "cookedPath": f"content/cooked/versions/{tree_sha}/{row['guid']}.bin",
                "type": row["type"],
                "format": row["format"],
                "size": int(row["size"]),
                "sha256": row["sha256"],
            }
            for row in cooked_manifest["assets"]
        ],
    }


def cook_presentation_catalog_with_nova_baker(
    *,
    project_cfg: dict[str, Any],
    validated_dep_paths: dict[str, Path],
    source_fingerprints: dict[str, str],
    staging_parent: Path,
    package_stage: Path,
    baker_profile: str = "web_webgl2",
    cache_dir: Path | None = None,
) -> dict[str, Any] | None:
    """Invoke tools/asset_baker/baker.py cook-presentation to emit content/presentation/ NPAC v1 bundle (P09->P23)."""
    raw_cfg = project_cfg.get("presentationCatalog")
    if raw_cfg is None:
        return None
    if not isinstance(raw_cfg, dict):
        raise BakerBridgeError("invalid_presentation_catalog", "'presentationCatalog' must be a JSON object")
    if not BAKER_CLI.is_file():
        raise BakerBridgeError("missing_nova_baker", f"Missing nova_baker CLI: {BAKER_CLI}")

    enabled = bool(raw_cfg.get("enabled", True))
    explicit_empty = bool(raw_cfg.get("explicitEmpty", False))
    allow_spine = bool(raw_cfg.get("allowSpine", False))
    if not enabled and not explicit_empty:
        raise BakerBridgeError(
            "invalid_presentation_catalog",
            "Disabled presentationCatalog must explicitly declare 'explicitEmpty': true (V00)",
        )
    if allow_spine and not bool(project_cfg.get("featureSwitches", {}).get("spine", False)):
        raise BakerBridgeError(
            "spine_extension_disabled",
            "presentationCatalog.allowSpine=true requires featureSwitches.spine=true",
        )

    work_dir = staging_parent / "presentation_baker_work"
    if work_dir.exists():
        shutil.rmtree(work_dir)
    src_dir = work_dir / "src"
    out_dir = work_dir / "out"
    baker_cache = (cache_dir / "presentation_baker_cache") if cache_dir is not None else (work_dir / "cache")
    src_dir.mkdir(parents=True, exist_ok=True)
    out_dir.mkdir(parents=True, exist_ok=True)
    baker_cache.mkdir(parents=True, exist_ok=True)

    baker_env = {k: v for k, v in os.environ.items() if k != "NOVA_BAKER_TEST_FAIL_LAST"}
    baker_env["PYTHONDONTWRITEBYTECODE"] = "1"
    baker_env["PYTHONUTF8"] = "1"

    raw_assets = raw_cfg.get("assets", [])
    if not isinstance(raw_assets, list):
        raise BakerBridgeError("invalid_presentation_catalog", "presentationCatalog.assets must be an array")
    if explicit_empty and raw_assets:
        raise BakerBridgeError(
            "invalid_presentation_catalog",
            "presentationCatalog with explicitEmpty=true must not declare assets",
        )
    if not explicit_empty and not raw_assets:
        raise BakerBridgeError(
            "invalid_presentation_catalog",
            "Active presentationCatalog requires at least one asset or explicitEmpty=true",
        )

    staged_specs: list[dict[str, Any]] = []
    seen_paths: set[str] = set()
    for idx, item in enumerate(raw_assets):
        if not isinstance(item, dict):
            raise BakerBridgeError("invalid_presentation_catalog", f"presentationCatalog.assets[{idx}] must be an object")
        rel = item.get("path")
        kind = item.get("kind")
        if not isinstance(rel, str) or rel not in validated_dep_paths:
            raise BakerBridgeError(
                "invalid_presentation_catalog",
                f"presentationCatalog.assets[{idx}].path '{rel}' must be listed in requiredProjectFiles",
            )
        if not isinstance(kind, str) or not kind:
            raise BakerBridgeError("invalid_presentation_catalog", f"Missing kind for presentationCatalog.assets[{idx}]")
        if rel in seen_paths:
            raise BakerBridgeError("invalid_presentation_catalog", f"Duplicate presentationCatalog asset path '{rel}'")
        seen_paths.add(rel)
        try:
            staged_file = safe_join(src_dir, rel, label="presentation staged asset")
        except PathTraversalError as exc:
            raise BakerBridgeError("path_traversal_rejected", str(exc)) from exc
        staged_file.parent.mkdir(parents=True, exist_ok=True)
        raw = validated_dep_paths[rel].read_bytes()
        if sha256_hex(raw) != source_fingerprints[rel]:
            raise BakerBridgeError("source_changed", f"Source '{rel}' changed during presentation baking")
        staged_file.write_bytes(raw)
        staged_specs.append({
            "path": rel,
            "kind": kind,
            "guid": item.get("guid"),
            "dependencies": item.get("dependencies", []),
            "params": item.get("params"),
        })

    if staged_specs:
        spec_file = work_dir / "register_presentation.json"
        spec_file.write_bytes(json.dumps(staged_specs, sort_keys=True, separators=(",", ":")).encode("utf-8"))
        rc, out_txt, err_txt = _run_baker_cli(
            ["register-batch", str(src_dir), str(spec_file)], cwd=work_dir, env=baker_env,
        )
        if rc != 0:
            raise BakerBridgeError(
                "presentation_bake_failed",
                f"nova_baker register-batch failed (rc={rc}): {err_txt.strip() or out_txt.strip()}",
                {"stderr": err_txt.strip()},
            )

    argv = [
        "cook-presentation",
        str(src_dir),
        "--output", str(out_dir),
        "--cache", str(baker_cache),
        "--profile", baker_profile,
        "--variant", str(int(raw_cfg.get("variant", 0))),
        "--quality-tier", str(int(raw_cfg.get("qualityTier", 0))),
    ]
    for root_ref in raw_cfg.get("roots", []) or ():
        argv.extend(["--root", str(root_ref)])
    if allow_spine:
        argv.append("--allow-spine")
    if explicit_empty:
        argv.append("--allow-empty")

    rc, cook_out, cook_err = _run_baker_cli(argv, cwd=work_dir, env=baker_env)
    if rc != 0:
        raise BakerBridgeError(
            "presentation_bake_failed",
            f"nova_baker cook-presentation failed (rc={rc}): {cook_err.strip() or cook_out.strip()}",
            {"profile": baker_profile, "stderr": cook_err.strip()},
        )
    try:
        reply = json.loads(cook_out)
        cat_sha = str(reply["catalogSha256"])
        pay_sha = str(reply["payloadSha256"])
        pres_build_id = str(reply["buildId"])
    except (ValueError, KeyError) as exc:
        raise BakerBridgeError("presentation_bake_failed", f"Malformed cook-presentation reply: {cook_out}") from exc

    manifest_src = out_dir / "presentation_manifest.json"
    if not manifest_src.is_file():
        raise BakerBridgeError("presentation_bake_failed", "cook-presentation did not emit presentation_manifest.json")
    pres_manifest = json.loads(manifest_src.read_text(encoding="utf-8"))
    cat_entry = pres_manifest.get("catalog") if isinstance(pres_manifest.get("catalog"), dict) else {}
    pay_entry = pres_manifest.get("payload") if isinstance(pres_manifest.get("payload"), dict) else {}
    cat_rel_out = str(cat_entry.get("path", pres_manifest.get("catalogPath", "catalog.npac")))
    pay_rel_out = str(pay_entry.get("path", pres_manifest.get("payloadPath", "payloads.nbl")))
    cat_src = safe_join(out_dir, cat_rel_out, label="presentation catalog")
    pay_src = safe_join(out_dir, pay_rel_out, label="presentation payload")
    cat_bytes = cat_src.read_bytes()
    pay_bytes = pay_src.read_bytes()
    if sha256_hex(cat_bytes) != cat_sha or sha256_hex(pay_bytes) != pay_sha:
        raise BakerBridgeError("presentation_digest_mismatch", "Staged NPAC catalog/payload digest mismatch")

    dst_pres = package_stage / "content" / "presentation"
    if dst_pres.exists():
        shutil.rmtree(dst_pres)
    dst_pres.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(manifest_src, dst_pres / "presentation_manifest.json")
    dst_cat = safe_join(dst_pres, cat_rel_out, label="staged presentation catalog")
    dst_pay = safe_join(dst_pres, pay_rel_out, label="staged presentation payload")
    dst_cat.parent.mkdir(parents=True, exist_ok=True)
    dst_pay.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(cat_src, dst_cat)
    shutil.copyfile(pay_src, dst_pay)

    return {
        "protocolVersion": int(pres_manifest.get("catalogProtocolVersion", 1)),
        "profile": baker_profile,
        "buildId": pres_build_id,
        "explicitEmpty": explicit_empty,
        "spineEnabled": allow_spine,
        "computeEnabled": False,
        "manifestPath": "content/presentation/presentation_manifest.json",
        "manifestSha256": sha256_hex(manifest_src.read_bytes()),
        "catalogPath": f"content/presentation/{cat_rel_out}",
        "catalogSha256": cat_sha,
        "catalogBytes": len(cat_bytes),
        "payloadPath": f"content/presentation/{pay_rel_out}",
        "payloadSha256": pay_sha,
        "payloadBytes": len(pay_bytes),
        "recordCount": len(pres_manifest.get("records", [])),
        "rootCount": len(pres_manifest.get("roots", [])),
    }
