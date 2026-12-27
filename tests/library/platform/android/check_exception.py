"""Prepare and verify Android CoreCLR managed diagnostic variants (LBSHIP-04).

Mirrors tests/library/platform/windows/check_exception.py for Android arm64-v8a
managed development packages, supporting both:
- `frame2-throw`: injects a frame-2 InvalidOperationException into Game.cs
- `half-opacity`: changes TargetOpacity from 1.0f to 0.5f in Game.cs

All offline checks fail closed and emit `deviceExecution: "not_run"`.
"""
from __future__ import annotations

import argparse
import copy
import hashlib
import json
from pathlib import Path
import re
import shutil
import stat
import sys
import zipfile

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import verify_apk as va

VARIANT_FRAME2_THROW = "frame2-throw"
VARIANT_HALF_OPACITY = "half-opacity"
VARIANTS = (VARIANT_FRAME2_THROW, VARIANT_HALF_OPACITY)

PROJECT_FILES = frozenset({"Game.cs", "project.cpp", "native.cpp", "project.h"})
FULL_RGB = ((255, 0, 0), (0, 255, 0))
HALF_RGB = ((128, 0, 0), (0, 128, 0))
FRAME2_THROW_MARKER = b"            uint* input = stackalloc uint[InputWords];"
FRAME2_THROW_LINE = b"            if (scope->frameId == 2) throw new InvalidOperationException();"
HALF_OPACITY_BEFORE = b"    private const float TargetOpacity = 1.0f;"
HALF_OPACITY_AFTER = b"    private const float TargetOpacity = 0.5f;"

_HEX64 = re.compile(r"^[0-9a-f]{64}$")
_NOVA_ANDROID_PREFIX = "NOVA_ANDROID "
_IMMUTABLE_RUNTIME_PREFIXES = (
    "lib/arm64-v8a/libcoreclr.so",
    "lib/arm64-v8a/libclrjit.so",
    "lib/arm64-v8a/libSystem.",
)


class AndroidDiagnosticError(ValueError):
    """Raised when an Android managed diagnostic project, package, or log fails checks."""


def _require(condition: bool, message: str) -> None:
    if not condition:
        raise AndroidDiagnosticError(message)


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _file_sha(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def _canonical(obj: object) -> bytes:
    return json.dumps(obj, allow_nan=False, sort_keys=True, separators=(",", ":")).encode("utf-8")


def _unique_pairs(pairs: list[tuple[str, object]]) -> dict[str, object]:
    result: dict[str, object] = {}
    for key, value in pairs:
        _require(key not in result, f"duplicate JSON key {key!r}")
        result[key] = value
    return result


def _load_json_bytes(raw: bytes, label: str) -> dict:
    try:
        parsed = json.loads(raw.decode("utf-8"), object_pairs_hook=_unique_pairs)
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise AndroidDiagnosticError(f"invalid JSON in {label}: {exc}") from exc
    _require(isinstance(parsed, dict), f"{label} must be a JSON object")
    return parsed


def _load_pinned_json(path: Path, pin: str, label: str) -> dict:
    _require(_HEX64.fullmatch(pin) is not None, f"invalid {label} pin: {pin!r}")
    _require(path.is_file(), f"missing {label}: {path}")
    _check_plain(path)
    raw = path.read_bytes()
    actual = _sha(raw)
    _require(actual == pin, f"{label} digest mismatch: expected {pin}, got {actual}")
    return _load_json_bytes(raw, label)


def _strict_int(obj: dict, key: str) -> int:
    _require(key in obj, f"missing integer field {key!r}")
    value = obj[key]
    _require(type(value) is int, f"expected int for {key!r}, got {type(value).__name__}")
    return value


def _strict_bool(obj: dict, key: str) -> bool:
    _require(key in obj, f"missing boolean field {key!r}")
    value = obj[key]
    _require(type(value) is bool, f"expected bool for {key!r}, got {type(value).__name__}")
    return value


def _strict_str(obj: dict, key: str) -> str:
    _require(key in obj, f"missing string field {key!r}")
    value = obj[key]
    _require(isinstance(value, str), f"expected str for {key!r}, got {type(value).__name__}")
    return value


def _check_plain(path: Path) -> None:
    info = path.lstat()
    _require(
        not stat.S_ISLNK(info.st_mode)
        and not (getattr(info, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)),
        f"linked or reparse entry forbidden: {path}",
    )
    _require(stat.S_ISREG(info.st_mode) or stat.S_ISDIR(info.st_mode), f"unsupported entry type: {path}")


def _repo_root() -> Path | None:
    for parent in Path(__file__).resolve().parents:
        if (parent / "AGENTS.md").is_file() and (parent / "scripts/agent_claims.py").is_file():
            return parent
    return None


def _directory_inventory(root: Path) -> dict[str, str]:
    _check_plain(root)
    _require(root.is_dir(), f"expected directory: {root}")
    inventory: dict[str, str] = {}
    pending = [root]
    while pending:
        current = pending.pop()
        _check_plain(current)
        if current.is_dir():
            pending.extend(sorted(current.iterdir()))
            continue
        _require(current.is_file(), f"non-file entry in {root}: {current}")
        rel = current.relative_to(root).as_posix()
        inventory[rel] = _file_sha(current)
    _require(len({k.casefold() for k in inventory}) == len(inventory), f"case-colliding files in {root}")
    return inventory


def modified_frame2_throw(game: bytes) -> bytes:
    """Return Game.cs with the exact single-line frame-2 throw injection."""
    _require(game.count(FRAME2_THROW_MARKER) == 1, "expected exactly one frame input site in Game.cs")
    _require(FRAME2_THROW_LINE not in game, "Game.cs already contains frame-2 throw injection")
    eol = b"\r\n" if b"\r\n" in game else b"\n"
    return game.replace(FRAME2_THROW_MARKER, FRAME2_THROW_LINE + eol + FRAME2_THROW_MARKER)


def modified_half_opacity(game: bytes) -> bytes:
    """Return Game.cs with TargetOpacity changed from 1.0f to 0.5f."""
    _require(game.count(HALF_OPACITY_BEFORE) == 1, "expected exactly one TargetOpacity = 1.0f site in Game.cs")
    _require(HALF_OPACITY_AFTER not in game, "Game.cs already sets TargetOpacity = 0.5f")
    return game.replace(HALF_OPACITY_BEFORE, HALF_OPACITY_AFTER)


def modified(game: bytes, variant: str = VARIANT_FRAME2_THROW) -> bytes:
    """Transform standard Game.cs bytes into the requested diagnostic variant."""
    _require(isinstance(game, (bytes, bytearray)), "Game.cs payload must be bytes")
    raw = bytes(game)
    if variant == VARIANT_FRAME2_THROW:
        return modified_frame2_throw(raw)
    if variant == VARIANT_HALF_OPACITY:
        return modified_half_opacity(raw)
    raise AndroidDiagnosticError(f"unsupported diagnostic variant: {variant!r}")


def verify_game_cs_diff(normal_bytes: bytes, diag_bytes: bytes, variant: str) -> dict:
    """Verify diag_bytes equals the exact single-edit transform of normal_bytes."""
    expected = modified(normal_bytes, variant)
    _require(diag_bytes != normal_bytes, f"diagnostic Game.cs is unchanged for variant {variant}")
    _require(diag_bytes == expected, f"diagnostic Game.cs is not the single expected {variant} edit")
    return {
        "variant": variant,
        "normalSha256": _sha(normal_bytes),
        "diagnosticSha256": _sha(diag_bytes),
        "exactMatch": True,
    }


def prepare(project: Path, out: Path, variant: str = VARIANT_FRAME2_THROW) -> dict:
    """Prepare a diagnostic Android project copy in a fresh out-of-repo directory."""
    _require(variant in VARIANTS, f"unsupported diagnostic variant: {variant!r}")
    _require(project.exists(), f"missing project directory: {project}")
    _check_plain(project)
    _require(project.is_dir(), f"project path is not a directory: {project}")
    project_resolved = project.resolve(strict=True)

    _require(not out.exists() and not out.is_symlink(), f"output directory must be fresh: {out}")
    out_resolved = out.resolve()
    _require(
        not out_resolved.is_relative_to(project_resolved) and not project_resolved.is_relative_to(out_resolved),
        "output directory must be disjoint from the source project",
    )
    repo = _repo_root()
    if repo is not None:
        _require(
            not out_resolved.is_relative_to(repo),
            f"diagnostic project output must be outside the repository: {out_resolved}",
        )

    entries = list(project_resolved.iterdir())
    names = {p.name for p in entries}
    _require(names == PROJECT_FILES, f"unexpected project inputs: {sorted(names)}")
    source_hashes: dict[str, str] = {}
    for entry in entries:
        _check_plain(entry)
        _require(entry.is_file(), f"project entry must be a regular file: {entry}")
        source_hashes[entry.name] = _file_sha(entry)

    normal_game = (project_resolved / "Game.cs").read_bytes()
    diag_game = modified(normal_game, variant)

    out_resolved.mkdir(parents=True, exist_ok=False)
    for name in sorted(PROJECT_FILES - {"Game.cs"}):
        shutil.copyfile(project_resolved / name, out_resolved / name)
    (out_resolved / "Game.cs").write_bytes(diag_game)

    out_hashes = {name: _file_sha(out_resolved / name) for name in sorted(PROJECT_FILES)}
    for name in sorted(PROJECT_FILES - {"Game.cs"}):
        _require(out_hashes[name] == source_hashes[name], f"copied file hash mismatch for {name}")
        _require(_file_sha(project_resolved / name) == source_hashes[name], f"source {name} mutated during prepare")
    _require(_file_sha(project_resolved / "Game.cs") == source_hashes["Game.cs"], "source Game.cs mutated during prepare")
    _require(out_hashes["Game.cs"] == _sha(diag_game) and out_hashes["Game.cs"] != source_hashes["Game.cs"],
             "diagnostic Game.cs digest check failed")

    return {
        "schema": "nova.platform.android.diagnostic_project.v1",
        "variant": variant,
        "project": str(project_resolved),
        "out": str(out_resolved),
        "sourceGameSha256": source_hashes["Game.cs"],
        "modifiedGameSha256": out_hashes["Game.cs"],
        "files": out_hashes,
    }


def _apk_entries(apk_path: Path) -> dict[str, str]:
    entries: dict[str, str] = {}
    with zipfile.ZipFile(apk_path, "r") as zf:
        for info in zf.infolist():
            name = info.filename
            _require(name not in entries, f"duplicate ZIP entry in APK: {name}")
            entries[name] = _sha(zf.read(info))
    return entries


def _is_managed_assembly_entry(name: str) -> bool:
    return (
        name == "lib/arm64-v8a/libassemblies.arm64-v8a.blob.so"
        or name.startswith("assemblies/")
        or name.endswith(".dll")
    )


def _is_immutable_runtime_lib(name: str) -> bool:
    return any(name == p or name.startswith(p) for p in _IMMUTABLE_RUNTIME_PREFIXES)


def unpack_managed_package(package: Path, pin: str) -> dict:
    """Verify one pinned Android managed development package and return its audited state."""
    _require(package.exists(), f"missing package directory: {package}")
    _check_plain(package)
    _require(package.is_dir(), f"package path is not a directory: {package}")
    package_resolved = package.resolve(strict=True)

    try:
        receipt = va._load_receipt(package_resolved, pin)
    except va.AndroidVerifyError as exc:
        raise AndroidDiagnosticError(str(exc)) from exc

    _require(receipt["target"] == "android", f"expected android target, got {receipt['target']!r}")
    _require(receipt["language"] == "managed", "expected a managed Android application")
    _require(receipt["profile"] == "development",
             "Android managed diagnostics require a development package (shipping forbidden)")
    _require(receipt["linked"] is True, "expected linked=true")
    _require(receipt["entry"] == "NovaGame.apk", f"unexpected entry {receipt['entry']!r}")
    _require(receipt["backend"] in ("gles3", "vulkan"), f"unsupported backend {receipt['backend']!r}")
    for key in ("buildId", "sdkBuildId", "languageBuildId"):
        _require(_HEX64.fullmatch(str(receipt.get(key, ""))) is not None, f"invalid {key}")
    _require(receipt["sdkBuildId"] == receipt["languageBuildId"], "sdkBuildId and languageBuildId mismatch")

    inputs = receipt.get("inputs")
    _require(isinstance(inputs, dict), "receipt missing inputs object")
    _require(inputs.get("target") == "android" and inputs.get("language") == "managed"
             and inputs.get("profile") == "development", "receipt inputs identity mismatch")
    _require(_strict_int(inputs, "abi") == 1, "development Android package must have ABI 1")
    _require(inputs.get("languageBuildId") == receipt["languageBuildId"], "inputs languageBuildId mismatch")
    _require(inputs.get("content") == receipt.get("content"), "inputs content mismatch")
    content = receipt.get("content")
    _require(isinstance(content, dict) and set(content.keys()) == {"p", "q"}, "receipt content must contain p and q")
    for slot in ("p", "q"):
        entry = content[slot]
        _require(isinstance(entry, dict), f"receipt content.{slot} must be an object")
        for field in ("delivery", "buildId", "compatibility", "contentRevision"):
            _require(_HEX64.fullmatch(str(entry.get(field, ""))) is not None,
                     f"invalid content.{slot}.{field}")
    _require(content["p"]["buildId"] == content["q"]["buildId"]
             and content["p"]["compatibility"] == content["q"]["compatibility"]
             and content["p"]["contentRevision"] != content["q"]["contentRevision"]
             and content["p"]["delivery"] != content["q"]["delivery"],
             "content p and q must share build/compatibility with distinct revisions")
    expected_build_id = _sha(_canonical(inputs))
    _require(receipt["buildId"] == expected_build_id,
             f"buildId does not match canonical(inputs): expected {expected_build_id}, got {receipt['buildId']}")

    project_inputs = inputs.get("project")
    source_inputs = inputs.get("sources")
    _require(isinstance(project_inputs, dict) and set(project_inputs.keys()) == PROJECT_FILES,
             "receipt inputs.project must contain exact 4 project files")
    _require(isinstance(source_inputs, dict), "receipt inputs.sources must be an object")
    for name in sorted(PROJECT_FILES):
        _require(_HEX64.fullmatch(str(project_inputs[name])) is not None, f"invalid project hash for {name}")
        _require(source_inputs.get(f"project/{name}") == project_inputs[name],
                 f"inputs.sources['project/{name}'] disagrees with inputs.project['{name}']")

    _require(isinstance(receipt.get("archives"), dict) and bool(receipt["archives"]), "receipt missing archives")

    app_dir = package_resolved / "app"
    inventory = _directory_inventory(app_dir)
    _require(receipt.get("files") == inventory, "deployed app/ inventory differs from receipt.files")

    apk_path = app_dir / "NovaGame.apk"
    try:
        va.inspect_apk_contents(apk_path, receipt)
    except va.AndroidVerifyError as exc:
        raise AndroidDiagnosticError(str(exc)) from exc

    apk_entries = _apk_entries(apk_path)
    host_entry = "lib/arm64-v8a/libnova_android_host.so"
    if "elf" in receipt:
        elf = receipt["elf"]
        _require(isinstance(elf, dict), "receipt elf metadata must be an object")
        _require(elf.get("soSha256") == apk_entries[host_entry],
                 "receipt elf.soSha256 disagrees with APK libnova_android_host.so")

    src_project = package_resolved / "src/project"
    _require(src_project.is_dir(), f"missing src/project in {package_resolved}")
    _check_plain(src_project)
    for name in sorted(PROJECT_FILES):
        src_file = src_project / name
        _require(src_file.is_file(), f"missing src/project/{name}")
        _check_plain(src_file)
        _require(_file_sha(src_file) == project_inputs[name],
                 f"src/project/{name} does not match receipt inputs.project")

    game_cs = (src_project / "Game.cs").read_bytes()
    return {
        "package": package_resolved,
        "pin": pin,
        "receipt": receipt,
        "gameCs": game_cs,
        "apkEntries": apk_entries,
    }


def compare(good: Path, good_pin: str, diag: Path, diag_pin: str,
            variant: str = VARIANT_FRAME2_THROW) -> dict:
    """Verify exact Game.cs diff and strict SHA-256 isolation between standard and diagnostic packages."""
    _require(variant in VARIANTS, f"unsupported diagnostic variant: {variant!r}")
    _require(good.exists() and diag.exists(), "both normal and diagnostic package directories must exist")
    _check_plain(good)
    _check_plain(diag)
    good_resolved = good.resolve(strict=True)
    diag_resolved = diag.resolve(strict=True)
    _require(
        good_resolved != diag_resolved
        and not good_resolved.is_relative_to(diag_resolved)
        and not diag_resolved.is_relative_to(good_resolved),
        "normal and diagnostic packages must be distinct, disjoint directories",
    )
    _require(good_pin != diag_pin, "normal and diagnostic packages must have distinct receipt pins")

    normal = unpack_managed_package(good_resolved, good_pin)
    diagnostic = unpack_managed_package(diag_resolved, diag_pin)

    n_rec = normal["receipt"]
    d_rec = diagnostic["receipt"]
    _require(n_rec["backend"] == d_rec["backend"],
             f"backend mismatch: normal={n_rec['backend']} vs diagnostic={d_rec['backend']}")
    _require(n_rec["sdkBuildId"] == d_rec["sdkBuildId"], "SDK build identity changed between packages")
    _require(n_rec["buildId"] != d_rec["buildId"], "unchanged application buildId")

    diff_info = verify_game_cs_diff(normal["gameCs"], diagnostic["gameCs"], variant)

    left = copy.deepcopy(n_rec["inputs"])
    right = copy.deepcopy(d_rec["inputs"])
    for section, key in (("project", "Game.cs"), ("sources", "project/Game.cs")):
        _require(left[section].pop(key) != right[section].pop(key), f"{section}[{key!r}] unchanged")
    _require(left == right, "unrelated input changes outside Game.cs")
    _require(n_rec["archives"] == d_rec["archives"], "linked SDK archives changed")

    n_files = dict(n_rec["files"])
    d_files = dict(d_rec["files"])
    n_apk_sha = n_files.pop("NovaGame.apk")
    d_apk_sha = d_files.pop("NovaGame.apk")
    _require(n_apk_sha != d_apk_sha, "expected a rebuilt NovaGame.apk")
    _require(n_files == d_files, "deployed p/q content or unrelated app files changed")

    n_apk = normal["apkEntries"]
    d_apk = diagnostic["apkEntries"]
    n_libs = {name for name in n_apk if name.startswith("lib/")}
    d_libs = {name for name in d_apk if name.startswith("lib/")}
    _require(n_libs == d_libs, "native library set inside APK changed")

    host_entry = "lib/arm64-v8a/libnova_android_host.so"
    coreclr_entry = "lib/arm64-v8a/libcoreclr.so"
    _require(n_apk[host_entry] != d_apk[host_entry], "expected a rebuilt libnova_android_host.so")
    _require(n_apk[coreclr_entry] == d_apk[coreclr_entry], "CoreCLR runtime library libcoreclr.so changed")
    for lib_name in sorted(n_libs):
        if _is_immutable_runtime_lib(lib_name):
            _require(n_apk[lib_name] == d_apk[lib_name], f"CoreCLR runtime library changed: {lib_name}")

    n_managed = {name: digest for name, digest in n_apk.items() if _is_managed_assembly_entry(name)}
    d_managed = {name: digest for name, digest in d_apk.items() if _is_managed_assembly_entry(name)}
    _require(bool(n_managed) and n_managed.keys() == d_managed.keys(),
             "missing or mismatched managed assembly payload in APK")
    changed_managed = sorted(name for name in n_managed if n_managed[name] != d_managed[name])
    _require(bool(changed_managed), "expected rebuilt managed assembly payload in diagnostic APK")

    n_assets = {name: digest for name, digest in n_apk.items() if name.startswith("assets/")}
    d_assets = {name: digest for name, digest in d_apk.items() if name.startswith("assets/")}
    _require(n_assets == d_assets, "embedded APK assets/ changed between standard and diagnostic packages")

    if "elf" in n_rec and "elf" in d_rec:
        _require(n_rec["elf"].get("needed") == d_rec["elf"].get("needed"),
                 "ELF DT_NEEDED library linkage changed between packages")
        _require(n_rec["elf"].get("soSha256") != d_rec["elf"].get("soSha256"),
                 "ELF host soSha256 unchanged between packages")

    return {
        "schema": "nova.platform.android.diagnostic_compare.v1",
        "status": "PASSED_OFFLINE_ONLY",
        "deviceExecution": "not_run",
        "variant": variant,
        "backend": n_rec["backend"],
        "profile": "development",
        "language": "managed",
        "normal": {
            "receiptPin": good_pin,
            "buildId": n_rec["buildId"],
            "apkSha256": n_apk_sha,
            "hostSoSha256": n_apk[host_entry],
            "gameCsSha256": diff_info["normalSha256"],
        },
        "diagnostic": {
            "receiptPin": diag_pin,
            "buildId": d_rec["buildId"],
            "apkSha256": d_apk_sha,
            "hostSoSha256": d_apk[host_entry],
            "gameCsSha256": diff_info["diagnosticSha256"],
        },
        "isolation": {
            "exactGameCsDiff": True,
            "coreClrUnchanged": True,
            "contentUnchanged": True,
            "archivesUnchanged": True,
            "hostSoRebuilt": True,
            "managedAssemblyRebuilt": True,
            "rebuiltManagedEntries": changed_managed,
        },
    }


def parse_android_log(log_text: str) -> list[dict]:
    """Extract and strictly parse structured NOVA_ANDROID JSON events from logcat text."""
    events: list[dict] = []
    for lineno, line in enumerate(log_text.splitlines(), 1):
        idx = line.find(_NOVA_ANDROID_PREFIX)
        if idx < 0:
            continue
        payload = line[idx + len(_NOVA_ANDROID_PREFIX):].strip()
        event = _load_json_bytes(payload.encode("utf-8"), f"NOVA_ANDROID line {lineno}")
        name = _strict_str(event, "event")
        _require(bool(name), f"empty event name at line {lineno}")
        events.append(event)
    return events


def check_log(log_text: str, *, build_id: str, backend: str,
              variant: str = VARIANT_FRAME2_THROW, tick_status: int | None = None) -> dict:
    """Validate captured NOVA_ANDROID log events for a managed diagnostic run."""
    _require(variant in VARIANTS, f"unsupported diagnostic variant: {variant!r}")
    _require(backend in ("gles3", "vulkan"), f"unsupported backend: {backend!r}")
    _require(_HEX64.fullmatch(build_id) is not None, f"invalid build_id: {build_id!r}")

    events = parse_android_log(log_text)
    _require(bool(events), "no NOVA_ANDROID events found in log")

    apps = [e for e in events if e["event"] == "application"]
    releases = [e for e in events if e["event"] == "release"]
    presents = [e for e in events if e["event"] == "present"]
    _require(len(apps) == 1, f"expected 1 application event, got {len(apps)}")
    _require(len(releases) == 1, f"expected 1 release event, got {len(releases)}")

    app = apps[0]
    _require(_strict_str(app, "appBuildId") == build_id, "application appBuildId mismatch")
    _require(_strict_str(app, "backend") == backend, "application backend mismatch")
    _require(_strict_bool(app, "managed") is True, "expected managed=true in application event")
    _require(_strict_bool(app, "development") is True, "expected development=true in application event")
    _require(_strict_int(app, "status") == 0, "application open status must be 0")

    rel = releases[0]
    _require(_strict_str(rel, "backend") == backend, "release backend mismatch")
    _require(_strict_int(rel, "status") == 0, "release status must be 0")
    _require(_strict_int(rel, "runtime") == 0, "runtime token not released")
    _require(_strict_bool(rel, "display") is False, "display not released")
    _require(_strict_bool(rel, "state") is False, "application state not released")
    _require(_strict_int(rel, "sourceReferences") == 0, "leaked content sourceReferences on release")

    if variant == VARIANT_FRAME2_THROW:
        if tick_status is not None:
            _require(type(tick_status) is int and tick_status == 9,
                     f"expected frame-2 tick status 9 (Status::Failed), got {tick_status!r}")
        for err in [e for e in events if e["event"] in ("error", "tick_error")]:
            _require(_strict_int(err, "status") == 9, "frame-2 error event must report status 9")
            if "frame" in err:
                _require(_strict_int(err, "frame") == 2, "frame-2 error event must report frame 2")
        _require(len(presents) == 1, f"frame2-throw must present exactly 1 frame, got {len(presents)}")
        first = presents[0]
        _require(_strict_str(first, "backend") == backend, "present backend mismatch")
        _require(_strict_int(first, "frame") == 1 and _strict_int(first, "present") == 1,
                 "frame2-throw first present must be frame 1 / present 1")
        _require(_strict_bool(first, "managed") is True, "expected managed=true on present")
        _require(_strict_int(first, "sdkCalls") == 8 and _strict_int(first, "batched") == 3
                 and _strict_int(first, "copiedBytes") == 24, "unexpected frame-1 SDK workload")
        outfit = _strict_int(first, "outfit")
        _require(outfit == 0, f"expected initial outfit 0 on frame 1, got {outfit}")
        rgba = tuple(_strict_int(first, c) for c in ("r", "g", "b", "a"))
        _require(rgba == FULL_RGB[0] + (255,), f"unexpected frame-1 color {rgba}")
        _require(
            [_strict_int(rel, k) for k in ("frame", "gameFrames", "callbacks", "settled", "cancelled")]
            == [1, 1, 1, 1, 0],
            "frame2-throw release must settle frame 1 with 1 callback and 0 cancellations",
        )
        return {
            "variant": variant,
            "buildId": build_id,
            "backend": backend,
            "presented": 1,
            "expectedTickStatus": 9,
            "released": True,
        }

    # VARIANT_HALF_OPACITY
    errors = [e for e in events if e["event"] in ("error", "tick_error")]
    _require(not errors, f"half-opacity log must not contain error events: {errors}")
    _require(len(presents) >= 1, "half-opacity log must contain at least 1 present event")
    prev_frame = 0
    prev_present = 0
    observed_outfits: set[int] = set()
    for row in presents:
        _require(_strict_str(row, "backend") == backend, "present backend mismatch")
        _require(_strict_bool(row, "managed") is True, "expected managed=true on present")
        frame_no = _strict_int(row, "frame")
        present_no = _strict_int(row, "present")
        _require(frame_no > prev_frame and present_no > prev_present, "non-increasing frame or present sequence")
        prev_frame, prev_present = frame_no, present_no
        _require(_strict_int(row, "sdkCalls") == frame_no * 8
                 and _strict_int(row, "batched") == frame_no * 3
                 and _strict_int(row, "copiedBytes") == frame_no * 24,
                 "unexpected cumulative SDK workload")
        outfit = _strict_int(row, "outfit")
        desired = _strict_int(row, "desired")
        _require(outfit in (0, 1) and desired in (0, 1), "invalid outfit or desired value")
        rgba = tuple(_strict_int(row, c) for c in ("r", "g", "b", "a"))
        expected_rgba = HALF_RGB[outfit] + (255,)
        _require(rgba == expected_rgba,
                 f"half-opacity present color mismatch for outfit {outfit}: expected {expected_rgba}, got {rgba}")
        observed_outfits.add(outfit)

    total_frames = _strict_int(rel, "frame")
    _require(total_frames >= prev_frame, "release frame count behind last present")
    _require(
        [_strict_int(rel, k) for k in ("gameFrames", "callbacks", "settled", "cancelled")]
        == [total_frames, total_frames - 1, total_frames, 1],
        "half-opacity release settlement counts mismatch",
    )
    return {
        "variant": variant,
        "buildId": build_id,
        "backend": backend,
        "presented": len(presents),
        "frames": total_frames,
        "observedOutfits": sorted(observed_outfits),
        "released": True,
    }


def replay(good: Path, good_pin: str, diag: Path, diag_pin: str,
           out: Path, report_pin: str, variant: str = VARIANT_FRAME2_THROW) -> dict:
    """Offline replay: re-verify pinned packages, report.json, and raw logcat.log."""
    _require(out.exists() and out.is_dir(), f"missing evidence directory: {out}")
    _check_plain(out)
    _require(good.exists() and diag.exists(), "both normal and diagnostic package directories must exist")
    _check_plain(good)
    _check_plain(diag)
    out_resolved = out.resolve(strict=True)
    good_resolved = good.resolve(strict=True)
    diag_resolved = diag.resolve(strict=True)
    _require(
        not out_resolved.is_relative_to(good_resolved) and not out_resolved.is_relative_to(diag_resolved),
        "unsafe evidence location inside package directory",
    )

    recorded = _load_pinned_json(out_resolved / "report.json", report_pin, "report.json")
    compared = compare(good_resolved, good_pin, diag_resolved, diag_pin, variant=variant)

    log_path = out_resolved / "logcat.log"
    _require(log_path.is_file(), f"missing logcat.log in {out_resolved}")
    _check_plain(log_path)
    actual_log_sha = _file_sha(log_path)
    _require(recorded.get("logcatSha256") == actual_log_sha, "logcat.log digest mismatch against report.json")

    tick_status = recorded.get("tickStatus")
    log_result = check_log(
        log_path.read_text(encoding="utf-8"),
        build_id=compared["diagnostic"]["buildId"],
        backend=compared["backend"],
        variant=variant,
        tick_status=tick_status,
    )

    expected = {
        "schema": "nova.platform.android.diagnostic_evidence.v1",
        "variant": variant,
        "backend": compared["backend"],
        "normal": compared["normal"],
        "diagnostic": compared["diagnostic"],
        "isolation": compared["isolation"],
        "log": log_result,
        "logcatSha256": actual_log_sha,
    }
    if tick_status is not None:
        expected["tickStatus"] = tick_status
    _require(recorded == expected, "diagnostic report disagrees with recomputed replay")
    return {
        **expected,
        "reportPin": report_pin,
        "replayed": True,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    commands = parser.add_subparsers(dest="command", required=True)

    p_prep = commands.add_parser("prepare", help="prepare a diagnostic project in a fresh out-of-repo directory")
    p_prep.add_argument("--project", type=Path, required=True)
    p_prep.add_argument("--out", type=Path, required=True)
    p_prep.add_argument("--variant", choices=VARIANTS, default=VARIANT_FRAME2_THROW)

    p_cmp = commands.add_parser("compare", help="verify exact Game.cs diff and SHA-256 isolation of two packages")
    p_cmp.add_argument("--package", type=Path, required=True)
    p_cmp.add_argument("--pin", required=True)
    p_cmp.add_argument("--diagnostic", "--fault", dest="diagnostic", type=Path, required=True)
    p_cmp.add_argument("--diagnostic-pin", "--fault-pin", dest="diagnostic_pin", required=True)
    p_cmp.add_argument("--variant", choices=VARIANTS, default=VARIANT_FRAME2_THROW)

    p_rep = commands.add_parser("replay", help="replay saved diagnostic logcat and report against pinned packages")
    p_rep.add_argument("--package", type=Path, required=True)
    p_rep.add_argument("--pin", required=True)
    p_rep.add_argument("--diagnostic", "--fault", dest="diagnostic", type=Path, required=True)
    p_rep.add_argument("--diagnostic-pin", "--fault-pin", dest="diagnostic_pin", required=True)
    p_rep.add_argument("--out", type=Path, required=True)
    p_rep.add_argument("--report-pin", required=True)
    p_rep.add_argument("--variant", choices=VARIANTS, default=VARIANT_FRAME2_THROW)

    args = parser.parse_args(argv)
    try:
        if args.command == "prepare":
            result = prepare(args.project, args.out, variant=args.variant)
        elif args.command == "compare":
            result = compare(args.package, args.pin, args.diagnostic, args.diagnostic_pin, variant=args.variant)
        else:
            result = replay(
                args.package, args.pin, args.diagnostic, args.diagnostic_pin,
                args.out, args.report_pin, variant=args.variant,
            )
    except (AndroidDiagnosticError, OSError) as exc:
        print(f"Android managed diagnostic failed: {exc}", file=sys.stderr)
        return 1
    print(json.dumps(result, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
