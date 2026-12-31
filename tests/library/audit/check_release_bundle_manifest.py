"""Pure-Python 3.11+ LBAUDIT-01 multi-platform release isolation aggregator.

Validates and aggregates per-target shipping isolation reports across all four
NovaEngine Library platforms:
  - windows (D3D12, NovaGame.exe)
  - web     (WebGL2, index.html, desktop + mobile browsers)
  - android (GLES3 / Vulkan, NovaGame.apk)
  - ios     (Metal static-only, NovaGame.ipa)

Verifies five LBAUDIT-01 isolation dimensions per target:
  1. Link isolation: shipping profile (abi=3), approved backend only, no dev/
     trace/fault archives or forbidden dynamic libs (iOS static-only policy).
  2. Symbol isolation: required shipping symbols present; zero dev/trace/
     inspect symbols, private headers, or local workspace paths.
  3. Asset delivery manifests: strict delivery.json (profile=shipping, abi=3,
     linked=false, valid SHA-256 pins, distinct p/q revisions, zero sourceMap
     or sources.json / .map / .pdb / .dSYM artifacts).
  4. Entrypoints: exact target shipping entrypoint, valid artifact SHA-256 and
     byte count, no dev launch modes (--trace/--update) or debug flags
     (novaInspect, get-task-allow, android:debuggable, dev channel).
  5. Leakage & cross-platform integrity: zero dev/trace/inspect leakage,
     optional pinned check_shipping_isolation.py report cross-verification,
     no cross-platform artifact SHA-256 replay, and anti-spoofing checks
     rejecting simulator/emulator/desktop-substituted device claims.

Manifest v1 accepts a single report or {path, sha256} per target as before.
For complete coverage, targets.<platform> = {"variants": [reportOrRef, ...]}.
Each shipping backend needs independent native and managed reports (FR-010-13).
An old language="both" summary can be inspected but does not identify either
individual artifact. Web desktop/mobile share the same artifact per language.
For Web, supply manifest.mobileWeb = {"matrix": ref, "inputs": ref}, each ref
being {path, sha256} relative to the manifest. Supply the frozen LBSHIP-03
matrix and LBSHIP-05 matrix_inputs.v1 with sessions and screenshots for all
eight cells. The verifier reads the original inputs, not a verdict summary.
For launcher-only Web reports, sourceEvidence.matrixSha256 must pin the
same matrix. An index.html digest alone cannot identify the deployed Wasm.

Honesty gate:
  - verdict == "PASSED"  ONLY when all variants pass all 5 isolation checks
                         AND have verified signing + physical device execution
                         + independent reviewer sign-off.
  - verdict == "BLOCKED" when zero isolation violations exist, but one or more
                         platforms are missing, unsigned, or lack physical
                         device execution / independent review.
  - verdict == "FAILED"  when any platform has an isolation violation, dev
                         leakage, spoofing attempt, or failed device run.

Supports two CLI modes:
  - Bundle mode:   --manifest <bundle.json> [--manifest-pin <64-hex>]
                   (exit 0=PASSED, 1=FAILED/invalid, 2=BLOCKED)
  - Live repo mode: --repo-root <path> [--strict-release-gate]
                   (reads specs/010-library/{tasks.md,work.md} and verifies
                   pre-audit tooling presence; remains BLOCKED even with
                   completed ledgers because this mode reads no artifacts;
                   exit 0 unless --strict-release-gate -> exit 2 on BLOCKED,
                   or exit 1 on integrity/error).

Pure Python standard library only. Read-only static aggregator.
"""
from __future__ import annotations

import argparse
from dataclasses import asdict, dataclass
import hashlib
import json
from pathlib import Path
import re
import stat
import sys
from typing import Any
import zipfile

SCHEMA_MANIFEST = "nova.library.audit.release_bundle_manifest.v1"
SCHEMA_TARGET_REPORT = "nova.library.audit.target_release_report.v1"
SCHEMA_REPORT = "nova.library.audit.release_bundle_report.v1"
SCHEMA_SHIPPING_ISOLATION = "nova.library.shipping_isolation.v1"
SCHEMA_RUNTIME_PROVENANCE = "nova.library.runtime_provenance.v1"

REQUIRED_PLATFORMS: tuple[str, ...] = ("windows", "web", "android", "ios")
REQUIRED_LANGUAGES = ("native", "managed")

PLATFORM_SPEC: dict[str, dict[str, Any]] = {
    "windows": {
        "entry": "NovaGame.exe",
        "backends": ("d3d12",),
        "requiredSymbols": ("NovaWinMain",),
        "allowedAltSymbols": ("D3D12SerializeRootSignature", "CreateDXGIFactory2"),
        "signingRequired": False,
        "staticOnly": False,
        "workItems": ("LBPORT-01", "LBSHIP-01"),
    },
    "web": {
        "entry": "index.html",
        "backends": ("webgl2",),
        "requiredSymbols": ("NovaWebStart", "NovaWebTick", "NovaWebStop", "NovaLangBind"),
        "allowedAltSymbols": (),
        "signingRequired": False,
        "staticOnly": False,
        "workItems": ("LBPORT-05", "LBSHIP-03", "LBPORT-02", "LBSHIP-05"),
    },
    "android": {
        "entry": "NovaGame.apk",
        "backends": ("gles3", "vulkan"),
        "requiredSymbols": ("NovaAndroidStart", "NovaAndroidTick", "NovaAndroidStop"),
        "allowedAltSymbols": (),
        "signingRequired": True,
        "staticOnly": False,
        "workItems": ("LBPORT-04", "LBSHIP-04"),
    },
    "ios": {
        "entry": "NovaGame.ipa",
        "backends": ("metal",),
        "requiredSymbols": ("NovaIosStart", "NovaIosTick", "NovaIosStop", "NovaIosBackendName"),
        "allowedAltSymbols": (),
        "signingRequired": True,
        "staticOnly": True,
        "workItems": ("LBPORT-03", "LBSHIP-02"),
    },
}

REQUIRED_PREAUDIT_SCRIPTS: tuple[str, ...] = (
    "tests/library/audit/check_shipping_isolation.py",
    "tests/library/audit/check_public_surface.py",
    "tests/library/audit/check_deterministic_builds.py",
    "tests/library/audit/check_abi_parity.py",
)

_HEX64_RE = re.compile(r"^[0-9a-f]{64}$")
_DRIVE_RELATIVE_RE = re.compile(r"^[A-Za-z]:(?![\\/])")

_FORBIDDEN_LINK_RE = re.compile(
    r"(?i)(?:"
    r"\b(?:lib)?nova_trace\b|"
    r"\bNovaTrace\b|"
    r"(?:^|/)graphics/(?:[a-z0-9_]+/)?(?:dev|fault)/|"
    r"(?:^|/)trace/(?:dev|fault)/|"
    r"libmonosgen|"
    r"libmscordaccore|"
    r"libmscordbi"
    r")"
)

_FORBIDDEN_IOS_DYLIB_RE = re.compile(
    r"(?i)(?:@rpath/|@loader_path/|@executable_path/|OpenGLES|GLKit|MoltenVK|libvulkan|libcoreclr|libmonosgen)"
)
_ALLOWED_IOS_SYSTEM_PREFIXES = ("/System/Library/Frameworks/", "/usr/lib/")

_FORBIDDEN_SYMBOL_RE = re.compile(
    r"(?<![A-Za-z0-9])(?:"
    r"novaInspect|NovaWebObserve|NovaWebEndObservation|novaWebView|"
    r"NovaLocalBridge|NovaReceive|NovaReply|novaReceive|novaReply|"
    r"NovaPollRestore|NovaRemoveListeners|NovaRequestLoss|"
    r"GetOrCreateWithForcedKeyForTest|LoseDevice|RejectUpload|QuarantineForStop|"
    r"NovaTrace[A-Za-z0-9_]*|[Nn]ova::[Tt]race(?:::[A-Za-z0-9_~]+)?|"
    r"DrawObserved|NOVA_GRAPHICS_TRACE"
    r")(?![A-Za-z0-9])|@trace@nova@@|_ZN4(?:nova|Nova)5(?:trace|Trace)[A-Za-z0-9_]*"
)

_FORBIDDEN_HEADER_RE = re.compile(
    r"(?i)(?:"
    r"(?:graphics|trace|world|webgl2|runtime_app)_internal\.hpp|"
    r"(?:texture_port|frame_queues|rhi|graphics_trace|graphics_test|trace_session|world_update|world_update_bridge)\.hpp|"
    r"(?:^|[/\\])nova[/\\]trace\.hpp|"
    r"[A-Za-z0-9_.-]+(?:_internal|_private)\.(?:hpp|hh|hxx|h)\b|"
    r"(?:^|[/\\])engine/(?:bridges|rendering/library/src|library/src|scene/library/src|asset/library/src)/"
    r")"
)

_FORBIDDEN_LOCAL_PATH_RE = re.compile(
    r"(?i)(?:"
    r"(?<![A-Za-z0-9_])f:/novaengine(?:/[A-Za-z0-9_. -]*)*|"
    r"(?<![A-Za-z0-9_])c:/users/(?:[A-Za-z0-9_. -]+(?:/[A-Za-z0-9_. -]*)*)?|"
    r"(?<![A-Za-z0-9_])[a-z]:/(?!/)[A-Za-z0-9_. -]+/[A-Za-z0-9_. -]+|"
    r"(?<![A-Za-z0-9_])/(?:Users|home|Volumes)/[A-Za-z0-9._-]+/"
    r")"
)

_FORBIDDEN_DEV_LAUNCH_MODES = frozenset(
    {"--trace", "--trace-read", "--trace-loss", "--update", "--update-read"}
)
_FORBIDDEN_ASSET_SUFFIXES = (".js.map", ".wasm.map", ".debug.wasm", ".pdb", ".dsym")

_FORBIDDEN_PROVENANCE_DEBUG_NAMES = frozenset({"createdump.exe", "mscordbi.dll", "sources.json"})
_FORBIDDEN_PROVENANCE_DEBUG_SUFFIXES = (".pdb", ".map", ".dsym", ".ilk", ".exp")
_FORBIDDEN_PROVENANCE_FIRST_PARTY_NAMES = frozenset(
    {
        "novagame.exe",
        "game.dll",
        "nova.wasm",
        "nova.js",
        "novaandroid.dll",
        "novaandroid.r2r.dll",
        "libnova_android_host.so",
    }
)
_FORBIDDEN_PROVENANCE_FIRST_PARTY_PREFIXES = ("p/", "q/", "assets/p/", "assets/q/")
_PROVENANCE_SUBLOCATION_SUFFIXES = (
    "!pdb",
    "!export",
    "!import",
    "!import-dll",
    "!DT_NEEDED",
    "!symtab",
    "!LC_LOAD_DYLIB",
    "!LC_RPATH",
    "!LC_SYMTAB",
)
_HOSTED_CI_POSIX_PREFIX_RE = re.compile(
    r"^/users/runner/work/1/s/[a-z0-9._-]+/[a-z0-9._/-]+$"
)
_DRIVE_PREFIX_RE = re.compile(r"^[A-Za-z]:")


# ---------------------------------------------------------------------------
# Exceptions & dataclasses
# ---------------------------------------------------------------------------


class ReleaseBundleError(ValueError):
    """Raised when a manifest or target report is structurally unreadable or invalid."""


@dataclass(frozen=True)
class Finding:
    ruleId: str
    dimension: str
    platform: str
    message: str
    detail: str = ""

    def to_dict(self) -> dict[str, str]:
        return asdict(self)


@dataclass(frozen=True)
class Blocker:
    code: str
    platform: str
    reason: str

    def to_dict(self) -> dict[str, str]:
        return asdict(self)


# ---------------------------------------------------------------------------
# Strict JSON, type, and path guards
# ---------------------------------------------------------------------------


def _is_int(value: object) -> bool:
    return type(value) is int


def _is_bool(value: object) -> bool:
    return type(value) is bool


def _is_str(value: object) -> bool:
    return type(value) is str


def _has_review_identity(value: object) -> bool:
    # Match scripts/library/check_lib_evidence.py even in the standalone auditor.
    return _is_str(value) and value.strip().casefold() not in {
        "", "-", "--", "—", "–", "待补", "未测", "待复核", "待实机",
        "tbd", "n/a", "na", "none", "null",
    }


def _includes_author(author: str, reviewer: str) -> bool:
    key = author.strip().casefold()
    return key == reviewer.strip().casefold() or any(
        key == token.strip().casefold() for token in re.split(r"[,/;、+]+", reviewer)
    )


def _is_digest(value: object) -> bool:
    return _is_str(value) and _HEX64_RE.fullmatch(value) is not None


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _normalize_slashes(text: str) -> str:
    return text.replace("\\\\", "/").replace("\\/", "/").replace("\\", "/")


def _check_plain_path(path: Path, label: str) -> None:
    raw = str(path)
    if "\x00" in raw:
        raise ReleaseBundleError(f"{label} contains NUL byte")
    if _DRIVE_RELATIVE_RE.match(raw) or (path.drive and not path.is_absolute()):
        raise ReleaseBundleError(f"drive-relative path rejected for {label}: {raw!r}")
    # Check each ancestor segment inside relative paths for '..'
    if not path.is_absolute() and ".." in path.parts:
        raise ReleaseBundleError(f"path traversal rejected for {label}: {raw!r}")
    try:
        info = path.lstat()
    except OSError as exc:
        raise ReleaseBundleError(f"cannot stat {label} ({path}): {exc}") from exc
    if stat.S_ISLNK(info.st_mode) or bool(
        getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
    ):
        raise ReleaseBundleError(f"symlink or reparse point rejected for {label}: {path}")


def _loads_strict_json(raw: bytes, label: str) -> dict[str, Any]:
    def unique_pairs(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
        obj: dict[str, Any] = {}
        for k, v in pairs:
            if k in obj:
                raise ReleaseBundleError(f"duplicate JSON key {k!r} in {label}")
            obj[k] = v
        return obj

    def reject_constant(token: str) -> Any:
        raise ReleaseBundleError(f"non-finite JSON constant {token!r} in {label}")

    try:
        parsed = json.loads(
            raw.decode("utf-8"),
            object_pairs_hook=unique_pairs,
            parse_constant=reject_constant,
        )
    except ReleaseBundleError:
        raise
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise ReleaseBundleError(f"invalid JSON in {label}: {exc}") from exc
    if not isinstance(parsed, dict):
        raise ReleaseBundleError(f"expected JSON object in {label}")
    return parsed


def _load_json_file(path: Path, label: str, *, pin: str | None = None) -> tuple[dict[str, Any], str]:
    _check_plain_path(path, label)
    if not path.is_file():
        raise ReleaseBundleError(f"expected regular file for {label}: {path}")
    raw = path.read_bytes()
    digest = _sha256_bytes(raw)
    if pin is not None:
        if not _is_digest(pin):
            raise ReleaseBundleError(f"invalid sha256 pin for {label}: {pin!r}")
        if digest != pin:
            raise ReleaseBundleError(f"sha256 pin mismatch for {label}: expected {pin}, got {digest}")
    return _loads_strict_json(raw, label), digest


def _resolve_child_path(base_dir: Path, rel_str: str, label: str) -> Path:
    if not _is_str(rel_str) or not rel_str.strip():
        raise ReleaseBundleError(f"invalid path string for {label}")
    if "\x00" in rel_str or "\\" in rel_str or rel_str.startswith("/"):
        raise ReleaseBundleError(f"unsafe relative path for {label}: {rel_str!r}")
    candidate = Path(rel_str)
    if candidate.is_absolute() or _DRIVE_RELATIVE_RE.match(rel_str) or ".." in candidate.parts:
        raise ReleaseBundleError(f"path traversal or absolute path rejected for {label}: {rel_str!r}")
    # Check intermediate directories before resolve to block symlink escapes
    cur = base_dir
    for part in candidate.parts:
        cur = cur / part
        _check_plain_path(cur, f"{label}:{part}")
    resolved_base = base_dir.resolve()
    resolved_target = cur.resolve()
    if not resolved_target.is_relative_to(resolved_base):
        raise ReleaseBundleError(f"path escapes manifest root for {label}: {rel_str!r}")
    return cur


# ---------------------------------------------------------------------------
# Per-platform validation logic (5 LBAUDIT-01 dimensions + evidence gate)
# ---------------------------------------------------------------------------


def _scan_strings_for_leaks(
    values: list[str],
    *,
    platform: str,
    dimension: str,
    context: str,
    findings: list[Finding],
) -> None:
    for item in values:
        if not _is_str(item):
            findings.append(
                Finding("INVALID_STRING_ENTRY", dimension, platform, f"{context} contains non-string entry")
            )
            continue
        norm = _normalize_slashes(item)
        if m := _FORBIDDEN_SYMBOL_RE.search(item):
            findings.append(
                Finding(
                    "FORBIDDEN_DEV_SYMBOL",
                    dimension,
                    platform,
                    f"{context} contains forbidden dev/trace/inspect symbol {m.group(0)!r}",
                    item[:160],
                )
            )
        if m := _FORBIDDEN_HEADER_RE.search(norm):
            findings.append(
                Finding(
                    "FORBIDDEN_PRIVATE_HEADER",
                    dimension,
                    platform,
                    f"{context} references private/dev header {m.group(0)!r}",
                    item[:160],
                )
            )
        if m := _FORBIDDEN_LOCAL_PATH_RE.search(norm):
            findings.append(
                Finding(
                    "FORBIDDEN_LOCAL_PATH",
                    dimension,
                    platform,
                    f"{context} leaks local workspace path {m.group(0)!r}",
                    item[:160],
                )
            )


def _strip_provenance_sublocation(location: str) -> str:
    for suffix in _PROVENANCE_SUBLOCATION_SUFFIXES:
        if location.endswith(suffix):
            return location[: -len(suffix)]
    custom_idx = location.rfind("!custom:")
    if custom_idx != -1:
        return location[:custom_idx]
    return location


def _check_provenance_binary_path(
    raw_path: object,
    *,
    platform: str,
    context: str,
    findings: list[Finding],
) -> str | None:
    if not _is_str(raw_path) or not raw_path.strip():
        findings.append(
            Finding(
                "RUNTIME_PROVENANCE_INVALID_PATH",
                "leakage_check",
                platform,
                f"{context} path must be a non-empty string",
            )
        )
        return None

    base_loc = _strip_provenance_sublocation(raw_path)
    if (
        "\x00" in raw_path
        or "\\" in raw_path
        or raw_path.startswith("/")
        or raw_path.endswith("/")
        or "//" in raw_path
        or _DRIVE_PREFIX_RE.match(raw_path) is not None
    ):
        findings.append(
            Finding(
                "RUNTIME_PROVENANCE_INVALID_PATH",
                "leakage_check",
                platform,
                f"{context} contains unsafe runtime provenance path {raw_path!r}",
                raw_path[:160],
            )
        )

    segments_to_check: list[str]
    if "!" in base_loc:
        bang_parts = base_loc.split("!")
        if len(bang_parts) != 2 or not bang_parts[0] or not bang_parts[1]:
            findings.append(
                Finding(
                    "RUNTIME_PROVENANCE_INVALID_PATH",
                    "leakage_check",
                    platform,
                    f"{context} contains malformed nested provenance path {raw_path!r}",
                    raw_path[:160],
                )
            )
        segments_to_check = [p for p in bang_parts if p]
    else:
        segments_to_check = [base_loc]

    for seg in segments_to_check:
        norm = _normalize_slashes(seg)
        parts = [p for p in norm.split("/") if p]
        if any(p in (".", "..") for p in parts):
            findings.append(
                Finding(
                    "RUNTIME_PROVENANCE_INVALID_PATH",
                    "leakage_check",
                    platform,
                    f"{context} contains path traversal segment in {raw_path!r}",
                    raw_path[:160],
                )
            )
        base_lower = parts[-1].lower() if parts else ""
        norm_lower = norm.lower()

        if (
            base_lower in _FORBIDDEN_PROVENANCE_DEBUG_NAMES
            or base_lower.startswith("mscordaccore")
            or "diasymreader" in base_lower
            or base_lower.endswith(_FORBIDDEN_PROVENANCE_DEBUG_SUFFIXES)
            or any(p.lower().endswith(".dsym") for p in parts)
        ):
            findings.append(
                Finding(
                    "RUNTIME_PROVENANCE_FORBIDDEN_DEBUG_BINARY",
                    "leakage_check",
                    platform,
                    f"{context} references forbidden debug/diagnostic binary {raw_path!r}",
                    raw_path[:160],
                )
            )

        is_ios_delivery_slot = (
            len(parts) >= 4
            and parts[0].lower() == "payload"
            and parts[1].lower().endswith(".app")
            and parts[2].lower() in ("p", "q")
        )
        if (
            base_lower in _FORBIDDEN_PROVENANCE_FIRST_PARTY_NAMES
            or base_lower.startswith("libnova_")
            or (
                base_lower.startswith("nova_")
                and base_lower.endswith((".dll", ".lib", ".so", ".a", ".dylib", ".exe", ".wasm"))
            )
            or (base_lower.startswith("novabrowser.") and base_lower.endswith(".wasm"))
            or norm_lower.startswith(_FORBIDDEN_PROVENANCE_FIRST_PARTY_PREFIXES)
            or is_ios_delivery_slot
        ):
            findings.append(
                Finding(
                    "RUNTIME_PROVENANCE_FORBIDDEN_FIRST_PARTY_BINARY",
                    "leakage_check",
                    platform,
                    f"{context} references forbidden first-party Nova/game binary {raw_path!r}",
                    raw_path[:160],
                )
            )

    return base_loc


def _validate_runtime_provenance(
    prov: Any,
    *,
    platform: str,
    findings: list[Finding],
) -> None:
    if not isinstance(prov, dict):
        findings.append(
            Finding(
                "INVALID_RUNTIME_PROVENANCE",
                "leakage_check",
                platform,
                "shippingIsolationReport.runtimeProvenance must be a JSON object",
            )
        )
        return

    if prov.get("schema") != SCHEMA_RUNTIME_PROVENANCE:
        findings.append(
            Finding(
                "RUNTIME_PROVENANCE_SCHEMA",
                "leakage_check",
                platform,
                f"unexpected runtimeProvenance schema {prov.get('schema')!r} (expected {SCHEMA_RUNTIME_PROVENANCE!r})",
            )
        )

    if not _is_digest(prov.get("manifestSha256")):
        findings.append(
            Finding(
                "RUNTIME_PROVENANCE_INVALID_MANIFEST_SHA256",
                "leakage_check",
                platform,
                "runtimeProvenance.manifestSha256 must be a valid 64-hex SHA-256 digest",
            )
        )

    meta_values: dict[str, str | None] = {}
    for field_name in ("runtimeName", "runtimeVersion", "vendor"):
        val = prov.get(field_name)
        if not _is_str(val) or not val.strip():
            findings.append(
                Finding(
                    "RUNTIME_PROVENANCE_MISSING_METADATA",
                    "leakage_check",
                    platform,
                    f"runtimeProvenance.{field_name} must be a non-empty string",
                )
            )
            meta_values[field_name] = None
        else:
            meta_values[field_name] = val

    verified_file_set: set[str] | None = None
    if "verifiedFiles" in prov:
        raw_vfiles = prov.get("verifiedFiles")
        if not isinstance(raw_vfiles, list):
            findings.append(
                Finding(
                    "RUNTIME_PROVENANCE_INVALID_VERIFIED_FILES",
                    "leakage_check",
                    platform,
                    "runtimeProvenance.verifiedFiles must be a list",
                )
            )
        else:
            verified_file_set = set()
            for idx, vf_path in enumerate(raw_vfiles):
                base_loc = _check_provenance_binary_path(
                    vf_path,
                    platform=platform,
                    context=f"runtimeProvenance.verifiedFiles[{idx}]",
                    findings=findings,
                )
                if base_loc is not None:
                    verified_file_set.add(base_loc)

    vfindings = prov.get("verifiedFindings")
    vcount = prov.get("verifiedFindingCount")
    if not isinstance(vfindings, list):
        findings.append(
            Finding(
                "RUNTIME_PROVENANCE_INVALID_FINDINGS",
                "leakage_check",
                platform,
                "runtimeProvenance.verifiedFindings must be a list",
            )
        )
        return

    if not _is_int(vcount) or vcount != len(vfindings):
        findings.append(
            Finding(
                "RUNTIME_PROVENANCE_COUNT_MISMATCH",
                "leakage_check",
                platform,
                f"runtimeProvenance.verifiedFindingCount ({vcount!r}) != len(verifiedFindings) ({len(vfindings)})",
            )
        )

    for idx, item in enumerate(vfindings):
        ctx = f"runtimeProvenance.verifiedFindings[{idx}]"
        if not isinstance(item, dict):
            findings.append(
                Finding(
                    "RUNTIME_PROVENANCE_INVALID_FINDING_ENTRY",
                    "leakage_check",
                    platform,
                    f"{ctx} must be an object",
                )
            )
            continue

        rule_id = item.get("ruleId")
        if rule_id != "LOCAL_WORKSPACE_PATH":
            findings.append(
                Finding(
                    "RUNTIME_PROVENANCE_FORBIDDEN_RULE",
                    "leakage_check",
                    platform,
                    f"{ctx} has forbidden ruleId {rule_id!r} (only 'LOCAL_WORKSPACE_PATH' allowed)",
                    str(rule_id),
                )
            )

        if "category" in item and item.get("category") != "local_path":
            findings.append(
                Finding(
                    "RUNTIME_PROVENANCE_FORBIDDEN_RULE",
                    "leakage_check",
                    platform,
                    f"{ctx} has unexpected category {item.get('category')!r} (expected 'local_path')",
                )
            )

        base_loc = _check_provenance_binary_path(
            item.get("location"),
            platform=platform,
            context=ctx,
            findings=findings,
        )
        if base_loc is not None and verified_file_set is not None and base_loc not in verified_file_set:
            findings.append(
                Finding(
                    "RUNTIME_PROVENANCE_UNLISTED_FILE",
                    "leakage_check",
                    platform,
                    f"{ctx} location {base_loc!r} is not listed in runtimeProvenance.verifiedFiles",
                    base_loc[:160],
                )
            )

        if "fileSha256" in item and not _is_digest(item.get("fileSha256")):
            findings.append(
                Finding(
                    "RUNTIME_PROVENANCE_INVALID_FILE_SHA256",
                    "leakage_check",
                    platform,
                    f"{ctx}.fileSha256 must be a valid 64-hex SHA-256 digest",
                )
            )

        for field_name in ("runtimeName", "runtimeVersion", "vendor"):
            if field_name in item and meta_values[field_name] is not None:
                if item.get(field_name) != meta_values[field_name]:
                    findings.append(
                        Finding(
                            "RUNTIME_PROVENANCE_METADATA_MISMATCH",
                            "leakage_check",
                            platform,
                            f"{ctx}.{field_name} ({item.get(field_name)!r}) disagrees with parent runtimeProvenance.{field_name} ({meta_values[field_name]!r})",
                        )
                    )

        if "match" in item:
            match_val = item.get("match")
            if not _is_str(match_val) or not match_val.strip():
                findings.append(
                    Finding(
                        "RUNTIME_PROVENANCE_INVALID_MATCH",
                        "leakage_check",
                        platform,
                        f"{ctx}.match must be a non-empty string",
                    )
                )
            else:
                norm_match = _normalize_slashes(match_val)
                norm_lower = norm_match.casefold()
                if m := _FORBIDDEN_SYMBOL_RE.search(match_val):
                    findings.append(
                        Finding(
                            "RUNTIME_PROVENANCE_FORBIDDEN_MATCH",
                            "leakage_check",
                            platform,
                            f"{ctx}.match contains forbidden dev/trace/inspect symbol {m.group(0)!r}",
                            match_val[:160],
                        )
                    )
                if m := _FORBIDDEN_HEADER_RE.search(norm_match):
                    findings.append(
                        Finding(
                            "RUNTIME_PROVENANCE_FORBIDDEN_MATCH",
                            "leakage_check",
                            platform,
                            f"{ctx}.match references private/dev header {m.group(0)!r}",
                            match_val[:160],
                        )
                    )
                if (
                    "f:/novaengine" in norm_lower
                    or "c:/users/" in norm_lower
                    or norm_lower.startswith("/home/")
                    or (
                        norm_lower.startswith("/users/")
                        and _HOSTED_CI_POSIX_PREFIX_RE.fullmatch(norm_lower.rstrip("/")) is None
                    )
                ):
                    findings.append(
                        Finding(
                            "RUNTIME_PROVENANCE_FORBIDDEN_LOCAL_MATCH",
                            "leakage_check",
                            platform,
                            f"{ctx}.match leaks disallowed developer/workspace path {match_val!r}",
                            match_val[:160],
                        )
                    )


def _validate_delivery_slot(
    slot_name: str,
    slot: Any,
    platform: str,
    findings: list[Finding],
) -> tuple[str | None, str | None, str | None]:
    if not isinstance(slot, dict):
        findings.append(
            Finding("INVALID_DELIVERY_SLOT", "asset_delivery", platform, f"slot {slot_name!r} must be an object")
        )
        return None, None, None

    if slot.get("schema") != "nova.library.delivery.v1":
        findings.append(
            Finding(
                "DELIVERY_SCHEMA_MISMATCH",
                "asset_delivery",
                platform,
                f"slot {slot_name!r} has unexpected schema {slot.get('schema')!r}",
            )
        )
    if slot.get("target") != platform:
        findings.append(
            Finding(
                "DELIVERY_TARGET_MISMATCH",
                "asset_delivery",
                platform,
                f"slot {slot_name!r} target {slot.get('target')!r} != {platform!r}",
            )
        )
    if slot.get("profile") != "shipping":
        findings.append(
            Finding(
                "DELIVERY_NON_SHIPPING_PROFILE",
                "asset_delivery",
                platform,
                f"slot {slot_name!r} profile must be 'shipping', got {slot.get('profile')!r}",
            )
        )
    if not _is_int(slot.get("abi")) or slot.get("abi") != 3:
        findings.append(
            Finding(
                "DELIVERY_INVALID_ABI",
                "asset_delivery",
                platform,
                f"slot {slot_name!r} shipping ABI must be integer 3, got {slot.get('abi')!r}",
            )
        )
    if slot.get("linked") is not False:
        findings.append(
            Finding(
                "DELIVERY_LINKED_NOT_FALSE",
                "asset_delivery",
                platform,
                f"slot {slot_name!r} linked flag must be false",
            )
        )
    if "sourceMap" in slot:
        findings.append(
            Finding(
                "DELIVERY_CONTAINS_SOURCEMAP",
                "asset_delivery",
                platform,
                f"shipping slot {slot_name!r} must not contain sourceMap",
            )
        )

    for key in ("buildId", "compatibility", "contentRevision", "deliverySha256"):
        if not _is_digest(slot.get(key)):
            findings.append(
                Finding(
                    "DELIVERY_INVALID_DIGEST",
                    "asset_delivery",
                    platform,
                    f"slot {slot_name!r} missing valid 64-hex {key}",
                )
            )

    packs = slot.get("packs")
    if not isinstance(packs, dict) or set(packs.keys()) != {"startup", "onDemand"}:
        findings.append(
            Finding(
                "DELIVERY_INVALID_PACKS",
                "asset_delivery",
                platform,
                f"slot {slot_name!r} packs must declare exactly startup and onDemand",
            )
        )
    else:
        for group in ("startup", "onDemand"):
            pack = packs[group]
            expected_file = f"{group}.pack"
            if (
                not isinstance(pack, dict)
                or pack.get("file") != expected_file
                or not _is_int(pack.get("size"))
                or pack["size"] <= 0
                or not _is_digest(pack.get("sha256"))
            ):
                findings.append(
                    Finding(
                        "DELIVERY_INVALID_PACK_ENTRY",
                        "asset_delivery",
                        platform,
                        f"slot {slot_name!r} pack {group!r} has invalid descriptor",
                    )
                )

    files = slot.get("files")
    if files is not None:
        if not isinstance(files, list):
            findings.append(
                Finding("DELIVERY_INVALID_FILES_LIST", "asset_delivery", platform, f"slot {slot_name!r} files must be list")
            )
        else:
            for fname in files:
                if not _is_str(fname):
                    findings.append(
                        Finding("DELIVERY_INVALID_FILENAME", "asset_delivery", platform, f"non-string filename in {slot_name!r}")
                    )
                    continue
                low = fname.lower()
                if low == "sources.json" or low.endswith("/sources.json") or any(
                    low.endswith(sfx) for sfx in _FORBIDDEN_ASSET_SUFFIXES
                ):
                    findings.append(
                        Finding(
                            "FORBIDDEN_DEV_ASSET_FILE",
                            "asset_delivery",
                            platform,
                            f"shipping slot {slot_name!r} packages forbidden dev file {fname!r}",
                            fname,
                        )
                    )

    return (
        slot.get("buildId") if _is_digest(slot.get("buildId")) else None,
        slot.get("compatibility") if _is_digest(slot.get("compatibility")) else None,
        slot.get("contentRevision") if _is_digest(slot.get("contentRevision")) else None,
    )


def _load_mobile_web(refs: object, base_dir: Path | None) -> dict[str, Any]:
    """Replay the two browsers' sessions and screenshots against one pinned desktop matrix."""
    if not isinstance(refs, dict) or set(refs) != {"matrix", "inputs"} or base_dir is None:
        raise ReleaseBundleError("mobileWeb requires matrix and inputs references under the bundle directory")

    def resolve(key: str) -> tuple[Path, str]:
        ref = refs[key]
        if not isinstance(ref, dict) or set(ref) != {"path", "sha256"} or not _is_digest(ref["sha256"]):
            raise ReleaseBundleError(f"mobileWeb.{key} requires a path and 64-hex sha256 pin")
        return _resolve_child_path(base_dir, ref["path"], f"mobileWeb.{key}"), ref["sha256"]

    matrix, matrix_pin = resolve("matrix")
    inputs, inputs_pin = resolve("inputs")
    mobile_dir = str(Path(__file__).resolve().parents[1] / "platform" / "mobile_web")
    if mobile_dir not in sys.path:
        sys.path.insert(0, mobile_dir)
    try:
        import check_mobile_matrix as mobile

        sessions, screenshots = mobile.load_pinned_matrix_inputs(inputs, inputs_pin, expected_matrix_pin=matrix_pin)
        verified = mobile.evaluate_mobile_matrix(matrix, matrix_pin, sessions, screenshots)
        frozen, _ = _load_json_file(matrix, "mobileWeb.matrix", pin=matrix_pin)
    except (OSError, ImportError, ValueError, TypeError, KeyError, IndexError, AttributeError,
            OverflowError, RecursionError, zipfile.BadZipFile) as exc:
        raise ReleaseBundleError(f"mobileWeb verification failed: {exc}") from exc
    return {
        "builds": frozen["builds"],
        "summary": {
            "inputsSha256": inputs_pin,
            **{key: verified[key] for key in (
                "matrixPin", "verdict", "physicalExecution", "requiredTargets", "passedCells", "totalCells", "missing",
            )},
        },
    }


def _check_mobile_web(report: dict[str, Any], mobile: dict[str, Any] | None,
                      findings: list[Finding], blockers: list[Blocker]) -> None:
    if mobile is None:
        blockers.append(Blocker("MISSING_MOBILE_WEB_MATRIX", "web",
                                "require pinned Android Chrome and iOS Safari sessions and screenshots"))
        return
    summary = mobile["summary"]
    if summary["verdict"] != "PASSED" or summary["physicalExecution"] != "complete":
        blockers.append(Blocker("INCOMPLETE_MOBILE_WEB_MATRIX", "web",
                                f"verified {summary['passedCells']}/{summary['totalCells']} mobile browser cells"))
    # Compare only well-formed shipping reports. Earlier checks diagnose
    # malformed reports, and language=both never satisfies either variant.
    if findings or report.get("language") not in REQUIRED_LANGUAGES:
        return
    key = "web/shipping/" + report["language"]
    build = mobile["builds"][key]
    files = build["files"]
    source = report.get("sourceEvidence", {})
    # check_shipping_isolation hashes all app files for a directory scan.
    # A launcher-only report needs a separate pin for all the deployed files.
    directory_sha = _sha256_bytes("".join(f"{name}:{files[name]}\n" for name in sorted(files)).encode())
    artifact = report["entrypoints"]["artifactSha256"]
    if artifact != directory_sha and isinstance(source, dict) and "matrixSha256" not in source:
        blockers.append(Blocker("MISSING_WEB_MATRIX_PIN", "web",
                                f"{key} launcher-only report requires sourceEvidence.matrixSha256"))
    mismatch = (
        not isinstance(source, dict)
        or source.get("matrixSha256", summary["matrixPin"]) != summary["matrixPin"]
        or source.get("matrixKey", key) != key
        or source.get("kitSha256", build["kit"]) != build["kit"]
        or report["buildId"] != build["buildId"]
        or artifact not in (directory_sha, files["index.html"])
        or (source.get("artifactScope") == "app-directory" and artifact != directory_sha)
    )
    ev = report.get("evidence")
    if isinstance(ev, dict) and _is_digest(ev.get("receiptSha256")):
        mismatch |= ev["receiptSha256"] != build["receipt"]
    slots = report["assetDelivery"]["slots"]
    mismatch |= set(slots) != {"p", "q"}
    for name in ("p", "q"):
        slot = slots[name]
        content = build["content"][name]
        mismatch |= any(slot[field] != content[field] for field in ("buildId", "compatibility", "contentRevision"))
        mismatch |= slot["deliverySha256"] != content["delivery"]
        mismatch |= any(pack["sha256"] != files[f"{name}/{kind}.pack"] for kind, pack in slot["packs"].items())
    if mismatch:
        findings.append(Finding("MOBILE_WEB_BUILD_MISMATCH", "evidence", "web",
                                f"{key} does not match the mobile matrix package, receipt or content"))


def validate_target_report(
    platform: str,
    report: dict[str, Any],
    *,
    base_dir: Path | None = None,
    _web_replay=None,
    _mobile_web=None,
) -> dict[str, Any]:
    """Validate one platform's release isolation report across all 5 dimensions + evidence."""
    if platform not in PLATFORM_SPEC:
        raise ReleaseBundleError(f"unsupported platform: {platform!r}")
    spec = PLATFORM_SPEC[platform]
    findings: list[Finding] = []
    blockers: list[Blocker] = []

    if report.get("schema") != SCHEMA_TARGET_REPORT:
        findings.append(
            Finding(
                "TARGET_SCHEMA_MISMATCH",
                "entrypoints",
                platform,
                f"expected schema {SCHEMA_TARGET_REPORT!r}, got {report.get('schema')!r}",
            )
        )
    if report.get("target") != platform:
        findings.append(
            Finding(
                "TARGET_NAME_MISMATCH",
                "entrypoints",
                platform,
                f"report target {report.get('target')!r} != {platform!r}",
            )
        )
    if report.get("profile") != "shipping":
        findings.append(
            Finding(
                "NON_SHIPPING_PROFILE",
                "link_isolation",
                platform,
                f"release report must declare profile='shipping', got {report.get('profile')!r}",
            )
        )
    if not _is_int(report.get("abi")) or report.get("abi") != 3:
        findings.append(
            Finding(
                "INVALID_SHIPPING_ABI",
                "link_isolation",
                platform,
                f"shipping ABI must be integer 3, got {report.get('abi')!r}",
            )
        )
    if report.get("language") not in (*REQUIRED_LANGUAGES, "both"):
        findings.append(
            Finding(
                "INVALID_LANGUAGE",
                "link_isolation",
                platform,
                f"language must be 'native', 'managed', or 'both', got {report.get('language')!r}",
            )
        )
    for id_key in ("buildId", "sdkBuildId"):
        if not _is_digest(report.get(id_key)):
            findings.append(
                Finding("INVALID_BUILD_ID", "link_isolation", platform, f"missing valid 64-hex {id_key}")
            )

    # ------------------------------------------------------------------
    # Dimension 1: Link isolation
    # ------------------------------------------------------------------
    link = report.get("linkIsolation")
    if not isinstance(link, dict):
        findings.append(Finding("MISSING_LINK_ISOLATION", "link_isolation", platform, "missing linkIsolation section"))
    else:
        backend = link.get("backend")
        if backend not in spec["backends"]:
            findings.append(
                Finding(
                    "UNAPPROVED_BACKEND",
                    "link_isolation",
                    platform,
                    f"backend {backend!r} not in allowed {spec['backends']}",
                )
            )
        archives = link.get("archives")
        if not isinstance(archives, list) or not archives:
            findings.append(Finding("MISSING_LINKED_ARCHIVES", "link_isolation", platform, "archives must be a non-empty list"))
        else:
            for item in archives:
                if not _is_str(item):
                    findings.append(Finding("INVALID_ARCHIVE_ENTRY", "link_isolation", platform, "non-string archive entry"))
                    continue
                norm = _normalize_slashes(item)
                if platform == "android":
                    named = re.search(r"(?:^|/)graphics/(gles3|vulkan)/", norm, re.IGNORECASE)
                    if named and named.group(1).lower() != backend:
                        findings.append(Finding(
                            "ANDROID_BACKEND_CONTAMINATION", "link_isolation", platform,
                            f"archive {item!r} contradicts declared backend {backend!r}", item,
                        ))
                if _FORBIDDEN_LINK_RE.search(norm):
                    findings.append(
                        Finding(
                            "FORBIDDEN_DEV_ARCHIVE",
                            "link_isolation",
                            platform,
                            f"shipping link includes forbidden dev/trace archive {item!r}",
                            item,
                        )
                    )
                if _FORBIDDEN_LOCAL_PATH_RE.search(norm):
                    findings.append(
                        Finding(
                            "FORBIDDEN_LOCAL_PATH",
                            "link_isolation",
                            platform,
                            f"linked archive leaks local path {item!r}",
                            item,
                        )
                    )

        dynamic_libs = link.get("dynamicLibs", [])
        if not isinstance(dynamic_libs, list):
            findings.append(Finding("INVALID_DYNAMIC_LIBS", "link_isolation", platform, "dynamicLibs must be a list"))
        else:
            for lib in dynamic_libs:
                if not _is_str(lib):
                    findings.append(Finding("INVALID_DYNAMIC_LIB", "link_isolation", platform, "non-string dynamicLib"))
                    continue
                if _FORBIDDEN_LINK_RE.search(lib):
                    findings.append(
                        Finding(
                            "FORBIDDEN_DYNAMIC_LIB",
                            "link_isolation",
                            platform,
                            f"shipping binary links forbidden dev/trace library {lib!r}",
                            lib,
                        )
                    )
                if platform == "android" and backend == "vulkan" and lib in ("libGLESv3.so", "libEGL.so"):
                    findings.append(
                        Finding(
                            "ANDROID_BACKEND_CONTAMINATION",
                            "link_isolation",
                            platform,
                            f"Vulkan Android build must not link {lib!r}",
                            lib,
                        )
                    )
                if platform == "android" and backend == "gles3" and lib == "libvulkan.so":
                    findings.append(
                        Finding(
                            "ANDROID_BACKEND_CONTAMINATION",
                            "link_isolation",
                            platform,
                            "GLES3 Android build must not link libvulkan.so",
                            lib,
                        )
                    )
                if platform == "ios":
                    if _FORBIDDEN_IOS_DYLIB_RE.search(lib) or not lib.startswith(_ALLOWED_IOS_SYSTEM_PREFIXES):
                        findings.append(
                            Finding(
                                "IOS_STATIC_POLICY_VIOLATION",
                                "link_isolation",
                                platform,
                                f"iOS binary links forbidden non-system dylib {lib!r}",
                                lib,
                            )
                        )
            if platform == "ios" and link.get("staticOnly") is not True:
                findings.append(
                    Finding(
                        "IOS_STATIC_ONLY_REQUIRED",
                        "link_isolation",
                        platform,
                        "iOS linkIsolation must declare staticOnly=true (ADR-0031)",
                    )
                )

    # ------------------------------------------------------------------
    # Dimension 2: Symbol isolation
    # ------------------------------------------------------------------
    sym = report.get("symbolIsolation")
    if not isinstance(sym, dict):
        findings.append(Finding("MISSING_SYMBOL_ISOLATION", "symbol_isolation", platform, "missing symbolIsolation section"))
    else:
        exported = sym.get("exportedSymbols", [])
        imported = sym.get("importedSymbols", [])
        strings = sym.get("embeddedStrings", [])
        if not isinstance(exported, list) or not isinstance(imported, list) or not isinstance(strings, list):
            findings.append(
                Finding(
                    "INVALID_SYMBOL_LISTS",
                    "symbol_isolation",
                    platform,
                    "exportedSymbols, importedSymbols, and embeddedStrings must be lists",
                )
            )
        else:
            _scan_strings_for_leaks(exported, platform=platform, dimension="symbol_isolation", context="exportedSymbols", findings=findings)
            _scan_strings_for_leaks(imported, platform=platform, dimension="symbol_isolation", context="importedSymbols", findings=findings)
            _scan_strings_for_leaks(strings, platform=platform, dimension="symbol_isolation", context="embeddedStrings", findings=findings)

            all_syms = {s.lstrip("_") for s in (*exported, *imported) if _is_str(s)}
            if platform == "web" and _web_replay is not None:
                # The standard Web build binds some symbols internally. Do
                # not count a manifest's own map, or report them as exports.
                try:
                    all_syms.update(_web_replay(report))
                except ValueError as exc:
                    findings.append(Finding("WEB_REPLAY_MISMATCH", "symbol_isolation", platform, str(exc)))
            req_syms = spec["requiredSymbols"]
            alt_syms = spec["allowedAltSymbols"]
            missing_req = [s for s in req_syms if s not in all_syms]
            if missing_req and not (alt_syms and all(a in all_syms for a in alt_syms)):
                findings.append(
                    Finding(
                        "MISSING_REQUIRED_SHIPPING_SYMBOLS",
                        "symbol_isolation",
                        platform,
                        f"missing required shipping symbols for {platform}: {missing_req}",
                    )
                )

    # ------------------------------------------------------------------
    # Dimension 3: Asset delivery manifests
    # ------------------------------------------------------------------
    delivery = report.get("assetDelivery")
    if not isinstance(delivery, dict) or not delivery:
        findings.append(Finding("MISSING_ASSET_DELIVERY", "asset_delivery", platform, "missing assetDelivery section"))
    else:
        slots = delivery.get("slots")
        if not isinstance(slots, dict) or not slots:
            findings.append(Finding("MISSING_DELIVERY_SLOTS", "asset_delivery", platform, "assetDelivery.slots must be non-empty"))
        else:
            slot_identities: dict[str, tuple[str | None, str | None, str | None]] = {}
            for slot_name in sorted(slots.keys()):
                slot_identities[slot_name] = _validate_delivery_slot(
                    slot_name, slots[slot_name], platform, findings
                )
            if not {"p", "q"}.issubset(slot_identities):
                findings.append(Finding(
                    "MISSING_DELIVERY_PAIR", "asset_delivery", platform, "shipping evidence requires both p and q"
                ))
            else:
                pb, pc, pr = slot_identities["p"]
                qb, qc, qr = slot_identities["q"]
                if pb and qb and pb != qb:
                    findings.append(
                        Finding("DELIVERY_PAIR_BUILDID_MISMATCH", "asset_delivery", platform, "p and q buildId mismatch")
                    )
                if pc and qc and pc != qc:
                    findings.append(
                        Finding("DELIVERY_PAIR_COMPAT_MISMATCH", "asset_delivery", platform, "p and q compatibility mismatch")
                    )
                if pr and qr and pr == qr:
                    findings.append(
                        Finding("DELIVERY_PAIR_IDENTICAL_REVISION", "asset_delivery", platform, "p and q contentRevision must be distinct")
                    )

    # ------------------------------------------------------------------
    # Dimension 4: Entrypoints & runtime controls
    # ------------------------------------------------------------------
    entry = report.get("entrypoints")
    artifact_sha: str | None = None
    if not isinstance(entry, dict):
        findings.append(Finding("MISSING_ENTRYPOINTS", "entrypoints", platform, "missing entrypoints section"))
    else:
        if entry.get("entry") != spec["entry"]:
            findings.append(
                Finding(
                    "ENTRYPOINT_MISMATCH",
                    "entrypoints",
                    platform,
                    f"expected entry {spec['entry']!r}, got {entry.get('entry')!r}",
                )
            )
        if not _is_digest(entry.get("artifactSha256")):
            findings.append(Finding("INVALID_ARTIFACT_SHA256", "entrypoints", platform, "missing valid 64-hex artifactSha256"))
        else:
            artifact_sha = entry["artifactSha256"]
        if not _is_int(entry.get("artifactBytes")) or entry["artifactBytes"] <= 0:
            findings.append(Finding("INVALID_ARTIFACT_BYTES", "entrypoints", platform, "artifactBytes must be positive integer"))

        launch_modes = entry.get("launchModes", [])
        if not isinstance(launch_modes, list):
            findings.append(Finding("INVALID_LAUNCH_MODES", "entrypoints", platform, "launchModes must be a list"))
        else:
            bad_modes = [m for m in launch_modes if _is_str(m) and m in _FORBIDDEN_DEV_LAUNCH_MODES]
            if bad_modes:
                findings.append(
                    Finding(
                        "FORBIDDEN_DEV_LAUNCH_MODE",
                        "entrypoints",
                        platform,
                        f"shipping entrypoint exposes dev launch mode(s): {bad_modes}",
                    )
                )

        for flag in ("getTaskAllow", "androidDebuggable"):
            if flag in entry and not _is_bool(entry[flag]):
                findings.append(Finding(
                    "INVALID_DEBUG_FLAG", "entrypoints", platform, f"entrypoints.{flag} must be boolean"
                ))
        if entry.get("getTaskAllow") is True:
            findings.append(
                Finding("IOS_GET_TASK_ALLOW_ENABLED", "entrypoints", platform, "shipping bundle enables get-task-allow")
            )
        if entry.get("androidDebuggable") is True:
            findings.append(
                Finding("ANDROID_DEBUGGABLE_ENABLED", "entrypoints", platform, "shipping APK enables android:debuggable")
            )

    # ------------------------------------------------------------------
    # Dimension 5: Leakage flags & optional shipping isolation report pin
    # ------------------------------------------------------------------
    leak = report.get("leakageCheck")
    if not isinstance(leak, dict):
        findings.append(Finding("MISSING_LEAKAGE_CHECK", "leakage_check", platform, "missing leakageCheck section"))
    else:
        for flag_name, rule_id in (
            ("novaInspectPresent", "LEAK_NOVA_INSPECT"),
            ("traceLinked", "LEAK_NOVA_TRACE"),
            ("sourcesJsonPresent", "LEAK_SOURCES_JSON"),
            ("privateHeadersPresent", "LEAK_PRIVATE_HEADERS"),
            ("localPathsPresent", "LEAK_LOCAL_PATHS"),
            ("devControlReachable", "LEAK_DEV_CONTROL"),
        ):
            val = leak.get(flag_name)
            if not _is_bool(val):
                findings.append(
                    Finding("INVALID_LEAKAGE_FLAG", "leakage_check", platform, f"leakageCheck.{flag_name} must be boolean")
                )
            elif val is True:
                findings.append(
                    Finding(rule_id, "leakage_check", platform, f"shipping leakage detected: {flag_name}=true")
                )

        iso_refs: list[tuple[str, Any]] = []
        for ref_name in ("shippingIsolationReport", "isolationReport"):
            if leak.get(ref_name) is not None:
                iso_refs.append((ref_name, leak[ref_name]))

        for ref_name, iso_ref in iso_refs:
            iso_doc: dict[str, Any] | None = None
            if isinstance(iso_ref, dict) and iso_ref.get("schema") == SCHEMA_SHIPPING_ISOLATION:
                iso_doc = iso_ref
            elif (isinstance(iso_ref, dict) and "path" in iso_ref and _is_digest(iso_ref.get("sha256"))
                  and base_dir is not None):
                iso_path = _resolve_child_path(base_dir, iso_ref["path"], f"{platform}.{ref_name}")
                iso_doc, _ = _load_json_file(iso_path, f"{platform}.{ref_name}", pin=iso_ref["sha256"])
            else:
                findings.append(
                    Finding(
                        "INVALID_ISOLATION_REPORT_REF",
                        "leakage_check",
                        platform,
                        f"{ref_name} must be a valid report object or {{path, sha256}} reference",
                    )
                )
            if iso_doc is not None:
                if iso_doc.get("schema") != SCHEMA_SHIPPING_ISOLATION:
                    findings.append(
                        Finding("ISOLATION_REPORT_SCHEMA", "leakage_check", platform, f"unexpected {ref_name} schema")
                    )
                if iso_doc.get("target") != platform:
                    findings.append(
                        Finding("ISOLATION_REPORT_TARGET", "leakage_check", platform, f"{ref_name} target mismatch")
                    )
                iso_findings = iso_doc.get("findings")
                if (
                    iso_doc.get("status") != "PASSED"
                    or not _is_int(iso_doc.get("findingCount"))
                    or iso_doc.get("findingCount") != 0
                    or (iso_findings is not None and (not isinstance(iso_findings, list) or len(iso_findings) != 0))
                ):
                    findings.append(
                        Finding(
                            "ISOLATION_REPORT_FAILED",
                            "leakage_check",
                            platform,
                            f"attached check_shipping_isolation report did not pass (status={iso_doc.get('status')!r}, findings={iso_doc.get('findingCount')!r})",
                        )
                    )
                if artifact_sha and iso_doc.get("sha256") != artifact_sha:
                    findings.append(
                        Finding(
                            "ISOLATION_REPORT_DIGEST_MISMATCH",
                            "leakage_check",
                            platform,
                            "attached check_shipping_isolation sha256 disagrees with entrypoints.artifactSha256",
                        )
                    )
                if "runtimeProvenance" in iso_doc:
                    _validate_runtime_provenance(
                        iso_doc["runtimeProvenance"],
                        platform=platform,
                        findings=findings,
                    )

    # ------------------------------------------------------------------
    # Signing & Physical Device Evidence Gate
    # ------------------------------------------------------------------
    ev = report.get("evidence")
    if not isinstance(ev, dict):
        blockers.append(Blocker("MISSING_EVIDENCE", platform, "missing signing and device execution evidence"))
    else:
        signed = ev.get("signed")
        dev_exec = ev.get("deviceExecution")
        is_physical = ev.get("isPhysicalDevice")
        is_sim = ev.get("isSimulator", False)
        is_emu = ev.get("isEmulated", False)
        reviewer = ev.get("independentReviewer")
        author = ev.get("author")
        receipt_sha = ev.get("receiptSha256")

        if not _is_bool(signed):
            findings.append(Finding("INVALID_SIGNED_FLAG", "evidence", platform, "evidence.signed must be boolean"))
        if not _is_bool(is_sim) or not _is_bool(is_emu):
            findings.append(
                Finding("INVALID_SIMULATOR_FLAGS", "evidence", platform, "isSimulator and isEmulated must be booleans")
            )
        if dev_exec == "passed" and "isPhysicalDevice" in ev and not _is_bool(is_physical):
            findings.append(Finding(
                "INVALID_PHYSICAL_DEVICE_FLAG", "evidence", platform, "isPhysicalDevice must be boolean"
            ))

        # Anti-spoofing: claiming passed on simulator/emulator/non-physical hardware is a hard failure
        if dev_exec == "passed" and (is_sim is True or is_emu is True or is_physical is False):
            findings.append(
                Finding(
                    "SPOOFED_DEVICE_EVIDENCE",
                    "evidence",
                    platform,
                    "cannot claim deviceExecution='passed' using simulator, emulator, or non-physical hardware",
                )
            )
        elif dev_exec == "failed":
            findings.append(
                Finding("DEVICE_EXECUTION_FAILED", "evidence", platform, "physical device execution failed")
            )
        elif dev_exec in ("not_run", "blocked", "simulator_only", "emulated", "desktop_only"):
            blockers.append(
                Blocker(
                    "MISSING_DEVICE_EXECUTION",
                    platform,
                    f"physical device execution incomplete ({dev_exec})",
                )
            )
        elif dev_exec != "passed":
            findings.append(
                Finding(
                    "INVALID_DEVICE_EXECUTION_STATUS",
                    "evidence",
                    platform,
                    f"unexpected evidence.deviceExecution status {dev_exec!r}",
                )
            )

        if spec["signingRequired"] and signed is not True:
            blockers.append(
                Blocker("MISSING_SIGNATURE", platform, f"{platform} release artifact is not signed")
            )

        if dev_exec == "passed":
            if "isPhysicalDevice" not in ev:
                blockers.append(Blocker(
                    "MISSING_PHYSICAL_DEVICE", platform, "passed execution requires isPhysicalDevice=true"
                ))
            if not _has_review_identity(author):
                blockers.append(Blocker(
                    "MISSING_AUTHOR", platform, "cannot establish independent review without an author"
                ))
            if not _has_review_identity(reviewer):
                blockers.append(
                    Blocker("MISSING_INDEPENDENT_REVIEW", platform, "missing independentReviewer sign-off")
                )
            elif _has_review_identity(author) and _includes_author(author, reviewer):
                findings.append(
                    Finding(
                        "SELF_REVIEW_REJECTED",
                        "evidence",
                        platform,
                        "independentReviewer must be distinct from author",
                    )
                )
            if not _is_digest(receipt_sha):
                blockers.append(
                    Blocker("MISSING_RECEIPT_PIN", platform, "missing valid 64-hex evidence.receiptSha256")
                )

    if platform == "web":
        _check_mobile_web(report, _mobile_web, findings, blockers)
    if findings:
        plat_status = "FAILED"
    elif blockers:
        plat_status = "BLOCKED"
    else:
        plat_status = "PASSED"

    return {
        "platform": platform,
        "status": plat_status,
        "artifactSha256": artifact_sha,
        "findingCount": len(findings),
        "blockerCount": len(blockers),
        "findings": [f.to_dict() for f in findings],
        "blockers": [b.to_dict() for b in blockers],
    }


# ---------------------------------------------------------------------------
# Multi-platform bundle aggregator
# ---------------------------------------------------------------------------


def _read_report(
    entry: object, base_dir: Path | None, label: str
) -> dict[str, Any]:
    if not isinstance(entry, dict) or "variants" in entry:
        raise ReleaseBundleError(f"{label} must be a target report or a pinned reference")
    if "path" not in entry:
        return entry
    if base_dir is None:
        raise ReleaseBundleError(f"{label} uses file path reference without a base_dir")
    pin = entry.get("sha256")
    if not _is_digest(pin):
        raise ReleaseBundleError(f"{label} file reference requires 64-hex sha256 pin")
    path = _resolve_child_path(base_dir, entry["path"], f"{label}.path")
    report, _ = _load_json_file(path, label, pin=pin)
    return report


def _aggregate_platform(
    platform: str,
    entry: object,
    base_dir: Path | None,
    identities: dict[tuple[str, str], tuple[str, str]],
    web_replay=None,
    mobile_web=None,
) -> dict[str, Any]:
    """Inspect every report, including incomplete historical platform summaries."""
    label = f"targets.{platform}"
    required = [f"{platform}/{backend}/{language}"
                for backend in PLATFORM_SPEC[platform]["backends"] for language in REQUIRED_LANGUAGES]
    if isinstance(entry, dict) and "variants" in entry:
        if set(entry) != {"variants"} or not isinstance(entry["variants"], list):
            raise ReleaseBundleError(f"{label} must contain only the variants array")
        entries = entry["variants"]
    else:
        entries = [] if entry is None else [entry]

    findings = []
    blockers = []
    variants = []
    reported = set()
    content = None
    for i, item in enumerate(entries):
        report = _read_report(item, base_dir, f"{label}[{i}]")
        result = validate_target_report(platform, report, base_dir=base_dir, _web_replay=web_replay,
                                        _mobile_web=mobile_web)
        link = report.get("linkIsolation")
        backend = link.get("backend") if isinstance(link, dict) else None
        language = report.get("language")
        key = f"{platform}/{backend}/{language}"
        ev = report.get("evidence")
        pins = {
            "artifactSha256": result["artifactSha256"],
            "buildId": report.get("buildId"),
            "receiptSha256": ev.get("receiptSha256") if isinstance(ev, dict) else None,
        }
        if key in reported:
            result["findings"].append(Finding(
                "DUPLICATE_VARIANT", "evidence", platform, f"duplicate shipping report for {key}"
            ).to_dict())
        reported.add(key)

        # check_matrix.group, check_android_matrix.group and check_ios_matrix.group
        # freeze a single content pair for each target/profile across variants.
        if key in required and not result["findings"]:
            slots = report["assetDelivery"]["slots"]
            pair = tuple(slots[slot][field] for slot in ("p", "q")
                         for field in ("buildId", "compatibility", "contentRevision", "deliverySha256"))
            if content is None:
                content = pair
            elif pair != content:
                result["findings"].append(Finding(
                    "VARIANT_CONTENT_MISMATCH", "asset_delivery", platform,
                    f"{key} does not use the same shipping p/q content as the other variants"
                ).to_dict())

        # A platform summary has no per-language identity. Still check it for
        # leakage and cross-platform replay, but never count it as two builds.
        for field, digest in pins.items():
            if not _is_digest(digest):
                continue
            prev_platform, prev_key = identities.setdefault((field, digest), (platform, key))
            if prev_platform != platform and field == "artifactSha256":
                rule = "CROSS_PLATFORM_ARTIFACT_REPLAY"
            elif platform == "web" and field == "artifactSha256":
                # Both Web builds may ship the same index.html launcher.
                continue
            elif prev_key != key:
                rule = "VARIANT_IDENTITY_REPLAY"
            else:
                continue
            result["findings"].append(Finding(
                rule, "leakage_check", platform, f"{key} reuses {field} from {prev_key}"
            ).to_dict())

        findings.extend(dict(f, variant=key) for f in result["findings"])
        blockers.extend(dict(b, variant=key) for b in result["blockers"])
        variants.append({"variant": key, **pins, "status": "FAILED" if result["findings"] else result["status"]})

    missing = [key for key in required if key not in reported]
    if missing:
        code = "MISSING_PLATFORM_REPORT" if not entries else "MISSING_SHIPPING_VARIANTS"
        blockers.append(Blocker(code, platform, f"missing shipping reports: {', '.join(missing)}").to_dict())
    return {
        "platform": platform,
        "status": "FAILED" if findings else "BLOCKED" if blockers else "PASSED",
        "artifactSha256": variants[0]["artifactSha256"] if len(variants) == 1 else None,
        "variants": variants,
        "requiredVariants": required,
        "missingVariants": missing,
        "findingCount": len(findings),
        "blockerCount": len(blockers),
        "findings": findings,
        "blockers": blockers,
    }


def aggregate_release_bundle(
    manifest: dict[str, Any],
    *,
    base_dir: Path | None = None,
    manifest_sha256: str | None = None,
    web_packages: tuple[Path, Path, str, Path, str] | None = None,
) -> dict[str, Any]:
    """Aggregate and validate a multi-platform LBAUDIT-01 release bundle manifest."""
    if not isinstance(manifest, dict):
        raise ReleaseBundleError("manifest must be a JSON object")
    if manifest.get("schema") != SCHEMA_MANIFEST:
        raise ReleaseBundleError(
            f"expected manifest schema {SCHEMA_MANIFEST!r}, got {manifest.get('schema')!r}"
        )

    targets_obj = manifest.get("targets")
    if not isinstance(targets_obj, dict):
        raise ReleaseBundleError("manifest.targets must be a JSON object")

    unknown = sorted(set(targets_obj.keys()) - set(REQUIRED_PLATFORMS))
    if unknown:
        raise ReleaseBundleError(f"unsupported target(s) in manifest: {unknown}")

    per_platform: dict[str, dict[str, Any]] = {}
    all_findings: list[dict[str, Any]] = []
    all_blockers: list[dict[str, Any]] = []
    identities: dict[tuple[str, str], tuple[str, str]] = {}

    web_replay = None
    if web_packages is not None:
        if not _is_digest(manifest_sha256):
            raise ReleaseBundleError("Web package replay requires a pinned release manifest")
        # Keep the original standalone validator usable without a checkout.
        if str(Path(__file__).resolve().parent) not in sys.path:
            sys.path.insert(0, str(Path(__file__).resolve().parent))
        import replay_web_symbols
        try:
            verified = replay_web_symbols.capture(*web_packages)
        except (OSError, ValueError, KeyError, IndexError, TypeError, AttributeError, StopIteration,
                zipfile.BadZipFile, RuntimeError) as exc:
            raise ReleaseBundleError(f"Web package replay failed: {exc}") from exc

        def web_replay(report):
            return replay_web_symbols.match(report, verified)

    mobile_web = _load_mobile_web(manifest["mobileWeb"], base_dir) if "mobileWeb" in manifest else None
    if web_packages is not None and mobile_web and web_packages[2] != mobile_web["summary"]["matrixPin"]:
        raise ReleaseBundleError("mobileWeb.matrix must match the replayed Web packages matrix")
    for platform in REQUIRED_PLATFORMS:
        res = _aggregate_platform(platform, targets_obj.get(platform), base_dir, identities, web_replay, mobile_web)
        if platform == "web" and mobile_web:
            res["mobileWeb"] = mobile_web["summary"]
        if platform == "web" and web_packages is not None:
            res["webLinkReplay"] = {"sha256": web_packages[4], "matrixSha256": web_packages[2],
                                    "symbolSource": "lld-code",
                                    "moduleTables": "deployed-wasm", "execution": "not_run"}

        per_platform[platform] = res
        all_findings.extend(res["findings"])
        all_blockers.extend(res["blockers"])

    passed_platforms = [p for p in REQUIRED_PLATFORMS if per_platform[p]["status"] == "PASSED"]
    blocked_platforms = [p for p in REQUIRED_PLATFORMS if per_platform[p]["status"] == "BLOCKED"]
    failed_platforms = [p for p in REQUIRED_PLATFORMS if per_platform[p]["status"] == "FAILED"]

    if failed_platforms:
        verdict = "FAILED"
    elif blocked_platforms or len(passed_platforms) != len(REQUIRED_PLATFORMS):
        verdict = "BLOCKED"
    else:
        verdict = "PASSED"

    return {
        "schema": SCHEMA_REPORT,
        "mode": "bundle",
        "manifestSha256": manifest_sha256,
        "requiredVariants": [v for p in per_platform.values() for v in p["requiredVariants"]],
        "missingVariants": [v for p in per_platform.values() for v in p["missingVariants"]],
        "verdict": verdict,
        "lbaudit01Ready": verdict == "PASSED",
        "requiredPlatforms": list(REQUIRED_PLATFORMS),
        "passedPlatforms": passed_platforms,
        "blockedPlatforms": blocked_platforms,
        "failedPlatforms": failed_platforms,
        "findingCount": len(all_findings),
        "blockerCount": len(all_blockers),
        "platforms": per_platform,
        "findings": all_findings,
        "blockers": all_blockers,
    }


def load_and_aggregate_manifest(manifest_path: Path, *, pin: str | None = None,
                                web_packages: tuple[Path, Path, str, Path, str] | None = None) -> dict[str, Any]:
    if web_packages is not None and pin is None:
        raise ReleaseBundleError("--web-packages requires --manifest-pin")
    path = Path(manifest_path)
    doc, digest = _load_json_file(path, "release_bundle_manifest", pin=pin)
    return aggregate_release_bundle(doc, base_dir=path.parent, manifest_sha256=digest, web_packages=web_packages)


# ---------------------------------------------------------------------------
# Live repo-root LBAUDIT-01 status audit (read-only)
# ---------------------------------------------------------------------------


def _parse_markdown_status_table(text: str) -> dict[str, str]:
    statuses: dict[str, str] = {}
    for line in text.splitlines():
        if not line.startswith("|"):
            continue
        cells = [c.strip() for c in line.strip().strip("|").split("|")]
        if len(cells) >= 8 and re.fullmatch(r"(?:LB[A-Z]+-\d+|TASK-010-\d+)", cells[0]):
            # work.md has Status at index 7 (0-based); tasks.md has Status at index 5
            if cells[0].startswith("TASK-010-"):
                statuses[cells[0]] = cells[5]
            else:
                statuses[cells[0]] = cells[7]
    return statuses


def audit_repo_release_readiness(repo_root: Path) -> dict[str, Any]:
    """Read-only LBAUDIT-01 release readiness audit from specs/010-library/ & audit tooling."""
    root = Path(repo_root)
    _check_plain_path(root, "repo_root")
    if not root.is_dir():
        raise ReleaseBundleError(f"repo root is not a directory: {root}")
    root = root.resolve()

    work_path = root / "specs/010-library/work.md"
    tasks_path = root / "specs/010-library/tasks.md"
    for p, label in ((work_path, "work.md"), (tasks_path, "tasks.md")):
        _check_plain_path(p, label)
        if not p.is_file():
            raise ReleaseBundleError(f"missing SPEC-010 ledger: {p}")

    statuses = {
        **_parse_markdown_status_table(tasks_path.read_text(encoding="utf-8-sig")),
        **_parse_markdown_status_table(work_path.read_text(encoding="utf-8-sig")),
    }

    findings: list[dict[str, Any]] = []
    for rel in REQUIRED_PREAUDIT_SCRIPTS:
        script_path = root / rel
        if not script_path.is_file():
            findings.append(
                Finding(
                    "MISSING_PREAUDIT_SCRIPT",
                    "leakage_check",
                    "shared",
                    f"missing required LBAUDIT-01 pre-audit script: {rel}",
                ).to_dict()
            )

    per_platform: dict[str, dict[str, Any]] = {}
    all_blockers: list[dict[str, Any]] = []

    task14_status = statuses.get("TASK-010-14", "Unknown")
    lbaudit01_status = statuses.get("LBAUDIT-01", "Unknown")

    for platform in REQUIRED_PLATFORMS:
        spec = PLATFORM_SPEC[platform]
        plat_blockers: list[dict[str, Any]] = []
        item_states = {item: statuses.get(item, "Unknown") for item in spec["workItems"]}
        for item, state in item_states.items():
            if state != "Done":
                plat_blockers.append(
                    Blocker(
                        "PREREQUISITE_NOT_DONE",
                        platform,
                        f"{item} status is {state!r} (signed physical-device evidence required)",
                    ).to_dict()
                )
        plat_blockers.append(Blocker(
            "RELEASE_BUNDLE_NOT_PINNED", platform,
            "repo_readiness reads no artifacts; verify the signed bundle with --manifest and --manifest-pin",
        ).to_dict())
        per_platform[platform] = {
            "platform": platform,
            "status": "BLOCKED",
            "workItems": item_states,
            "findingCount": 0,
            "blockerCount": len(plat_blockers),
            "findings": [],
            "blockers": plat_blockers,
        }
        all_blockers.extend(plat_blockers)

    return {
        "schema": SCHEMA_REPORT,
        "mode": "repo_readiness",
        "repoRoot": str(root),
        "verdict": "FAILED" if findings else "BLOCKED",
        "lbaudit01Ready": False,
        "task01014Status": task14_status,
        "lbaudit01Status": lbaudit01_status,
        "preAuditScriptsPresent": len(REQUIRED_PREAUDIT_SCRIPTS) - len(findings),
        "preAuditScriptsTotal": len(REQUIRED_PREAUDIT_SCRIPTS),
        "requiredPlatforms": list(REQUIRED_PLATFORMS),
        "passedPlatforms": [],
        "blockedPlatforms": list(REQUIRED_PLATFORMS),
        "failedPlatforms": [],
        "findingCount": len(findings),
        "blockerCount": len(all_blockers),
        "platforms": per_platform,
        "findings": findings,
        "blockers": all_blockers,
    }


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------


def _default_repo_root() -> Path:
    return Path(__file__).resolve().parents[3]


def _format_text(report: dict[str, Any]) -> str:
    lines = [
        f"release_bundle_manifest verdict={report['verdict']} "
        f"mode={report['mode']} "
        f"passed={len(report['passedPlatforms'])}/{len(report['requiredPlatforms'])} "
        f"findings={report['findingCount']} blockers={report['blockerCount']}",
    ]
    for plat in report["requiredPlatforms"]:
        info = report["platforms"][plat]
        lines.append(
            f"  [{plat}] status={info['status']} findings={info['findingCount']} blockers={info['blockerCount']}"
        )
        for f in info["findings"]:
            lines.append(f"    FAIL {f['ruleId']} ({f['dimension']}): {f['message']}")
        for b in info["blockers"]:
            lines.append(f"    BLOCKED {b['code']}: {b['reason']}")
    return "\n".join(lines) + "\n"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--manifest",
        type=Path,
        help="path to a nova.library.audit.release_bundle_manifest.v1 JSON file",
    )
    parser.add_argument(
        "--manifest-pin",
        help="optional expected 64-hex SHA-256 digest of --manifest",
    )
    parser.add_argument(
        "--repo-root",
        type=Path,
        default=_default_repo_root(),
        help="repository root for live read-only LBAUDIT-01 status scan (when --manifest is omitted)",
    )
    parser.add_argument(
        "--strict-release-gate",
        action="store_true",
        help="in --repo-root mode, exit 2 when verdict is BLOCKED (always true in --manifest mode)",
    )
    parser.add_argument("--web-packages", nargs=5,
                        metavar=("ROOT", "MATRIX", "MATRIX_SHA256", "LINK_JSON", "LINK_SHA256"),
                        help="with a pinned manifest, recheck both Web packages, LLD maps and deployed Wasm tables")
    parser.add_argument("--json", action="store_true", help="emit canonical JSON report to stdout")
    parser.add_argument("--out", type=Path, help="optional path to write JSON report")
    parser.add_argument("--quiet", action="store_true", help="suppress stdout output")
    args = parser.parse_args(argv)

    try:
        web = None
        if args.web_packages:
            if args.manifest is None:
                raise ReleaseBundleError("--web-packages requires --manifest and --manifest-pin")
            root, matrix, matrix_pin, link, digest = args.web_packages
            web = (Path(root), Path(matrix), matrix_pin, Path(link), digest)
        if args.manifest is not None:
            report = load_and_aggregate_manifest(args.manifest, pin=args.manifest_pin, web_packages=web)
        else:
            report = audit_repo_release_readiness(args.repo_root)
    except ReleaseBundleError as exc:
        print(f"release_bundle_manifest error: {exc}", file=sys.stderr)
        return 1

    rendered_json = json.dumps(report, indent=2, sort_keys=True) + "\n"
    if args.out is not None:
        try:
            args.out.parent.mkdir(parents=True, exist_ok=True)
            with args.out.open("x", encoding="utf-8", newline="\n") as stream:
                stream.write(rendered_json)
        except OSError as exc:
            print(f"cannot create release audit report: {exc}", file=sys.stderr)
            return 1

    if not args.quiet:
        sys.stdout.write(rendered_json if args.json else _format_text(report))

    if report["verdict"] == "FAILED":
        return 1
    if report["verdict"] == "BLOCKED":
        if args.manifest is not None or args.strict_release_gate:
            return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
