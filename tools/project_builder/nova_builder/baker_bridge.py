"""Bridge invoking tools/asset_baker/baker.py to emit a verified multi-asset CookedBundle."""
from __future__ import annotations

import hashlib
import heapq
import json
import os
from pathlib import Path
import re
import shutil
import struct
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

PRESENTATION_VALID_KINDS = frozenset({
    "Texture", "Atlas", "SpriteMap", "PrefabTree",
    "Material", "Effect", "Mesh", "Spine",
})
_NON_COMPUTE_BACKENDS = frozenset({"WebGL2", "GLES3", "None", "Null"})
_HEX16_RE = re.compile(r"^[0-9a-f]{16}$")
_HEX64_RE = re.compile(r"^[0-9a-f]{64}$")
_NPAC_HEADER = struct.Struct("<4sHH6I")
_NPAC_RECORD = struct.Struct("<QIHHQQIIII32s")
_NPAC_MAX_RECORDS = 16_384
_NPAC_MAX_EDGES = 1_048_576
_NPAC_MAX_RECORD_EDGES = 4_096
_NPAC_MAX_CATALOG_BYTES = 32 * 1024 * 1024
_NPAC_MAX_PAYLOAD_BYTES = 128 * 1024 * 1024
_NPAC_MAX_TOTAL_PAYLOAD_BYTES = 1024 * 1024 * 1024
_NPAC_KIND_TEXTURE = 1
_NPAC_KIND_ATLAS = 2
_NPAC_KIND_SPINE = 8
_NPAC_NBL1_KINDS = frozenset({3, 4, 5, 6, 7, 8})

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


def _reject_dup_json_keys(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    obj: dict[str, Any] = {}
    for k, v in pairs:
        if k in obj:
            raise ValueError(f"duplicate JSON key '{k}'")
        obj[k] = v
    return obj


def _verify_npac_v1_binary(
    cat_bytes: bytes,
    pay_bytes: bytes,
    *,
    explicit_empty: bool,
    allow_spine: bool,
) -> dict[str, Any]:
    """Independently verify NPAC v1 binary layout, payload SHA-256, reachability, acyclicity, and Spine gate."""
    if len(cat_bytes) < 32 or len(cat_bytes) > _NPAC_MAX_CATALOG_BYTES:
        raise BakerBridgeError(
            "invalid_npac_catalog",
            f"NPAC catalog byte length out of range ({len(cat_bytes)} B)",
        )
    if len(pay_bytes) > _NPAC_MAX_TOTAL_PAYLOAD_BYTES:
        raise BakerBridgeError(
            "invalid_npac_catalog",
            f"NPAC payload blob exceeds 1 GiB limit ({len(pay_bytes)} B)",
        )
    magic, major, minor, feat_bits, n_rec, n_edges, n_roots, res0, res1 = _NPAC_HEADER.unpack_from(cat_bytes, 0)
    if magic != b"NPAC":
        raise BakerBridgeError("invalid_npac_catalog", f"Bad NPAC magic: {magic!r}")
    if major != 1 or minor != 0 or feat_bits != 0 or res0 != 0 or res1 != 0:
        raise BakerBridgeError(
            "invalid_npac_catalog",
            f"Unsupported NPAC version/reserved header (v{major}.{minor}, feat={feat_bits}, res=({res0},{res1}))",
        )
    if n_rec > _NPAC_MAX_RECORDS or n_edges > _NPAC_MAX_EDGES or n_roots > n_rec:
        raise BakerBridgeError(
            "invalid_npac_catalog",
            f"NPAC header counts out of bounds (N={n_rec}, E={n_edges}, R={n_roots})",
        )
    expected_cat_len = 32 + 80 * n_rec + 4 * n_edges + 4 * n_roots
    if len(cat_bytes) != expected_cat_len:
        raise BakerBridgeError(
            "invalid_npac_catalog",
            f"NPAC catalog size {len(cat_bytes)} != header expected {expected_cat_len}",
        )
    if explicit_empty:
        if n_rec != 0 or n_edges != 0 or n_roots != 0 or len(pay_bytes) != 0:
            raise BakerBridgeError(
                "invalid_npac_catalog",
                "explicitEmpty NPAC catalog must have 0 records, 0 edges, 0 roots, and 0 payload bytes",
            )
        return {"recordCount": 0, "edgeCount": 0, "rootCount": 0, "spineRecordCount": 0}
    if n_rec == 0 or n_roots == 0:
        raise BakerBridgeError(
            "invalid_npac_catalog",
            "Non-empty NPAC catalog requires at least 1 record and 1 root",
        )

    rec_off = 32
    edge_off = rec_off + 80 * n_rec
    root_off = edge_off + 4 * n_edges

    prev_key: tuple[int, int] | None = None
    expected_pay_off = 0
    expected_edge_start = 0
    spine_count = 0
    record_edge_slices: list[tuple[int, int]] = []
    keys_by_idx: list[tuple[int, int]] = []

    for i in range(n_rec):
        (
            guid_u64, variant, kind, body_ver, content_ver,
            pay_offset, pay_len, edge_start, edge_count, reserved, rec_sha,
        ) = _NPAC_RECORD.unpack_from(cat_bytes, rec_off + i * 80)
        if guid_u64 == 0 or body_ver == 0 or content_ver == 0 or reserved != 0:
            raise BakerBridgeError("invalid_npac_catalog", f"NPAC record[{i}] invalid identity/version/reserved")
        key = (guid_u64, variant)
        if prev_key is not None and key <= prev_key:
            raise BakerBridgeError("invalid_npac_catalog", f"NPAC records not strictly ascending at index {i}")
        prev_key = key
        keys_by_idx.append(key)
        if kind < 1 or kind > 8:
            raise BakerBridgeError("invalid_npac_catalog", f"NPAC record[{i}] unknown kind={kind}")
        if kind == _NPAC_KIND_SPINE:
            spine_count += 1
            if not allow_spine:
                raise BakerBridgeError(
                    "spine_extension_disabled",
                    f"NPAC catalog contains Spine record[{i}] ({guid_u64:016x}) while Spine is disabled",
                )
        if (pay_offset != expected_pay_off or pay_len < 1 or pay_len > _NPAC_MAX_PAYLOAD_BYTES
                or pay_len > len(pay_bytes) - pay_offset):
            raise BakerBridgeError("invalid_npac_catalog", f"NPAC record[{i}] payload range invalid/non-contiguous")
        expected_pay_off += pay_len
        if rec_sha == b"\x00" * 32:
            raise BakerBridgeError("invalid_npac_catalog", f"NPAC record[{i}] zero SHA-256")
        chunk = pay_bytes[pay_offset : pay_offset + pay_len]
        if hashlib.sha256(chunk).digest() != rec_sha:
            raise BakerBridgeError("invalid_npac_catalog", f"NPAC record[{i}] payload SHA-256 mismatch")
        if kind == _NPAC_KIND_TEXTURE and (len(chunk) < 8 or chunk[:4] != b"NRG1"):
            raise BakerBridgeError("invalid_npac_catalog", f"NPAC record[{i}] invalid NRG1 header")
        if kind == _NPAC_KIND_ATLAS and (len(chunk) < 8 or chunk[:4] != b"NAT2"):
            raise BakerBridgeError("invalid_npac_catalog", f"NPAC record[{i}] invalid NAT2 header")
        if kind in _NPAC_NBL1_KINDS and (len(chunk) <= 4 or chunk[:4] != b"NBL1"):
            raise BakerBridgeError("invalid_npac_catalog", f"NPAC record[{i}] invalid NBL1 envelope")
        if edge_start != expected_edge_start or edge_count > _NPAC_MAX_RECORD_EDGES or edge_start + edge_count > n_edges:
            raise BakerBridgeError("invalid_npac_catalog", f"NPAC record[{i}] edge slice invalid/non-contiguous")
        expected_edge_start += edge_count
        record_edge_slices.append((edge_start, edge_count))

    if expected_pay_off != len(pay_bytes):
        raise BakerBridgeError("invalid_npac_catalog", "NPAC payload blob has trailing unreferenced bytes")
    if expected_edge_start != n_edges:
        raise BakerBridgeError("invalid_npac_catalog", "NPAC edge table has trailing unreferenced edges")

    edges_by_idx: list[list[int]] = []
    for i, (e_start, e_cnt) in enumerate(record_edge_slices):
        row_edges: list[int] = []
        prev_dst = -1
        for k in range(e_cnt):
            dst = struct.unpack_from("<I", cat_bytes, edge_off + (e_start + k) * 4)[0]
            if dst >= n_rec or dst == i:
                raise BakerBridgeError("invalid_npac_catalog", f"NPAC record[{i}] edge out of range or self-loop ({dst})")
            if dst <= prev_dst:
                raise BakerBridgeError("invalid_npac_catalog", f"NPAC record[{i}] edges not strictly ascending")
            prev_dst = dst
            row_edges.append(dst)
        edges_by_idx.append(row_edges)

    roots: list[int] = []
    prev_r = -1
    for r in range(n_roots):
        ri = struct.unpack_from("<I", cat_bytes, root_off + r * 4)[0]
        if ri >= n_rec or ri <= prev_r:
            raise BakerBridgeError("invalid_npac_catalog", f"NPAC root[{r}] out of range or unsorted ({ri})")
        prev_r = ri
        roots.append(ri)

    # Reachability from roots
    seen: set[int] = set()
    stack = list(roots)
    while stack:
        cur = stack.pop()
        if cur in seen:
            continue
        seen.add(cur)
        for nxt in edges_by_idx[cur]:
            if nxt not in seen:
                stack.append(nxt)
    if len(seen) != n_rec:
        raise BakerBridgeError("invalid_npac_catalog", "NPAC catalog has record(s) unreachable from declared roots")

    # Acyclicity (Kahn topological sort)
    rem = [len(es) for es in edges_by_idx]
    users: list[list[int]] = [[] for _ in range(n_rec)]
    for src_i, es in enumerate(edges_by_idx):
        for dst_i in es:
            users[dst_i].append(src_i)
    heap = [(keys_by_idx[i], i) for i in range(n_rec) if rem[i] == 0]
    heapq.heapify(heap)
    visited_cnt = 0
    while heap:
        _, cur = heapq.heappop(heap)
        visited_cnt += 1
        for u in users[cur]:
            rem[u] -= 1
            if rem[u] == 0:
                heapq.heappush(heap, (keys_by_idx[u], u))
    if visited_cnt != n_rec:
        raise BakerBridgeError("invalid_npac_catalog", "NPAC catalog dependency graph contains a cycle")

    return {
        "recordCount": n_rec,
        "edgeCount": n_edges,
        "rootCount": n_roots,
        "spineRecordCount": spine_count,
    }


def verify_presentation_catalog_dir(
    pres_dir: Path,
    *,
    expected_profile: str | None = None,
    expected_catalog_sha256: str | None = None,
    expected_payload_sha256: str | None = None,
    expected_explicit_empty: bool | None = None,
    expected_spine_enabled: bool | None = None,
    expected_record_count: int | None = None,
    expected_root_count: int | None = None,
) -> dict[str, Any]:
    """Independently verify content/presentation/ manifest + NPAC v1 catalog + NBL1 payload blob."""
    manifest_path = pres_dir / "presentation_manifest.json"
    if manifest_path.is_symlink() or not manifest_path.is_file():
        raise BakerBridgeError("missing_presentation_manifest", f"Missing presentation_manifest.json in {pres_dir}")
    try:
        pres_manifest = json.loads(
            manifest_path.read_text(encoding="utf-8"),
            object_pairs_hook=_reject_dup_json_keys,
        )
    except (OSError, UnicodeDecodeError, ValueError) as exc:
        raise BakerBridgeError("invalid_presentation_manifest", f"Malformed presentation_manifest.json: {exc}") from exc
    if not isinstance(pres_manifest, dict):
        raise BakerBridgeError("invalid_presentation_manifest", "presentation_manifest.json root must be an object")
    if pres_manifest.get("catalogProtocolVersion") != 1:
        raise BakerBridgeError(
            "invalid_presentation_manifest",
            f"Unsupported catalogProtocolVersion: {pres_manifest.get('catalogProtocolVersion')!r}",
        )
    if expected_profile is not None and pres_manifest.get("profile") != expected_profile:
        raise BakerBridgeError(
            "presentation_profile_mismatch",
            f"presentation_manifest profile '{pres_manifest.get('profile')}' != expected '{expected_profile}'",
        )
    cat_entry = pres_manifest.get("catalog")
    pay_entry = pres_manifest.get("payload")
    if not isinstance(cat_entry, dict) or not isinstance(pay_entry, dict):
        raise BakerBridgeError("invalid_presentation_manifest", "presentation_manifest missing catalog or payload descriptors")
    cat_rel = cat_entry.get("path")
    pay_rel = pay_entry.get("path")
    if not isinstance(cat_rel, str) or not isinstance(pay_rel, str):
        raise BakerBridgeError("invalid_presentation_manifest", "Invalid catalog/payload relative path")
    try:
        cat_path = safe_join(pres_dir, cat_rel, label="presentation catalog")
        pay_path = safe_join(pres_dir, pay_rel, label="presentation payload")
    except PathTraversalError as exc:
        raise BakerBridgeError("path_traversal_rejected", str(exc)) from exc
    if cat_path.is_symlink() or not cat_path.is_file():
        raise BakerBridgeError("missing_presentation_catalog", f"Missing NPAC catalog file '{cat_rel}'")
    if pay_path.is_symlink() or not pay_path.is_file():
        raise BakerBridgeError("missing_presentation_payload", f"Missing NPAC payload file '{pay_rel}'")

    cat_bytes = cat_path.read_bytes()
    pay_bytes = pay_path.read_bytes()
    cat_sha = sha256_hex(cat_bytes)
    pay_sha = sha256_hex(pay_bytes)
    if cat_entry.get("bytes") != len(cat_bytes) or cat_entry.get("sha256") != cat_sha:
        raise BakerBridgeError("presentation_digest_mismatch", "catalog.npac size or SHA-256 disagrees with presentation_manifest.json")
    if pay_entry.get("bytes") != len(pay_bytes) or pay_entry.get("sha256") != pay_sha:
        raise BakerBridgeError("presentation_digest_mismatch", "payloads.nbl size or SHA-256 disagrees with presentation_manifest.json")
    if expected_catalog_sha256 is not None and cat_sha != expected_catalog_sha256:
        raise BakerBridgeError("presentation_digest_mismatch", "catalog.npac SHA-256 disagrees with build-manifest.json")
    if expected_payload_sha256 is not None and pay_sha != expected_payload_sha256:
        raise BakerBridgeError("presentation_digest_mismatch", "payloads.nbl SHA-256 disagrees with build-manifest.json")

    explicit_empty = (pres_manifest.get("enabled") is False) if expected_explicit_empty is None else expected_explicit_empty
    if expected_explicit_empty is not None and bool(pres_manifest.get("enabled", True)) == expected_explicit_empty:
        raise BakerBridgeError("invalid_presentation_manifest", "presentation_manifest.enabled disagrees with explicitEmpty")
    allow_spine = bool(expected_spine_enabled) if expected_spine_enabled is not None else False
    binary_stats = _verify_npac_v1_binary(
        cat_bytes, pay_bytes, explicit_empty=explicit_empty, allow_spine=allow_spine
    )
    records = pres_manifest.get("records")
    roots = pres_manifest.get("roots")
    if not isinstance(records, list) or not isinstance(roots, list):
        raise BakerBridgeError("invalid_presentation_manifest", "presentation_manifest records/roots must be arrays")
    if len(records) != binary_stats["recordCount"] or len(roots) != binary_stats["rootCount"]:
        raise BakerBridgeError("invalid_presentation_manifest", "presentation_manifest record/root counts disagree with NPAC binary")
    if expected_record_count is not None and binary_stats["recordCount"] != expected_record_count:
        raise BakerBridgeError("invalid_presentation_manifest", "presentationCatalog.recordCount disagrees with NPAC binary")
    if expected_root_count is not None and binary_stats["rootCount"] != expected_root_count:
        raise BakerBridgeError("invalid_presentation_manifest", "presentationCatalog.rootCount disagrees with NPAC binary")
    return pres_manifest


def resolve_effect_compiler(explicit: Path | None, env: dict[str, str]) -> Path | None:
    """Use only a caller-provided host tool, never a path from the game project."""
    if explicit is None:
        configured = env.get("NOVA_VFX_COOK_CLI", "").strip()
        if not configured:
            return None
        explicit = Path(configured)
    if explicit.is_symlink() or not explicit.is_file():
        raise BakerBridgeError(
            "missing_effect_compiler_tool",
            f"Invalid or missing P12 effect compiler executable: {explicit}",
        )
    return explicit.resolve()


def cook_presentation_catalog_with_nova_baker(
    *,
    project_cfg: dict[str, Any],
    validated_dep_paths: dict[str, Path],
    source_fingerprints: dict[str, str],
    staging_parent: Path,
    package_stage: Path,
    baker_profile: str = "web_webgl2",
    cache_dir: Path | None = None,
    presentation_profile_meta: dict[str, Any] | None = None,
    gpu_backend: str = "",
    target: str = "",
    effect_compiler_path: Path | None = None,
    env: dict[str, str] | None = None,
) -> dict[str, Any] | None:
    """Invoke tools/asset_baker/baker.py cook-presentation to emit content/presentation/ NPAC v1 bundle (P09->P23)."""
    raw_cfg = project_cfg.get("presentationCatalog")
    if raw_cfg is None:
        return None
    if not isinstance(raw_cfg, dict):
        raise BakerBridgeError("invalid_presentation_catalog", "'presentationCatalog' must be a JSON object")
    if not BAKER_CLI.is_file():
        raise BakerBridgeError("missing_nova_baker", f"Missing nova_baker CLI: {BAKER_CLI}")

    raw_explicit_empty = raw_cfg.get("explicitEmpty", False)
    if type(raw_explicit_empty) is not bool:
        raise BakerBridgeError("invalid_presentation_catalog", "presentationCatalog.explicitEmpty must be a boolean")
    explicit_empty = raw_explicit_empty

    if "enabled" in raw_cfg:
        if type(raw_cfg["enabled"]) is not bool:
            raise BakerBridgeError("invalid_presentation_catalog", "presentationCatalog.enabled must be a boolean")
        enabled = raw_cfg["enabled"]
    else:
        enabled = not explicit_empty

    if not enabled and not explicit_empty:
        raise BakerBridgeError(
            "invalid_presentation_catalog",
            "Disabled presentationCatalog must explicitly declare 'explicitEmpty': true (V00)",
        )
    if enabled and explicit_empty:
        raise BakerBridgeError(
            "invalid_presentation_catalog",
            "presentationCatalog cannot set both enabled=true and explicitEmpty=true",
        )

    raw_variant = raw_cfg.get("variant", 0)
    if type(raw_variant) is not int or not (0 <= raw_variant <= 0xFFFFFFFF):
        raise BakerBridgeError("invalid_presentation_catalog", "presentationCatalog.variant must be uint32")
    raw_quality = raw_cfg.get("qualityTier", 0)
    if type(raw_quality) is not int or not (0 <= raw_quality <= 3):
        raise BakerBridgeError("invalid_presentation_catalog", "presentationCatalog.qualityTier must be int in 0..3")

    feature_switches = project_cfg.get("featureSwitches")
    if feature_switches is not None and not isinstance(feature_switches, dict):
        raise BakerBridgeError("invalid_presentation_catalog", "'featureSwitches' must be a JSON object")
    feature_switches = feature_switches or {}
    for fs_key in ("spine", "compute"):
        if fs_key in feature_switches and type(feature_switches[fs_key]) is not bool:
            raise BakerBridgeError("invalid_presentation_catalog", f"featureSwitches.{fs_key} must be a boolean")
    fs_spine = bool(feature_switches.get("spine", False))
    fs_compute = bool(feature_switches.get("compute", False))
    prof_spine = bool((presentation_profile_meta or {}).get("spine", {}).get("enabled", False))
    prof_compute = bool((presentation_profile_meta or {}).get("compute", {}).get("enabled", False))

    if "allowSpine" in raw_cfg and type(raw_cfg["allowSpine"]) is not bool:
        raise BakerBridgeError("invalid_presentation_catalog", "presentationCatalog.allowSpine must be a boolean")
    if "allowCompute" in raw_cfg and type(raw_cfg["allowCompute"]) is not bool:
        raise BakerBridgeError("invalid_presentation_catalog", "presentationCatalog.allowCompute must be a boolean")
    allow_spine = raw_cfg["allowSpine"] if "allowSpine" in raw_cfg else prof_spine
    allow_compute = raw_cfg["allowCompute"] if "allowCompute" in raw_cfg else prof_compute

    if allow_spine and not (fs_spine or prof_spine):
        raise BakerBridgeError(
            "spine_extension_disabled",
            "presentationCatalog.allowSpine=true requires featureSwitches.spine=true or presentationProfile.spine.enabled=true",
        )
    if presentation_profile_meta is not None and raw_cfg.get("allowSpine") is True and not prof_spine:
        raise BakerBridgeError(
            "spine_extension_disabled",
            "presentationCatalog.allowSpine=true conflicts with presentationProfile.spine.enabled=false",
        )
    if presentation_profile_meta is not None and raw_cfg.get("allowCompute") is True and not prof_compute:
        raise BakerBridgeError(
            "compute_profile_mismatch",
            "presentationCatalog.allowCompute=true conflicts with presentationProfile.compute.enabled=false",
        )

    effective_spine = bool(allow_spine or fs_spine or prof_spine)
    effective_compute = bool(allow_compute or fs_compute or prof_compute)
    if target == "headless" and (effective_spine or effective_compute):
        raise BakerBridgeError(
            "headless_enhanced_forbidden",
            "Headless target forbids Spine and Compute presentation features",
        )
    if effective_compute and gpu_backend in _NON_COMPUTE_BACKENDS:
        raise BakerBridgeError(
            "compute_unsupported_backend",
            f"Compute cannot be enabled for target '{target}' with backend '{gpu_backend}'",
            {"target": target, "backend": gpu_backend},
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

    baker_env = {k: v for k, v in (env if env is not None else os.environ).items() if k != "NOVA_BAKER_TEST_FAIL_LAST"}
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
    has_effect_asset = False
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
        if not isinstance(kind, str) or kind not in PRESENTATION_VALID_KINDS:
            raise BakerBridgeError(
                "invalid_presentation_catalog",
                f"Unsupported presentationCatalog.assets[{idx}].kind '{kind}'",
            )
        if kind == "Spine" and not effective_spine:
            raise BakerBridgeError(
                "spine_extension_disabled",
                f"Spine asset '{rel}' rejected because Spine extension is disabled",
            )
        if kind == "Effect":
            has_effect_asset = True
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

    resolved_effect_cli = resolve_effect_compiler(effect_compiler_path, baker_env) if has_effect_asset else None
    if has_effect_asset and resolved_effect_cli is None:
        raise BakerBridgeError(
            "missing_effect_compiler_tool",
            "presentationCatalog contains Effect asset(s) but no P12 effect compiler (effect_compiler_path / NOVA_VFX_COOK_CLI) was supplied",
        )

    raw_roots = raw_cfg.get("roots")
    if raw_roots is not None:
        if not isinstance(raw_roots, list):
            raise BakerBridgeError("invalid_presentation_catalog", "presentationCatalog.roots must be an array")
        for ridx, root_ref in enumerate(raw_roots):
            if not isinstance(root_ref, str) or not _HEX16_RE.fullmatch(root_ref.lower()) or root_ref == "0" * 16:
                raise BakerBridgeError(
                    "invalid_presentation_catalog",
                    f"presentationCatalog.roots[{ridx}] must be a non-zero 16-hex GUID (got {root_ref!r})",
                )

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
        "--variant", str(raw_variant),
        "--quality-tier", str(raw_quality),
    ]
    for root_ref in raw_roots or ():
        argv.extend(["--root", str(root_ref)])
    if resolved_effect_cli is not None:
        argv.extend(["--effect-compiler", str(resolved_effect_cli), "--effect-compiler-protocol", "p12_cli"])
    if effective_spine:
        argv.append("--allow-spine")
    # A requested default of CpuOnly can still be part of a switchable package.
    # Limit variants only when Compute was explicitly disabled for this project.
    profile = project_cfg.get("presentationProfile")
    compute = profile.get("compute") if isinstance(profile, dict) else None
    explicitly_disabled = (
        raw_cfg.get("allowCompute") is False
        or feature_switches.get("compute") is False
        or (isinstance(compute, dict) and compute.get("enabled") is False)
    )
    if has_effect_asset and not effective_compute and explicitly_disabled and gpu_backend not in _NON_COMPUTE_BACKENDS:
        argv.append("--disable-effect-compute")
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
    pres_manifest = verify_presentation_catalog_dir(
        out_dir,
        expected_profile=baker_profile,
        expected_catalog_sha256=cat_sha,
        expected_payload_sha256=pay_sha,
        expected_explicit_empty=explicit_empty,
        expected_spine_enabled=effective_spine,
    )
    cat_entry = pres_manifest["catalog"]
    pay_entry = pres_manifest["payload"]
    cat_rel_out = str(cat_entry["path"])
    pay_rel_out = str(pay_entry["path"])
    cat_src = safe_join(out_dir, cat_rel_out, label="presentation catalog")
    pay_src = safe_join(out_dir, pay_rel_out, label="presentation payload")
    cat_bytes = cat_src.read_bytes()
    pay_bytes = pay_src.read_bytes()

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

    # Re-verify staged copy independently before returning.
    verify_presentation_catalog_dir(
        dst_pres,
        expected_profile=baker_profile,
        expected_catalog_sha256=cat_sha,
        expected_payload_sha256=pay_sha,
        expected_explicit_empty=explicit_empty,
        expected_spine_enabled=effective_spine,
    )

    return {
        "protocolVersion": int(pres_manifest.get("catalogProtocolVersion", 1)),
        "minReaderVersion": int(pres_manifest.get("minReaderVersion", 1)),
        "profile": baker_profile,
        "variant": raw_variant,
        "qualityTier": raw_quality,
        "buildId": pres_build_id,
        "explicitEmpty": explicit_empty,
        "spineEnabled": effective_spine,
        "computeEnabled": effective_compute,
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
        "roots": list(pres_manifest.get("roots", [])),
    }
