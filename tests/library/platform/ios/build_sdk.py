"""Cross-compile and install the full iOS arm64 (Metal) Nova library SDK.

Mirrors tests/library/platform/android/build_sdk.py for Apple Silicon macOS
hosts with Xcode 27+ and the iPhoneOS device SDK per ADR-0031 and SPEC-010
(LBSHIP-02).

Installs Runtime, Modules, optional Halo (ship), Language (platform=ios), World,
Resources/WorldResources, and Graphics (Metal dev/ship) into a fresh
out-of-repo directory and writes a pinned sdk.json manifest compatible with
tools/project_builder/nova_platform.py export --target ios.

HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED:
Non-macOS and non-Apple-Silicon hosts fail closed immediately with a
MAC-HANDOFF-REQUIRED diagnostic. Pure-Python plan generation and offline
sdk.json verification (--verify-only) remain runnable on any host.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform as py_platform
import re
import shutil
import stat
import subprocess
import sys
from typing import Callable

ROOT = Path(__file__).resolve().parents[4]

MAC_HANDOFF_TAG = "MAC-HANDOFF-REQUIRED"
IOS_MIN_VERSION = (15, 0, 0)
IOS_MIN_VERSION_STR = "15.0"
XCODE_MIN_VERSION = (27, 0, 0)
MSL_MIN_VERSION_STR = "2.4"
TARGET_TRIPLE_PREFIX = "arm64-apple-ios"

EXPECTED_BASE_SDK_ARCHIVES = (
    "runtime/lib/libnova_runtime.a",
    "modules/lib/libnova_services.a",
    "ship/lib/libnova_halo.a",
    "language/lib/libnova_language.a",
    "world/lib/libnova_world.a",
    "resources/lib/libnova_resources.a",
    "resources/lib/libnova_world_resources.a",
    "graphics/metal/dev/lib/libnova_graphics.a",
    "graphics/metal/ship/lib/libnova_graphics.a",
)

EXPECTED_RESOURCES_SHIP_ARCHIVES = (
    "resources/ship/lib/libnova_resources.a",
    "resources/ship/lib/libnova_world_resources.a",
)

EXPECTED_SDK_ARCHIVES = EXPECTED_BASE_SDK_ARCHIVES + EXPECTED_RESOURCES_SHIP_ARCHIVES

REQUIRED_BASE_SDK_METADATA = (
    "runtime/lib/cmake/NovaRuntime/NovaRuntimeConfig.cmake",
    "modules/lib/cmake/NovaModules/NovaModulesConfig.cmake",
    "ship/lib/cmake/NovaHalo/NovaHaloConfig.cmake",
    "language/lib/cmake/NovaLanguage/NovaLanguageConfig.cmake",
    "language/share/NovaLanguage/manifest.json",
    "language/share/NovaLanguage/Nova.Language.cs",
    "language/share/NovaLanguage/Nova.Language.g.cs",
    "world/lib/cmake/NovaWorld/NovaWorldConfig.cmake",
    "resources/lib/cmake/NovaResources/NovaResourcesConfig.cmake",
    "graphics/metal/dev/lib/cmake/NovaGraphics/NovaGraphicsConfig.cmake",
    "graphics/metal/ship/lib/cmake/NovaGraphics/NovaGraphicsConfig.cmake",
)

REQUIRED_RESOURCES_SHIP_METADATA = (
    "resources/ship/lib/cmake/NovaResources/NovaResourcesConfig.cmake",
)

REQUIRED_SDK_METADATA = REQUIRED_BASE_SDK_METADATA + REQUIRED_RESOURCES_SHIP_METADATA

FORBIDDEN_SDK_SUFFIXES = (
    ".dylib",
    ".so",
    ".dll",
    ".framework",
)

FORBIDDEN_SDK_FILENAMES = (
    "graphics_test.hpp",
    "graphics_trace.hpp",
    "sources.json",
)

SCRUBBED_ENV_KEYS = (
    "CMAKE_PREFIX_PATH",
    "CMAKE_TOOLCHAIN_FILE",
    "CFLAGS",
    "CXXFLAGS",
    "OBJCFLAGS",
    "OBJCXXFLAGS",
    "LDFLAGS",
    "SDKROOT",
    "IPHONEOS_DEPLOYMENT_TARGET",
)

_HEX64_RE = re.compile(r"^[0-9a-f]{64}$")
_VERSION_RE = re.compile(r"^[1-9]\d{0,4}\.(?:0|[1-9]\d{0,2})(?:\.(?:0|[1-9]\d{0,2}))?$", re.ASCII)
_XCODE_VER_RE = re.compile(
    r"^(?:Xcode\s+)?([1-9]\d{0,4}\.(?:0|[1-9]\d{0,2})(?:\.(?:0|[1-9]\d{0,2}))?)$",
    re.ASCII,
)
_BUILD_ID_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]*$", re.ASCII)
_IPHONEOS_SDK_RE = re.compile(r"(?:^|/)iPhoneOS[^/]*\.sdk$")


class IosSdkHostError(RuntimeError):
    """Raised when the host OS, CPU arch, or Xcode 27+ toolchain cannot build iOS arm64."""


class IosSdkValidationError(ValueError):
    """Raised when inputs, paths, SDK contents, or manifests violate ADR-0031 / LIB contracts."""


def _require(ok: bool, message: str) -> None:
    if not ok:
        raise IosSdkValidationError(message)


def _profile_files(paths: tuple[str, ...], no_halo: bool) -> tuple[str, ...]:
    # Only the top-level ship prefix contains the sample. Shipping resources and graphics stay.
    return tuple(p for p in paths if not (no_halo and p.startswith("ship/")))


def _sha_file(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def _canonical_json_bytes(obj: object) -> bytes:
    return (json.dumps(obj, allow_nan=False, sort_keys=True, separators=(",", ":")) + "\n").encode("utf-8")


def _load_strict_json(raw: bytes, label: str) -> dict:
    def unique_pairs(pairs: list[tuple[str, object]]) -> dict:
        out: dict = {}
        for k, v in pairs:
            if k in out:
                raise IosSdkValidationError(f"duplicate JSON key {k!r} in {label}")
            out[k] = v
        return out

    def reject_constant(token: str) -> None:
        raise IosSdkValidationError(f"non-finite JSON constant {token!r} in {label}")

    try:
        parsed = json.loads(
            raw.decode("utf-8"),
            object_pairs_hook=unique_pairs,
            parse_constant=reject_constant,
        )
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise IosSdkValidationError(f"invalid JSON in {label}: {exc}") from exc
    _require(isinstance(parsed, dict), f"expected JSON object in {label}")
    return parsed


def _check_plain(path: Path) -> None:
    """Reject symlinks and Windows reparse points BEFORE resolving."""
    try:
        attrs = path.lstat()
    except OSError as exc:
        raise IosSdkValidationError(f"cannot stat path {path}: {exc}") from exc
    is_reparse = bool(getattr(attrs, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0))
    _require(not stat.S_ISLNK(attrs.st_mode) and not is_reparse, f"symlink or reparse point rejected: {path}")
    _require(stat.S_ISDIR(attrs.st_mode) or stat.S_ISREG(attrs.st_mode), f"unexpected filesystem entry: {path}")


def _check_ancestors_plain(path: Path) -> None:
    """Reject symlinks/reparse points on any existing ancestor of path."""
    abs_path = Path(os.path.abspath(str(path)))
    for candidate in (abs_path, *abs_path.parents):
        if os.path.lexists(candidate):
            _check_plain(candidate)


def parse_version_tuple(value: str) -> tuple[int, int, int]:
    """Parse strict major.minor[.patch] version into an NVSH/Mach-O 3-tuple."""
    _require(
        isinstance(value, str) and _VERSION_RE.fullmatch(value.strip()) is not None,
        f"version must be major.minor or major.minor.patch, got {value!r}",
    )
    parts = [int(x) for x in (value.strip().split(".") + ["0"])[:3]]
    major, minor, patch = parts
    _require(major <= 65535 and minor <= 255 and patch <= 255, f"version out of range: {value!r}")
    return major, minor, patch


def validate_min_os(min_os: str) -> str:
    """Enforce ADR-0031 iOS/iPadOS 15.0+ deployment baseline."""
    _require(isinstance(min_os, str), f"expected iOS deployment version string, got {min_os!r}")
    cleaned = min_os.strip()
    parsed = parse_version_tuple(cleaned)
    _require(
        parsed >= IOS_MIN_VERSION,
        f"ADR-0031 rejects iOS/iPadOS deployment target below {IOS_MIN_VERSION_STR} (got {min_os!r})",
    )
    return cleaned


def parse_xcode_version(value: str) -> tuple[str, tuple[int, int, int]]:
    """Enforce ADR-0031 Xcode 27.0+ baseline (rejects Xcode 26 and earlier)."""
    _require(isinstance(value, str), f"expected Xcode version string >= 27.0, got {value!r}")
    match = _XCODE_VER_RE.fullmatch(value.strip())
    _require(match is not None, f"invalid Xcode version: {value!r}")
    normalized = match.group(1)
    parsed = parse_version_tuple(normalized)
    if parsed < XCODE_MIN_VERSION:
        raise IosSdkHostError(
            f"{MAC_HANDOFF_TAG}: ADR-0031 requires Xcode 27.0 or later "
            f"(Xcode 26 and earlier rejected), got {value!r}"
        )
    return normalized, parsed


def parse_xcodebuild_version_output(text: str) -> tuple[str, tuple[int, int, int], str]:
    """Parse `xcodebuild -version` output and enforce Xcode 27.0+."""
    lines = [line.strip() for line in text.splitlines() if line.strip()]
    _require(
        len(lines) >= 2 and lines[0].startswith("Xcode ") and lines[1].startswith("Build version "),
        f"unexpected xcodebuild -version output: {lines!r}",
    )
    ver_str, ver_tuple = parse_xcode_version(lines[0])
    build = lines[1][len("Build version "):].strip()
    _require(_BUILD_ID_RE.fullmatch(build) is not None, f"invalid Xcode build identifier: {build!r}")
    return ver_str, ver_tuple, build


def require_macos_host(*, host_platform: str | None = None, host_arch: str | None = None) -> dict[str, str]:
    """Fail closed with MAC-HANDOFF-REQUIRED when not running on Apple Silicon macOS."""
    plat = sys.platform if host_platform is None else host_platform
    arch = py_platform.machine().lower() if host_arch is None else host_arch.lower()
    if plat != "darwin":
        raise IosSdkHostError(
            f"{MAC_HANDOFF_TAG}: iOS arm64/Metal SDK build requires Apple Silicon macOS "
            f"(macOS 26.6+) with Xcode 27+ and iPhoneOS SDK (current host: {plat}/{arch}). "
            f"See ci/library/ios/README.md for the Mac handoff runbook."
        )
    if arch not in ("arm64", "aarch64"):
        raise IosSdkHostError(
            f"{MAC_HANDOFF_TAG}: ADR-0031 requires an Apple Silicon (arm64) Mac host for Xcode 27+ "
            f"(current arch: {arch}). See ci/library/ios/README.md for the Mac handoff runbook."
        )
    return {"platform": plat, "arch": arch}


def validate_iphoneos_sdk_path(sdk_path_str: str, *, check_exists: bool = True) -> Path:
    """Reject empty or Simulator SDK paths; require an iPhoneOS device SDK."""
    _require(isinstance(sdk_path_str, str) and bool(sdk_path_str.strip()), "empty iPhoneOS SDK path")
    cleaned = sdk_path_str.strip().replace("\\", "/")
    _require(
        "simulator" not in cleaned.lower(),
        f"ADR-0031 requires iPhoneOS device SDK (Simulator rejected): {sdk_path_str!r}",
    )
    _require(
        _IPHONEOS_SDK_RE.search(cleaned) is not None,
        f"expected iPhoneOS*.sdk path, got {sdk_path_str!r}",
    )
    sdk_path = Path(sdk_path_str.strip())
    if check_exists:
        _require(sdk_path.is_dir(), f"iPhoneOS SDK directory not found: {sdk_path}")
    return sdk_path


def resolve_developer_dir(xcode: Path | None) -> Path | None:
    """Resolve an optional --xcode path to its Contents/Developer directory."""
    if xcode is None:
        return None
    _check_ancestors_plain(xcode)
    resolved = xcode.resolve(strict=True)
    dev_dir = resolved / "Contents/Developer" if (resolved / "Contents/Developer").is_dir() else resolved
    _require(dev_dir.is_dir(), f"invalid Xcode developer directory: {xcode}")
    return dev_dir


def _scrub_env(base_env: dict[str, str], developer_dir: Path | None = None) -> dict[str, str]:
    env = dict(base_env)
    for key in SCRUBBED_ENV_KEYS:
        env.pop(key, None)
    if developer_dir is not None:
        env["DEVELOPER_DIR"] = str(developer_dir)
    return env


def _default_runner(work: Path, label: str, cmd: list[str], env: dict[str, str]) -> str:
    log = work / f"{label}.log"
    with log.open("xb") as out:
        proc = subprocess.run(cmd, cwd=work, env=env, stdout=out, stderr=subprocess.STDOUT)
    with (work / "commands.jsonl").open("a", encoding="utf-8") as stream:
        stream.write(json.dumps({
            "argv": cmd,
            "cwd": str(work),
            "log": log.name,
            "returncode": proc.returncode,
        }) + "\n")
    if proc.returncode != 0:
        tail = log.read_text(encoding="utf-8-sig", errors="replace").splitlines()[-40:]
        raise RuntimeError(f"{label} exited {proc.returncode} (see {log}):\n" + "\n".join(tail))
    return log.read_text(encoding="utf-8-sig", errors="replace")


def probe_xcode_toolchain(
    work: Path,
    env: dict[str, str],
    *,
    xcode: Path | None = None,
    min_os: str = IOS_MIN_VERSION_STR,
    host_platform: str | None = None,
    host_arch: str | None = None,
    runner: Callable[[Path, str, list[str], dict[str, str]], str] | None = None,
    which: Callable[[str, str | None], str | None] | None = None,
    check_sdk_exists: bool = True,
) -> dict:
    """Validate Apple Silicon macOS host, Xcode 27+, iPhoneOS SDK (>=15.0), and tools."""
    host = require_macos_host(host_platform=host_platform, host_arch=host_arch)
    min_os_clean = validate_min_os(min_os)
    dev_dir = resolve_developer_dir(xcode)
    probe_env = _scrub_env(env, developer_dir=dev_dir)
    run_cmd = runner or _default_runner
    find_exec = which or (lambda name, path: shutil.which(name, path=path))

    resolved_host_tools: dict[str, str] = {}
    for tool in ("xcodebuild", "xcrun", "cmake", "ninja"):
        found = find_exec(tool, probe_env.get("PATH"))
        if not found:
            raise IosSdkHostError(
                f"{MAC_HANDOFF_TAG}: missing required macOS/Xcode build tool {tool!r}"
            )
        resolved_host_tools[tool] = found

    xcode_out = run_cmd(work, "xcode-version", [resolved_host_tools["xcodebuild"], "-version"], probe_env)
    xcode_ver, _xcode_tuple, xcode_build = parse_xcodebuild_version_output(xcode_out)

    sdk_path_out = run_cmd(
        work,
        "ios-sdk-path",
        [resolved_host_tools["xcrun"], "--sdk", "iphoneos", "--show-sdk-path"],
        probe_env,
    ).strip()
    sdk_path = validate_iphoneos_sdk_path(sdk_path_out, check_exists=check_sdk_exists)

    sdk_ver = run_cmd(
        work,
        "ios-sdk-version",
        [resolved_host_tools["xcrun"], "--sdk", "iphoneos", "--show-sdk-version"],
        probe_env,
    ).strip()
    _require(
        parse_version_tuple(sdk_ver) >= parse_version_tuple(min_os_clean),
        f"iPhoneOS SDK version {sdk_ver!r} is below requested deployment target {min_os_clean}",
    )

    sdk_build = run_cmd(
        work,
        "ios-sdk-build",
        [resolved_host_tools["xcrun"], "--sdk", "iphoneos", "--show-sdk-build-version"],
        probe_env,
    ).strip()
    _require(_BUILD_ID_RE.fullmatch(sdk_build) is not None, f"invalid iPhoneOS SDK build: {sdk_build!r}")

    sdk_tools: dict[str, str] = {}
    for tool in ("clang++", "libtool", "metal", "metallib"):
        tool_out = run_cmd(
            work,
            f"xcrun-find-{tool.replace('+', 'p')}",
            [resolved_host_tools["xcrun"], "--sdk", "iphoneos", "--find", tool],
            probe_env,
        ).strip()
        _require(bool(tool_out), f"xcrun returned empty path for iphoneos tool {tool!r}")
        if check_sdk_exists:
            _require(Path(tool_out).is_file(), f"missing Xcode iphoneos tool {tool}: {tool_out!r}")
        sdk_tools[tool] = tool_out

    return {
        "host": host,
        "xcodeVersion": xcode_ver,
        "xcodeBuild": xcode_build,
        "sdkPath": str(sdk_path),
        "sdkVersion": sdk_ver,
        "sdkBuild": sdk_build,
        "minimumOS": min_os_clean,
        "msl": MSL_MIN_VERSION_STR,
        "targetTriple": f"{TARGET_TRIPLE_PREFIX}{min_os_clean}",
        "developerDir": str(dev_dir) if dev_dir is not None else probe_env.get("DEVELOPER_DIR"),
        "hostTools": resolved_host_tools,
        "sdkTools": sdk_tools,
    }


def plan_sdk_steps(
    *,
    repo_root: Path,
    sdk: Path,
    sysroot: Path | str,
    min_os: str = IOS_MIN_VERSION_STR,
    xcode_version: str = "27.0",
    python_exe: str | None = None,
    no_halo: bool = False,
) -> list[dict]:
    """Return the deterministic CMake install plan for the iOS arm64 Metal SDK."""
    min_os_clean = validate_min_os(min_os)
    xcode_ver_norm, _ = parse_xcode_version(xcode_version)
    sysroot_str = str(sysroot).replace("\\", "/")
    _require(
        "simulator" not in sysroot_str.lower(),
        f"ADR-0031 forbids Simulator sysroot in SDK build plan: {sysroot_str!r}",
    )

    py_bin = python_exe or sys.executable
    common_cmake = [
        "-DCMAKE_SYSTEM_NAME=iOS",
        "-DCMAKE_OSX_ARCHITECTURES=arm64",
        f"-DCMAKE_OSX_SYSROOT={sysroot_str}",
        f"-DCMAKE_OSX_DEPLOYMENT_TARGET={min_os_clean}",
        "-DCMAKE_BUILD_TYPE=Release",
        "-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY",
        "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
        "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF",
        f"-DNOVA_XCODE_VERSION={xcode_ver_norm}",
        f"-DPython3_EXECUTABLE={py_bin}",
    ]

    runtime_dir = sdk / "runtime"
    modules_dir = sdk / "modules"
    ship_dir = sdk / "ship"
    language_dir = sdk / "language"
    world_dir = sdk / "world"
    resources_dir = sdk / "resources"
    resources_ship_dir = sdk / "resources/ship"

    common_gfx = [
        f"-DNovaRuntime_DIR={(runtime_dir / 'lib/cmake/NovaRuntime').as_posix()}",
        f"-DNovaWorld_DIR={(world_dir / 'lib/cmake/NovaWorld').as_posix()}",
        "-DNOVA_GRAPHICS_TESTS=OFF",
        "-DNOVA_GRAPHICS_TRACE=OFF",
        "-DNOVA_GRAPHICS_METAL=ON",
    ]

    steps = [
        {
            "name": "runtime",
            "source": repo_root / "cmake/library",
            "prefix": runtime_dir,
            "cmakeArgs": [*common_cmake],
        },
        {
            "name": "modules",
            "source": repo_root / "engine/extension/package",
            "prefix": modules_dir,
            "cmakeArgs": [
                *common_cmake,
                f"-DNovaRuntime_DIR={(runtime_dir / 'lib/cmake/NovaRuntime').as_posix()}",
            ],
        },
        {
            "name": "halo",
            "source": repo_root / "tests/library/metadata",
            "prefix": ship_dir,
            "cmakeArgs": [
                *common_cmake,
                "-DNOVA_HALO_DEVELOPMENT=OFF",
                f"-DNovaModules_DIR={(modules_dir / 'lib/cmake/NovaModules').as_posix()}",
            ],
        },
        {
            "name": "language",
            "source": repo_root / "engine/scripting/language",
            "prefix": language_dir,
            "cmakeArgs": [
                *common_cmake,
                f"-DNovaRuntime_DIR={(runtime_dir / 'lib/cmake/NovaRuntime').as_posix()}",
                "-DNOVA_LANGUAGE_HALO=OFF" if no_halo else
                f"-DNovaHalo_DIR={(ship_dir / 'lib/cmake/NovaHalo').as_posix()}",
            ],
        },
        {
            "name": "world",
            "source": repo_root / "engine/scene/library",
            "prefix": world_dir,
            "cmakeArgs": [
                *common_cmake,
                f"-DNovaRuntime_DIR={(runtime_dir / 'lib/cmake/NovaRuntime').as_posix()}",
                f"-DNovaModules_DIR={(modules_dir / 'lib/cmake/NovaModules').as_posix()}",
            ],
        },
        {
            "name": "resources",
            "source": repo_root / "engine/asset/library",
            "prefix": resources_dir,
            "cmakeArgs": [
                *common_cmake,
                "-DNOVA_RESOURCES_WORLD=ON",
                "-DNOVA_RESOURCES_SHIPPING_STRIP=OFF",
                f"-DNovaRuntime_DIR={(runtime_dir / 'lib/cmake/NovaRuntime').as_posix()}",
                f"-DNovaWorld_DIR={(world_dir / 'lib/cmake/NovaWorld').as_posix()}",
            ],
        },
        {
            "name": "resources-ship",
            "source": repo_root / "engine/asset/library",
            "prefix": resources_ship_dir,
            "cmakeArgs": [
                *common_cmake,
                "-DNOVA_RESOURCES_WORLD=ON",
                "-DNOVA_RESOURCES_SHIPPING_STRIP=ON",
                f"-DNovaRuntime_DIR={(runtime_dir / 'lib/cmake/NovaRuntime').as_posix()}",
                f"-DNovaWorld_DIR={(world_dir / 'lib/cmake/NovaWorld').as_posix()}",
            ],
        },
        {
            "name": "graphics-metal-dev",
            "source": repo_root / "engine/rendering/library",
            "prefix": sdk / "graphics/metal/dev",
            "cmakeArgs": [
                *common_cmake,
                *common_gfx,
                f"-DNovaResources_DIR={(resources_dir / 'lib/cmake/NovaResources').as_posix()}",
                "-DNOVA_SHIPPING=OFF",
            ],
        },
        {
            "name": "graphics-metal-ship",
            "source": repo_root / "engine/rendering/library",
            "prefix": sdk / "graphics/metal/ship",
            "cmakeArgs": [
                *common_cmake,
                *common_gfx,
                f"-DNovaResources_DIR={(resources_ship_dir / 'lib/cmake/NovaResources').as_posix()}",
                "-DNOVA_SHIPPING=ON",
            ],
        },
    ]
    return [step for step in steps if not no_halo or step["name"] != "halo"]


def inventory_sdk(sdk: Path) -> dict[str, str]:
    """Hash every regular file in sdk/ with strict symlink, case-collision, and static-only checks."""
    _check_plain(sdk)
    _require(sdk.is_dir(), f"missing SDK directory: {sdk}")
    result: dict[str, str] = {}

    def walk(directory: Path) -> None:
        for entry in sorted(directory.iterdir()):
            _check_plain(entry)
            rel = entry.relative_to(sdk).as_posix()
            rel_lower = rel.lower()
            if entry.is_dir():
                _require(
                    not rel_lower.endswith(".framework"),
                    f"dynamic framework forbidden in static iOS SDK: {rel}",
                )
                walk(entry)
                continue
            _require(
                not any(rel_lower.endswith(sfx) for sfx in FORBIDDEN_SDK_SUFFIXES),
                f"dynamic binary forbidden in static iOS SDK: {rel}",
            )
            _require(
                entry.name.lower() not in FORBIDDEN_SDK_FILENAMES,
                f"forbidden test/trace/source-map artifact in installed iOS SDK: {rel}",
            )
            result[rel] = _sha_file(entry)

    walk(sdk)
    _require(len({k.casefold() for k in result}) == len(result), f"case-colliding paths in {sdk}")
    return result


def verify_installed_sdk(
    sdk: Path,
    *,
    files: dict[str, str] | None = None,
    require_resources_ship: bool = False,
    no_halo: bool = False,
) -> dict:
    """Verify static archives, CMake config files, and iOS NovaLanguage manifest.json."""
    actual = inventory_sdk(sdk) if files is None else files
    for archive in _profile_files(EXPECTED_BASE_SDK_ARCHIVES, no_halo):
        _require(archive in actual, f"missing required iOS SDK static archive: {archive}")
        _require((sdk / archive).stat().st_size > 0, f"empty iOS SDK static archive: {archive}")
    for meta in _profile_files(REQUIRED_BASE_SDK_METADATA, no_halo):
        _require(meta in actual, f"missing required iOS SDK metadata file: {meta}")

    has_resources_ship_entries = any(k.startswith("resources/ship/") for k in actual)
    check_resources_ship = no_halo or require_resources_ship or has_resources_ship_entries
    if check_resources_ship:
        for archive in EXPECTED_RESOURCES_SHIP_ARCHIVES:
            _require(archive in actual, f"missing required iOS SDK shipping resources archive: {archive}")
            _require((sdk / archive).stat().st_size > 0, f"empty iOS SDK shipping resources archive: {archive}")
        for meta in REQUIRED_RESOURCES_SHIP_METADATA:
            _require(meta in actual, f"missing required iOS SDK shipping resources metadata: {meta}")

    lang_manifest_path = sdk / "language/share/NovaLanguage/manifest.json"
    manifest = _load_strict_json(lang_manifest_path.read_bytes(), "language/share/NovaLanguage/manifest.json")
    _require(
        manifest.get("platform") == "ios"
        and type(manifest.get("abiVersion")) is int
        and manifest.get("abiVersion") == 1
        and manifest.get("callConvention") == "cdecl"
        and isinstance(manifest.get("buildId"), str)
        and _HEX64_RE.fullmatch(manifest["buildId"]) is not None,
        f"incompatible iOS NovaLanguage manifest.json: {manifest!r}",
    )
    if no_halo:
        _require(not any(path.startswith("ship/") for path in actual), "unexpected Halo package")
        functions = manifest.get("functions")
        api = functions.get("Api") if isinstance(functions, dict) else None
        _require(manifest.get("runtimeVersion") == 2 and "haloVersion" not in manifest
                 and isinstance(api, dict) and api and not any(key.startswith("halo") for key in api),
                 "expected a NovaLanguage manifest without Halo")
        for name in ("Nova.Game.cs", "Nova.Game.cpp", "Nova.UI.cs", "Nova.Vfx.cs", "Nova.Spatial.cs"):
            _require("language/share/NovaLanguage/" + name in actual, f"missing game SDK file: {name}")
    archives = EXPECTED_SDK_ARCHIVES if check_resources_ship else EXPECTED_BASE_SDK_ARCHIVES
    return {
        "languageBuildId": manifest["buildId"],
        "archiveCount": len(_profile_files(archives, no_halo)),
        "fileCount": len(actual),
        "resourcesShip": check_resources_ship,
    }


def _atomic_write_bytes(path: Path, data: bytes) -> str:
    pending = path.with_suffix(path.suffix + ".pending")
    with pending.open("xb") as stream:
        stream.write(data)
    digest = hashlib.sha256(data).hexdigest()
    _require(_sha_file(pending) == digest, f"short write while sealing {path.name}")
    pending.rename(path)
    return digest


def verify_sdk_package(out_dir: Path, pin: str, *, require_resources_ship: bool = False, no_halo: bool = False) -> dict:
    """Offline-verify an installed iOS SDK directory against its pinned sdk.json SHA-256."""
    _require(isinstance(pin, str) and _HEX64_RE.fullmatch(pin) is not None, f"invalid sdkPin: {pin!r}")
    _check_ancestors_plain(out_dir)
    out_resolved = out_dir.resolve(strict=True)
    sdk_dir = out_resolved / "sdk"
    manifest_path = out_resolved / "sdk.json"
    _check_plain(manifest_path)
    raw = manifest_path.read_bytes()
    actual_pin = hashlib.sha256(raw).hexdigest()
    _require(actual_pin == pin, f"sdk.json digest mismatch: expected {pin}, got {actual_pin}")
    expected_files = _load_strict_json(raw, "sdk.json")
    for k, v in expected_files.items():
        _require(
            isinstance(k, str) and isinstance(v, str) and _HEX64_RE.fullmatch(v) is not None,
            f"invalid sdk.json entry {k!r}: {v!r}",
        )
    actual_files = inventory_sdk(sdk_dir)
    if actual_files != expected_files:
        bad = sorted(k for k in actual_files.keys() | expected_files.keys() if actual_files.get(k) != expected_files.get(k))
        raise IosSdkValidationError(f"sdk/ contents disagree with sdk.json: {bad[:5]}")
    summary = verify_installed_sdk(sdk_dir, files=actual_files, require_resources_ship=require_resources_ship,
                                   no_halo=no_halo)
    return {
        "schema": "nova.platform.ios.sdk_verify.v1",
        "status": "PASSED_OFFLINE_ONLY",
        "sdk": str(sdk_dir),
        "sdkJson": str(manifest_path),
        "sdkPin": pin,
        "files": len(actual_files),
        "languageBuildId": summary["languageBuildId"],
        "resourcesShip": summary["resourcesShip"],
    }


def _cmake_install(
    work: Path,
    step: dict,
    *,
    jobs: int,
    env: dict[str, str],
    cmake_exe: str,
    runner: Callable[[Path, str, list[str], dict[str, str]], str],
) -> None:
    name = step["name"]
    bdir = work / f"build-{name}"
    bdir.mkdir(parents=True)
    runner(
        work,
        f"{name}-cfg",
        [
            cmake_exe,
            "-G",
            "Ninja",
            "-S",
            str(step["source"]),
            "-B",
            str(bdir),
            f"-DCMAKE_INSTALL_PREFIX={step['prefix']}",
            *step["cmakeArgs"],
        ],
        env,
    )
    runner(work, f"{name}-build", [cmake_exe, "--build", str(bdir), "--parallel", str(jobs)], env)
    runner(work, f"{name}-install", [cmake_exe, "--install", str(bdir)], env)


def build_ios_sdk(
    *,
    out: Path,
    no_halo: bool = False,
    jobs: int = 4,
    xcode: Path | None = None,
    min_os: str = IOS_MIN_VERSION_STR,
    repo_root: Path = ROOT,
    host_platform: str | None = None,
    host_arch: str | None = None,
    runner: Callable[[Path, str, list[str], dict[str, str]], str] | None = None,
    which: Callable[[str, str | None], str | None] | None = None,
    check_sdk_exists: bool = True,
) -> dict:
    """Build and install the full iOS arm64 Metal SDK and emit a pinned sdk.json."""
    _require(type(jobs) is int and jobs > 0, f"invalid --jobs value: {jobs!r}")
    min_os_clean = validate_min_os(min_os)
    _check_ancestors_plain(out)
    out_resolved = Path(os.path.abspath(str(out)))
    repo_resolved = repo_root.resolve(strict=True)
    _require(
        not out_resolved.is_relative_to(repo_resolved) and not repo_resolved.is_relative_to(out_resolved),
        f"output directory must be outside repository root ({repo_resolved}): {out_resolved}",
    )
    _require(not os.path.lexists(out_resolved), f"output directory already exists: {out_resolved}")

    # Fail closed on non-macOS / non-Apple-Silicon BEFORE creating output directories.
    require_macos_host(host_platform=host_platform, host_arch=host_arch)

    out_resolved.mkdir(parents=True, exist_ok=False)
    work = out_resolved / "work"
    sdk = out_resolved / "sdk"
    work.mkdir()
    sdk.mkdir()

    run_cmd = runner or _default_runner
    toolchain = probe_xcode_toolchain(
        work,
        os.environ,
        xcode=xcode,
        min_os=min_os_clean,
        host_platform=host_platform,
        host_arch=host_arch,
        runner=run_cmd,
        which=which,
        check_sdk_exists=check_sdk_exists,
    )
    dev_dir = Path(toolchain["developerDir"]) if toolchain.get("developerDir") else None
    env = _scrub_env(os.environ, developer_dir=dev_dir)
    cmake_exe = toolchain["hostTools"]["cmake"]

    steps = plan_sdk_steps(
        repo_root=repo_resolved,
        sdk=sdk,
        sysroot=toolchain["sdkPath"],
        min_os=min_os_clean,
        xcode_version=toolchain["xcodeVersion"],
        no_halo=no_halo,
    )
    for step in steps:
        _cmake_install(work, step, jobs=jobs, env=env, cmake_exe=cmake_exe, runner=run_cmd)

    files = inventory_sdk(sdk)
    summary = verify_installed_sdk(sdk, files=files, require_resources_ship=True, no_halo=no_halo)
    manifest_bytes = _canonical_json_bytes(files)
    manifest_path = out_resolved / "sdk.json"
    pin = _atomic_write_bytes(manifest_path, manifest_bytes)

    meta = {
        "schema": "nova.platform.ios.sdk_meta.v1",
        "target": "ios",
        "arch": "arm64",
        "backend": "metal",
        "staticOnly": True,
        "resourcesShip": "resources/ship",
        "languageBuildId": summary["languageBuildId"],
        "sdkPin": pin,
        "files": len(files),
        "archives": list(_profile_files(EXPECTED_SDK_ARCHIVES, no_halo)),
        "toolchain": {
            "xcodeVersion": toolchain["xcodeVersion"],
            "xcodeBuild": toolchain["xcodeBuild"],
            "sdkVersion": toolchain["sdkVersion"],
            "sdkBuild": toolchain["sdkBuild"],
            "minimumOS": toolchain["minimumOS"],
            "msl": toolchain["msl"],
            "targetTriple": toolchain["targetTriple"],
        },
    }
    meta_path = out_resolved / "sdk_meta.json"
    meta_pin = _atomic_write_bytes(meta_path, _canonical_json_bytes(meta))

    return {
        "sdk": str(sdk),
        "sdkJson": str(manifest_path),
        "sdkPin": pin,
        "sdkMeta": str(meta_path),
        "sdkMetaPin": meta_pin,
        "resourcesShip": "resources/ship",
        "files": len(files),
        "languageBuildId": summary["languageBuildId"],
        "toolchain": meta["toolchain"],
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, help="Fresh out-of-repo directory for the installed iOS SDK")
    parser.add_argument("--xcode", type=Path, help="Optional Xcode.app or Contents/Developer directory (Xcode 27+)")
    parser.add_argument("--min-os", default=IOS_MIN_VERSION_STR, help="Minimum iOS/iPadOS deployment target (>= 15.0)")
    parser.add_argument("--jobs", type=int, default=4, help="Parallel build jobs")
    parser.add_argument("--no-halo", action="store_true", help="Plan, build or verify without the V05 Halo sample")
    parser.add_argument("--verify-only", type=Path, help="Offline-verify an existing iOS SDK output directory")
    parser.add_argument("--pin", help="Expected 64-hex SHA-256 of sdk.json (required with --verify-only)")
    parser.add_argument(
        "--plan-only",
        action="store_true",
        help="Emit the deterministic iOS SDK CMake plan without building (host-portable)",
    )
    args = parser.parse_args(argv)
    try:
        if args.verify_only is not None:
            _require(bool(args.pin), "--pin is required with --verify-only")
            res = verify_sdk_package(args.verify_only, args.pin, no_halo=args.no_halo)
        elif args.plan_only:
            out_dir = args.out or Path("/tmp/nova-ios-sdk-plan")
            min_os_clean = validate_min_os(args.min_os)
            steps = plan_sdk_steps(
                repo_root=ROOT,
                sdk=out_dir / "sdk",
                sysroot="/Applications/Xcode.app/Contents/Developer/Platforms/iPhoneOS.platform/Developer/SDKs/iPhoneOS27.0.sdk",
                min_os=min_os_clean,
                xcode_version="27.0",
                no_halo=args.no_halo,
            )
            host_ready = sys.platform == "darwin" and py_platform.machine().lower() in ("arm64", "aarch64")
            res = {
                "schema": "nova.platform.ios.sdk_plan.v1",
                "status": "PLAN_ONLY_MAC_READY" if host_ready else f"PLAN_ONLY_{MAC_HANDOFF_TAG}",
                "minimumOS": min_os_clean,
                "msl": MSL_MIN_VERSION_STR,
                "targetTriple": f"{TARGET_TRIPLE_PREFIX}{min_os_clean}",
                "steps": [
                    {
                        "name": s["name"],
                        "source": str(s["source"].relative_to(ROOT).as_posix()),
                        "prefix": str(s["prefix"]),
                        "cmakeArgs": s["cmakeArgs"],
                    }
                    for s in steps
                ],
            }
        else:
            _require(args.out is not None, "--out is required unless --verify-only or --plan-only is set")
            res = build_ios_sdk(out=args.out, jobs=args.jobs, xcode=args.xcode, min_os=args.min_os,
                                no_halo=args.no_halo)
    except (OSError, ValueError, RuntimeError) as exc:
        print(f"iOS SDK build failed: {exc}", file=sys.stderr)
        return 1
    print(json.dumps(res, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
