"""C25 Formal NovaEngine SDK Packager, Integrity Verifier & External Consumer Upgrade Checker.

Runnable as a standalone module:
  python -B -m nova_builder.sdk_pack pack --out <out-of-tree-dir> [--sdk-version 0.1.0] [--channel stable]
  python -B -m nova_builder.sdk_pack verify --sdk-manifest <path/to/sdk_manifest.json> [--trusted-public-key <hex>]
  python -B -m nova_builder.sdk_pack upgrade-check --sdk-manifest <path/to/sdk_manifest.json> --project <dir_or_json>
"""
from __future__ import annotations

import argparse
import copy
import gzip
import io
import json
import os
from pathlib import Path, PureWindowsPath
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
from typing import Any
import zipfile

sys.dont_write_bytecode = True

from .crypto import (
    constant_time_compare,
    ed25519_public_key,
    ed25519_sign,
    ed25519_verify,
    sha256_hex,
    validate_ed25519_public_key_hex,
    validate_ed25519_seed_hex,
    validate_ed25519_signature_hex,
    validate_sha256_hex,
)
from .manifest import canonical_json_bytes
from .path_safety import (
    PathTraversalError,
    assert_no_case_collisions,
    is_symlink_or_junction,
    is_windows_reserved_name,
    safe_join,
)

DETERMINISTIC_MTIME_EPOCH = 1577836800  # 2020-01-01T00:00:00Z
DETERMINISTIC_ZIP_DATE_TIME = (2020, 1, 1, 0, 0, 0)
DETERMINISTIC_FILE_MODE = 0o644
DEFAULT_MAX_FILE_BYTES = 64 * 1024 * 1024  # 64 MiB per file
DEFAULT_MAX_TOTAL_BYTES = 256 * 1024 * 1024  # 256 MiB total
DEFAULT_MAX_FILES = 10000
from .profiles import (
    FEATURE_PROFILES,
    PLATFORM_POLICIES,
    RETIRED_MODULES,
    RETIRED_PROFILES,
    RETIRED_TARGETS,
)

REPO_ROOT = Path(__file__).resolve().parents[3]
SDK_MANIFEST_SCHEMA_VERSION = 1
SDK_PRODUCT_NAME = "NovaEngine-SDK"

ALLOWED_CHANNELS_DEFAULT = ("stable", "lts", "candidate")
VALID_SDK_CHANNELS = ("stable", "lts", "candidate", "preview")
DEPRECATED_CHANNELS = frozenset({"deprecated", "legacy", "nightly-retired"})

RETIRED_RUNTIME_MODES = ("static", "full-2d")
RETIRED_SIMULATION_MODES = ("default-sandbox",)
RETIRED_PROJECT_FIELDS = (
    "animJson",
    "animClip",
    "animation",
    "shaderVariants",
    "hardwareCaptureSha256",
)

_SEMVER_RE = re.compile(r"^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$")
_HEX64_RE = re.compile(r"^[0-9a-f]{64}$")
_GIT_SHA_RE = re.compile(r"^[0-9a-f]{40}$")

_FORMAL_TARGETS = frozenset({"web", "windows", "android", "ios"})
_CANDIDATE_TARGETS = frozenset({"macos"})
_AUXILIARY_TARGETS = frozenset({"headless"})

_TOP_LEVEL_BUILDER_TOOLS = ("nova_build.py", "build_native.py", "n04_evidence.py")
_RUNTIME2D_PUBLIC_HEADERS = (
    "runtime2d_types.hpp",
    "runtime_app.hpp",
    "script_world_api.hpp",
)
_EXTENSION_PUBLIC_HEADERS = (
    "nova_extension_api.h",
    "nova_extension_reload.h",
)


class SdkPackError(Exception):
    """Structured error raised by SDK packaging, verification, or upgrade checks."""

    def __init__(self, code: str, message: str, details: dict[str, Any] | None = None):
        super().__init__(message)
        self.code = code
        self.message = message
        self.details = details or {}


def _unique_json_pairs(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for key, value in pairs:
        if key in out:
            raise ValueError(f"duplicate JSON key '{key}'")
        out[key] = value
    return out


def _reject_json_constant(token: str) -> Any:
    raise ValueError(f"Non-finite JSON constant rejected: {token}")


def _load_json_strict(path: Path, *, label: str) -> dict[str, Any]:
    if not path.is_file():
        raise SdkPackError("missing_file", f"{label} not found: {path}", {"path": str(path)})
    try:
        raw = path.read_text(encoding="utf-8")
        obj = json.loads(raw, object_pairs_hook=_unique_json_pairs, parse_constant=_reject_json_constant)
    except (OSError, ValueError) as exc:
        raise SdkPackError("malformed_json", f"Invalid {label}: {exc}", {"path": str(path)}) from exc
    if not isinstance(obj, dict):
        raise SdkPackError("malformed_json", f"{label} root must be a JSON object", {"path": str(path)})
    return obj


def parse_semver(text: Any) -> tuple[int, int, int] | None:
    """Strictly parse canonical MAJOR.MINOR.PATCH SemVer string; returns None on invalid or 0.0.0."""
    if not isinstance(text, str):
        return None
    m = _SEMVER_RE.fullmatch(text.strip())
    if not m:
        return None
    major, minor, patch = int(m.group(1)), int(m.group(2)), int(m.group(3))
    if major == 0 and minor == 0 and patch == 0:
        return None
    if major > 0xFFFFFFFF or minor > 0xFFFFFFFF or patch > 0xFFFFFFFF:
        return None
    return (major, minor, patch)


def compare_semver(lhs: tuple[int, int, int], rhs: tuple[int, int, int]) -> int:
    if lhs < rhs:
        return -1
    if lhs > rhs:
        return 1
    return 0


def negotiate_sdk_compatibility(
    *,
    sdk_version: str,
    sdk_channel: str,
    allowed_channels: tuple[str, ...] | list[str],
    min_supported_engine_version: str,
    abi_epoch: int,
    schema_version: int,
    min_supported_schema_version: int,
    min_supported_runtime_version: int,
    consumer_sdk_version: str,
    consumer_channel: str,
    consumer_engine_version: str | None = None,
    consumer_abi_epoch: int | None = None,
    consumer_schema_version: int | None = None,
    consumer_runtime_version: int | None = None,
    require_migration_on_minor_jump: bool = True,
) -> dict[str, Any]:
    """Python counterpart to nova::pkg::NegotiateSdkCompatibility."""
    flags: list[str] = []
    norm_channel = str(consumer_channel).strip().lower()
    allowed_set = {str(c).strip().lower() for c in allowed_channels}
    if norm_channel in DEPRECATED_CHANNELS:
        flags.append("channel_deprecated")
    if not norm_channel or norm_channel not in allowed_set or sdk_channel.strip().lower() not in VALID_SDK_CHANNELS:
        flags.append("unsupported_channel")
        return {
            "classification": "UnsupportedChannel",
            "flags": flags,
            "canLoadWithoutMigration": False,
            "requiresMigration": False,
        }

    sv_sdk = parse_semver(sdk_version)
    sv_consumer = parse_semver(consumer_sdk_version)
    sv_min_eng = parse_semver(min_supported_engine_version)
    sv_eng = parse_semver(consumer_engine_version if consumer_engine_version is not None else consumer_sdk_version)
    if sv_sdk is None or sv_consumer is None or sv_min_eng is None or sv_eng is None:
        return {
            "classification": "BreakingUpgrade",
            "flags": ["invalid_version"],
            "canLoadWithoutMigration": False,
            "requiresMigration": False,
        }

    breaking = False
    migration = False
    if sv_consumer[0] != sv_sdk[0]:
        flags.append("major_mismatch")
        breaking = True
    if compare_semver(sv_consumer, sv_sdk) > 0:
        flags.append("consumer_newer_than_sdk")
        breaking = True
    if compare_semver(sv_eng, sv_min_eng) < 0:
        flags.append("engine_too_old")
        breaking = True
    if consumer_runtime_version is not None and consumer_runtime_version < min_supported_runtime_version:
        flags.append("runtime_too_old")
        breaking = True
    if consumer_abi_epoch is not None and consumer_abi_epoch != abi_epoch:
        flags.append("abi_epoch_mismatch")
        breaking = True
    if consumer_schema_version is not None:
        if consumer_schema_version < min_supported_schema_version or consumer_schema_version > schema_version:
            flags.append("schema_epoch_mismatch")
            breaking = True
        elif consumer_schema_version < schema_version:
            flags.append("schema_migration_needed")
            migration = True
    if not breaking and sv_consumer[1] < sv_sdk[1] and require_migration_on_minor_jump:
        flags.append("minor_migration_needed")
        migration = True

    if breaking:
        return {
            "classification": "BreakingUpgrade",
            "flags": flags,
            "canLoadWithoutMigration": False,
            "requiresMigration": False,
        }
    if migration:
        return {
            "classification": "MigrationRequired",
            "flags": flags,
            "canLoadWithoutMigration": False,
            "requiresMigration": True,
        }
    return {
        "classification": "Compatible",
        "flags": flags,
        "canLoadWithoutMigration": True,
        "requiresMigration": False,
    }


def _ensure_out_of_tree(out_dir: Path, repo_root: Path) -> Path:
    if is_symlink_or_junction(out_dir):
        raise SdkPackError(
            "target_symlink_rejected",
            f"SDK destination '{out_dir}' must not be a symlink or junction",
            {"out": str(out_dir)},
        )
    resolved_out = out_dir.resolve()
    resolved_repo = repo_root.resolve()
    norm_out = Path(os.path.normcase(os.path.realpath(out_dir)))
    roots = [resolved_repo]
    if (resolved_repo.parent / ".git").exists():
        roots.append(resolved_repo.parent.resolve())
    for root in roots:
        norm_root = Path(os.path.normcase(os.path.realpath(root)))
        if (
            resolved_out == root
            or resolved_out.is_relative_to(root)
            or root.is_relative_to(resolved_out)
            or norm_out == norm_root
            or norm_out.is_relative_to(norm_root)
            or norm_root.is_relative_to(norm_out)
        ):
            raise SdkPackError(
                "in_tree_destination_forbidden",
                f"SDK staging destination must be strictly out-of-tree (got '{resolved_out}', repo '{root}')",
                {"out": str(resolved_out), "repoRoot": str(root)},
            )
    return resolved_out


def _validate_archive_member_rel(name: str) -> str:
    """Validate that an archive member name is a canonical relative POSIX path with no host leak."""
    if not isinstance(name, str) or not name:
        raise SdkPackError("invalid_archive_path", "Archive member path must be a non-empty string")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in name):
        raise SdkPackError("invalid_archive_path", f"Control character in archive path: {name!r}")
    if "\\" in name or name.startswith("/") or name.startswith("//"):
        raise SdkPackError("invalid_archive_path", f"Non-POSIX or absolute archive path rejected: {name!r}")
    if PureWindowsPath(name).drive or ":" in name:
        raise SdkPackError("invalid_archive_path", f"Host drive or colon leaked in archive path: {name!r}")
    parts = name.split("/")
    if any(not part or part in (".", "..") for part in parts):
        raise SdkPackError("invalid_archive_path", f"Non-canonical or traversal archive path rejected: {name!r}")
    for part in parts:
        if part.endswith((" ", ".")) or is_windows_reserved_name(part):
            raise SdkPackError("invalid_archive_path", f"Unsafe or reserved archive path segment: {name!r}")
    return name


def _detect_engine_version(repo_root: Path) -> str:
    cmake_path = repo_root / "CMakeLists.txt"
    if cmake_path.is_file():
        text = cmake_path.read_text(encoding="utf-8", errors="replace")
        m = re.search(r"project\s*\(\s*NovaEngine\s+VERSION\s+(\d+\.\d+\.\d+)", text)
        if m and parse_semver(m.group(1)) is not None:
            return m.group(1)
    return "0.1.0"


def _detect_c_abi_versions(repo_root: Path) -> tuple[int, int]:
    ext_hdr = repo_root / "engine" / "extension" / "nova_extension_api.h"
    major, minor = 1, 0
    if ext_hdr.is_file():
        text = ext_hdr.read_text(encoding="utf-8", errors="replace")
        m_maj = re.search(r"#define\s+NOVA_EXT_ABI_MAJOR\s+(\d+)u?", text)
        m_min = re.search(r"#define\s+NOVA_EXT_ABI_MINOR\s+(\d+)u?", text)
        if m_maj:
            major = int(m_maj.group(1))
        if m_min:
            minor = int(m_min.group(1))
    return major, minor


def _detect_git_commit(repo_root: Path) -> str:
    try:
        res = subprocess.run(
            ["git", "-C", str(repo_root), "rev-parse", "HEAD"],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=False,
            timeout=10,
        )
        if res.returncode == 0:
            sha = res.stdout.decode("ascii", errors="replace").strip().lower()
            if _GIT_SHA_RE.fullmatch(sha):
                return sha
    except (OSError, subprocess.SubprocessError):
        pass
    return "unknown"


def _build_platform_support_matrix() -> dict[str, dict[str, Any]]:
    matrix: dict[str, dict[str, Any]] = {}
    for target in sorted(PLATFORM_POLICIES):
        policy = PLATFORM_POLICIES[target]
        if target in _FORMAL_TARGETS:
            tier = "formal"
            status = "supported"
        elif target in _CANDIDATE_TARGETS:
            tier = "candidate"
            status = "candidate"
        elif target in _AUXILIARY_TARGETS:
            tier = "auxiliary"
            status = "supported"
        else:
            tier = "auxiliary"
            status = "supported"
        backends = list(policy["backends"]) if "backends" in policy else [policy["gpuBackend"]]
        profiles = sorted(
            name for name, spec in FEATURE_PROFILES.items() if target in spec.get("supportedTargets", ())
        )
        entry: dict[str, Any] = {
            "tier": tier,
            "status": status,
            "backends": backends,
            "abis": list(policy["abis"]),
            "profiles": profiles,
            "policyVersion": policy["policyVersion"],
            "jitAllowed": bool(policy.get("jitAllowed", False)),
            "remoteLogicAllowed": bool(policy.get("remoteLogicAllowed", False)),
            "requiresPhysicalDeviceOutsideHost": bool(policy.get("requiresPhysicalDeviceOutsideHost", False)),
        }
        if target == "android":
            entry["minSdk"] = policy.get("minSdk", 29)
            entry["targetSdk"] = policy.get("targetSdk", 34)
        if target == "ios":
            entry["minDeploymentTarget"] = "15.0"
            entry["strictlyNoJit"] = True
        matrix[target] = entry

    # Preserve retired target placeholders explicitly (ADR-0020 / ADR-0024).
    matrix["ohos"] = {
        "tier": "retired",
        "status": "retired_adr0024",
        "wireIdReserved": 5,
        "backends": [],
        "abis": [],
        "profiles": [],
        "migration": RETIRED_TARGETS["ohos"]["migration"],
    }
    for retired in ("minigame_wx", "minigame_tt"):
        matrix[retired] = {
            "tier": "retired",
            "status": "retired_adr0020",
            "backends": [],
            "abis": [],
            "profiles": [],
            "migration": RETIRED_TARGETS[retired]["migration"],
        }
    return matrix


def _collect_sdk_sources(repo_root: Path) -> dict[str, list[tuple[Path, str, str]]]:
    """Collect (source_disk_path, staged_rel_posix, repo_rel_posix) grouped by SDK category."""
    public_headers: list[tuple[Path, str, str]] = []
    templates: list[tuple[Path, str, str]] = []
    builder_tools: list[tuple[Path, str, str]] = []

    def _has_symlink_ancestor(path: Path, stop_at: Path) -> bool:
        cur = path
        while True:
            if is_symlink_or_junction(cur):
                return True
            if cur == stop_at or cur == cur.parent:
                break
            cur = cur.parent
        return False

    def _add(bucket: list[tuple[Path, str, str]], src: Path, staged_rel: str) -> None:
        if not src.is_file() or _has_symlink_ancestor(src, repo_root):
            return
        repo_rel = src.relative_to(repo_root).as_posix()
        bucket.append((src, staged_rel, repo_rel))

    # 1. Public headers: foundation (excluding tests/private), packaging, extension C-ABI, runtime_2d public API
    foundation_dir = repo_root / "engine" / "foundation"
    if foundation_dir.is_dir():
        for p in sorted(foundation_dir.rglob("*")):
            if not p.is_file() or p.suffix not in (".hpp", ".h"):
                continue
            rel = p.relative_to(foundation_dir)
            if any(part in ("tests", "private", "__pycache__") for part in rel.parts):
                continue
            _add(public_headers, p, f"include/foundation/{rel.as_posix()}")

    packaging_dir = repo_root / "engine" / "packaging"
    if packaging_dir.is_dir():
        for p in sorted(packaging_dir.glob("*.hpp")):
            _add(public_headers, p, f"include/packaging/{p.name}")

    ext_dir = repo_root / "engine" / "extension"
    for name in _EXTENSION_PUBLIC_HEADERS:
        _add(public_headers, ext_dir / name, f"include/extension/{name}")

    r2d_dir = repo_root / "engine" / "runtime_2d"
    for name in _RUNTIME2D_PUBLIC_HEADERS:
        _add(public_headers, r2d_dir / name, f"include/runtime_2d/{name}")

    # 2. Templates
    templates_dir = repo_root / "templates"
    if templates_dir.is_dir():
        for p in sorted(templates_dir.rglob("*")):
            if not p.is_file():
                continue
            rel = p.relative_to(templates_dir)
            if "__pycache__" in rel.parts or p.suffix == ".pyc":
                continue
            _add(templates, p, f"templates/{rel.as_posix()}")

    # 3. Builder tools (excluding test_*.py and __pycache__)
    pb_dir = repo_root / "tools" / "project_builder"
    for name in _TOP_LEVEL_BUILDER_TOOLS:
        _add(builder_tools, pb_dir / name, f"tools/project_builder/{name}")
    nb_dir = pb_dir / "nova_builder"
    if nb_dir.is_dir():
        for p in sorted(nb_dir.glob("*.py")):
            if p.name.startswith("test_"):
                continue
            _add(builder_tools, p, f"tools/project_builder/nova_builder/{p.name}")

    for bucket in (public_headers, templates, builder_tools):
        bucket.sort(key=lambda item: item[1])

    all_staged = [item[1] for bucket in (public_headers, templates, builder_tools) for item in bucket]
    try:
        assert_no_case_collisions(all_staged, label="SDK staged path")
    except PathTraversalError as exc:
        raise SdkPackError("path_collision_rejected", str(exc)) from exc

    if not public_headers:
        raise SdkPackError("missing_sdk_headers", f"No public headers found under {repo_root / 'engine'}")
    if not templates:
        raise SdkPackError("missing_sdk_templates", f"No templates found under {repo_root / 'templates'}")
    if not builder_tools:
        raise SdkPackError("missing_sdk_builder_tools", f"No builder tools found under {pb_dir}")

    return {
        "publicHeaders": public_headers,
        "templates": templates,
        "builderTools": builder_tools,
    }


def _category_aggregate_sha256(entries: list[dict[str, Any]]) -> str:
    ordered = sorted(entries, key=lambda e: e["path"])
    return sha256_hex(canonical_json_bytes(ordered))


def _load_signing_key(signing_key_path: Path) -> tuple[int, bytes]:
    data = _load_json_strict(signing_key_path, label="signing key")
    key_id = data.get("keyId")
    seed_hex = data.get("seedHex")
    if type(key_id) is not int or key_id <= 0:
        raise SdkPackError("invalid_signing_key", "signing key 'keyId' must be a positive integer")
    if not isinstance(seed_hex, str):
        raise SdkPackError("invalid_signing_key", "signing key 'seedHex' must be a 64-hex Ed25519 seed")
    try:
        seed = validate_ed25519_seed_hex(seed_hex.strip(), label="signing key 'seedHex'")
    except ValueError as exc:
        raise SdkPackError("invalid_signing_key", str(exc)) from exc
    return key_id, seed


def _validate_size_caps(max_file_bytes: int, max_total_bytes: int, max_files: int) -> None:
    for name, val in (
        ("max_file_bytes", max_file_bytes),
        ("max_total_bytes", max_total_bytes),
        ("max_files", max_files),
    ):
        if type(val) is not int or val <= 0:
            raise SdkPackError("invalid_size_cap", f"{name} must be a positive integer (got {val!r})")


def create_deterministic_sdk_archive(
    sdk_dir: Path,
    archive_path: Path,
    *,
    max_file_bytes: int = DEFAULT_MAX_FILE_BYTES,
    max_total_bytes: int = DEFAULT_MAX_TOTAL_BYTES,
    max_files: int = DEFAULT_MAX_FILES,
) -> dict[str, Any]:
    """Create a reproducible .zip or .tar.gz archive from a staged SDK directory.

    Guarantees:
      - Lexicographically sorted canonical relative POSIX entries
      - Fixed timestamps (2020-01-01T00:00:00Z) and permissions (0644, uid/gid 0)
      - Zero host paths leaked in archive member names or gzip headers
      - Strict per-file, total-byte, and file-count size caps; symlinks/junctions rejected
    """
    _validate_size_caps(max_file_bytes, max_total_bytes, max_files)
    if is_symlink_or_junction(sdk_dir) or not sdk_dir.is_dir():
        raise SdkPackError("missing_sdk_dir", f"SDK directory not found or invalid: {sdk_dir}")
    if is_symlink_or_junction(archive_path):
        raise SdkPackError("target_symlink_rejected", f"Archive path must not be a symlink or junction: {archive_path}")

    resolved_sdk = sdk_dir.resolve()
    name_lower = archive_path.name.lower()
    if name_lower.endswith(".zip"):
        fmt = "zip"
    elif name_lower.endswith((".tar.gz", ".tgz")):
        fmt = "tar.gz"
    elif name_lower.endswith(".tar"):
        fmt = "tar"
    else:
        raise SdkPackError(
            "unsupported_archive_format",
            f"Unsupported SDK archive format for '{archive_path.name}'; expected .zip, .tar.gz, .tgz, or .tar",
            {"archivePath": str(archive_path)},
        )

    rel_entries: list[tuple[str, Path]] = []
    for cur_root, dirnames, filenames in os.walk(resolved_sdk, followlinks=False):
        clean_dirs: list[str] = []
        for d in sorted(dirnames):
            dp = Path(cur_root) / d
            if is_symlink_or_junction(dp):
                raise SdkPackError("symlink_rejected", f"Symlink or junction rejected in SDK directory: {dp.name}")
            if d == "__pycache__":
                continue
            clean_dirs.append(d)
        dirnames[:] = clean_dirs
        for fname in sorted(filenames):
            fp = Path(cur_root) / fname
            if is_symlink_or_junction(fp):
                raise SdkPackError("symlink_rejected", f"Symlink or junction rejected in SDK directory: {fname}")
            if fname.endswith(".pyc"):
                continue
            rel = fp.relative_to(resolved_sdk).as_posix()
            _validate_archive_member_rel(rel)
            safe_join(resolved_sdk, rel, label="SDK archive member")
            rel_entries.append((rel, fp))

    rel_entries.sort(key=lambda item: item[0])
    try:
        assert_no_case_collisions([rel for rel, _ in rel_entries], label="SDK archive member")
    except PathTraversalError as exc:
        raise SdkPackError("path_collision_rejected", str(exc)) from exc

    if len(rel_entries) > max_files:
        raise SdkPackError(
            "size_cap_exceeded",
            f"SDK archive file count {len(rel_entries)} exceeds max_files cap {max_files}",
            {"fileCount": len(rel_entries), "maxFiles": max_files},
        )

    payloads: list[tuple[str, bytes]] = []
    total_bytes = 0
    for rel, fp in rel_entries:
        st_size = fp.stat().st_size
        if st_size > max_file_bytes:
            raise SdkPackError(
                "size_cap_exceeded",
                f"SDK file '{rel}' ({st_size} bytes) exceeds max_file_bytes cap {max_file_bytes}",
                {"path": rel, "sizeBytes": st_size, "maxFileBytes": max_file_bytes},
            )
        if total_bytes + st_size > max_total_bytes:
            raise SdkPackError(
                "size_cap_exceeded",
                f"SDK archive total size exceeds max_total_bytes cap {max_total_bytes}",
                {"totalBytes": total_bytes + st_size, "maxTotalBytes": max_total_bytes},
            )
        raw = fp.read_bytes()
        if len(raw) > max_file_bytes or total_bytes + len(raw) > max_total_bytes:
            raise SdkPackError("size_cap_exceeded", f"SDK file '{rel}' exceeded size cap while reading")
        total_bytes += len(raw)
        payloads.append((rel, raw))

    abs_archive = Path(os.path.abspath(archive_path))
    abs_archive.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{abs_archive.name}.tmp-", dir=str(abs_archive.parent))
    os.close(fd)
    tmp_path = Path(tmp_name)
    try:
        if fmt == "zip":
            with zipfile.ZipFile(tmp_path, mode="w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
                for rel, raw in payloads:
                    zi = zipfile.ZipInfo(filename=rel, date_time=DETERMINISTIC_ZIP_DATE_TIME)
                    zi.create_system = 3  # Unix
                    zi.external_attr = (0o100000 | DETERMINISTIC_FILE_MODE) << 16
                    zi.compress_type = zipfile.ZIP_DEFLATED
                    zf.writestr(zi, raw)
        elif fmt == "tar.gz":
            with tmp_path.open("wb") as raw_fp:
                with gzip.GzipFile(filename="", mode="wb", fileobj=raw_fp, compresslevel=9, mtime=0) as gz_fp:
                    with tarfile.TarFile(fileobj=gz_fp, mode="w", format=tarfile.PAX_FORMAT) as tf:
                        for rel, raw in payloads:
                            ti = tarfile.TarInfo(name=rel)
                            ti.size = len(raw)
                            ti.mtime = DETERMINISTIC_MTIME_EPOCH
                            ti.mode = DETERMINISTIC_FILE_MODE
                            ti.uid = 0
                            ti.gid = 0
                            ti.uname = ""
                            ti.gname = ""
                            ti.type = tarfile.REGTYPE
                            tf.addfile(ti, io.BytesIO(raw))
        else:
            with tarfile.open(tmp_path, mode="w", format=tarfile.PAX_FORMAT) as tf:
                for rel, raw in payloads:
                    ti = tarfile.TarInfo(name=rel)
                    ti.size = len(raw)
                    ti.mtime = DETERMINISTIC_MTIME_EPOCH
                    ti.mode = DETERMINISTIC_FILE_MODE
                    ti.uid = 0
                    ti.gid = 0
                    ti.uname = ""
                    ti.gname = ""
                    ti.type = tarfile.REGTYPE
                    tf.addfile(ti, io.BytesIO(raw))

        archive_sha = sha256_hex(tmp_path.read_bytes())
        os.replace(tmp_path, abs_archive)
    except BaseException:
        try:
            if tmp_path.exists():
                tmp_path.unlink()
        except OSError:
            pass
        raise

    return {
        "ok": True,
        "archivePath": str(abs_archive.resolve()),
        "format": fmt,
        "archiveSha256": archive_sha,
        "fileCount": len(payloads),
        "totalBytes": total_bytes,
        "entries": [rel for rel, _ in payloads],
    }


def verify_sdk_archive(
    archive_path: Path,
    *,
    max_file_bytes: int = DEFAULT_MAX_FILE_BYTES,
    max_total_bytes: int = DEFAULT_MAX_TOTAL_BYTES,
    max_files: int = DEFAULT_MAX_FILES,
) -> dict[str, Any]:
    """Verify deterministic structure, path safety, size caps, and manifest integrity of an SDK archive."""
    _validate_size_caps(max_file_bytes, max_total_bytes, max_files)
    errors: list[str] = []
    if is_symlink_or_junction(archive_path) or not archive_path.is_file():
        return {"ok": False, "errors": [f"SDK archive not found or invalid: {archive_path}"], "entries": []}

    name_lower = archive_path.name.lower()
    entries: list[str] = []
    contents: dict[str, bytes] = {}
    total_bytes = 0

    try:
        if name_lower.endswith(".zip"):
            with zipfile.ZipFile(archive_path, mode="r") as zf:
                infos = zf.infolist()
                if len(infos) > max_files:
                    errors.append(f"SIZE_CAP_EXCEEDED: archive file count {len(infos)} > {max_files}")
                for info in infos:
                    if info.is_dir():
                        errors.append(f"UNEXPECTED_DIR_ENTRY: '{info.filename}'")
                        continue
                    mode_type = (info.external_attr >> 16) & 0o170000
                    if mode_type == 0o120000:
                        errors.append(f"SYMLINK_REJECTED: '{info.filename}'")
                        continue
                    try:
                        rel = _validate_archive_member_rel(info.filename)
                    except SdkPackError as exc:
                        errors.append(f"INVALID_ARCHIVE_PATH: {exc.message}")
                        continue
                    if rel in contents:
                        errors.append(f"DUPLICATE_ENTRY: '{rel}'")
                        continue
                    if info.file_size > max_file_bytes:
                        errors.append(f"SIZE_CAP_EXCEEDED: '{rel}' size {info.file_size} > {max_file_bytes}")
                        continue
                    if total_bytes + info.file_size > max_total_bytes:
                        errors.append(f"SIZE_CAP_EXCEEDED: total archive bytes > {max_total_bytes}")
                        break
                    with zf.open(info, "r") as stream:
                        raw = stream.read(max_file_bytes + 1)
                    if len(raw) > max_file_bytes or total_bytes + len(raw) > max_total_bytes:
                        errors.append(f"SIZE_CAP_EXCEEDED: '{rel}' uncompressed size exceeded cap")
                        break
                    total_bytes += len(raw)
                    entries.append(rel)
                    contents[rel] = raw
        elif name_lower.endswith((".tar.gz", ".tgz", ".tar")):
            with tarfile.open(archive_path, mode="r:*") as tf:
                members = tf.getmembers()
                if len(members) > max_files:
                    errors.append(f"SIZE_CAP_EXCEEDED: archive file count {len(members)} > {max_files}")
                for member in members:
                    if member.issym() or member.islnk():
                        errors.append(f"SYMLINK_REJECTED: '{member.name}'")
                        continue
                    if not member.isfile():
                        errors.append(f"NON_REGULAR_MEMBER: '{member.name}'")
                        continue
                    try:
                        rel = _validate_archive_member_rel(member.name)
                    except SdkPackError as exc:
                        errors.append(f"INVALID_ARCHIVE_PATH: {exc.message}")
                        continue
                    if rel in contents:
                        errors.append(f"DUPLICATE_ENTRY: '{rel}'")
                        continue
                    if member.size > max_file_bytes:
                        errors.append(f"SIZE_CAP_EXCEEDED: '{rel}' size {member.size} > {max_file_bytes}")
                        continue
                    if total_bytes + member.size > max_total_bytes:
                        errors.append(f"SIZE_CAP_EXCEEDED: total archive bytes > {max_total_bytes}")
                        break
                    extracted = tf.extractfile(member)
                    if extracted is None:
                        errors.append(f"UNREADABLE_MEMBER: '{rel}'")
                        continue
                    raw = extracted.read(max_file_bytes + 1)
                    if len(raw) > max_file_bytes or total_bytes + len(raw) > max_total_bytes:
                        errors.append(f"SIZE_CAP_EXCEEDED: '{rel}' uncompressed size exceeded cap")
                        break
                    total_bytes += len(raw)
                    entries.append(rel)
                    contents[rel] = raw
        else:
            return {"ok": False, "errors": [f"UNSUPPORTED_FORMAT: '{archive_path.name}'"], "entries": []}
    except (OSError, zipfile.BadZipFile, tarfile.TarError, EOFError) as exc:
        return {"ok": False, "errors": [f"CORRUPT_ARCHIVE: {exc}"], "entries": []}

    if entries != sorted(entries):
        errors.append("UNSORTED_ARCHIVE_ENTRIES: archive members are not in canonical sorted order")

    try:
        assert_no_case_collisions(entries, label="archive member")
    except PathTraversalError as exc:
        errors.append(f"CASE_COLLISION: {exc}")

    if "sdk_manifest.json" not in contents:
        errors.append("MISSING_MANIFEST: sdk_manifest.json not present in archive")
    else:
        try:
            manifest = json.loads(
                contents["sdk_manifest.json"].decode("utf-8"),
                object_pairs_hook=_unique_json_pairs,
                parse_constant=_reject_json_constant,
            )
        except (UnicodeDecodeError, ValueError) as exc:
            errors.append(f"MALFORMED_MANIFEST: {exc}")
            manifest = None
        if manifest is not None and not isinstance(manifest, dict):
            errors.append("MALFORMED_MANIFEST: sdk_manifest.json root must be a JSON object")
        elif isinstance(manifest, dict):
            checksums = manifest.get("checksums")
            if not isinstance(checksums, dict):
                errors.append("INVALID_CHECKSUMS: checksums must be a JSON object")
            else:
                declared: set[str] = {"sdk_manifest.json"}
                for cat_name in ("publicHeaders", "templates", "builderTools"):
                    cat = checksums.get(cat_name)
                    if not isinstance(cat, dict) or not isinstance(cat.get("files"), list) or not cat["files"]:
                        errors.append(f"MISSING_CATEGORY: checksums.{cat_name} must be an object with non-empty files")
                        continue
                    if cat.get("count") != len(cat["files"]):
                        errors.append(
                            f"COUNT_MISMATCH: checksums.{cat_name}.count={cat.get('count')!r} != {len(cat['files'])}"
                        )
                    valid_entries: list[dict[str, Any]] = []
                    for entry in cat["files"]:
                        rel = entry.get("path") if isinstance(entry, dict) else None
                        sha = entry.get("sha256") if isinstance(entry, dict) else None
                        size = entry.get("sizeBytes") if isinstance(entry, dict) else None
                        if not isinstance(rel, str) or rel not in contents:
                            errors.append(f"MISSING_ARCHIVE_FILE: '{rel}'")
                            continue
                        declared.add(rel)
                        raw = contents[rel]
                        if type(size) is not int or len(raw) != size:
                            errors.append(f"SIZE_MISMATCH: '{rel}' expected {size!r}, got {len(raw)}")
                        actual_sha = sha256_hex(raw)
                        try:
                            norm_sha = validate_sha256_hex(sha, label=f"{rel}.sha256")
                        except ValueError:
                            norm_sha = ""
                        if not norm_sha or not constant_time_compare(actual_sha, norm_sha):
                            errors.append(f"DIGEST_MISMATCH: '{rel}'")
                        valid_entries.append(entry)
                    recomputed_agg = _category_aggregate_sha256(valid_entries)
                    if not isinstance(cat.get("aggregateSha256"), str) or not constant_time_compare(
                        cat.get("aggregateSha256", ""), recomputed_agg
                    ):
                        errors.append(f"AGGREGATE_DIGEST_MISMATCH: checksums.{cat_name}")
                recomputed_content = sha256_hex(canonical_json_bytes(checksums))
                if not isinstance(manifest.get("contentDigestSha256"), str) or not constant_time_compare(
                    manifest.get("contentDigestSha256", ""), recomputed_content
                ):
                    errors.append("CONTENT_DIGEST_MISMATCH: sdk_manifest.json contentDigestSha256 mismatch")
                for rel in entries:
                    if rel not in declared:
                        errors.append(f"UNDECLARED_ARCHIVE_FILE: '{rel}'")

    return {
        "ok": len(errors) == 0,
        "archivePath": str(archive_path.resolve()),
        "entryCount": len(entries),
        "totalBytes": total_bytes,
        "entries": entries,
        "errors": errors,
    }


def pack_sdk(
    *,
    out_dir: Path,
    repo_root: Path | None = None,
    sdk_version: str | None = None,
    channel: str = "stable",
    min_supported_engine_version: str | None = None,
    git_commit: str | None = None,
    signing_key_path: Path | None = None,
    archive_path: Path | None = None,
    max_file_bytes: int = DEFAULT_MAX_FILE_BYTES,
    max_total_bytes: int = DEFAULT_MAX_TOTAL_BYTES,
    max_files: int = DEFAULT_MAX_FILES,
) -> dict[str, Any]:
    """Package a clean, reproducible NovaEngine SDK staging layout & sdk_manifest.json out-of-tree."""
    _validate_size_caps(max_file_bytes, max_total_bytes, max_files)
    root = (repo_root or REPO_ROOT).resolve()
    dest = _ensure_out_of_tree(out_dir, root)
    if dest.exists() and not dest.is_dir():
        raise SdkPackError(
            "target_not_directory",
            f"SDK destination '{dest}' exists and is not a directory",
            {"out": str(dest)},
        )
    resolved_archive: Path | None = None
    if archive_path is not None:
        resolved_archive = _ensure_out_of_tree(archive_path, root)

    eff_version = sdk_version or _detect_engine_version(root)
    if parse_semver(eff_version) is None:
        raise SdkPackError("invalid_sdk_version", f"Invalid SDK SemVer: {eff_version!r}")

    eff_min_engine = min_supported_engine_version or eff_version
    if parse_semver(eff_min_engine) is None:
        raise SdkPackError(
            "invalid_min_engine_version", f"Invalid minSupportedEngineVersion: {eff_min_engine!r}"
        )

    norm_channel = channel.strip().lower()
    if norm_channel not in VALID_SDK_CHANNELS:
        raise SdkPackError(
            "invalid_channel",
            f"Unsupported SDK channel '{channel}'; expected one of {VALID_SDK_CHANNELS}",
            {"channel": channel, "validChannels": list(VALID_SDK_CHANNELS)},
        )

    eff_commit = git_commit if git_commit is not None else _detect_git_commit(root)
    if eff_commit != "unknown" and not _GIT_SHA_RE.fullmatch(eff_commit):
        raise SdkPackError("invalid_git_commit", f"Invalid 40-hex git commit: {eff_commit!r}")

    ext_abi_major, ext_abi_minor = _detect_c_abi_versions(root)
    collected = _collect_sdk_sources(root)

    dest.parent.mkdir(parents=True, exist_ok=True)
    staging = dest.parent / f".{dest.name}.staging.{os.getpid()}"
    if staging.exists():
        shutil.rmtree(staging)
    staging.mkdir(parents=True, exist_ok=True)

    try:
        checksums: dict[str, dict[str, Any]] = {}
        total_files = 0
        total_bytes = 0

        for cat_name in ("publicHeaders", "templates", "builderTools"):
            entries: list[dict[str, Any]] = []
            for src_path, staged_rel, repo_rel in collected[cat_name]:
                total_files += 1
                if total_files > max_files:
                    raise SdkPackError(
                        "size_cap_exceeded",
                        f"SDK file count exceeds max_files cap {max_files}",
                        {"maxFiles": max_files},
                    )
                st_size = src_path.stat().st_size
                if st_size > max_file_bytes:
                    raise SdkPackError(
                        "size_cap_exceeded",
                        f"SDK source '{staged_rel}' ({st_size} bytes) exceeds max_file_bytes cap {max_file_bytes}",
                        {"path": staged_rel, "sizeBytes": st_size, "maxFileBytes": max_file_bytes},
                    )
                if total_bytes + st_size > max_total_bytes:
                    raise SdkPackError(
                        "size_cap_exceeded",
                        f"SDK total size exceeds max_total_bytes cap {max_total_bytes}",
                        {"totalBytes": total_bytes + st_size, "maxTotalBytes": max_total_bytes},
                    )
                dst_path = safe_join(staging, staged_rel, label=f"staged {cat_name} path")
                dst_path.parent.mkdir(parents=True, exist_ok=True)
                raw = src_path.read_bytes()
                if len(raw) > max_file_bytes or total_bytes + len(raw) > max_total_bytes:
                    raise SdkPackError("size_cap_exceeded", f"SDK source '{staged_rel}' exceeded size cap")
                dst_path.write_bytes(raw)
                os.utime(dst_path, (DETERMINISTIC_MTIME_EPOCH, DETERMINISTIC_MTIME_EPOCH))
                digest = sha256_hex(raw)
                entries.append(
                    {
                        "path": staged_rel,
                        "sourcePath": repo_rel,
                        "sizeBytes": len(raw),
                        "sha256": digest,
                    }
                )
                total_bytes += len(raw)

            checksums[cat_name] = {
                "count": len(entries),
                "aggregateSha256": _category_aggregate_sha256(entries),
                "files": entries,
            }

        content_digest = sha256_hex(canonical_json_bytes(checksums))
        manifest: dict[str, Any] = {
            "sdkManifestSchemaVersion": SDK_MANIFEST_SCHEMA_VERSION,
            "product": SDK_PRODUCT_NAME,
            "sdkVersion": eff_version,
            "channel": norm_channel,
            "engineGitCommit": eff_commit,
            "minSupportedEngineVersion": eff_min_engine,
            "minSupportedRuntimeVersion": 1,
            "cAbi": {
                "extensionAbiMajor": ext_abi_major,
                "extensionAbiMinor": ext_abi_minor,
                "minSupportedMajor": ext_abi_major,
                "maxSupportedMajor": ext_abi_major,
                "engineAbiVersion": 1,
                "abiEpoch": 1,
            },
            "schemaVersions": {
                "buildManifestSchema": {"current": 1, "minSupported": 1, "maxSupported": 1},
                "psoPrewarmSchema": {"current": 2, "minSupported": 2, "maxSupported": 2},
                "presentationCatalogProtocol": {"current": 1, "minSupported": 1, "maxSupported": 1},
                "localeFallbackGraphSchema": {"current": 1, "minSupported": 1, "maxSupported": 1},
                "projectConfigSchema": {"current": 1, "minSupported": 1, "maxSupported": 1},
            },
            "compatibilityPolicy": {
                "semverRule": "same-major-required; minor-jump-requires-migration; patch-backward-compatible",
                "allowedChannels": list(ALLOWED_CHANNELS_DEFAULT),
                "retiredTargets": sorted(RETIRED_TARGETS.keys()),
                "retiredProfiles": sorted(RETIRED_PROFILES.keys()),
                "retiredRuntimeModes": list(RETIRED_RUNTIME_MODES),
                "retiredSimulationModes": list(RETIRED_SIMULATION_MODES),
                "retiredModules": sorted(RETIRED_MODULES),
                "retiredProjectFields": list(RETIRED_PROJECT_FIELDS),
            },
            "platformSupportMatrix": _build_platform_support_matrix(),
            "checksums": checksums,
            "contentDigestSha256": content_digest,
            "upgradeCheckCommand": (
                "python -B -m nova_builder.sdk_pack upgrade-check "
                "--sdk-manifest <path/to/sdk_manifest.json> --project <path/to/project_dir>"
            ),
        }

        if signing_key_path is not None:
            key_id, seed = _load_signing_key(signing_key_path)
            pub_hex = ed25519_public_key(seed).hex()
            manifest["signing"] = {
                "signed": True,
                "algorithm": "Ed25519",
                "keyId": key_id,
                "publicKeyHex": pub_hex,
            }
            payload = canonical_json_bytes(manifest)
            manifest["signing"]["signatureHex"] = ed25519_sign(seed, payload).hex()

        manifest_bytes = (json.dumps(manifest, indent=2, sort_keys=True, ensure_ascii=True) + "\n").encode("utf-8")
        staged_manifest = staging / "sdk_manifest.json"
        staged_manifest.write_bytes(manifest_bytes)
        os.utime(staged_manifest, (DETERMINISTIC_MTIME_EPOCH, DETERMINISTIC_MTIME_EPOCH))

        # Atomic-style publish with clean rollback if destination swap fails.
        backup: Path | None = None
        if dest.exists():
            backup = dest.parent / f".{dest.name}.backup.{os.getpid()}"
            if backup.exists():
                shutil.rmtree(backup)
            dest.rename(backup)
        try:
            staging.rename(dest)
        except OSError:
            if backup is not None and backup.exists() and not dest.exists():
                backup.rename(dest)
            raise
        if backup is not None and backup.exists():
            shutil.rmtree(backup)
    except Exception:
        if staging.exists():
            shutil.rmtree(staging, ignore_errors=True)
        raise

    manifest_path = dest / "sdk_manifest.json"
    result: dict[str, Any] = {
        "ok": True,
        "sdkDir": str(dest),
        "manifestPath": str(manifest_path),
        "manifestSha256": sha256_hex(manifest_path.read_bytes()),
        "sdkVersion": eff_version,
        "channel": norm_channel,
        "engineGitCommit": eff_commit,
        "contentDigestSha256": content_digest,
        "fileCounts": {k: checksums[k]["count"] for k in ("publicHeaders", "templates", "builderTools")},
        "totalFiles": total_files,
        "totalBytes": total_bytes,
        "signed": signing_key_path is not None,
    }
    if resolved_archive is not None:
        arch = create_deterministic_sdk_archive(
            dest,
            resolved_archive,
            max_file_bytes=max_file_bytes,
            max_total_bytes=max_total_bytes,
            max_files=max_files,
        )
        result["archivePath"] = arch["archivePath"]
        result["archiveSha256"] = arch["archiveSha256"]
        result["archiveFormat"] = arch["format"]
    return result


def verify_sdk_package(
    sdk_manifest_path: Path,
    *,
    trusted_public_keys_hex: set[str] | list[str] | tuple[str, ...] | None = None,
    max_file_bytes: int = DEFAULT_MAX_FILE_BYTES,
    max_total_bytes: int = DEFAULT_MAX_TOTAL_BYTES,
    max_files: int = DEFAULT_MAX_FILES,
) -> dict[str, Any]:
    """Verify an SDK staging directory against sdk_manifest.json (digests, tamper, injection, signature)."""
    _validate_size_caps(max_file_bytes, max_total_bytes, max_files)
    if is_symlink_or_junction(sdk_manifest_path):
        return {"ok": False, "errors": [f"SYMLINK_REJECTED: SDK manifest must not be a symlink: {sdk_manifest_path}"], "signatureVerified": False}
    mpath = sdk_manifest_path.resolve()
    errors: list[str] = []
    if not mpath.is_file():
        return {"ok": False, "errors": [f"SDK manifest not found: {mpath}"], "signatureVerified": False}
    if mpath.stat().st_size > max_file_bytes:
        return {"ok": False, "errors": [f"SIZE_CAP_EXCEEDED: sdk_manifest.json exceeds {max_file_bytes} bytes"], "signatureVerified": False}

    try:
        manifest = _load_json_strict(mpath, label="sdk_manifest.json")
    except SdkPackError as exc:
        return {"ok": False, "errors": [exc.message], "signatureVerified": False}

    sdk_root = mpath.parent

    required_top = (
        "sdkManifestSchemaVersion",
        "product",
        "sdkVersion",
        "channel",
        "engineGitCommit",
        "minSupportedEngineVersion",
        "minSupportedRuntimeVersion",
        "cAbi",
        "schemaVersions",
        "compatibilityPolicy",
        "platformSupportMatrix",
        "checksums",
        "contentDigestSha256",
        "upgradeCheckCommand",
    )
    for field in required_top:
        if field not in manifest:
            errors.append(f"MISSING_FIELD: required field '{field}' absent from sdk_manifest.json")

    if manifest.get("sdkManifestSchemaVersion") != SDK_MANIFEST_SCHEMA_VERSION:
        errors.append(
            f"UNSUPPORTED_SCHEMA: sdkManifestSchemaVersion={manifest.get('sdkManifestSchemaVersion')!r}"
        )
    if manifest.get("product") != SDK_PRODUCT_NAME:
        errors.append(f"INVALID_PRODUCT: expected '{SDK_PRODUCT_NAME}', got {manifest.get('product')!r}")
    if parse_semver(manifest.get("sdkVersion")) is None:
        errors.append(f"INVALID_SEMVER: sdkVersion={manifest.get('sdkVersion')!r}")
    if parse_semver(manifest.get("minSupportedEngineVersion")) is None:
        errors.append(
            f"INVALID_SEMVER: minSupportedEngineVersion={manifest.get('minSupportedEngineVersion')!r}"
        )
    if str(manifest.get("channel", "")).strip().lower() not in VALID_SDK_CHANNELS:
        errors.append(f"INVALID_CHANNEL: channel={manifest.get('channel')!r}")

    # Verify checksums block & staged files on disk.
    checksums = manifest.get("checksums")
    declared_paths: set[str] = set()
    checked_files = 0
    total_verified_bytes = 0
    if not isinstance(checksums, dict):
        errors.append("INVALID_CHECKSUMS: checksums must be a JSON object")
    else:
        for cat_name in ("publicHeaders", "templates", "builderTools"):
            cat = checksums.get(cat_name)
            if not isinstance(cat, dict):
                errors.append(f"MISSING_CATEGORY: checksums.{cat_name} missing or not an object")
                continue
            files = cat.get("files")
            if not isinstance(files, list) or not files:
                errors.append(f"EMPTY_CATEGORY: checksums.{cat_name}.files must be a non-empty list")
                continue
            if cat.get("count") != len(files):
                errors.append(
                    f"COUNT_MISMATCH: checksums.{cat_name}.count={cat.get('count')!r} != {len(files)}"
                )
            valid_entries: list[dict[str, Any]] = []
            for entry in files:
                if not isinstance(entry, dict):
                    errors.append(f"MALFORMED_ENTRY: non-object entry in checksums.{cat_name}")
                    continue
                rel = entry.get("path")
                size = entry.get("sizeBytes")
                sha = entry.get("sha256")
                if not isinstance(rel, str) or not rel:
                    errors.append(f"INVALID_ENTRY_PATH: missing path in checksums.{cat_name}")
                    continue
                if checked_files >= max_files:
                    errors.append(f"SIZE_CAP_EXCEEDED: manifest declares more than {max_files} files")
                    break
                try:
                    disk = safe_join(sdk_root, rel, label=f"checksums.{cat_name}.path")
                except PathTraversalError as exc:
                    errors.append(f"PATH_TRAVERSAL: {exc}")
                    continue
                norm_rel = disk.relative_to(sdk_root).as_posix()
                if rel != norm_rel:
                    errors.append(f"NON_CANONICAL_PATH: '{rel}' != '{norm_rel}'")
                    continue
                if norm_rel in declared_paths:
                    errors.append(f"DUPLICATE_PATH: '{norm_rel}' listed more than once")
                    continue
                declared_paths.add(norm_rel)

                unres = sdk_root.joinpath(*norm_rel.split("/"))
                if is_symlink_or_junction(unres) or is_symlink_or_junction(disk):
                    errors.append(f"SYMLINK_REJECTED: '{norm_rel}' must not be a symlink or junction")
                    continue
                if not disk.is_file():
                    errors.append(f"MISSING_STAGED_FILE: '{norm_rel}' not found on disk")
                    continue
                disk_size = disk.stat().st_size
                if disk_size > max_file_bytes:
                    errors.append(f"SIZE_CAP_EXCEEDED: '{norm_rel}' ({disk_size} bytes) > {max_file_bytes}")
                    continue
                if total_verified_bytes + disk_size > max_total_bytes:
                    errors.append(f"SIZE_CAP_EXCEEDED: total verified SDK bytes > {max_total_bytes}")
                    continue
                raw = disk.read_bytes()
                total_verified_bytes += len(raw)
                if type(size) is not int or len(raw) != size:
                    errors.append(f"SIZE_MISMATCH: '{norm_rel}' expected {size!r} bytes, got {len(raw)}")
                actual_sha = sha256_hex(raw)
                try:
                    norm_sha = validate_sha256_hex(sha, label=f"{norm_rel}.sha256")
                except ValueError:
                    norm_sha = ""
                if not norm_sha or not constant_time_compare(actual_sha, norm_sha):
                    errors.append(f"DIGEST_MISMATCH: '{norm_rel}' expected {sha!r}, got {actual_sha}")
                checked_files += 1
                valid_entries.append(entry)

            recomputed_agg = _category_aggregate_sha256(valid_entries)
            if not isinstance(cat.get("aggregateSha256"), str) or not constant_time_compare(
                cat.get("aggregateSha256", ""), recomputed_agg
            ):
                errors.append(
                    f"AGGREGATE_DIGEST_MISMATCH: checksums.{cat_name}.aggregateSha256="
                    f"{cat.get('aggregateSha256')!r} != {recomputed_agg}"
                )

        try:
            assert_no_case_collisions(declared_paths, label="SDK manifest path")
        except PathTraversalError as exc:
            errors.append(f"CASE_COLLISION: {exc}")

        recomputed_content = sha256_hex(canonical_json_bytes(checksums))
        if not isinstance(manifest.get("contentDigestSha256"), str) or not constant_time_compare(
            manifest.get("contentDigestSha256", ""), recomputed_content
        ):
            errors.append(
                f"CONTENT_DIGEST_MISMATCH: contentDigestSha256={manifest.get('contentDigestSha256')!r} "
                f"!= {recomputed_content}"
            )

    # Detect undeclared injected files inside staged SDK subtrees.
    for subtree_name in ("include", "templates", "tools"):
        subtree = sdk_root / subtree_name
        if not subtree.exists():
            continue
        if is_symlink_or_junction(subtree):
            errors.append(f"SYMLINK_REJECTED: '{subtree_name}'")
            continue
        for cur_root, dirnames, filenames in os.walk(subtree, followlinks=False):
            clean_dirs: list[str] = []
            for d in sorted(dirnames):
                dp = Path(cur_root) / d
                if is_symlink_or_junction(dp):
                    errors.append(f"SYMLINK_REJECTED: '{dp.relative_to(sdk_root).as_posix()}'")
                    continue
                clean_dirs.append(d)
            dirnames[:] = clean_dirs
            for fname in sorted(filenames):
                item = Path(cur_root) / fname
                if is_symlink_or_junction(item):
                    errors.append(f"SYMLINK_REJECTED: '{item.relative_to(sdk_root).as_posix()}'")
                    continue
                rel = item.relative_to(sdk_root).as_posix()
                if rel not in declared_paths:
                    errors.append(f"UNDECLARED_STAGED_FILE: '{rel}' is not listed in sdk_manifest.json")

    # Verify optional Ed25519 signature.
    signature_verified = False
    signing_key_trusted = False
    trusted_set: set[str] | None = None
    if trusted_public_keys_hex is not None:
        trusted_set = set()
        for k in trusted_public_keys_hex:
            if isinstance(k, str):
                trusted_set.add(k.strip().lower())
    signing = manifest.get("signing")
    if signing is not None:
        if not isinstance(signing, dict):
            errors.append("SIGNATURE_ERROR: signing block must be an object")
        else:
            if signing.get("signed") is not True or signing.get("algorithm") != "Ed25519":
                errors.append("SIGNATURE_ERROR: signing block must declare signed=true and algorithm='Ed25519'")
            pub_hex = signing.get("publicKeyHex")
            sig_hex = signing.get("signatureHex")
            if not isinstance(pub_hex, str) or not isinstance(sig_hex, str):
                errors.append("SIGNATURE_ERROR: signing block requires publicKeyHex and signatureHex")
            else:
                pub_norm = pub_hex.strip().lower()
                if trusted_set is not None and not any(constant_time_compare(pub_norm, tk) for tk in trusted_set):
                    errors.append(f"UNTRUSTED_SIGNING_KEY: publicKeyHex '{pub_norm}' not in trusted keyring")
                else:
                    unsigned = copy.deepcopy(manifest)
                    unsigned["signing"] = {k: v for k, v in signing.items() if k != "signatureHex"}
                    payload = canonical_json_bytes(unsigned)
                    try:
                        pub_bytes = validate_ed25519_public_key_hex(pub_norm, label="publicKeyHex")
                        sig_bytes = validate_ed25519_signature_hex(sig_hex.strip(), label="signatureHex")
                        ok_sig = ed25519_verify(pub_bytes, payload, sig_bytes)
                    except ValueError as exc:
                        ok_sig = False
                        errors.append(f"SIGNATURE_ERROR: malformed key/signature: {exc}")
                    if not ok_sig:
                        errors.append("SIGNATURE_ERROR: Ed25519 sdk_manifest signature verification FAILED")
                    else:
                        signature_verified = True
                        signing_key_trusted = trusted_set is not None
    elif trusted_set is not None:
        errors.append("SIGNATURE_ERROR: trusted public key specified but sdk_manifest.json is unsigned")

    return {
        "ok": len(errors) == 0,
        "manifestPath": str(mpath),
        "sdkVersion": manifest.get("sdkVersion"),
        "channel": manifest.get("channel"),
        "checkedFiles": checked_files,
        "contentDigestSha256": manifest.get("contentDigestSha256"),
        "signatureVerified": signature_verified,
        "signingKeyTrusted": signing_key_trusted,
        "errors": errors,
    }


def _resolve_project_json_path(project_arg: Path) -> Path:
    resolved = project_arg.resolve()
    if resolved.is_dir():
        return resolved / "nova.project.json"
    return resolved


def check_project_upgrade(
    sdk_manifest_path: Path,
    project_path: Path,
    *,
    strict_pin: bool = False,
) -> dict[str, Any]:
    """Compare an external consumer's nova.project.json against an SDK manifest.

    Returns a structured compatibility report with classification:
      Compatible | MigrationRequired | BreakingUpgrade | UnsupportedChannel
    plus exact breakingChanges, migrationSteps, and warnings.
    """
    sdk_manifest = _load_json_strict(sdk_manifest_path.resolve(), label="sdk_manifest.json")
    proj_json_path = _resolve_project_json_path(project_path)
    proj = _load_json_strict(proj_json_path, label="nova.project.json")

    sdk_version = str(sdk_manifest.get("sdkVersion", ""))
    sdk_channel = str(sdk_manifest.get("channel", "stable")).strip().lower()
    if parse_semver(sdk_version) is None:
        raise SdkPackError("invalid_sdk_manifest", f"sdk_manifest.json has invalid sdkVersion: {sdk_version!r}")

    compat_policy = sdk_manifest.get("compatibilityPolicy", {})
    allowed_channels = tuple(compat_policy.get("allowedChannels", ALLOWED_CHANNELS_DEFAULT))
    min_engine_ver = str(sdk_manifest.get("minSupportedEngineVersion", sdk_version))
    min_runtime_ver = int(sdk_manifest.get("minSupportedRuntimeVersion", 1))
    c_abi = sdk_manifest.get("cAbi", {})
    sdk_abi_epoch = int(c_abi.get("abiEpoch", c_abi.get("engineAbiVersion", 1)))
    sdk_ext_major = int(c_abi.get("extensionAbiMajor", 1))
    schema_versions = sdk_manifest.get("schemaVersions", {})
    proj_schema_spec = schema_versions.get("projectConfigSchema", {"current": 1, "minSupported": 1, "maxSupported": 1})
    platform_matrix = sdk_manifest.get("platformSupportMatrix", {})

    breaking_changes: list[dict[str, str]] = []
    migration_steps: list[dict[str, str]] = []
    warnings: list[str] = []
    unsupported_channel = False

    def add_breaking(code: str, field: str, message: str, migration: str) -> None:
        breaking_changes.append(
            {"code": code, "field": field, "message": message, "migration": migration}
        )

    def add_migration(code: str, field: str, message: str, action: str) -> None:
        migration_steps.append(
            {"code": code, "field": field, "message": message, "action": action}
        )

    # Extract optional consumer SDK metadata block.
    sdk_block = proj.get("sdk") if isinstance(proj.get("sdk"), dict) else {}
    proj_channel = proj.get("sdkChannel", sdk_block.get("channel"))
    proj_sdk_ver = proj.get("sdkVersion", proj.get("novaSdkVersion", sdk_block.get("version")))
    proj_engine_ver = proj.get("engineVersion", sdk_block.get("engineVersion"))
    proj_abi = proj.get("engineABI", proj.get("abiEpoch", sdk_block.get("abiEpoch")))
    proj_c_abi_major = proj.get("cAbiMajor", sdk_block.get("extensionAbiMajor"))
    proj_schema = proj.get("projectSchemaVersion", proj.get("schemaVersion", sdk_block.get("schemaVersion")))
    proj_runtime_ver = proj.get("minRuntimeVersion", sdk_block.get("runtimeVersion"))

    # 1. Channel negotiation
    effective_channel = str(proj_channel).strip().lower() if proj_channel is not None else sdk_channel
    if proj_channel is not None:
        if effective_channel in DEPRECATED_CHANNELS or effective_channel not in {c.lower() for c in allowed_channels}:
            unsupported_channel = True
            add_breaking(
                "unsupported_sdk_channel",
                "sdkChannel",
                f"Consumer channel '{proj_channel}' is not allowed by SDK policy (allowed: {list(allowed_channels)})",
                f"Switch consumer sdkChannel to one of {list(allowed_channels)} (recommended: '{sdk_channel}')",
            )

    # 2. SDK version & ABI / schema negotiation
    if proj_sdk_ver is None:
        if strict_pin:
            add_migration(
                "unpinned_sdk_version",
                "sdkVersion",
                "Project does not pin 'sdkVersion'",
                f"Set \"sdkVersion\": \"{sdk_version}\" in nova.project.json for deterministic SDK upgrades",
            )
        else:
            warnings.append(
                f"Project does not pin 'sdkVersion'; recommend setting \"sdkVersion\": \"{sdk_version}\""
            )
    else:
        neg = negotiate_sdk_compatibility(
            sdk_version=sdk_version,
            sdk_channel=sdk_channel,
            allowed_channels=allowed_channels,
            min_supported_engine_version=min_engine_ver,
            abi_epoch=sdk_abi_epoch,
            schema_version=int(proj_schema_spec["current"]),
            min_supported_schema_version=int(proj_schema_spec["minSupported"]),
            min_supported_runtime_version=min_runtime_ver,
            consumer_sdk_version=str(proj_sdk_ver),
            consumer_channel=effective_channel if not unsupported_channel else sdk_channel,
            consumer_engine_version=str(proj_engine_ver) if proj_engine_ver is not None else None,
            consumer_abi_epoch=int(proj_abi) if type(proj_abi) is int else None,
            consumer_schema_version=int(proj_schema) if type(proj_schema) is int else None,
            consumer_runtime_version=int(proj_runtime_ver) if type(proj_runtime_ver) is int else None,
        )
        for flag in neg["flags"]:
            if flag == "invalid_version":
                add_breaking(
                    "invalid_sdk_version",
                    "sdkVersion",
                    f"Malformed SemVer '{proj_sdk_ver}' (or engineVersion '{proj_engine_ver}')",
                    f"Use canonical MAJOR.MINOR.PATCH SemVer matching SDK '{sdk_version}'",
                )
            elif flag == "major_mismatch":
                add_breaking(
                    "sdk_major_version_mismatch",
                    "sdkVersion",
                    f"Project targets SDK '{proj_sdk_ver}' whose major version differs from installed SDK '{sdk_version}'",
                    f"Follow major upgrade guide to SDK {sdk_version}, regenerate native/web shells, and rebuild all AOT/cooked outputs",
                )
            elif flag == "consumer_newer_than_sdk":
                add_breaking(
                    "consumer_newer_than_sdk",
                    "sdkVersion",
                    f"Project requires SDK '{proj_sdk_ver}', which is newer than installed SDK '{sdk_version}'",
                    f"Upgrade installed NovaEngine SDK to >= {proj_sdk_ver}",
                )
            elif flag == "engine_too_old":
                add_breaking(
                    "engine_version_too_old",
                    "engineVersion",
                    f"Declared engineVersion '{proj_engine_ver}' is below minimum supported '{min_engine_ver}'",
                    f"Upgrade project engineVersion to >= {min_engine_ver}",
                )
            elif flag == "runtime_too_old":
                add_breaking(
                    "runtime_version_too_old",
                    "minRuntimeVersion",
                    f"Declared runtimeVersion {proj_runtime_ver} is below minimum supported {min_runtime_ver}",
                    f"Upgrade runtime version requirement to >= {min_runtime_ver}",
                )
            elif flag == "abi_epoch_mismatch":
                add_breaking(
                    "abi_epoch_mismatch",
                    "engineABI",
                    f"Project ABI epoch {proj_abi} does not match SDK ABI epoch {sdk_abi_epoch}",
                    f"Recompile native shells, C-ABI extensions, and Nano AOT outputs against ABI epoch {sdk_abi_epoch}",
                )
            elif flag == "schema_epoch_mismatch":
                add_breaking(
                    "project_schema_unsupported",
                    "schemaVersion",
                    f"Project schemaVersion {proj_schema} is outside SDK supported range "
                    f"[{proj_schema_spec['minSupported']}, {proj_schema_spec['maxSupported']}]",
                    f"Migrate nova.project.json to schemaVersion {proj_schema_spec['current']}",
                )
            elif flag == "schema_migration_needed":
                add_migration(
                    "project_schema_migration",
                    "schemaVersion",
                    f"Project schemaVersion {proj_schema} is behind current SDK schemaVersion {proj_schema_spec['current']}",
                    f"Update schemaVersion to {proj_schema_spec['current']} and re-run nova_build.py export/validate",
                )
            elif flag == "minor_migration_needed":
                add_migration(
                    "sdk_minor_upgrade_migration",
                    "sdkVersion",
                    f"Project targets older minor SDK '{proj_sdk_ver}' vs installed SDK '{sdk_version}'",
                    f"Update sdkVersion to '{sdk_version}', re-export templates/prewarm v2 manifests, and re-verify tests",
                )

    # Standalone ABI / schema checks even when sdkVersion was omitted
    if proj_sdk_ver is None:
        if proj_abi is not None and proj_abi != sdk_abi_epoch:
            add_breaking(
                "abi_epoch_mismatch",
                "engineABI",
                f"Project engineABI={proj_abi!r} does not match SDK engineAbiVersion={sdk_abi_epoch}",
                f"Update engineABI to {sdk_abi_epoch} and rebuild shells/AOT artifacts",
            )
        if proj_schema is not None:
            if type(proj_schema) is not int or proj_schema < int(proj_schema_spec["minSupported"]) or proj_schema > int(proj_schema_spec["maxSupported"]):
                add_breaking(
                    "project_schema_unsupported",
                    "schemaVersion",
                    f"Project schemaVersion={proj_schema!r} is unsupported by SDK",
                    f"Migrate nova.project.json to schemaVersion {proj_schema_spec['current']}",
                )
            elif proj_schema < int(proj_schema_spec["current"]):
                add_migration(
                    "project_schema_migration",
                    "schemaVersion",
                    f"Project schemaVersion {proj_schema} is behind current {proj_schema_spec['current']}",
                    f"Update schemaVersion to {proj_schema_spec['current']}",
                )

    if proj_c_abi_major is not None and proj_c_abi_major != sdk_ext_major:
        add_breaking(
            "c_abi_major_mismatch",
            "cAbiMajor",
            f"Project C-ABI major {proj_c_abi_major!r} != SDK C-ABI major {sdk_ext_major}",
            f"Rebuild C extensions against include/extension/nova_extension_api.h (NOVA_EXT_ABI_MAJOR={sdk_ext_major})",
        )

    # 3. Retired targets, profiles, runtimeMode, simulationMode (ADR-0020 / ADR-0024 / C22-01)
    proj_target = proj.get("target")
    if isinstance(proj_target, str) and proj_target:
        if proj_target in RETIRED_TARGETS:
            add_breaking(
                "retired_target",
                "target",
                f"Target '{proj_target}' is retired: {RETIRED_TARGETS[proj_target]['reason']}",
                RETIRED_TARGETS[proj_target]["migration"],
            )
        elif proj_target not in platform_matrix or platform_matrix[proj_target].get("tier") == "retired":
            add_breaking(
                "unsupported_target",
                "target",
                f"Target '{proj_target}' is not supported by this SDK",
                "Select a supported formal target: web, windows, android, or ios (or auxiliary headless)",
            )
        else:
            t_spec = platform_matrix[proj_target]
            proj_backend = proj.get("backend", proj.get("gpuBackend", proj.get("backendType")))
            supported_backends = t_spec.get("backends", [])
            if proj_backend is not None and proj_backend not in supported_backends:
                add_breaking(
                    "unsupported_backend",
                    "backend",
                    f"Backend '{proj_backend}' is unsupported for target '{proj_target}' (supported: {supported_backends})",
                    f"Set backend to one of {supported_backends} for target '{proj_target}'",
                )
            elif proj_target == "android" and proj_backend is None:
                add_migration(
                    "android_explicit_backend_required",
                    "backend",
                    "Android exports require an explicit graphics backend (ADR-0026)",
                    "Pass --backend GLES3 or --backend Vulkan (or declare 'backend' in nova.project.json)",
                )

    proj_profile = proj.get("profile")
    if isinstance(proj_profile, str) and proj_profile:
        if proj_profile in RETIRED_PROFILES or proj_profile.startswith("release-2d-minigame-"):
            rec = RETIRED_PROFILES.get(proj_profile, "release-2d-web-static")
            add_breaking(
                "retired_profile",
                "profile",
                f"Profile '{proj_profile}' is retired under ADR-0020",
                f"Migrate profile to '{rec}'",
            )

    r2d = proj.get("runtime2d") if isinstance(proj.get("runtime2d"), dict) else {}
    for prefix, container in (("", proj), ("runtime2d.", r2d)):
        rmode = container.get("runtimeMode")
        if isinstance(rmode, str) and rmode in RETIRED_RUNTIME_MODES:
            add_breaking(
                "retired_runtime_mode",
                f"{prefix}runtimeMode",
                f"runtimeMode '{rmode}' is retired",
                "Migrate runtimeMode to 'runtime-2d' and provide layout, styles, and script-driven gameplay",
            )
        smode = container.get("simulationMode")
        if isinstance(smode, str) and smode in RETIRED_SIMULATION_MODES:
            add_breaking(
                "retired_simulation_mode",
                f"{prefix}simulationMode",
                f"simulationMode '{smode}' is retired",
                "Migrate gameplay logic out of default-sandbox into explicit 'simulationMode': 'script-driven' + 'entryScript'",
            )
        for anim_field in ("animJson", "animClip", "animation"):
            if anim_field in container and container[anim_field] is not None:
                add_breaking(
                    "retired_animation_field",
                    f"{prefix}{anim_field}",
                    f"Field '{prefix}{anim_field}' is retired under ADR-0020",
                    "Remove retired animation fields and migrate animation markers to fixed-step script events",
                )

    eff_sim_mode = proj.get("simulationMode") or r2d.get("simulationMode")
    if eff_sim_mode is None:
        add_migration(
            "missing_simulation_mode",
            "simulationMode",
            "Explicit 'simulationMode' is missing (required by C22-01 / docs/packaging.md §3)",
            "Add \"simulationMode\": \"script-driven\" and ensure \"entryScript\" is listed in \"requiredProjectFiles\"",
        )
    elif eff_sim_mode == "script-driven":
        entry_script = proj.get("entryScript") or r2d.get("entryScript")
        req_files = proj.get("requiredProjectFiles", [])
        if not isinstance(entry_script, str) or not entry_script.strip():
            add_migration(
                "missing_entry_script",
                "entryScript",
                "simulationMode='script-driven' requires an explicit 'entryScript'",
                "Set \"entryScript\" to your relative .das gameplay entry and list it in \"requiredProjectFiles\"",
            )
        elif not isinstance(req_files, list) or entry_script not in req_files:
            add_migration(
                "entry_script_not_in_required_files",
                "requiredProjectFiles",
                f"entryScript '{entry_script}' is not listed in requiredProjectFiles",
                f"Add '{entry_script}' to requiredProjectFiles in nova.project.json",
            )

    # 4. Retired modules, legacy shaders, deprecated hardware claim fields & license hygiene
    extra_mods = proj.get("extraModules", [])
    if isinstance(extra_mods, list):
        for mod in extra_mods:
            if mod in RETIRED_MODULES:
                add_breaking(
                    "retired_module",
                    "extraModules",
                    f"Module '{mod}' is retired under ADR-0020",
                    "Remove 'animation_fixed' from extraModules and migrate animation markers to fixed-step script events",
                )

    if "shaderVariants" in proj and proj.get("shaderVariants"):
        add_breaking(
            "legacy_shader_variants",
            "shaderVariants",
            "Legacy 'shaderVariants' schema is rejected by pso_prewarm v2",
            "Migrate material shaders to explicit 'shaderPasses' per docs/architecture/SHADER_PACKAGE.md",
        )

    if "hardwareCaptureSha256" in proj:
        add_breaking(
            "deprecated_hardware_claim",
            "hardwareCaptureSha256",
            "Deprecated project field 'hardwareCaptureSha256' must be removed (docs/packaging.md §1.1)",
            "Remove 'hardwareCaptureSha256' from nova.project.json and re-export",
        )
    for claim_key in ("liveComputeHardwareVerified", "claimOfficialVendorV15Pass"):
        if proj.get(claim_key) is True:
            add_breaking(
                "invalid_self_reported_verification",
                claim_key,
                f"Self-reported '{claim_key}=true' is forbidden in project manifests",
                f"Remove or set '{claim_key}' to false and supply independent verification receipts",
            )

    licenses = proj.get("thirdPartyLicenses")
    if not isinstance(licenses, list) or not licenses:
        add_migration(
            "missing_third_party_licenses",
            "thirdPartyLicenses",
            "Project has no 'thirdPartyLicenses' entries",
            "Add thirdPartyLicenses (including nova_foundation: 'MIT (Godot Engine)') for strict release validation",
        )
    else:
        for lic in licenses:
            if (
                isinstance(lic, dict)
                and str(lic.get("name", "")).lower() == "nova_foundation"
                and lic.get("license") == "Apache-2.0"
            ):
                add_migration(
                    "mislabeled_foundation_license",
                    "thirdPartyLicenses",
                    "nova_foundation is mislabeled as 'Apache-2.0'",
                    "Update nova_foundation license to 'MIT (Godot Engine)'",
                )

    # Final 4-tier classification
    if unsupported_channel:
        classification = "UnsupportedChannel"
    elif breaking_changes:
        classification = "BreakingUpgrade"
    elif migration_steps:
        classification = "MigrationRequired"
    else:
        classification = "Compatible"

    summary = (
        f"{classification}: {len(breaking_changes)} breaking change(s), "
        f"{len(migration_steps)} migration step(s), {len(warnings)} warning(s) "
        f"against NovaEngine SDK {sdk_version} ({sdk_channel})"
    )

    return {
        "ok": classification == "Compatible",
        "classification": classification,
        "sdkVersion": sdk_version,
        "sdkChannel": sdk_channel,
        "projectPath": str(proj_json_path),
        "projectName": proj.get("projectName"),
        "projectSdkVersion": proj_sdk_ver,
        "breakingChanges": breaking_changes,
        "migrationSteps": migration_steps,
        "warnings": warnings,
        "summary": summary,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="nova_builder.sdk_pack", description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    p_pack = sub.add_parser("pack", help="Package a reproducible out-of-tree NovaEngine SDK staging directory")
    p_pack.add_argument("--out", type=Path, required=True, help="Out-of-tree destination directory")
    p_pack.add_argument("--repo-root", type=Path, default=REPO_ROOT, help="NovaEngine repository root")
    p_pack.add_argument("--sdk-version", default=None, help="SDK SemVer override (default: CMakeLists.txt VERSION)")
    p_pack.add_argument(
        "--channel", default="stable", choices=VALID_SDK_CHANNELS, help="SDK release channel"
    )
    p_pack.add_argument(
        "--min-engine-version", default=None, help="Minimum supported engine SemVer (default: sdk-version)"
    )
    p_pack.add_argument("--git-commit", default=None, help="Explicit 40-hex git commit override")
    p_pack.add_argument("--signing-key", type=Path, default=None, help="Optional Ed25519 signing key JSON")

    p_verify = sub.add_parser("verify", help="Verify sdk_manifest.json integrity and staged file checksums")
    p_verify.add_argument("--sdk-manifest", type=Path, required=True, help="Path to staged sdk_manifest.json")
    p_verify.add_argument(
        "--trusted-public-key", action="append", default=None, help="Trusted Ed25519 public key hex"
    )

    p_up = sub.add_parser(
        "upgrade-check",
        help="Compare an external project's nova.project.json against an SDK manifest",
    )
    p_up.add_argument("--sdk-manifest", type=Path, required=True, help="Path to sdk_manifest.json")
    p_up.add_argument("--project", type=Path, required=True, help="Project directory or nova.project.json path")
    p_up.add_argument(
        "--strict-pin",
        action="store_true",
        help="Require nova.project.json to explicitly pin sdkVersion (else MigrationRequired)",
    )

    args = parser.parse_args(argv)
    try:
        if args.command == "pack":
            res = pack_sdk(
                out_dir=args.out,
                repo_root=args.repo_root,
                sdk_version=args.sdk_version,
                channel=args.channel,
                min_supported_engine_version=args.min_engine_version,
                git_commit=args.git_commit,
                signing_key_path=args.signing_key,
            )
            print(json.dumps(res, indent=2, sort_keys=True))
            return 0
        if args.command == "verify":
            res = verify_sdk_package(
                args.sdk_manifest,
                trusted_public_keys_hex=args.trusted_public_key,
            )
            print(json.dumps(res, indent=2, sort_keys=True))
            return 0 if res["ok"] else 2
        if args.command == "upgrade-check":
            res = check_project_upgrade(
                args.sdk_manifest,
                args.project,
                strict_pin=args.strict_pin,
            )
            print(json.dumps(res, indent=2, sort_keys=True))
            if res["classification"] == "Compatible":
                return 0
            if res["classification"] == "MigrationRequired":
                return 3
            return 2
    except SdkPackError as exc:
        err = {"ok": False, "code": exc.code, "message": exc.message, "details": exc.details}
        print(json.dumps(err, indent=2, sort_keys=True), file=sys.stderr)
        return 2
    return 2


if __name__ == "__main__":
    raise SystemExit(main())
