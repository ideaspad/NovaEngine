"""Apple Silicon Mac / Xcode 27+ handoff pre-flight manifest & bundle checker.

HOST CONTRACT ONLY / PASSED_OFFLINE_ONLY / MAC-HANDOFF-REQUIRED:
Audits all required LBSHIP-02 & LBPORT-03 handoff files in a NovaEngine checkout
(C++, ObjC++, Metal MSL 2.4, C#, CMake, Info.plist.in, platform/project builder,
SDK builder, physical device runner, IPA verifier, matrix checker, contract
runners, and ADR-0031 docs), optionally tracks Wave-3 LBPORT-03 managed probe
and Metal shader audit files when present (so it passes cleanly both on 45bb8eb
and post-merge), and emits/verifies a deterministic SHA-256 handoff manifest
with honest `deviceExecution: "not_run"` and `macHandoffRequired: true`.

Zero macOS/Xcode compilation, Apple signing, or physical iPhone/iPad execution
is claimed by this offline pre-flight tool.
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
from hashlib import sha256
import json
import math
import os
from pathlib import Path, PurePosixPath
import re
import stat
import sys

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
DEFAULT_REPO_ROOT = HERE.parents[3]

SCHEMA = "nova.platform.ios.mac_handoff_bundle.v1"
STATUS_OFFLINE = "PASSED_OFFLINE_ONLY"
HANDOFF_STATUS = "MAC-HANDOFF-REQUIRED"
DEVICE_EXECUTION = "not_run"
MAC_HANDOFF_REQUIRED = True

_HEX64_RE = re.compile(r"^[0-9a-f]{64}$")

ADR_0031_BASELINE = {
    "adr": "ADR-0031",
    "hostArch": "arm64",
    "hostOs": "macOS 26.6+",
    "xcodeMin": "27.0",
    "minIosVersion": "15.0",
    "targetArch": "arm64",
    "backend": "metal",
    "gpuFamilyMin": "Apple3",
    "mslVersion": "2.4",
    "staticOnly": True,
}


@dataclass(frozen=True)
class BundleSpec:
    path: str
    category: str
    work_item: str
    required: bool = True
    must_contain: tuple[str, ...] = ()
    must_not_contain: tuple[str, ...] = ()


# Required LBSHIP-02 / LBPORT-03 handoff files present on baseline 45bb8eb+.
REQUIRED_SPECS: tuple[BundleSpec, ...] = (
    # C++ asset/runtime Target::Ios wiring & shared LIB application harness
    BundleSpec(
        "engine/asset/library/public/nova/resources.hpp",
        "cpp_asset",
        "LBSHIP-02",
        must_contain=("Ios",),
    ),
    BundleSpec(
        "engine/asset/library/src/resources.cpp",
        "cpp_asset",
        "LBSHIP-02",
        must_contain=("Target::Ios",),
    ),
    BundleSpec(
        "engine/asset/library/src/delivery.cpp",
        "cpp_asset",
        "LBSHIP-02",
        must_contain=("Target::Ios", '"ios"'),
    ),
    BundleSpec(
        "engine/asset/library/src/pack.cpp",
        "cpp_asset",
        "LBSHIP-02",
        must_contain=("Target::Ios",),
    ),
    BundleSpec(
        "tools/asset_baker/nova_baker/library_catalog.py",
        "builder",
        "LBSHIP-02",
        must_contain=('"ios": 4',),
    ),
    BundleSpec("templates/library/shared/application.hpp", "cpp_shared", "LBSHIP-02"),
    BundleSpec("templates/library/shared/application.cpp", "cpp_shared", "LBSHIP-02"),
    BundleSpec("templates/library/shared/content.cpp", "cpp_shared", "LBSHIP-02"),
    BundleSpec("templates/library/shared/frame.cpp", "cpp_shared", "LBSHIP-02"),
    BundleSpec("templates/library/shared/internal.hpp", "cpp_shared", "LBSHIP-02"),
    BundleSpec("templates/library/shared/project.hpp", "cpp_shared", "LBSHIP-02"),
    # ObjC++ / Metal LIB graphics backend & MSL 2.4 shaders
    BundleSpec(
        "engine/rendering/library/CMakeLists.txt",
        "cmake",
        "LBSHIP-02",
        must_contain=("NOVA_GRAPHICS_METAL", "metal.mm", "quad_metal.metal"),
    ),
    BundleSpec(
        "engine/rendering/library/src/graphics.cpp",
        "cpp_graphics",
        "LBSHIP-02",
        must_contain=("NOVA_GRAPHICS_METAL", "Target::Ios"),
    ),
    BundleSpec(
        "engine/rendering/library/src/pipeline.cpp",
        "cpp_graphics",
        "LBSHIP-02",
        must_contain=("NOVA_GRAPHICS_METAL",),
    ),
    BundleSpec(
        "engine/rendering/library/src/metal.mm",
        "objcxx_metal",
        "LBSHIP-02",
        must_contain=("OpenBackend", "MTLPixelFormatBGRA8Unorm", "!TARGET_OS_IOS || TARGET_OS_SIMULATOR"),
        must_not_contain=("<vector>", "<string>", "dlopen(", "F:/NovaEngine", "C:/Users/"),
    ),
    BundleSpec(
        "engine/rendering/library/src/quad_metal.metal",
        "metal_shader",
        "LBSHIP-02",
        must_contain=("#include <metal_stdlib>", "vertex ", "fragment "),
    ),
    # iOS LIB shell host (zero-STL ObjC++ over CAMetalLayer)
    BundleSpec(
        "shells/ios/library/host.hpp",
        "objcxx_shell",
        "LBSHIP-02",
        must_contain=("HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED", "NovaIosStart", "NovaIosBackendName"),
        must_not_contain=("<vector>", "<string>", "dlopen(", "novaInspect", "F:/NovaEngine", "C:/Users/"),
    ),
    BundleSpec(
        "shells/ios/library/host.mm",
        "objcxx_shell",
        "LBSHIP-02",
        must_contain=(
            "HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED",
            "CAMetalLayer",
            "VerifyStaticOnlyCompliance",
            "__IPHONE_OS_VERSION_MIN_REQUIRED < 150000",
        ),
        must_not_contain=("<vector>", "<string>", "dlopen(", "dlsym(", "novaInspect", "sources.json", "F:/NovaEngine", "C:/Users/"),
    ),
    # Managed .NET 10 iOS host (NativeAOT static-only)
    BundleSpec(
        "engine/modules/managed/ios/AppDelegate.cs",
        "csharp_managed",
        "LBSHIP-02",
        must_contain=('SupportedOSPlatform("ios15.0")', "NovaIosStart", "NovaIosBackendName"),
        must_not_contain=("F:/NovaEngine", "C:/Users/"),
    ),
    BundleSpec(
        "engine/modules/managed/ios/NovaIos.csproj",
        "csharp_managed",
        "LBSHIP-02",
        must_contain=("net10.0-ios", "ios-arm64", "<SupportedOSPlatformVersion>15.0</SupportedOSPlatformVersion>", "<PublishAot>true</PublishAot>", "<UseInterpreter>false</UseInterpreter>"),
        must_not_contain=("F:/NovaEngine", "C:/Users/"),
    ),
    # CMake & Info.plist templates
    BundleSpec(
        "templates/library/ios/CMakeLists.txt",
        "cmake",
        "LBSHIP-02",
        must_contain=("NOVA_IOS_BACKEND", "15.0", "arm64"),
        must_not_contain=("F:/NovaEngine", "C:/Users/"),
    ),
    BundleSpec(
        "templates/library/ios/Info.plist.in",
        "plist",
        "LBSHIP-02",
        must_contain=("MinimumOSVersion", "arm64", "metal", "LSRequiresIPhoneOS"),
        must_not_contain=("F:/NovaEngine", "C:/Users/"),
    ),
    # Builder & project wiring
    BundleSpec(
        "tools/project_builder/nova_builder/platform.py",
        "builder",
        "LBSHIP-02",
        must_contain=("platform_ios", '"ios"'),
    ),
    BundleSpec(
        "tools/project_builder/nova_builder/platform_ios.py",
        "builder",
        "LBSHIP-02",
        must_contain=("MAC-HANDOFF-REQUIRED",),
    ),
    BundleSpec(
        "tools/project_builder/nova_builder/library_project.py",
        "builder",
        "LBSHIP-02",
        must_contain=("ios",),
    ),
    # SDK builder, device runner, IPA verifier, matrix checker & contract tests
    BundleSpec("tests/library/platform/ios/build_sdk.py", "sdk_builder", "LBSHIP-02", must_contain=("MAC-HANDOFF-REQUIRED",)),
    BundleSpec("tests/library/platform/ios/test_build_sdk.py", "sdk_builder", "LBSHIP-02"),
    BundleSpec("tests/library/platform/ios/run_device.py", "device_runner", "LBSHIP-02"),
    BundleSpec("tests/library/platform/ios/test_run_device.py", "device_runner", "LBSHIP-02"),
    BundleSpec("tests/library/platform/ios/verify_ipa.py", "ipa_verifier", "LBSHIP-02"),
    BundleSpec("tests/library/platform/ios/test_ios_platform.py", "ipa_verifier", "LBSHIP-02"),
    BundleSpec("tests/library/platform/ios/check_ios_matrix.py", "matrix_checker", "LBSHIP-02", must_contain=("MAC-HANDOFF-REQUIRED",)),
    BundleSpec("tests/library/platform/ios/test_ios_matrix.py", "matrix_checker", "LBSHIP-02"),
    BundleSpec("tests/library/platform/ios/metal_contract_test.cpp", "contract_test", "LBSHIP-02", must_contain=("MAC-HANDOFF-REQUIRED",)),
    BundleSpec("tests/library/platform/ios/run_metal_contracts.py", "contract_test", "LBSHIP-02", must_contain=("MAC-HANDOFF-REQUIRED",)),
    BundleSpec("tests/library/platform/ios/test_ios_host_contracts.cpp", "contract_test", "LBSHIP-02", must_contain=("MAC-HANDOFF-REQUIRED",)),
    BundleSpec("tests/library/platform/ios/run_ios_host_contracts.py", "contract_test", "LBSHIP-02", must_contain=("MAC-HANDOFF-REQUIRED",)),
    BundleSpec("tests/library/assets/test_ios_target_cook.py", "contract_test", "LBSHIP-02"),
    BundleSpec("tests/library/platform/test_ios_builder_unit.py", "contract_test", "LBSHIP-02"),
    # Docs & ADR baseline
    BundleSpec("docs/adr/0031-ios-metal-baseline.md", "docs", "LBSHIP-02", must_contain=("Xcode 27", "15.0", "Apple3")),
    BundleSpec("ci/library/ios/README.md", "docs", "LBSHIP-02", must_contain=("MAC-HANDOFF-REQUIRED",)),
    BundleSpec("tests/library/platform/ios/README.md", "docs", "LBSHIP-02", must_contain=("PASSED_OFFLINE_ONLY",)),
)

# Optional Wave-3 parallel LBPORT-03 probe & iOS offline verifier files.
# Tracked cleanly when present; absent on 45bb8eb unless --require-lbport03 is passed.
OPTIONAL_SPECS: tuple[BundleSpec, ...] = (
    BundleSpec(
        "probes/library_managed/ios/README.md",
        "lbport03_probe",
        "LBPORT-03",
        required=False,
        must_contain=("MAC-HANDOFF-REQUIRED",),
    ),
    BundleSpec(
        "probes/library_managed/ios/Program.cs",
        "lbport03_probe",
        "LBPORT-03",
        required=False,
    ),
    BundleSpec(
        "probes/library_managed/ios/NovaIosProbe.csproj",
        "lbport03_probe",
        "LBPORT-03",
        required=False,
        must_contain=("net10.0-ios", "ios-arm64", "15.0", "PublishAot"),
    ),
    BundleSpec(
        "tests/library/managed/ios/check_probe.py",
        "lbport03_test",
        "LBPORT-03",
        required=False,
    ),
    BundleSpec(
        "tests/library/managed/ios/test_probe.py",
        "lbport03_test",
        "LBPORT-03",
        required=False,
    ),
    BundleSpec(
        "tests/library/managed/ios/README.md",
        "lbport03_test",
        "LBPORT-03",
        required=False,
    ),
    BundleSpec(
        "tests/library/platform/ios/check_metal_shaders.py",
        "shader_audit",
        "LBSHIP-02",
        required=False,
    ),
    BundleSpec(
        "tests/library/platform/ios/test_metal_shaders.py",
        "shader_audit",
        "LBSHIP-02",
        required=False,
    ),
    BundleSpec(
        "tests/library/platform/ios/test_ios_end_to_end_offline.py",
        "offline_e2e",
        "LBSHIP-02",
        required=False,
    ),
)

LBPORT03_PATHS = frozenset(spec.path for spec in OPTIONAL_SPECS if spec.work_item == "LBPORT-03")


class HandoffBundleError(ValueError):
    """Raised when handoff bundle validation or manifest verification fails."""


def _require(condition: bool, message: str) -> None:
    if not condition:
        raise HandoffBundleError(message)


def _canonical_bytes(obj: object) -> bytes:
    return json.dumps(obj, allow_nan=False, sort_keys=True, separators=(",", ":")).encode("utf-8")


def _sha256_bytes(data: bytes) -> str:
    return sha256(data).hexdigest()


def _is_reparse_point(st: os.stat_result) -> bool:
    reparse = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(getattr(st, "st_file_attributes", 0) & reparse)


def _check_plain(path: Path, *, allow_missing: bool = False) -> None:
    """Reject symlinks and Windows NTFS junctions/reparse points BEFORE any .resolve()."""
    raw = str(path)
    _require("\x00" not in raw, f"NUL byte in path: {raw!r}")
    if not path.exists() and not path.is_symlink():
        if allow_missing:
            return
        raise HandoffBundleError(f"missing path: {path}")
    st = path.lstat()
    _require(not stat.S_ISLNK(st.st_mode) and not _is_reparse_point(st),
             f"linked or reparse entry rejected: {path}")
    _require(stat.S_ISDIR(st.st_mode) or stat.S_ISREG(st.st_mode),
             f"unexpected non-file/dir entry: {path}")


def _validate_rel_path(rel: str) -> PurePosixPath:
    """Reject absolute paths, Windows drive-relative paths (C:foo), traversal, or backslashes."""
    _require(isinstance(rel, str) and bool(rel), "empty relative path")
    _require("\x00" not in rel and "\\" not in rel and ":" not in rel,
             f"invalid relative path characters: {rel!r}")
    _require(not rel.startswith("/"), f"absolute relative path forbidden: {rel!r}")
    pure = PurePosixPath(rel)
    _require(not pure.is_absolute() and bool(pure.parts), f"invalid relative path: {rel!r}")
    for part in pure.parts:
        _require(part not in ("", ".", ".."), f"unsafe relative path segment in {rel!r}")
    _require(pure.as_posix() == rel, f"non-canonical relative path: {rel!r}")
    return pure


def _safe_join_file(repo_root: Path, rel: str) -> Path:
    """Join a validated relative path under repo_root while checking every intermediate segment."""
    pure = _validate_rel_path(rel)
    cur = repo_root
    for part in pure.parts:
        cur = cur / part
        _check_plain(cur, allow_missing=True)
    if cur.exists():
        resolved_root = repo_root.resolve(strict=True)
        resolved_target = cur.resolve(strict=True)
        _require(resolved_target.is_relative_to(resolved_root), f"path escapes repo root: {rel}")
    return cur


def _read_pinned_json(file: Path, pin: str) -> dict:
    _require(isinstance(pin, str) and _HEX64_RE.fullmatch(pin) is not None,
             f"invalid 64-hex SHA-256 pin: {pin!r}")
    _check_plain(file)
    _require(file.is_file(), f"manifest is not a regular file: {file}")
    raw = file.read_bytes()
    actual = _sha256_bytes(raw)
    _require(actual == pin, f"manifest SHA-256 mismatch: expected {pin}, got {actual}")

    def unique_pairs(pairs: list[tuple[str, object]]) -> dict:
        obj = dict(pairs)
        _require(len(obj) == len(pairs), f"duplicate JSON key in {file}")
        return obj

    def reject_nonfinite(token: str) -> None:
        raise HandoffBundleError(f"non-finite JSON constant {token!r} in {file}")

    try:
        parsed = json.loads(
            raw.decode("utf-8"),
            object_pairs_hook=unique_pairs,
            parse_constant=reject_nonfinite,
        )
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise HandoffBundleError(f"invalid JSON in {file}: {exc}") from exc
    _require(isinstance(parsed, dict), f"manifest root must be a JSON object: {file}")
    return parsed


def _check_spec_content(spec: BundleSpec, data: bytes) -> list[str]:
    findings: list[str] = []
    if not spec.must_contain and not spec.must_not_contain:
        return findings
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError:
        return [f"{spec.path}: file is not valid UTF-8"]
    for token in spec.must_contain:
        if token not in text:
            findings.append(f"{spec.path}: missing required contract token {token!r}")
    for token in spec.must_not_contain:
        if token in text:
            findings.append(f"{spec.path}: contains forbidden token {token!r}")
    return findings


def _check_no_float_nan(value: object) -> None:
    if isinstance(value, float):
        _require(math.isfinite(value), "non-finite float in manifest")
    elif isinstance(value, dict):
        for v in value.values():
            _check_no_float_nan(v)
    elif isinstance(value, list):
        for v in value:
            _check_no_float_nan(v)


def inspect_bundle(
    repo_root: Path,
    *,
    require_lbport03: bool = False,
) -> dict:
    """Scan repo_root and build a deterministic SHA-256 Apple Silicon Mac handoff manifest."""
    _check_plain(repo_root)
    _require(repo_root.is_dir(), f"repo root is not a directory: {repo_root}")

    all_specs = REQUIRED_SPECS + OPTIONAL_SPECS
    _require(len({s.path for s in all_specs}) == len(all_specs), "duplicate spec paths")

    missing_required: list[str] = []
    content_findings: list[str] = []
    required_entries: dict[str, dict] = {}
    optional_entries: dict[str, dict] = {}
    required_digests: dict[str, str] = {}
    present_digests: dict[str, str] = {}
    category_counts: dict[str, int] = {}

    for spec in REQUIRED_SPECS:
        target = _safe_join_file(repo_root, spec.path)
        if not target.is_file():
            missing_required.append(spec.path)
            continue
        _check_plain(target)
        data = target.read_bytes()
        _require(len(data) > 0, f"required handoff file is empty: {spec.path}")
        digest = _sha256_bytes(data)
        content_findings.extend(_check_spec_content(spec, data))
        required_entries[spec.path] = {
            "bytes": len(data),
            "category": spec.category,
            "required": True,
            "sha256": digest,
            "workItem": spec.work_item,
        }
        required_digests[spec.path] = digest
        present_digests[spec.path] = digest
        category_counts[spec.category] = category_counts.get(spec.category, 0) + 1

    for spec in OPTIONAL_SPECS:
        target = _safe_join_file(repo_root, spec.path)
        is_mandatory = require_lbport03 and (spec.path in LBPORT03_PATHS)
        if target.is_file():
            _check_plain(target)
            data = target.read_bytes()
            _require(len(data) > 0, f"optional handoff file is empty: {spec.path}")
            digest = _sha256_bytes(data)
            content_findings.extend(_check_spec_content(spec, data))
            optional_entries[spec.path] = {
                "bytes": len(data),
                "category": spec.category,
                "present": True,
                "required": is_mandatory,
                "sha256": digest,
                "workItem": spec.work_item,
            }
            present_digests[spec.path] = digest
            if is_mandatory:
                required_digests[spec.path] = digest
            category_counts[spec.category] = category_counts.get(spec.category, 0) + 1
        else:
            if is_mandatory:
                missing_required.append(spec.path)
            optional_entries[spec.path] = {
                "bytes": 0,
                "category": spec.category,
                "present": False,
                "required": is_mandatory,
                "sha256": None,
                "workItem": spec.work_item,
            }

    if missing_required:
        raise HandoffBundleError(
            f"missing {len(missing_required)} required Mac handoff file(s): {', '.join(missing_required[:5])}"
        )
    if content_findings:
        raise HandoffBundleError(
            f"handoff contract check failed ({len(content_findings)} finding(s)): {'; '.join(content_findings[:5])}"
        )

    lbport03_present = all(optional_entries[p]["present"] for p in LBPORT03_PATHS)
    optional_present_count = sum(1 for item in optional_entries.values() if item["present"])
    required_digest = _sha256_bytes(_canonical_bytes(required_digests))
    bundle_digest = _sha256_bytes(_canonical_bytes(present_digests))

    manifest = {
        "schema": SCHEMA,
        "status": STATUS_OFFLINE,
        "handoffStatus": HANDOFF_STATUS,
        "deviceExecution": DEVICE_EXECUTION,
        "macHandoffRequired": MAC_HANDOFF_REQUIRED,
        "baseline": dict(ADR_0031_BASELINE),
        "requireLbport03": bool(require_lbport03),
        "summary": {
            "requiredFiles": len(required_entries),
            "optionalFilesTracked": len(optional_entries),
            "optionalFilesPresent": optional_present_count,
            "totalPresentFiles": len(present_digests),
            "lbport03ProbePresent": lbport03_present,
            "categories": dict(sorted(category_counts.items())),
        },
        "requiredDigest": required_digest,
        "bundleDigest": bundle_digest,
        "files": dict(sorted(required_entries.items())),
        "optionalFiles": dict(sorted(optional_entries.items())),
        "macPreflightSteps": [
            "1. Verify this manifest against the complete checkout or independently verified source archive "
            "using tests/library/platform/ios/check_mac_handoff_bundle.py verify with --repo-root, --manifest "
            "and the independent manifest --pin. Follow ci/library/ios/README.md for the exact commands.",
            "2. Confirm Apple Silicon Mac (macOS 26.6+), Xcode 27.0+, iPhoneOS SDK >= 15.0, Metal tools, "
            "CMake 3.24+, Ninja, Python 3.11+ and the .NET 10 ios-arm64 workload.",
            (
                "3. For LBPORT-03, publish and sign probes/library_managed/ios/NovaIosProbe.csproj per its README.md. "
                "Capture NOVA_LB03 on physical hardware. Use tests/library/managed/ios/check_probe.py with "
                "--metadata, --device-log and --emit-receipt, then replay the v2 --receipt with its independent "
                "--pin and the same --device-log."
                if lbport03_present else
                "3. LBPORT-03 inputs are incomplete. Obtain the full probe and complete independent device review."
            ),
            "4. For LBSHIP-02, prepare both P/Q pairs with tests/library/platform/ios/prepare_content.py. "
            "Build and pin the iOS arm64 Metal SDK with tests/library/platform/ios/build_sdk.py. "
            "Export via tools/project_builder/nova_platform.py and use the installed kit to build "
            "all four development/shipping and native/managed combinations.",
            "5. Build signed LBSHIP-02 variants for installation in fresh directories with authorized "
            "external signing inputs. Verify the final packages and their own receipt pins with the kit, "
            "tests/library/platform/ios/verify_ipa.py and tests/library/platform/ios/check_ios_matrix.py.",
            "6. Use tests/library/platform/ios/run_device.py for direct LBSHIP-02 capture on iOS 17+ only. "
            "For iOS 15.x/16.x use signed distribution, independent device capture and --logs replay. "
            "Review the full matrix with tests/library/platform/ios/check_device_matrix.py and retain "
            "missing measurements for independent review.",
        ],
    }
    _check_no_float_nan(manifest)
    return manifest


def write_manifest(manifest: dict, out_path: Path, repo_root: Path) -> str:
    """Atomically write canonical manifest JSON outside repo_root and return its SHA-256 pin."""
    _require("\x00" not in str(out_path), "NUL byte in output path")
    _check_plain(out_path, allow_missing=True)
    _require(not out_path.exists(), f"output manifest already exists: {out_path}")
    _check_plain(out_path.parent)
    _require(out_path.parent.is_dir(), f"output parent directory does not exist: {out_path.parent}")
    resolved_root = repo_root.resolve(strict=True)
    resolved_out_parent = out_path.parent.resolve(strict=True)
    _require(
        not resolved_out_parent.is_relative_to(resolved_root),
        f"output manifest must be written outside repo root: {out_path}",
    )

    encoded = _canonical_bytes(manifest) + b"\n"
    expected_pin = _sha256_bytes(encoded)
    pending = out_path.with_name(out_path.name + ".pending")
    _check_plain(pending, allow_missing=True)
    _require(not pending.exists(), f"stale pending output exists: {pending}")
    try:
        with pending.open("xb") as stream:
            stream.write(encoded)
        _require(_sha256_bytes(pending.read_bytes()) == expected_pin, f"short write to {pending}")
        pending.rename(out_path)
    except Exception:
        if pending.exists() and not pending.is_symlink():
            pending.unlink(missing_ok=True)
        raise
    return expected_pin


def verify_manifest(repo_root: Path, manifest_path: Path, pin: str) -> dict:
    """Verify a pinned Mac handoff manifest against every recorded file in repo_root."""
    _check_plain(repo_root)
    _require(repo_root.is_dir(), f"repo root is not a directory: {repo_root}")
    manifest = _read_pinned_json(manifest_path, pin)

    _require(manifest.get("schema") == SCHEMA, f"unexpected manifest schema: {manifest.get('schema')!r}")
    _require(manifest.get("status") == STATUS_OFFLINE, f"unexpected offline status: {manifest.get('status')!r}")
    _require(manifest.get("handoffStatus") == HANDOFF_STATUS,
             f"unexpected handoffStatus: {manifest.get('handoffStatus')!r}")
    _require(manifest.get("deviceExecution") == DEVICE_EXECUTION,
             f"handoff manifest must keep deviceExecution={DEVICE_EXECUTION!r}, got {manifest.get('deviceExecution')!r}")
    _require(manifest.get("macHandoffRequired") is True,
             "handoff manifest must keep macHandoffRequired=true")
    _require(manifest.get("baseline") == ADR_0031_BASELINE, "ADR-0031 baseline mismatch in manifest")

    files = manifest.get("files")
    optional_files = manifest.get("optionalFiles")
    _require(isinstance(files, dict) and bool(files), "manifest missing files map")
    _require(isinstance(optional_files, dict), "manifest missing optionalFiles map")
    _require(set(files.keys()) == {s.path for s in REQUIRED_SPECS},
             "manifest required file set does not match canonical REQUIRED_SPECS")
    _require(set(optional_files.keys()) == {s.path for s in OPTIONAL_SPECS},
             "manifest optional file set does not match canonical OPTIONAL_SPECS")

    require_lbport03 = manifest.get("requireLbport03")
    _require(type(require_lbport03) is bool, "requireLbport03 must be boolean")

    recomputed_required: dict[str, str] = {}
    recomputed_present: dict[str, str] = {}

    for spec in REQUIRED_SPECS:
        rec = files[spec.path]
        _require(isinstance(rec, dict) and rec.get("required") is True, f"invalid required entry for {spec.path}")
        _require(type(rec.get("bytes")) is int and rec["bytes"] > 0, f"invalid bytes for {spec.path}")
        _require(_HEX64_RE.fullmatch(str(rec.get("sha256", ""))) is not None, f"invalid sha256 for {spec.path}")
        target = _safe_join_file(repo_root, spec.path)
        _require(target.is_file(), f"missing required file during verification: {spec.path}")
        _check_plain(target)
        data = target.read_bytes()
        _require(len(data) == rec["bytes"],
                 f"size mismatch for {spec.path}: expected {rec['bytes']}, got {len(data)}")
        digest = _sha256_bytes(data)
        _require(digest == rec["sha256"],
                 f"SHA-256 mismatch for {spec.path}: expected {rec['sha256']}, got {digest}")
        findings = _check_spec_content(spec, data)
        _require(not findings, f"content contract failed during verification: {'; '.join(findings)}")
        recomputed_required[spec.path] = digest
        recomputed_present[spec.path] = digest

    for spec in OPTIONAL_SPECS:
        rec = optional_files[spec.path]
        _require(isinstance(rec, dict) and type(rec.get("present")) is bool,
                 f"invalid optional entry for {spec.path}")
        target = _safe_join_file(repo_root, spec.path)
        if rec["present"]:
            _require(type(rec.get("bytes")) is int and rec["bytes"] > 0, f"invalid bytes for {spec.path}")
            _require(_HEX64_RE.fullmatch(str(rec.get("sha256", ""))) is not None, f"invalid sha256 for {spec.path}")
            _require(target.is_file(), f"manifest claims optional file present, but missing on disk: {spec.path}")
            _check_plain(target)
            data = target.read_bytes()
            _require(len(data) == rec["bytes"], f"size mismatch for {spec.path}")
            digest = _sha256_bytes(data)
            _require(digest == rec["sha256"], f"SHA-256 mismatch for {spec.path}")
            findings = _check_spec_content(spec, data)
            _require(not findings, f"content contract failed for {spec.path}: {'; '.join(findings)}")
            recomputed_present[spec.path] = digest
            if require_lbport03 and spec.path in LBPORT03_PATHS:
                recomputed_required[spec.path] = digest
        else:
            _require(rec.get("sha256") is None and rec.get("bytes") == 0,
                     f"absent optional entry has non-empty metadata: {spec.path}")
            _require(not (require_lbport03 and spec.path in LBPORT03_PATHS),
                     f"LBPORT-03 required but absent in manifest: {spec.path}")

    expected_req_digest = _sha256_bytes(_canonical_bytes(recomputed_required))
    expected_bundle_digest = _sha256_bytes(_canonical_bytes(recomputed_present))
    _require(manifest.get("requiredDigest") == expected_req_digest,
             f"requiredDigest mismatch: expected {expected_req_digest}, got {manifest.get('requiredDigest')}")
    _require(manifest.get("bundleDigest") == expected_bundle_digest,
             f"bundleDigest mismatch: expected {expected_bundle_digest}, got {manifest.get('bundleDigest')}")

    return {
        "ok": True,
        "operation": "verify",
        "schema": SCHEMA,
        "status": STATUS_OFFLINE,
        "handoffStatus": HANDOFF_STATUS,
        "deviceExecution": DEVICE_EXECUTION,
        "macHandoffRequired": MAC_HANDOFF_REQUIRED,
        "manifestPin": pin,
        "verifiedFiles": len(recomputed_present),
        "requiredDigest": expected_req_digest,
        "bundleDigest": expected_bundle_digest,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    sub = parser.add_subparsers(dest="command")

    gen = sub.add_parser("generate", help="inspect repo and generate deterministic Mac handoff manifest")
    gen.add_argument("--repo-root", type=Path, default=DEFAULT_REPO_ROOT)
    gen.add_argument("--out", type=Path, help="write deterministic canonical JSON manifest to a new out-of-repo file")
    gen.add_argument("--require-lbport03", action="store_true",
                     help="require probes/library_managed/ios/ and tests/library/managed/ios/ to be present")
    gen.add_argument("--json", action="store_true", help="emit full canonical JSON manifest to stdout")

    ver = sub.add_parser("verify", help="verify a pinned Mac handoff manifest against a repo checkout")
    ver.add_argument("--repo-root", type=Path, default=DEFAULT_REPO_ROOT)
    ver.add_argument("--manifest", type=Path, required=True)
    ver.add_argument("--pin", required=True, help="64-hex SHA-256 of the manifest JSON")
    ver.add_argument("--json", action="store_true", help="emit JSON verification receipt")

    # Allow invoking without a subcommand (defaults to `generate`).
    raw_argv = list(sys.argv[1:] if argv is None else argv)
    if not raw_argv or raw_argv[0] not in ("generate", "verify", "-h", "--help"):
        raw_argv = ["generate", *raw_argv]
    args = parser.parse_args(raw_argv)

    try:
        if args.command == "verify":
            receipt = verify_manifest(args.repo_root, args.manifest, args.pin)
            if args.json:
                print(json.dumps(receipt, indent=2, sort_keys=True))
            else:
                print(
                    f"OK Mac handoff bundle verified [{receipt['status']} / {receipt['handoffStatus']}] | "
                    f"files={receipt['verifiedFiles']} | bundleDigest={receipt['bundleDigest'][:16]} | "
                    f"deviceExecution={receipt['deviceExecution']} | macHandoffRequired=true"
                )
            return 0

        manifest = inspect_bundle(args.repo_root, require_lbport03=args.require_lbport03)
        manifest_pin = _sha256_bytes(_canonical_bytes(manifest) + b"\n")
        if args.out is not None:
            written_pin = write_manifest(manifest, args.out, args.repo_root)
            _require(written_pin == manifest_pin, "written manifest pin mismatch")
        if args.json:
            print(json.dumps({"ok": True, "manifestPin": manifest_pin, "manifest": manifest}, indent=2, sort_keys=True))
        else:
            s = manifest["summary"]
            print(
                f"OK Mac handoff bundle pre-flight [{manifest['status']} / {manifest['handoffStatus']}] | "
                f"required={s['requiredFiles']} optionalPresent={s['optionalFilesPresent']}/{s['optionalFilesTracked']} "
                f"lbport03ProbePresent={s['lbport03ProbePresent']} | "
                f"manifestPin={manifest_pin[:16]} | bundleDigest={manifest['bundleDigest'][:16]} | "
                f"deviceExecution={manifest['deviceExecution']} | macHandoffRequired=true"
            )
        return 0
    except (HandoffBundleError, OSError, ValueError) as exc:
        if getattr(args, "json", False):
            print(json.dumps({"ok": False, "error": str(exc)}, sort_keys=True), file=sys.stderr)
        else:
            print(f"FAIL: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
