"""N00 / RFC-0014 §2.2. Bind one controlled installation to one build request.

The build host supplies the source snapshot digest, effective options and exact
version/origin for each file. Only the inventory contains absolute file paths.
Nothing is downloaded, discovered on PATH or executed to fill missing entries.
Approval is external to both files. A newly generated digest is a candidate.
"""
from __future__ import annotations

import argparse
from functools import cache
from hashlib import file_digest, sha256
import json
import os
from pathlib import Path
import platform
import re
import runpy
import shutil
import stat
import subprocess
import sys
from typing import Any, Iterable

from .manifest import canonical_json_bytes
from .path_safety import validate_identifier
from .profiles import FEATURE_PROFILES, ResolveError


class ToolchainLockError(ValueError):
    """The supplied installation cannot be used for the requested build."""


_KEY = ("target", "backendType", "profile", "abi", "configuration")
_ROOT = Path(__file__).resolve().parents[3]
_SOURCE_DEPENDENCIES = {"dascript", "rmlui", "spine-cpp"}
# P03 private/spine_vendor_42_admission.hpp. Hash the unmodified Git archive
# of <commit>:spine-cpp/spine-cpp using the same source algorithm as the lock.
SPINE_COMMIT = "0cc0803ea7003a51a1939b87262c8bedb4986494"
SPINE_CPP_SHA256 = "d106449054bcc5763fa4281e024f53fa0d6274535f6ede52c5480626ad7341ba"
SPINE_LICENSE_SHA256 = "4f3df0da5f25a2375b88dec49bc1c6ba47c01f2dab338881499b6c6b0344b00d"
_FIELDS = {*_KEY, "schemaVersion", "sourceSha256", "languageStandard", "runtime",
           "targetTriple", "minimumOS", "sdk", "options", "tools", "dependencies",
           "patches", "platform"}
_OPTIONS = {"compile", "link", "slang", "optimization", "debug"}
_SDK = {"web": "Emscripten", "windows": "WindowsSDK", "android": "AndroidSDK", "ios": "iPhoneOS"}
_TOOLS = {
    "web": {"emcc", "wasm-ld", "node"},
    "windows": {"cl", "link", "dxc", "dxil.dll"},
    "android": {"clang", "ld.lld", "javac", "gradle"},
    "ios": {"apple-clang", "ld", "xcodebuild", "metal", "metallib"},
}
_TRIPLES = {
    "web": r"wasm32-(?:unknown-)?emscripten",
    "windows": r"x86_64-(?:pc-)?windows-msvc[0-9.]*",
    "android": r"aarch64-(?:none-)?linux-android([0-9]*)",
    "ios": r"arm64-apple-ios([1-9][0-9]{0,4}\.(?:0|[1-9][0-9]{0,2})(?:\.(?:0|[1-9][0-9]{0,2}))?)",
}
IOS_MIN_DEPLOYMENT_TARGET = (15, 0, 0)
IOS_MIN_XCODE_VERSION = (27, 0, 0)
IOS_MIN_MSL_VERSION = (2, 4, 0)
_SEMVER_RE = re.compile(r"[1-9][0-9]{0,4}\.(?:0|[1-9][0-9]{0,2})(?:\.(?:0|[1-9][0-9]{0,2}))?", re.ASCII)
_MAJOR_MINOR_RE = re.compile(r"[1-9][0-9]{0,4}\.(?:0|[1-9][0-9]{0,2})", re.ASCII)
_XCODE_VER_RE = re.compile(
    r"(?:Xcode\s+)?([1-9][0-9]{0,4}\.(?:0|[1-9][0-9]{0,2})(?:\.(?:0|[1-9][0-9]{0,2}))?)", re.ASCII
)
_BUILD_ID_RE = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]*", re.ASCII)


def _parse_ios_semver(value: Any, field: str, *, allow_patch: bool = True,
                      max_minor: int = 255) -> tuple[int, int, int]:
    pattern = _SEMVER_RE if allow_patch else _MAJOR_MINOR_RE
    if not isinstance(value, str) or not pattern.fullmatch(value):
        fmt = "major.minor[.patch]" if allow_patch else "major.minor (zero patch)"
        raise ToolchainLockError(f"{field}: expected {fmt}, got {value!r}")
    parts = [int(x) for x in (value.split(".") + ["0"])[:3]]
    major, minor, patch = parts
    if major > 65535 or minor > max_minor or patch > 255:
        raise ToolchainLockError(f"{field}: version out of NVSH 16/8/8 range: {value!r}")
    return major, minor, patch


def _parse_xcode_version(value: Any, field: str) -> tuple[str, tuple[int, int, int]]:
    if not isinstance(value, str):
        raise ToolchainLockError(f"{field}: expected Xcode version >= 27.0, got {value!r}")
    match = _XCODE_VER_RE.fullmatch(value.strip())
    if not match:
        raise ToolchainLockError(f"{field}: expected Xcode major.minor[.patch], got {value!r}")
    normalized = match.group(1)
    parsed = _parse_ios_semver(normalized, field, allow_patch=True)
    if parsed < IOS_MIN_XCODE_VERSION:
        raise ToolchainLockError(
            f"{field}: ADR-0031 requires Xcode 27.0 or later (Xcode 26 and earlier rejected), got {value!r}")
    return normalized, parsed


def _check_ios_options(options: dict, *, minimum_os: str, target_triple: str) -> None:
    for group in ("compile", "link"):
        args = options[group]
        for idx, arg in enumerate(args):
            lower = arg.lower()
            if "simulator" in lower:
                raise ToolchainLockError(
                    f"options.{group}: simulator flag or triple {arg!r} is forbidden for arm64 iPhoneOS target")
            dep_match = re.fullmatch(r"-m(?:ios|iphoneos)-version-min=(.+)", arg)
            if dep_match:
                _expect(f"options.{group} deployment target", minimum_os, dep_match.group(1))
            target_eq = re.fullmatch(r"--?target=(.+)", arg)
            if target_eq:
                _expect(f"options.{group} target triple", target_triple, target_eq.group(1))
            if arg in ("-target", "--target") and idx + 1 < len(args):
                _expect(f"options.{group} target triple", target_triple, args[idx + 1])


def _expect(field: str, wanted: Any, actual: Any) -> None:
    if type(actual) is not type(wanted) or actual != wanted:
        raise ToolchainLockError(f"{field}: expected {wanted!r}, got {actual!r}")


def _object(value, field, keys=None):
    if not isinstance(value, dict) or any(not isinstance(k, str) for k in value):
        raise ToolchainLockError(f"{field}: expected a JSON object")
    if keys is not None:
        _expect(field + " keys", sorted(keys), sorted(value))
    return value


def _required(value, field, names):
    missing = set(names) - value.keys()
    if missing:
        raise ToolchainLockError(f"{field}: missing {sorted(missing)}, got {sorted(value)}")


def _digest(text, field):
    if not isinstance(text, str) or not re.fullmatch("[0-9a-f]{64}", text):
        raise ToolchainLockError(f"{field}: expected lower-case SHA-256")


def _text(value, field, *, option=False):
    if (not isinstance(value, str) or not value.strip() or not value.isprintable()
            or value.lower().strip() in {"default", "latest", "unknown", "auto", "*"}):
        raise ToolchainLockError(f"{field}: expected explicit nonempty text")
    # Keep machine-specific locations and credentials out of the portable lock.
    # MSVC switches like /O2 and /std:c++20 are not directory names.
    switch = option and re.fullmatch(r"/[A-Za-z][^/\\]*", value)
    # Compiler revisions can contain upstream HTTPS URLs (notably Android clang).
    portable = re.sub(r"https?://", "scheme-", value)
    if (re.search(r"[A-Za-z]:[/\\]|\\|(?:^|[ =,@:])/|(?:-I|-L|-isystem)/", portable) and not switch
            or re.search(r"(?i)://[^/]*@|file://|private[_ -]?key|password|secret|access[_-]?token", value)):
        raise ToolchainLockError(f"{field}: expected logical names without local paths or credentials")


def _parse(raw: bytes, path: Path) -> dict:
    def unique(pairs):
        obj = {}
        for key, value in pairs:
            if key in obj:
                raise ToolchainLockError(f"duplicate key {key!r}")
            obj[key] = value
        return obj

    try:
        return _object(json.loads(raw.decode("utf-8"), object_pairs_hook=unique), "root")
    except (ValueError, RecursionError) as exc:
        raise ToolchainLockError(f"invalid JSON at {path}: {exc}") from exc


def _read(path: Path) -> bytes:
    try:
        return path.read_bytes()
    except OSError as exc:
        raise ToolchainLockError(f"cannot read {path}: {exc}") from exc


def load_inventory(path: Path) -> dict:
    """Read host metadata. File identities are measured when creating or verifying a lock."""
    path = Path(path)
    return _parse(_read(path), path)


@cache
def _source_api():
    # Reuse the clean-build algorithm from the running engine. Never execute a
    # script from a dependency directory or a caller-supplied source snapshot.
    return runpy.run_path(str(_ROOT / "ci/verify_clean_build.py"))


def source_tree_sha256(root: Path, *, dependency: str | None = None) -> str:
    """Remeasure all source bytes. Only the scanner, never its results, is cached."""
    try:
        api = _source_api()
        files, _ = api["scan_source_tree"](Path(root))
        if dependency == "dascript":
            # The AOT host writes its module cache beneath its working tree.
            # Exclude only generated cache entries, never source or scripts.
            files = {name: row for name, row in files.items()
                     if not re.fullmatch(r"\.cache/daslang/module_cache/[^/]+\.dascache", name)}
        if not files:
            raise ToolchainLockError(f"sourceSha256: missing or empty source tree {root}")
        return api["combined_tree_sha256"]({name: row[0] for name, row in files.items()})
    except OSError as exc:
        raise ToolchainLockError(f"sourceSha256: cannot measure {root}: {exc}") from exc


def verify_spine_checkout(root: Path) -> Path:
    """Verify P03 inputs even for an unlocked developer build, without requiring Git."""
    root = root.resolve(strict=True)
    cpp = root / "spine-cpp/spine-cpp"
    license_file = root / "LICENSE"
    if (cpp.resolve(strict=True) != cpp or license_file.resolve(strict=True) != license_file
            or any(path.is_symlink() or path.resolve(strict=True) != path for path in cpp.rglob("*"))):
        raise ToolchainLockError("Unexpected redirect in Spine checkout")
    if sha256(license_file.read_bytes()).hexdigest() != SPINE_LICENSE_SHA256:
        raise ToolchainLockError("Official Spine LICENSE differs from P03 admission")
    if source_tree_sha256(cpp, dependency="spine-cpp") != SPINE_CPP_SHA256:
        raise ToolchainLockError("Official Spine source differs from admitted commit " + SPINE_COMMIT)
    return root


def locked_spine_checkout(inventory: dict) -> Path:
    dep = inventory["dependencies"].get("spine-cpp")
    if not dep or dep["version"] != SPINE_COMMIT:
        raise ToolchainLockError("Missing spine-cpp dependency at the admitted commit")
    cpp = Path(dep["path"])
    if cpp.parts[-2:] != ("spine-cpp", "spine-cpp"):
        raise ToolchainLockError("Spine dependency must point to checkout/spine-cpp/spine-cpp")
    return verify_spine_checkout(cpp.parent.parent)


def _files(entries, field, *, installed):
    result = {}
    for name, row in _object(entries, field).items():
        label = f"{field}.{name}"
        try:
            validate_identifier(name, label=field)
        except ValueError as exc:
            raise ToolchainLockError(str(exc)) from exc
        _object(row, label, {"version", "origin", "path" if installed else "sha256"})
        for key in ("version", "origin"):
            _text(row[key], f"{label}.{key}")
        if not installed:
            _digest(row["sha256"], label)
            result[name] = row
            continue
        location = row["path"]
        if not isinstance(location, str) or not Path(location).is_absolute() or "\0" in location:
            raise ToolchainLockError(f"{label}: absolute inventory file path required")
        path = Path(location)
        if field == "dependencies" and name in _SOURCE_DEPENDENCIES:
            result[name] = dict(origin=row["origin"], version=row["version"],
                                sha256=source_tree_sha256(path, dependency=name))
            continue
        try:
            if not path.is_file() or path.stat().st_size == 0:
                raise ToolchainLockError(f"{label}: missing or empty installation file {path}")
            with path.open("rb") as stream:
                digest = file_digest(stream, "sha256").hexdigest()
        except OSError as exc:
            raise ToolchainLockError(f"{label}: cannot hash {path}: {exc}") from exc
        result[name] = dict(origin=row["origin"], version=row["version"], sha256=digest)
    return result


def _validate_target(row: dict, host: dict) -> None:
    from .profiles import resolve_target_policy

    target = row["target"]
    if target not in _SDK:
        raise ToolchainLockError(f"unsupported toolchain target: {target!r}")
    try:
        policy = resolve_target_policy(target, row["backendType"])
    except ResolveError as exc:
        raise ToolchainLockError(f"backendType: {exc}, {exc.details}") from exc
    _expect("abi", policy["abis"], [row["abi"]])
    profiles = [name for name in ("release-2d-web-source", "release-2d-web-static",
                                  "release-2d-windows-static", "release-2d-mobile")
                if target in FEATURE_PROFILES[name]["supportedTargets"]]
    if row["profile"] not in profiles:
        raise ToolchainLockError(f"profile: expected {profiles}, got {row['profile']!r}")
    if row["configuration"] not in ("Release", "Debug", "Development"):
        raise ToolchainLockError(f"unsupported configuration: {row['configuration']!r}")
    if target == "ios":
        triple_text = row["targetTriple"]
        if "simulator" in triple_text.lower():
            raise ToolchainLockError(
                f"targetTriple: simulator triple {triple_text!r} is forbidden for arm64 iPhoneOS device target")
        if triple_text == "arm64-apple-ios":
            raise ToolchainLockError(
                "targetTriple: explicit iOS deployment target version required (empty version triple rejected)")
    triple = re.fullmatch(_TRIPLES[target], row["targetTriple"])
    if not triple:
        raise ToolchainLockError(f"targetTriple: expected {_TRIPLES[target]}, got {row['targetTriple']!r}")
    sdk = row["sdk"]
    _expect("sdk.name", _SDK[target], sdk["name"])
    components = _object(sdk["components"], "sdk.components")
    if not components:
        raise ToolchainLockError("sdk.components: expected the nonempty list of used components")
    tools = _object(row["tools"], "tools")
    deps = _object(row["dependencies"], "dependencies")
    _required(tools, "tools", {"cmake", "slangc"} | _TOOLS[target])
    if target != "windows":
        _required(tools, "tools", {"spirv-val", "spirv-cross"})
    settings = _object(row["platform"], "platform")
    if target == "windows":
        _expect("host.system", "Windows", host["system"])
        sdk_version = re.fullmatch(r"([0-9]{1,5})\.([0-9]{1,5})\.([0-9]{1,6})(?:\.[0-9]{1,6})?", sdk["build"])
        if not sdk_version or tuple(map(int, sdk_version.groups())) < (10, 0, 22621):
            raise ToolchainLockError(f"sdk.build: expected Windows SDK 10.0.22621+, got {sdk['build']!r}")
        _object(settings, "platform", {"allocator", "agility", "debugLayer"})
        if settings["allocator"] not in ("D3D12MA", "ID3D12Heap"):
            raise ToolchainLockError("platform.allocator: expected D3D12MA or ID3D12Heap")
        _required(deps, "dependencies", [settings["allocator"]])
        _required(components, "sdk.components", {"d3d12.h", "dxgi1_6.h", "d3d12.lib", "dxgi.lib"})
        for flag, file in (("agility", "agility"), ("debugLayer", "d3d12sdklayers.dll")):
            _expect("platform." + flag, file in components, settings[flag])
        if row["configuration"] == "Release":
            _expect("platform.debugLayer", False, settings["debugLayer"])
    elif target == "android":
        _object(settings, "platform", {"minApi", "targetApi"})
        low, high = settings["minApi"], settings["targetApi"]
        if type(low) is not int or type(high) is not int or not 0 < low <= high:
            raise ToolchainLockError("platform: expected 0 < minApi <= targetApi")
        _expect("platform.minApi", policy["minSdk"], low)
        _expect("platform.targetApi", policy["targetSdk"], high)
        _expect("minimumOS", str(low), row["minimumOS"])
        if triple[1]:
            _expect("targetTriple API", str(low), triple[1])
        _required(components, "sdk.components", {"ndk", "buildTools"})
        _required(deps, "dependencies", {"agp"})
        if row["backendType"] == "Vulkan":
            _required(components, "sdk.components", {"vulkanHeaders", "vulkanLoader", "validationLayers"})
            _required(deps, "dependencies", {"vma"})
    elif target == "ios":
        _expect("host.system", "Darwin", host["system"])
        _object(settings, "platform", {"xcodeBuild", "msl"})
        _text(settings["xcodeBuild"], "platform.xcodeBuild")
        if not _BUILD_ID_RE.fullmatch(settings["xcodeBuild"]):
            raise ToolchainLockError(f"platform.xcodeBuild: expected compact build identifier, got {settings['xcodeBuild']!r}")
        if not _BUILD_ID_RE.fullmatch(sdk["build"]):
            raise ToolchainLockError(f"sdk.build: expected compact iPhoneOS SDK build identifier, got {sdk['build']!r}")
        min_ios = _parse_ios_semver(row["minimumOS"], "minimumOS", allow_patch=True)
        if min_ios < IOS_MIN_DEPLOYMENT_TARGET:
            raise ToolchainLockError(
                f"minimumOS: ADR-0031 requires iOS/iPadOS 15.0 or later (13/14 rejected), got {row['minimumOS']!r}")
        _expect("deployment target", triple[1], row["minimumOS"])
        msl_ver = _parse_ios_semver(settings["msl"], "platform.msl", allow_patch=False, max_minor=99)
        if msl_ver < IOS_MIN_MSL_VERSION:
            raise ToolchainLockError(
                f"platform.msl: ADR-0031 requires MSL 2.4 or later, got {settings['msl']!r}")
        xcode_tool = _object(tools["xcodebuild"], "tools.xcodebuild")
        if "version" not in xcode_tool:
            raise ToolchainLockError("tools.xcodebuild.version: missing Xcode product version")
        _parse_xcode_version(xcode_tool["version"], "tools.xcodebuild.version")
        _check_ios_options(row["options"], minimum_os=row["minimumOS"], target_triple=row["targetTriple"])
    else:
        _object(settings, "platform", set())


def _record(data: dict, *, installed: bool) -> dict:
    extras = set() if installed else {"host"}
    _object(data, "root", _FIELDS | extras)
    _expect("schemaVersion", 1, data["schemaVersion"])
    _digest(data["sourceSha256"], "sourceSha256")
    for key in (*_KEY, "targetTriple", "minimumOS", "runtime"):
        _text(data[key], key)
    _expect("languageStandard", "C++20", data["languageStandard"])
    host = (dict(system=platform.system(), release=platform.version(), architecture=platform.machine())
            if installed else _object(data["host"], "host", {"system", "release", "architecture"}))
    for key, value in host.items():
        _text(value, "host." + key)
    for name, args in _object(data["options"], "options", _OPTIONS).items():
        if not isinstance(args, list):
            raise ToolchainLockError(f"options.{name}: expected ordered argument array")
        for arg in args:
            _text(arg, "options." + name, option=True)
    sdk = _object(data["sdk"], "sdk", {"name", "build", "components"} |
                  (set() if installed else {"componentsSha256"}))
    _text(sdk["build"], "sdk.build")
    _validate_target(data, host)
    result = dict(data, host=host)
    for group in ("tools", "dependencies", "patches"):
        result[group] = _files(data[group], group, installed=installed)
    components = _files(sdk["components"], "sdk.components", installed=installed)
    digest = sha256(canonical_json_bytes(components)).hexdigest()
    if not installed:
        _expect("sdk.componentsSha256", digest, sdk["componentsSha256"])
    result["sdk"] = dict(sdk, components=components, componentsSha256=digest)
    return result


def write_toolchain_lock(path: Path, installed: dict) -> str:
    """Create one new, read-only candidate. Never overwrite a previous lock."""
    path = Path(path)
    raw = canonical_json_bytes(_record(installed, installed=True))
    try:
        with path.open("xb") as stream:
            stream.write(raw)
        path.chmod(stat.S_IRUSR | stat.S_IRGRP | stat.S_IROTH)
    except OSError as exc:
        raise ToolchainLockError(f"cannot create new lock {path}: {exc}") from exc
    return sha256(raw).hexdigest()


def read_toolchain_lock(path: Path, approved_sha256: str) -> dict:
    """Authenticate the original bytes before parsing or interpreting any fields."""
    path = Path(path)
    _digest(approved_sha256, "approved_sha256")
    raw = _read(path)
    _expect("approved_sha256", approved_sha256, sha256(raw).hexdigest())
    record = _parse(raw, path)
    try:
        canonical = canonical_json_bytes(record)
    except (ValueError, RecursionError) as exc:
        raise ToolchainLockError(f"invalid lock encoding: {exc}") from exc
    if raw != canonical:
        raise ToolchainLockError("expected canonical JSON without BOM or trailing whitespace")
    return _record(record, installed=False)


def _compare(expected, actual, field: str) -> None:
    if isinstance(expected, dict):
        _expect(field + " keys", sorted(expected), sorted(actual))
        for name in expected:
            _compare(expected[name], actual[name], f"{field}.{name}")
    else:
        _expect(field, expected, actual)


def resolve_toolchain_lock(candidates: Iterable[tuple[Path, str]], installed: dict, *,
                           target: str, backend_type: str, profile: str, abi: str,
                           configuration: str, source_root: Path | None = None) -> dict:
    """Select exactly one approved record, then remeasure all of its local inputs.

    Return the portable fields to include in the unsigned BuildId preimage.
    No lock-controlled pathname is ever opened during the installation check.
    """
    key = dict(zip(_KEY, (target, backend_type, profile, abi, configuration)))
    entries = []
    for path, pin in candidates:
        row = read_toolchain_lock(path, pin)
        entries.append(({k: row[k] for k in _KEY}, row, pin))
    matches = [(row, pin) for address, row, pin in entries if address == key]
    if len(matches) != 1:
        raise ToolchainLockError(
            f"expected one toolchain lock for {key}, got {len(matches)} among {[e[0] for e in entries]}")
    expected, digest = matches[0]
    _object(installed, "inventory")
    for k, value in key.items():
        _expect(k, value, installed.get(k))
    measured = _record(installed, installed=True)
    _compare(expected, measured, "lock")
    _expect("sourceSha256", expected["sourceSha256"], source_tree_sha256(source_root or _ROOT))
    return {"toolchainLockSha256": digest, "toolchainTarget": key}


def verify_toolchain_lock(path: Path, approved_sha256: str, installed: dict, *,
                          target: str, backend_type: str, profile: str, abi: str,
                          configuration: str, source_root: Path | None = None) -> dict:
    return resolve_toolchain_lock([(path, approved_sha256)], installed, target=target,
                                  backend_type=backend_type, profile=profile, abi=abi,
                                  configuration=configuration, source_root=source_root)


def _same_path(label: str, wanted: Path, actual: str | Path) -> None:
    candidate = Path(actual)
    if not candidate.is_absolute() or candidate.resolve() != wanted.resolve():
        raise ToolchainLockError(f"{label}: expected {wanted}, got {actual}")


def _check_xcode(installed: dict, env: dict[str, str]) -> None:
    """xcrun chooses Metal tools independently of PATH and may use DEVELOPER_DIR."""
    tools = installed["tools"]
    expected_xcode_ver, _ = _parse_xcode_version(tools["xcodebuild"]["version"], "tools.xcodebuild.version")
    expected_min_ios = _parse_ios_semver(installed["minimumOS"], "minimumOS", allow_patch=True)
    if expected_min_ios < IOS_MIN_DEPLOYMENT_TARGET:
        raise ToolchainLockError(
            f"minimumOS: ADR-0031 requires iOS/iPadOS 15.0 or later, got {installed['minimumOS']!r}")

    def query(*args):
        try:
            return subprocess.check_output(
                [env["NOVA_XCRUN"], "--sdk", "iphoneos", *args], text=True,
                env=env, stderr=subprocess.PIPE, timeout=30).strip()
        except (OSError, subprocess.SubprocessError) as exc:
            raise ToolchainLockError(f"xcrun {args}: {exc}") from exc

    for name, tool_cmd in (
        ("apple-clang", "clang"),
        ("ld", "ld"),
        ("metal", "metal"),
        ("metallib", "metallib"),
        ("xcodebuild", "xcodebuild"),
    ):
        _same_path(name, Path(tools[name]["path"]), query("--find", tool_cmd))
    sdk_path = query("--show-sdk-path")
    if "simulator" in sdk_path.lower() or "iphoneos" not in sdk_path.lower():
        raise ToolchainLockError(f"sdk.path: expected iPhoneOS device SDK, got {sdk_path!r}")
    sdk_ver = _parse_ios_semver(query("--show-sdk-version"), "sdk.version", allow_patch=True)
    if sdk_ver < expected_min_ios:
        raise ToolchainLockError(
            f"sdk.version: iPhoneOS SDK {sdk_ver} is below locked minimumOS {installed['minimumOS']!r}")
    _expect("sdk.build", installed["sdk"]["build"], query("--show-sdk-build-version"))
    xcode_lines = [line.strip() for line in query("xcodebuild", "-version").splitlines() if line.strip()]
    if len(xcode_lines) != 2 or not xcode_lines[0].startswith("Xcode ") or not xcode_lines[1].startswith("Build version "):
        raise ToolchainLockError(f"xcodebuild -version: unexpected output {xcode_lines!r}")
    actual_xcode_ver, _ = _parse_xcode_version(xcode_lines[0], "xcodebuild -version")
    _expect("tools.xcodebuild.version", expected_xcode_ver, actual_xcode_ver)
    _expect("platform.xcodeBuild", "Build version " + installed["platform"]["xcodeBuild"], xcode_lines[1])


def verified_build_environment(installed: dict, environ: dict[str, str], *,
                               runtime: bool, web_script_profile: str) -> dict[str, str]:
    """Bind G12's subprocesses to a just-verified inventory, never to a fallback.

    Only called after verify_toolchain_lock has remeasured the source and all
    installation bytes. Returns a private child environment, leaving os.environ
    alone. Checks both direct selectors and the actual G06 SDK search layout.
    """
    env = dict(environ)
    tools, deps = installed["tools"], installed["dependencies"]
    target = installed["target"]

    def location(name, group=tools):
        _required(group, "execution inputs", [name])
        return Path(group[name]["path"]).resolve()

    def bind(key, wanted):
        if env.get(key):
            _same_path(key, wanted, env[key])
        env[key] = str(wanted)

    def adjacent(name, parent, filename):
        path = location(name)
        _same_path(name, path, parent / filename)
        if not (parent / filename).is_file():
            raise ToolchainLockError(f"{name}: missing {parent / filename}")

    _same_path("tools.python", location("python"), sys.executable)
    windows = sys.platform == "win32"
    suffix = ".exe" if windows else ""
    slang = location("slangc")
    sdk = location("spirv-cross").parent
    bind("NOVA_SLANGC", slang)
    for name in ("spirv-val", "spirv-cross", "glslangValidator"):
        adjacent(name, sdk, name + suffix)
    cross = ("spirv-cross-c-shared.dll" if windows else
             "libspirv-cross-c-shared.dylib" if sys.platform == "darwin" else "libspirv-cross-c-shared.so")
    libdir = sdk
    if sys.platform == "darwin" and not (sdk / cross).is_file():
        libdir = sdk.parent / "lib"
    adjacent(cross, libdir, cross)
    if windows:
        adjacent("slang-compiler.dll", slang.parent, "slang-compiler.dll")
        if (sdk / "SPIRV-Tools-shared.dll").exists() or "SPIRV-Tools-shared.dll" in tools:
            adjacent("SPIRV-Tools-shared.dll", sdk, "SPIRV-Tools-shared.dll")
    for key in ("NOVA_SHADER_SDK", "NOVA_VULKAN_SDK", "VULKAN_SDK"):
        if env.get(key):
            root = Path(env[key])
            if not root.is_absolute() or sdk not in (root.resolve(), (root / "bin").resolve(),
                                                      (root / "Bin").resolve()):
                raise ToolchainLockError(f"{key}: expected SDK containing {sdk}, got {root}")
    env["NOVA_SHADER_SDK"] = str(sdk)
    if target == "windows":
        dxc = location("dxc")
        bind("NOVA_DXC", dxc)
        for name in ("dxil.dll", "dxcompiler.dll"):
            adjacent(name, dxc.parent, name)
    elif target == "ios":
        bind("NOVA_XCRUN", location("xcrun"))
        _check_xcode(installed, env)
    elif target == "android":
        sdk_components = installed["sdk"]["components"]
        ndk = location("ndk", sdk_components).parent
        android_sdk = location("buildTools", sdk_components).parent.parent.parent
        bind("JAVA_HOME", location("javac").parent.parent)
        for key in ("ANDROID_NDK", "ANDROID_NDK_HOME", "ANDROID_NDK_ROOT"):
            bind(key, ndk)
        for key in ("ANDROID_HOME", "ANDROID_SDK_ROOT"):
            bind(key, android_sdk)
    elif target == "web":
        for name in ("emcc", "emxx", "wasm-ld", "node", "cmake", "ninja"):
            command = "em++" if name == "emxx" else name
            actual = shutil.which(command, path=env.get("PATH", ""))
            if not actual:
                raise ToolchainLockError(f"PATH: missing {command}")
            _same_path(f"PATH {command}", location(name), actual)
        if runtime:
            bind("EM_CONFIG", location("em-config", deps))
            for key in ("CFLAGS", "CXXFLAGS", "LDFLAGS", "EMCC_CFLAGS", "EM_COMPILER_WRAPPER"):
                if env.get(key):
                    raise ToolchainLockError(f"{key}: untracked compiler option override")
    if runtime:
        bind("RMLUI_SOURCE_DIR", location("rmlui", deps))
        bind("DASCRIPT_DIR", location("dascript", deps))
        if target != "web" or web_script_profile == "nano-aot":
            bind("NOVA_DASLANG_HOST", location("daslang-host"))
        if target == "web" and web_script_profile == "nano-aot":
            bind("NOVA_DAS_NANO_ARCHIVE", location("das-nano", deps))
        if target == "web" and web_script_profile == "interpreter":
            archive = location("libnova_das_full.a", deps).parent
            for name in ("libnova_das_full.a", "libnova_das_uriparser.a"):
                _same_path(name, location(name, deps), archive / name)
            bind("NOVA_DAS_ARCHIVE_DIR", archive)
    return env


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("operation", choices=("create", "verify"))
    parser.add_argument("--inventory", type=Path, required=True)
    parser.add_argument("--lock", type=Path, required=True)
    parser.add_argument("--approved-sha256", help="External approval digest for verify only")
    args = parser.parse_args()
    try:
        if args.operation == "create":
            if args.approved_sha256 is not None:
                parser.error("creation cannot approve a candidate")
            print(write_toolchain_lock(args.lock, load_inventory(args.inventory)))
        else:
            if not args.approved_sha256:
                parser.error("verify requires --approved-sha256")
            inventory = load_inventory(args.inventory)
            data = verify_toolchain_lock(
                args.lock, args.approved_sha256, inventory, target=inventory.get("target"),
                backend_type=inventory.get("backendType"), profile=inventory.get("profile"),
                abi=inventory.get("abi"), configuration=inventory.get("configuration"))
            print(canonical_json_bytes(data).decode("ascii"))
    except ToolchainLockError as exc:
        parser.error(str(exc))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
