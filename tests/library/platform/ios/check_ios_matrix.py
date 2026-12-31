"""Offline 4-cell iOS Metal matrix verifier & macOS handoff checklist aggregator (LBSHIP-02).

Validates all 4 standard iOS arm64 + Metal configurations:
  metal x (development, shipping) x (native, managed)
against one pinned iOS kit.json, one frozen game project, and same-source
V05 p/q cooked NBL1 content revisions. Enforces ADR-0031 (iOS 15.0+, arm64,
Metal single backend, Xcode 27+), App Store static-only linking, native no-VM
vs managed static AOT separation, and shipping isolation.

Also aggregates a deterministic macOS / Xcode 27+ / physical iPhone & iPad
handoff checklist. All offline runs emit honest `status: "PASSED_OFFLINE_ONLY"`,
`handoffStatus: "MAC-HANDOFF-REQUIRED"`, and `deviceExecution: "not_run"` and
never substitute for macOS compilation, Apple signing, or physical device runs.
"""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
import os
from pathlib import Path, PurePosixPath
import re
import stat
import sys
import zipfile

_HERE = Path(__file__).resolve().parent
_ROOT = _HERE.parents[3]
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import build_sdk
import verify_ipa as vi

MATRIX_SCHEMA = "nova.platform.ios.matrix.v1"
HANDOFF_SCHEMA = "nova.platform.ios.mac_handoff_checklist.v1"
MAC_HANDOFF_STATUS = "MAC-HANDOFF-REQUIRED"

TARGET = "ios"
BACKEND = "metal"
PROFILES = ("development", "shipping")
LANGUAGES = ("native", "managed")
REQUIRED_VARIANTS = tuple(
    (BACKEND, profile, language)
    for profile in PROFILES
    for language in LANGUAGES
)
ABI_BY_PROFILE = {"development": 1, "shipping": 3}
PROJECT_FILES = frozenset({"project.h", "project.cpp", "native.cpp", "Game.cs"})
COMMON_NATIVE_TOOL_KEYS = ("cmake", "ninja", "xcodeVersion", "xcodeBuild")
MANAGED_ONLY_TOOL_KEYS = ("dotnet", "dotnetSdk")
MANAGED_OPTIONAL_TOOL_KEYS = (
    "MSBuild.dll",
    "Roslyn/bincore/csc.dll",
    "Roslyn/bincore/Microsoft.CodeAnalysis.CSharp.dll",
)
ALL_MANAGED_TOOL_KEYS = MANAGED_ONLY_TOOL_KEYS + MANAGED_OPTIONAL_TOOL_KEYS

_HEX64 = re.compile(r"^[0-9a-f]{64}$")
_VERSION_RE = re.compile(r"^[1-9]\d{0,4}(?:\.(?:0|[1-9]\d{0,2})){1,2}$", re.ASCII)

_SHIPPING_FORBIDDEN_MAP_SYMBOLS = (
    "novaInspect",
    "NovaTrace",
    "Nova::Trace",
    "NOVA_GRAPHICS_TRACE",
    "NovaIosQueryObservation",
)

_IOS_TEMPLATE_FILES = (
    ("src/shared/application.cpp", "templates/library/shared/application.cpp"),
    ("src/shared/application.hpp", "templates/library/shared/application.hpp"),
    ("src/shared/project.hpp", "templates/library/shared/project.hpp"),
    ("src/shared/internal.hpp", "templates/library/shared/internal.hpp"),
    ("src/shared/world_objects.hpp", "templates/library/shared/world_objects.hpp"),
    ("src/shared/content.cpp", "templates/library/shared/content.cpp"),
    ("src/shared/frame.cpp", "templates/library/shared/frame.cpp"),
    ("src/ios/host.hpp", "shells/ios/library/host.hpp"),
    ("src/ios/host.mm", "shells/ios/library/host.mm"),
    ("src/ios/native_main.mm", "templates/library/ios/native_main.mm"),
    ("src/ios/CMakeLists.txt", "templates/library/ios/CMakeLists.txt"),
    ("src/ios/Info.plist.in", "templates/library/ios/Info.plist.in"),
    ("src/managed/NovaIos.csproj", "engine/modules/managed/ios/NovaIos.csproj"),
    ("src/managed/AppDelegate.cs", "engine/modules/managed/ios/AppDelegate.cs"),
    ("nova_builder/platform_ios.py", "tools/project_builder/nova_builder/platform_ios.py"),
)

_HOST_CONTRACT_ARTIFACTS = (
    "engine/rendering/library/src/metal.mm",
    "engine/rendering/library/src/quad_metal.metal",
    "shells/ios/library/host.hpp",
    "shells/ios/library/host.mm",
    "templates/library/ios/native_main.mm",
    "engine/modules/managed/ios/AppDelegate.cs",
    "engine/modules/managed/ios/NovaIos.csproj",
    "templates/library/ios/CMakeLists.txt",
    "templates/library/ios/Info.plist.in",
    "tools/project_builder/nova_builder/platform_ios.py",
    "ci/library/ios/README.md",
    "tests/library/platform/ios/verify_ipa.py",
    "tests/library/platform/ios/test_ios_platform.py",
    "tests/library/platform/ios/metal_contract_test.cpp",
    "tests/library/platform/ios/check_ios_matrix.py",
    "tests/library/platform/ios/test_ios_matrix.py",
)

_REQUIRED_MAC_STEPS = (
    {
        "id": "MAC-01",
        "step": "Verify Apple Silicon Mac (macOS 26.6+), Xcode 27.0+ (reject Xcode 26), iPhoneOS SDK >= 15.0, and .NET 10 ios-arm64 workload",
        "status": "pending_mac_host",
    },
    {
        "id": "MAC-02",
        "step": "Build and pin relocated iOS arm64 Metal public SDK (dev + ship) via tests/library/platform/ios/build_sdk.py",
        "status": "pending_mac_host",
    },
    {
        "id": "MAC-03",
        "step": "Export iOS kit and build all 4 cells ({development,shipping} x {native,managed}) via tools/project_builder/nova_platform.py",
        "status": "pending_mac_host",
    },
    {
        "id": "MAC-04",
        "step": "Run tests/library/platform/ios/check_ios_matrix.py and verify_ipa.py across all 4 cells (confirm 0 static-only/shipping/V05 violations)",
        "status": "pending_mac_host",
    },
    {
        "id": "MAC-05",
        "step": "Sign IPAs with controlled out-of-repo Apple distribution certificate/profile (no JIT/get-task-allow in shipping)",
        "status": "pending_apple_signing",
    },
    {
        "id": "MAC-06",
        "step": "Execute LBPORT-03 & LBSHIP-02 on physical iPhone/iPad (iOS 15.x/16.x via signed distribution + iOS 17+ debug host; reject Simulator & Apple2)",
        "status": "pending_physical_device",
    },
    {
        "id": "MAC-07",
        "step": "Complete independent reviewer sign-off with pinned receipts, device logs, and pixel captures",
        "status": "pending_independent_review",
    },
)

_OPEN_BLOCKERS = (
    "macOS 26.6+ Apple Silicon host with Xcode 27.0+ and iPhoneOS SDK unavailable on current Windows/Linux host",
    "Controlled Apple signing certificate & provisioning profile required outside repository",
    "LBPORT-03 physical iOS arm64 managed probe sign-off still Planned",
    "LBSHIP-02 physical iPhone/iPad Metal execution (iOS 15.x/16.x baseline + iOS 17+ debug + Apple2 rejection) not yet run",
)


class IosMatrixError(ValueError):
    """Raised when the iOS Metal 4-cell matrix or any member build fails offline audit."""


def require(condition: bool, message: str) -> None:
    if not condition:
        raise IosMatrixError(message)


def _sha_bytes(data: bytes) -> str:
    return sha256(data).hexdigest()


def _sha_file(path: Path) -> str:
    with path.open("rb") as stream:
        return sha256(stream.read()).hexdigest()


def _canonical(obj: object) -> bytes:
    return json.dumps(obj, allow_nan=False, sort_keys=True, separators=(",", ":")).encode("utf-8")


def _check_plain(path: Path) -> None:
    """Fail closed on symlinks or Windows NTFS junctions/reparse points BEFORE resolving."""
    try:
        attrs = path.lstat()
    except OSError as exc:
        raise IosMatrixError(f"cannot stat path {path}: {exc}") from exc
    require(
        not stat.S_ISLNK(attrs.st_mode)
        and not (getattr(attrs, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)),
        f"symlink or reparse point forbidden at {path}",
    )
    require(stat.S_ISDIR(attrs.st_mode) or stat.S_ISREG(attrs.st_mode), f"unexpected entry type at {path}")


def _validate_rel_posix(rel: str, label: str) -> str:
    require(
        isinstance(rel, str)
        and bool(rel)
        and "\\" not in rel
        and ":" not in rel
        and "\x00" not in rel
        and not rel.startswith("/"),
        f"unsafe relative path {rel!r} in {label}",
    )
    parts = PurePosixPath(rel).parts
    require(".." not in parts and "." not in parts, f"path traversal forbidden in {label}: {rel!r}")
    return rel


def _unique_json_loads(raw: bytes, label: str) -> dict:
    def unique_pairs(pairs: list[tuple[str, object]]) -> dict:
        obj: dict = {}
        for k, v in pairs:
            if k in obj:
                raise IosMatrixError(f"duplicate JSON key {k!r} in {label}")
            obj[k] = v
        return obj

    def reject_constant(token: str) -> None:
        raise IosMatrixError(f"non-finite JSON constant {token!r} in {label}")

    try:
        obj = json.loads(raw.decode("utf-8"), object_pairs_hook=unique_pairs, parse_constant=reject_constant)
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise IosMatrixError(f"invalid JSON in {label}: {exc}") from exc
    require(isinstance(obj, dict), f"expected JSON object in {label}")
    return obj


def _read_pinned_json(path: Path, pin: str, label: str) -> dict:
    require(isinstance(pin, str) and _HEX64.fullmatch(pin) is not None, f"invalid SHA-256 pin for {label}: {pin!r}")
    require(path.exists(), f"missing {label} at {path}")
    _check_plain(path)
    require(path.is_file(), f"expected regular file for {label} at {path}")
    raw = path.read_bytes()
    actual = _sha_bytes(raw)
    require(actual == pin, f"digest mismatch for {label}: expected {pin}, got {actual}")
    return _unique_json_loads(raw, label)


def _collect_files(directory: Path, *, exclude: str | None = None) -> dict[str, str]:
    require(directory.exists(), f"missing directory {directory}")
    _check_plain(directory)
    require(directory.is_dir(), f"expected directory at {directory}")
    result: dict[str, str] = {}

    def walk(base: Path) -> None:
        for child in sorted(base.iterdir()):
            _check_plain(child)
            if child.is_dir():
                walk(child)
            else:
                rel = child.relative_to(directory).as_posix()
                _validate_rel_posix(rel, str(directory))
                if rel != exclude:
                    result[rel] = _sha_file(child)

    walk(directory)
    require(len({k.casefold() for k in result}) == len(result), f"case-colliding file names in {directory}")
    return result


def _match_files(actual: dict[str, str], expected: dict[str, str], label: str) -> None:
    if actual != expected:
        bad = sorted(k for k in actual.keys() | expected.keys() if actual.get(k) != expected.get(k))
        raise IosMatrixError(f"changed, missing, or unexpected file in {label}: {bad[:4]}")


def _parse_version(value: str, label: str) -> tuple[int, int, int]:
    require(isinstance(value, str) and _VERSION_RE.fullmatch(value) is not None,
            f"invalid version string {value!r} for {label}")
    parts = [int(p) for p in value.split(".")]
    if len(parts) == 2:
        parts.append(0)
    return parts[0], parts[1], parts[2]


def _packages_header(contents: dict, abi: int) -> str:
    rows = [
        f'    {{"{name}", "{item["compatibility"]}",\n     "{item["delivery"]}"}},'
        for name, item in contents.items()
    ]
    return "\n".join([
        "#pragma once",
        '#include "application.hpp"',
        "",
        "namespace nova::app {",
        f"inline constexpr uint32_t kAbi = {abi};",
        "inline constexpr Package kPackages[2] = {",
        *rows,
        "};",
        "} // namespace nova::app",
        "",
    ])


def _has_shipping_resources(files: dict) -> bool:
    # The builder only falls back for SDKs with no resources/ship prefix at all.
    prefix = "sdk/resources/ship"
    return any(k == prefix or k.startswith(prefix + "/") for k in files)


def kit_input(folder: Path, pin: str, *, check_templates: bool = True, repo_root: Path | None = None) -> dict:
    """Pin and validate a single iOS arm64/Metal platform kit.json and its SDK/template tree."""
    require(folder.exists(), f"missing iOS kit folder: {folder}")
    _check_plain(folder)
    kit = _read_pinned_json(folder / "kit.json", pin, f"{folder}/kit.json")
    require(
        kit.get("schema") == "nova.platform.kit.v1" and kit.get("target") == TARGET,
        f"expected iOS kit (schema=nova.platform.kit.v1, target=ios) at {folder}",
    )
    require(
        isinstance(kit.get("sdkSha256"), str) and _HEX64.fullmatch(kit["sdkSha256"]) is not None
        and isinstance(kit.get("languageBuildId"), str) and _HEX64.fullmatch(kit["languageBuildId"]) is not None,
        f"invalid sdkSha256 or languageBuildId in {folder}/kit.json",
    )
    files = kit.get("files")
    require(isinstance(files, dict) and bool(files), f"missing files map in {folder}/kit.json")
    for k, v in files.items():
        _validate_rel_posix(k, "kit.json files")
        require(isinstance(v, str) and _HEX64.fullmatch(v) is not None, f"invalid digest for kit file {k!r}")

    _match_files(_collect_files(folder, exclude="kit.json"), files, str(folder))

    # Older snapshots without a full language manifest require the original sample archive.
    manifest = "sdk/language/share/NovaLanguage/manifest.json"
    halo = True
    if manifest in files:
        language = _read_pinned_json(folder / manifest, files[manifest], manifest)
        require(language.get("platform") == TARGET and language.get("buildId") == kit["languageBuildId"],
                "wrong iOS kit language identity")
        if "functions" in language:
            table = language["functions"]
            api = table.get("Api") if isinstance(table, dict) else None
            halo = "haloVersion" in language
            require(isinstance(api, dict) and api and any(k.startswith("halo") for k in api) == halo,
                    "inconsistent iOS Halo declarations")
    require(halo == ("sdk/ship/lib/libnova_halo.a" in files), "wrong iOS Halo archive profile")
    common_archives = (
        "sdk/runtime/lib/libnova_runtime.a",
        "sdk/language/lib/libnova_language.a",
        "sdk/world/lib/libnova_world.a",
        "sdk/resources/lib/libnova_resources.a",
        "sdk/resources/lib/libnova_world_resources.a",
    )
    for rel in common_archives:
        require(rel in files, f"iOS kit missing required static SDK archive {rel}")

    # Empty directories do not appear in kit.json. An empty shipping prefix
    # still prevents platform_ios.resolve_resources_root from falling back.
    if _has_shipping_resources(files) or (folder / "sdk/resources/ship").exists():
        for rel in (*build_sdk.EXPECTED_RESOURCES_SHIP_ARCHIVES, *build_sdk.REQUIRED_RESOURCES_SHIP_METADATA):
            name = "sdk/" + rel
            require(name in files, f"iOS kit missing shipping resources input {name}")
            if rel in build_sdk.EXPECTED_RESOURCES_SHIP_ARCHIVES:
                require((folder / name).stat().st_size > 0, f"empty iOS shipping resources archive {name}")

    gfx_digests: dict[str, str] = {}
    for tier in ("dev", "ship"):
        metal_rel = f"sdk/graphics/metal/{tier}/lib/libnova_graphics.a"
        flat_rel = f"sdk/graphics/{tier}/lib/libnova_graphics.a"
        if metal_rel in files:
            gfx_digests[tier] = files[metal_rel]
        elif flat_rel in files:
            gfx_digests[tier] = files[flat_rel]
        else:
            raise IosMatrixError(f"iOS kit missing Metal graphics archive for {tier} ({metal_rel})")
    require(
        gfx_digests["dev"] != gfx_digests["ship"],
        "iOS kit aliases development and shipping Metal graphics archives",
    )

    if check_templates:
        base_root = _ROOT if repo_root is None else repo_root
        for key, rel_origin in _IOS_TEMPLATE_FILES:
            origin = base_root / rel_origin
            if origin.is_file():
                require(
                    files.get(key) == _sha_file(origin),
                    f"rebuild iOS kit after change to {rel_origin}",
                )
    return kit


def assets(folder: Path) -> dict[str, list[str]]:
    """Verify cooked V05 NBL1 asset blocks for one iOS content slot (p or q)."""
    require(folder.exists(), f"missing content slot directory {folder}")
    _check_plain(folder)
    catalog_path = folder / "catalog.json"
    _check_plain(catalog_path)
    catalog = _unique_json_loads(catalog_path.read_bytes(), str(catalog_path))
    require(isinstance(catalog.get("graph"), dict) and isinstance(catalog.get("assets"), dict),
            f"invalid catalog structure in {folder}")

    result: dict[str, list[str]] = {}
    for group_name in ("startup", "onDemand"):
        pack_path = folder / f"{group_name}.pack"
        require(pack_path.exists(), f"missing {pack_path}")
        _check_plain(pack_path)
        data = pack_path.read_bytes()
        require(len(data) >= 4 and data[:4] == b"NPK1", f"invalid NPK1 header in {pack_path}")
        guids = catalog["graph"].get(group_name)
        require(isinstance(guids, list), f"missing graph.{group_name} list in {catalog_path}")
        for guid in guids:
            require(isinstance(guid, str) and guid in catalog["assets"],
                    f"graph.{group_name} references unknown asset {guid!r} in {folder}")
            item = catalog["assets"][guid]
            require(isinstance(item, dict), f"invalid asset entry {guid!r} in {folder}")
            start, length = item.get("offset"), item.get("size")
            require(
                item.get("pack") == group_name
                and guid not in result
                and type(start) is int
                and type(length) is int
                and start >= 0
                and length > 0
                and start + length <= len(data),
                f"invalid V05 cooked block bounds for {guid} in {folder}",
            )
            block = data[start:start + length]
            require(
                block.startswith(b"NBL1") and _sha_bytes(block) == item.get("sha256"),
                f"wrong V05 cooked NBL1 block for {guid} in {folder}",
            )
            require(
                isinstance(item.get("key"), str) and isinstance(item.get("typeGuid"), str),
                f"missing key/typeGuid for {guid} in {folder}",
            )
            result[guid] = [item["key"], item["typeGuid"], item["sha256"]]
    require(bool(result) and result.keys() == catalog["assets"].keys(),
            f"incomplete V05 asset closure in {folder}")
    return {guid: result[guid] for guid in sorted(result)}


def check_libraries(profile: str, language: str, libraries: dict, installed: dict, *, halo: bool = True) -> None:
    """Require the exact iOS static SDK archive roles matching the selected profile."""
    require(profile in PROFILES, f"unsupported profile {profile!r}")
    require(language in LANGUAGES, f"unsupported language {language!r}")
    require(isinstance(libraries, dict), "receipt archives must be a JSON object")

    tier = "dev" if profile == "development" else "ship"
    metal_gfx = f"graphics/metal/{tier}/lib/libnova_graphics.a"
    flat_gfx = f"graphics/{tier}/lib/libnova_graphics.a"
    gfx_key = metal_gfx if ("sdk/" + metal_gfx) in installed else flat_gfx
    resources = "resources/ship" if profile == "shipping" and _has_shipping_resources(installed) else "resources"

    expected = {
        "runtime/lib/libnova_runtime.a",
        "language/lib/libnova_language.a",
        "world/lib/libnova_world.a",
        f"{resources}/lib/libnova_resources.a",
        f"{resources}/lib/libnova_world_resources.a",
        gfx_key,
    }
    if halo:
        expected.add("ship/lib/libnova_halo.a")
    require(
        libraries.keys() == expected,
        f"wrong iOS static archive set for metal/{profile}/{language}: {sorted(libraries.keys())}",
    )
    for name, digest in libraries.items():
        require(
            isinstance(digest, str) and _HEX64.fullmatch(digest) is not None
            and installed.get("sdk/" + name) == digest,
            f"iOS static archive differs from pinned kit SDK: {name}",
        )


def _check_tools_policy(tools: dict, language: str, label: str) -> None:
    require(isinstance(tools, dict), f"missing inputs.tools in {label}")
    require(tools.get("backend") == BACKEND, f"tools.backend must be 'metal' in {label}, got {tools.get('backend')!r}")
    for key in COMMON_NATIVE_TOOL_KEYS:
        val = tools.get(key)
        require(isinstance(val, str) and bool(val), f"missing tools.{key} in {label}")
    xcode_ver = _parse_version(tools["xcodeVersion"], f"{label} tools.xcodeVersion")
    require(
        xcode_ver >= (27, 0, 0),
        f"ADR-0031 requires Xcode >= 27.0 (Xcode 26 rejected) in {label}, got {tools['xcodeVersion']!r}",
    )
    sdk_name = tools.get("iosSdk")
    if sdk_name is not None:
        require(
            isinstance(sdk_name, str) and sdk_name == "iPhoneOS",
            f"ADR-0031 requires iPhoneOS device SDK in {label}, got {sdk_name!r}",
        )
    min_os = tools.get("minimumOS")
    if min_os is not None:
        require(
            isinstance(min_os, str) and _parse_version(min_os, f"{label} tools.minimumOS") == (15, 0, 0),
            f"ADR-0031 requires tools.minimumOS=='15.0' in {label}, got {min_os!r}",
        )
    triple = tools.get("targetTriple")
    if triple is not None:
        require(
            isinstance(triple, str) and "simulator" not in triple.lower() and triple == "arm64-apple-ios15.0",
            f"ADR-0031 requires tools.targetTriple=='arm64-apple-ios15.0' in {label}, got {triple!r}",
        )
    if language == "managed":
        for key in MANAGED_ONLY_TOOL_KEYS:
            val = tools.get(key)
            require(isinstance(val, str) and bool(val), f"managed iOS build missing tools.{key} in {label}")
        require(
            re.fullmatch(r"10\.0\.\d+", tools["dotnetSdk"]) is not None,
            f"managed iOS build requires .NET 10 SDK in {label}, got {tools['dotnetSdk']!r}",
        )
    else:
        for key in ALL_MANAGED_TOOL_KEYS:
            require(key not in tools, f"native no-VM iOS build must not record tools.{key} in {label}")


def inspect_ios_package(folder: Path, pin: str, kit_pin: str, kit: dict, project: dict) -> dict:
    """Audit one iOS arm64/Metal build against the pinned kit, project, and V05 content."""
    require(folder.exists(), f"missing iOS package folder: {folder}")
    _check_plain(folder)
    receipt = _read_pinned_json(folder / "receipt.json", pin, f"{folder}/receipt.json")

    try:
        offline_verdict = vi.verify_package(folder, pin)
    except vi.IosVerifyError as exc:
        raise IosMatrixError(f"iOS offline package verification failed at {folder}: {exc}") from exc

    profile = receipt["profile"]
    language = receipt["language"]
    require(receipt["backend"] == BACKEND and profile in PROFILES and language in LANGUAGES,
            f"invalid iOS variant {receipt.get('backend')}/{profile}/{language} at {folder}")

    inputs = receipt.get("inputs")
    require(isinstance(inputs, dict), f"receipt.json missing inputs object at {folder}")
    require(
        receipt["buildId"] == _sha_bytes(_canonical(inputs)),
        f"buildId does not match canonical sha256(inputs) at {folder}",
    )
    abi = inputs.get("abi")
    require(
        type(abi) is int and abi == ABI_BY_PROFILE[profile],
        f"invalid ABI {abi!r} for iOS {profile} build at {folder}",
    )
    require(
        inputs.get("target") == TARGET
        and inputs.get("profile") == profile
        and inputs.get("language") == language
        and inputs.get("kit") == kit_pin
        and inputs.get("sdkSha256") == kit["sdkSha256"]
        and inputs.get("languageBuildId") == kit["languageBuildId"]
        and receipt.get("sdkBuildId") == kit["languageBuildId"]
        and receipt.get("languageBuildId") == kit["languageBuildId"]
        and inputs.get("content") == receipt["content"],
        f"kit or application identity mismatch at {folder}",
    )
    _check_tools_policy(inputs.get("tools"), language, str(folder))

    # Verify project + kit sources + generated packages.hpp match disk src/
    expected_sources = {k[4:]: v for k, v in kit["files"].items() if k.startswith("src/")}
    for slot in ("p", "q"):
        slot_meta = receipt["content"][slot]
        require(
            isinstance(slot_meta.get("compatibility"), str) and _HEX64.fullmatch(slot_meta["compatibility"]) is not None,
            f"missing content.{slot}.compatibility in {folder}/receipt.json",
        )
    header = _packages_header(receipt["content"], abi)
    expected_sources["generated/packages.hpp"] = _sha_bytes(header.encode("ascii"))
    expected_sources.update({"project/" + key: value for key, value in project.items()})
    require(
        inputs.get("project") == project and inputs.get("sources") == expected_sources,
        f"project or kit sources mismatch in receipt inputs at {folder}",
    )
    _match_files(_collect_files(folder / "src"), expected_sources, f"{folder}/src")

    # Verify app/ directory files exactly match receipt["files"]
    _match_files(_collect_files(folder / "app"), receipt["files"], f"{folder}/app")
    if profile == "development":
        for slot in ("p", "q"):
            require(f"{slot}/sources.json" in receipt["files"],
                    f"development iOS package missing {slot}/sources.json in app/ at {folder}")
    else:
        for slot in ("p", "q"):
            require(f"{slot}/sources.json" not in receipt["files"],
                    f"shipping iOS package must not ship {slot}/sources.json at {folder}")

    # Verify link map inside work/
    map_rel = receipt.get("map")
    map_sha = receipt.get("mapSha256")
    require(isinstance(map_rel, str) and bool(map_rel) and isinstance(map_sha, str) and _HEX64.fullmatch(map_sha) is not None,
            f"missing map or mapSha256 in {folder}/receipt.json")
    _validate_rel_posix(map_rel, f"{folder}/receipt.json map")
    work_dir = folder / "work"
    _check_plain(work_dir)
    require(work_dir.is_dir(), f"missing work directory at {work_dir}")
    link_map = work_dir / map_rel
    require(link_map.exists(), f"missing link map at {link_map}")
    _check_plain(link_map)
    resolved_work = work_dir.resolve()
    resolved_map = link_map.resolve()
    require(
        resolved_map.is_relative_to(resolved_work)
        and link_map.stat().st_size > 0
        and _sha_file(link_map) == map_sha,
        f"link map mismatch or escape at {folder}",
    )
    if profile == "shipping":
        map_text = link_map.read_text(encoding="utf-8", errors="replace")
        for sym in _SHIPPING_FORBIDDEN_MAP_SYMBOLS:
            require(sym not in map_text, f"shipping link map {map_rel} leaked forbidden dev symbol {sym!r}")

    check_libraries(profile, language, receipt.get("archives"), kit["files"],
                    halo="sdk/ship/lib/libnova_halo.a" in kit["files"])

    # Verify V05 NBL1 cooked asset blocks in app/p and app/q
    blocks = {slot: assets(folder / "app" / slot) for slot in ("p", "q")}
    require(
        blocks["p"].keys() == blocks["q"].keys() and blocks["p"] != blocks["q"],
        f"no distinct V05 p/q asset replacement at {folder}",
    )

    vm_runtime = "none" if language == "native" else "dotnet_ios_aot_static"
    return {
        "target": TARGET,
        "backend": BACKEND,
        "profile": profile,
        "language": language,
        "receipt": pin,
        "buildId": receipt["buildId"],
        "kit": kit_pin,
        "tools": inputs["tools"],
        "content": receipt["content"],
        "assets": blocks,
        "files": receipt["files"],
        "archives": receipt["archives"],
        "package": offline_verdict["package"],
        "macho": offline_verdict["macho"],
        "infoPlist": offline_verdict["infoPlist"],
        "vmRuntime": vm_runtime,
        "staticOnly": True,
        "shippingIsolated": profile == "shipping",
    }


def group(rows: list[dict]) -> dict[str, dict]:
    """Validate completeness and cross-variant invariants across all 4 iOS Metal builds."""
    require(bool(rows), "empty iOS matrix")
    required = set(REQUIRED_VARIANTS)
    indexed: dict[tuple[str, str, str], dict] = {}
    contents_by_profile: dict[str, dict] = {}
    tools_by_language: dict[str, dict] = {}
    shared_native_tools: dict[str, str] | None = None
    first_kit = rows[0]["kit"]
    first_assets = rows[0]["assets"]

    for row in rows:
        require(row.get("target") == TARGET and row.get("backend") == BACKEND,
                f"non-iOS/Metal entry in iOS matrix: {row.get('target')}/{row.get('backend')}")
        key = (row["backend"], row["profile"], row["language"])
        require(key in required and key not in indexed, f"duplicate or unexpected iOS variant {key}")
        require(row["kit"] == first_kit, f"mixed iOS kit pin for {key}")
        require(row["assets"] == first_assets, f"cooked V05 p/q assets differ across iOS matrix at {key}")
        require(
            row["content"] == contents_by_profile.setdefault(row["profile"], row["content"]),
            f"different {row['profile']} content metadata for {key}",
        )

        tools = row["tools"]
        require(
            tools == tools_by_language.setdefault(row["language"], tools),
            f"different {row['language']} toolchain fingerprint for {key}",
        )
        native_subset = {k: v for k, v in tools.items() if k not in ALL_MANAGED_TOOL_KEYS}
        if shared_native_tools is None:
            shared_native_tools = native_subset
        else:
            require(native_subset == shared_native_tools, f"divergent native Xcode/iOS toolchain for {key}")

        expected_vm = "none" if row["language"] == "native" else "dotnet_ios_aot_static"
        require(row.get("vmRuntime") == expected_vm, f"wrong vmRuntime for {key}")
        require(row.get("shippingIsolated") is (row["profile"] == "shipping"), f"wrong shippingIsolated for {key}")
        require(row.get("staticOnly") is True, f"staticOnly must be true for {key}")
        indexed[key] = row

    missing = sorted(required - indexed.keys())
    require(not missing, f"missing iOS matrix builds {missing}")
    require(
        contents_by_profile["development"] != contents_by_profile["shipping"],
        "development and shipping iOS variants must not share identical content metadata",
    )

    for field in ("receipt", "buildId"):
        require(len({r[field] for r in rows}) == len(rows), f"reused {field} across iOS matrix")
    for pkg_field in ("sha256", "executableSha256"):
        require(
            len({r["package"][pkg_field] for r in rows}) == len(rows),
            f"reused package.{pkg_field} across iOS matrix",
        )

    return {"/".join((TARGET, *key)): indexed[key] for key in sorted(indexed)}


def scan_host_contract_readiness(repo_root: Path | None = None) -> dict:
    """Read-only inventory of checked-in iOS LIB host-contract files in the repository."""
    root = _ROOT if repo_root is None else repo_root
    present = []
    missing = []
    for rel in _HOST_CONTRACT_ARTIFACTS:
        p = root / rel
        if p.is_file():
            present.append({"path": rel, "sha256Prefix": _sha_file(p)[:16], "bytes": p.stat().st_size})
        else:
            missing.append(rel)
    return {
        "totalExpected": len(_HOST_CONTRACT_ARTIFACTS),
        "presentCount": len(present),
        "missing": missing,
        "files": present,
    }


def build_macos_handoff_checklist(
    matrix_report: dict | None = None,
    *,
    repo_root: Path | None = None,
) -> dict:
    """Aggregate an honest MAC-HANDOFF-REQUIRED checklist from matrix audit + repo readiness."""
    cells = []
    if matrix_report is not None:
        builds = matrix_report.get("builds", {})
        for key in sorted(builds):
            row = builds[key]
            cells.append({
                "cell": key,
                "profile": row["profile"],
                "language": row["language"],
                "entry": row["package"]["entry"],
                "format": row["package"]["format"],
                "buildId": row["buildId"],
                "receipt": row["receipt"],
                "packageSha256": row["package"]["sha256"],
                "executableSha256": row["package"]["executableSha256"],
                "minOS": row["infoPlist"]["minimumOSVersion"],
                "machoPlatform": row["macho"]["platform"],
                "vmRuntime": row["vmRuntime"],
                "staticOnly": row["staticOnly"],
                "shippingIsolated": row["shippingIsolated"],
                "offlineVerdict": "PASSED_OFFLINE_ONLY",
                "deviceExecution": "not_run",
            })

    return {
        "schema": HANDOFF_SCHEMA,
        "status": MAC_HANDOFF_STATUS,
        "offlineMatrixStatus": "PASSED_OFFLINE_ONLY" if len(cells) == len(REQUIRED_VARIANTS) else "PENDING_MAC_BUILD",
        "deviceExecution": "not_run",
        "releaseApproved": False,
        "adrBaseline": "ADR-0031",
        "hostRequirements": {
            "os": "macOS >= 26.6 (Apple Silicon arm64)",
            "xcode": ">= 27.0 (Xcode 26 and earlier rejected)",
            "sdk": "iPhoneOS >= 15.0 (iPhoneSimulator rejected)",
            "minimumOSVersion": "15.0",
            "gpuBackend": "metal (Apple3 feature set, MSL 2.4; OpenGLES/MoltenVK forbidden)",
            "managedWorkload": ".NET 10 net10.0-ios / ios-arm64 static AOT (managed variants only)",
        },
        "verifiedCells": len(cells),
        "expectedCells": len(REQUIRED_VARIANTS),
        "cells": cells,
        "hostContractReadiness": scan_host_contract_readiness(repo_root),
        "requiredMacSteps": list(_REQUIRED_MAC_STEPS),
        "openBlockers": list(_OPEN_BLOCKERS),
    }


def audit_ios_matrix(
    kit_folder: Path,
    kit_pin: str,
    packages: list[tuple[Path, str]],
    project: Path,
    *,
    check_templates: bool = True,
    repo_root: Path | None = None,
) -> dict:
    """Run the complete offline audit over 1 pinned iOS kit and 4 iOS Metal builds."""
    kit = kit_input(Path(kit_folder), kit_pin, check_templates=check_templates, repo_root=repo_root)
    project_files = _collect_files(Path(project))
    require(PROJECT_FILES <= project_files.keys()
            and all(name.endswith((".cs", ".cpp", ".h", ".hpp"))
                    and all(re.fullmatch(r"[\w.+ -]+", part) and not part.endswith((" ", "."))
                            for part in name.split("/")) for name in project_files),
            f"expected project sources including {sorted(PROJECT_FILES)}, got {sorted(project_files.keys())}")

    rows = [
        inspect_ios_package(Path(folder), pin, kit_pin, kit, project_files)
        for folder, pin in packages
    ]
    builds = group(rows)
    report = {
        "schema": MATRIX_SCHEMA,
        "status": "PASSED_OFFLINE_ONLY",
        "handoffStatus": MAC_HANDOFF_STATUS,
        "deviceExecution": "not_run",
        "releaseApproved": False,
        "target": TARGET,
        "backend": BACKEND,
        "kit": {
            "pin": kit_pin,
            "sdkSha256": kit["sdkSha256"],
            "languageBuildId": kit["languageBuildId"],
        },
        "project": project_files,
        "matrix": {
            "expected": len(REQUIRED_VARIANTS),
            "verified": len(builds),
            "backend": BACKEND,
            "profiles": list(PROFILES),
            "languages": list(LANGUAGES),
        },
        "builds": builds,
    }
    report["handoffChecklist"] = build_macos_handoff_checklist(report, repo_root=repo_root)
    return report


def archive(report: dict, packages: list[tuple[Path, str]], output: Path) -> dict:
    """Write deterministic verified deployment ZIPs (app/ + receipt.json only)."""
    sources = {pin: Path(folder) for folder, pin in packages}
    pending = output.with_name(output.name + ".pending")
    require(not os.path.lexists(output) and not os.path.lexists(pending),
            f"archive destination already exists: {output}")
    _check_plain(output.parent)
    require(output.parent.is_dir(), f"archive parent directory missing: {output.parent}")
    pending.mkdir()
    index = {}
    try:
        for key, row in report["builds"].items():
            source = sources[row["receipt"]]
            name = key.replace("/", "-") + ".zip"
            dest = pending / name
            entries = {"receipt.json": row["receipt"]}
            entries.update({"app/" + path: digest for path, digest in row["files"].items()})
            _match_files(_collect_files(source / "app"), row["files"], f"{source}/app")
            with zipfile.ZipFile(dest, "x") as zf:
                for rel in sorted(entries):
                    info = zipfile.ZipInfo(rel)
                    info.create_system = 3
                    info.external_attr = 0o100644 << 16
                    zf.writestr(info, (source / rel).read_bytes(), compress_type=zipfile.ZIP_DEFLATED)
            with zipfile.ZipFile(dest, "r") as zf:
                require(zf.namelist() == sorted(entries), f"unexpected archive entries in {dest}")
                for rel, expected_sha in entries.items():
                    require(_sha_bytes(zf.read(rel)) == expected_sha, f"archive entry digest drift: {rel}")
            index[key] = {"file": name, "sha256": _sha_file(dest), "size": dest.stat().st_size}
        pending.rename(output)
    except Exception:
        for child in pending.glob("*"):
            child.unlink(missing_ok=True)
        if pending.exists():
            pending.rmdir()
        raise
    return index


def _write_json_exclusive(path: Path, obj: dict) -> str:
    require(not os.path.lexists(path), f"output file already exists: {path}")
    _check_plain(path.parent)
    require(path.parent.is_dir(), f"output parent directory missing: {path.parent}")
    pending = path.with_suffix(path.suffix + ".pending")
    require(not os.path.lexists(pending), f"pending file already exists: {pending}")
    encoded = _canonical(obj) + b"\n"
    with pending.open("xb") as stream:
        stream.write(encoded)
    digest = _sha_bytes(encoded)
    require(_sha_file(pending) == digest, f"short write to {pending}")
    pending.rename(path)
    return digest


def _check_output_disjoint(out_path: Path, input_roots: list[Path]) -> None:
    resolved_out = out_path.parent.resolve() / out_path.name
    for root in input_roots:
        resolved_root = root.resolve()
        require(not resolved_out.is_relative_to(resolved_root),
                f"output path {out_path} must not be inside input directory {root}")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--handoff-only", action="store_true",
                        help="emit a pre-Mac handoff readiness checklist without requiring 4 built iOS packages")
    parser.add_argument("--kit", nargs=2, metavar=("FOLDER", "KIT_PIN"))
    parser.add_argument("--app", action="append", nargs=2, metavar=("PACKAGE", "RECEIPT_PIN"))
    parser.add_argument("--project", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--archive", type=Path, help="write verified deployment ZIPs to a new directory")
    parser.add_argument("--handoff-out", type=Path, help="optional standalone path for the macOS handoff checklist JSON")
    parser.add_argument("--repo-root", type=Path, help="override repository root for host-contract readiness scan")
    parser.add_argument("--skip-template-check", action="store_true",
                        help="skip comparing kit templates against workspace files")
    args = parser.parse_args(argv)

    try:
        if args.repo_root is not None:
            _check_plain(args.repo_root)
        repo_root = args.repo_root.resolve() if args.repo_root is not None else None

        if args.handoff_only:
            checklist = build_macos_handoff_checklist(None, repo_root=repo_root)
            digest = _write_json_exclusive(args.out, checklist)
            print(json.dumps({
                "status": checklist["status"],
                "offlineMatrixStatus": checklist["offlineMatrixStatus"],
                "deviceExecution": checklist["deviceExecution"],
                "report": str(args.out),
                "sha256": digest,
            }, sort_keys=True))
            return 0

        require(args.kit is not None and args.project is not None and bool(args.app),
                "require --kit, --project, and 4 --app arguments (or pass --handoff-only)")
        input_roots = [args.project, Path(args.kit[0]), *(Path(folder) for folder, _ in args.app)]
        for root in input_roots:
            _check_plain(root)
        for out_target in (args.out, args.archive, args.handoff_out):
            if out_target is not None:
                require(not os.path.lexists(out_target), f"output already exists: {out_target}")
                _check_output_disjoint(out_target, input_roots)

        packages = [(Path(folder), pin) for folder, pin in args.app]
        report = audit_ios_matrix(
            Path(args.kit[0]),
            args.kit[1],
            packages,
            args.project,
            check_templates=not args.skip_template_check,
            repo_root=repo_root,
        )
        if args.archive is not None:
            report["archives"] = archive(report, packages, args.archive)
        if args.handoff_out is not None:
            _write_json_exclusive(args.handoff_out, report["handoffChecklist"])
        digest = _write_json_exclusive(args.out, report)
        print(json.dumps({
            "status": report["status"],
            "handoffStatus": report["handoffStatus"],
            "deviceExecution": report["deviceExecution"],
            "verified": report["matrix"]["verified"],
            "report": str(args.out),
            "sha256": digest,
        }, sort_keys=True))
        return 0
    except IosMatrixError as exc:
        print(f"iOS matrix audit failed: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
