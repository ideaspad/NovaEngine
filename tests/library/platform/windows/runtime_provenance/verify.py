"""LBSHIP-01 Windows CoreCLR runtime provenance generator and fail-closed verifier.

Generates and verifies a cryptographically pinned `nova.library.runtime_provenance.v1`
manifest for the Microsoft-signed .NET 10 app-local runtime binaries shipped with a
Windows managed package.

Pure Python 3.11+ standard library only. Never executes target game binaries.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath
import re
import stat
import subprocess
import sys

SCHEMA = "nova.library.runtime_provenance.v1"
TARGET = "windows"
RUNTIME_NAME = "Microsoft.NETCore.App"
VENDOR = "Microsoft Corporation"
ALLOWED_RULE_IDS = ["LOCAL_WORKSPACE_PATH"]
ALLOWED_PREFIXES = ["D:/a/_work/1/s/src/runtime/"]

# Signed win-x64 10.0.16 binaries from SDK 10.0.405 use a different build drive.
# Bind it to the exact upstream files, never infer it from strings in the app.
_WIN_X64_16 = {
    "hostfxr.dll": "a9079f418d751ceb5242da26c18eebc902cf7d6a5f736cccaad0da050fd9ab12",
    "clrgc.dll": "0bcfa6346379d470738bd8bbe84be02c65d39b2513238bf26cbf16b3f0fe6174",
    "clrjit.dll": "6cf6baa059419173a82f5b22b683251779e4547ec27bc22f145373f3346255a4",
    "coreclr.dll": "14e0754bf3a6ac6643d16b1813ac716eb20193ec741e2614c73f1b6e3b4495b2",
    "hostpolicy.dll": "b73a6a481080d43c40aa2dcb23fa77af724c1061c8174fed8ab84f87519da703",
    "mscorrc.dll": "f2a55cf25144049cdf78d55e02803ffc2d4fc6071b3cc316dabb27dcbd10422b",
}


def _build_prefixes(version: str, rel: str, digest: str) -> list[str]:
    if version == "10.0.16" and _WIN_X64_16.get(PurePosixPath(rel).name) == digest:
        return ["C:/a/_work/1/s/src/runtime/"]
    return list(ALLOWED_PREFIXES)

_VERSION_RE = re.compile(r"10\.0\.\d+")
_HEX64_RE = re.compile(r"[0-9a-f]{64}")

_REQUIRED_FRAMEWORK_NATIVE_DLLS = (
    "hostpolicy.dll",
    "coreclr.dll",
    "clrjit.dll",
    "clrgc.dll",
    "mscorrc.dll",
)
_OPTIONAL_FRAMEWORK_NATIVE_DLLS = (
    "System.IO.Compression.Native.dll",
)
_FORBIDDEN_EXACT = frozenset({
    "createdump.exe",
    "mscordbi.dll",
    "mscordaccore.dll",
    "clretwrc.dll",
    "clrgcexp.dll",
    "msquic.dll",
})
_FORBIDDEN_PREFIXES = (
    "mscordaccore_",
    "microsoft.diasymreader",
)


def _require(ok: bool, message: str) -> None:
    if not ok:
        raise ValueError(message)


def _sha256_bytes(raw: bytes) -> str:
    return hashlib.sha256(raw).hexdigest()


def _sha256_file(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def _reject_symlink(path: Path) -> None:
    try:
        info = path.lstat()
    except OSError as exc:
        raise ValueError(f"cannot stat {path}: {exc}") from exc
    if path.is_symlink() or bool(getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
        raise ValueError(f"symlink or reparse point rejected: {path}")


def _safe_child(root: Path, relative: str) -> Path:
    _require(
        bool(relative)
        and "\\" not in relative
        and not relative.startswith("/")
        and "\x00" not in relative,
        f"unsafe relative path: {relative!r}",
    )
    parts = PurePosixPath(relative).parts
    _require(bool(parts) and all(p not in ("", ".", "..") for p in parts), f"unsafe path segments: {relative!r}")
    _reject_symlink(root)
    cur = root
    for part in parts:
        cur = cur / part
        _reject_symlink(cur)
    _require(cur.is_file(), f"missing or non-regular file: {cur}")
    return cur


def _load_json_strict(raw: bytes, label: str) -> dict:
    def unique_pairs(pairs: list[tuple[str, object]]) -> dict[str, object]:
        obj: dict[str, object] = {}
        for k, v in pairs:
            if k in obj:
                raise ValueError(f"duplicate JSON key {k!r} in {label}")
            obj[k] = v
        return obj

    try:
        doc = json.loads(raw.decode("utf-8"), object_pairs_hook=unique_pairs)
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise ValueError(f"invalid JSON in {label}: {exc}") from exc
    _require(isinstance(doc, dict), f"expected JSON object in {label}")
    return doc


def _is_forbidden_debug_binary(name: str) -> bool:
    leaf = PurePosixPath(name).name.casefold()
    if leaf in _FORBIDDEN_EXACT:
        return True
    if leaf.endswith(".exe"):
        return True
    return any(leaf.startswith(prefix) and leaf.endswith(".dll") for prefix in _FORBIDDEN_PREFIXES)


def _walk_dotnet_dir(dotnet_dir: Path) -> list[str]:
    _reject_symlink(dotnet_dir)
    _require(dotnet_dir.is_dir(), f"missing dotnet directory: {dotnet_dir}")
    files: list[str] = []
    stack = [dotnet_dir]
    while stack:
        current = stack.pop()
        for child in sorted(current.iterdir(), key=lambda p: p.name):
            _reject_symlink(child)
            if child.is_dir():
                stack.append(child)
            elif child.is_file():
                files.append(child.relative_to(dotnet_dir).as_posix())
            else:
                raise ValueError(f"non-regular file rejected: {child}")
    files.sort()
    _require(len({f.casefold() for f in files}) == len(files), f"case-colliding files in {dotnet_dir}")
    return files


def _detect_runtime_version(app_dir: Path) -> str:
    shared_root = app_dir / "dotnet" / "shared" / RUNTIME_NAME
    for ancestor in (app_dir, app_dir / "dotnet", app_dir / "dotnet" / "shared", shared_root):
        _reject_symlink(ancestor)
    _require(shared_root.is_dir(), f"missing {RUNTIME_NAME} directory under {app_dir}")
    versions = sorted(
        child.name
        for child in shared_root.iterdir()
        if child.is_dir() and _VERSION_RE.fullmatch(child.name)
    )
    _require(len(versions) == 1, f"expected exactly one .NET 10 runtime version in {shared_root}, found {versions}")
    return versions[0]


def _check_authenticode_batch(paths: list[Path]) -> dict[Path, tuple[str, str]]:
    """Query Windows Authenticode signature status and signer subject for each file."""
    _require(sys.platform == "win32", "--verify-authenticode is only supported on Windows")
    if not paths:
        return {}
    script = (
        "$ErrorActionPreference = 'Stop'; "
        # A child of pwsh can inherit PowerShell 7's incompatible Security
        # and Utility modules. Use the built-ins of this Windows PowerShell.
        "$env:PSModulePath = [IO.Path]::Combine($PSHOME, 'Modules'); "
        "[Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false); "
        "$paths = ConvertFrom-Json -InputObject ($input -join ''); "
        "$out = foreach ($p in $paths) { "
        "  $sig = Get-AuthenticodeSignature -LiteralPath $p; "
        "  [PSCustomObject]@{ "
        "    path = $p; "
        "    status = [string]$sig.Status; "
        "    subject = if ($null -ne $sig.SignerCertificate) { [string]$sig.SignerCertificate.Subject } else { '' } "
        "  } "
        "}; "
        "ConvertTo-Json -InputObject @($out) -Compress"
    )
    proc = subprocess.run(
        ["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", script],
        # Windows PowerShell decodes $input with the console code page before
        # the script runs. ASCII JSON escapes preserve every input path.
        input=(json.dumps(list(map(str, paths)), ensure_ascii=True) + "\n").encode("ascii"),
        capture_output=True,
        check=False,
        timeout=60,
    )
    _require(
        proc.returncode == 0,
        f"Authenticode check failed (exit {proc.returncode}): {proc.stderr.decode('utf-8', errors='replace').strip()}",
    )
    raw = proc.stdout.decode("utf-8-sig").strip()
    try:
        rows = json.loads(raw)
    except json.JSONDecodeError as exc:
        raise ValueError(f"invalid Authenticode output JSON: {exc}") from exc
    if isinstance(rows, dict):
        rows = [rows]
    _require(isinstance(rows, list) and len(rows) == len(paths), "incomplete Authenticode response")
    results: dict[Path, tuple[str, str]] = {}
    for expected_path, row in zip(paths, rows, strict=True):
        _require(isinstance(row, dict), "malformed Authenticode row")
        _require(row.get("path") == str(expected_path), "Authenticode response path mismatch")
        status = str(row.get("status", ""))
        subject = str(row.get("subject", ""))
        _require(
            status == "Valid",
            f"invalid Authenticode signature for {expected_path}: status={status!r}",
        )
        _require(
            f"O={VENDOR}" in subject,
            f"Authenticode signer for {expected_path} is not {VENDOR}: {subject!r}",
        )
        results[expected_path] = (status, subject)
    return results


def _canonical_json(doc: dict) -> bytes:
    return (json.dumps(doc, sort_keys=True, indent=2, allow_nan=False) + "\n").encode("utf-8")


def _required_rel_paths(version: str) -> list[str]:
    framework_prefix = f"dotnet/shared/{RUNTIME_NAME}/{version}"
    return [
        f"dotnet/host/fxr/{version}/hostfxr.dll",
        *(f"{framework_prefix}/{name}" for name in _REQUIRED_FRAMEWORK_NATIVE_DLLS),
    ]


def _optional_rel_paths(version: str) -> list[str]:
    framework_prefix = f"dotnet/shared/{RUNTIME_NAME}/{version}"
    return [f"{framework_prefix}/{name}" for name in _OPTIONAL_FRAMEWORK_NATIVE_DLLS]


def generate(
    *,
    dotnet_root: Path,
    app_dir: Path,
    out_path: Path,
    verify_authenticode: bool = False,
) -> dict:
    """Generate a deterministic runtime provenance manifest from a verified app and dotnet root."""
    _reject_symlink(dotnet_root)
    _reject_symlink(app_dir)
    _require(dotnet_root.is_dir(), f"missing dotnet root: {dotnet_root}")
    _require(app_dir.is_dir(), f"missing app directory: {app_dir}")
    resolved_out = out_path.resolve()
    _require(
        not resolved_out.is_relative_to(app_dir.resolve())
        and not resolved_out.is_relative_to(dotnet_root.resolve()),
        "manifest output path must be outside --app and --dotnet-root",
    )

    dotnet_files = _walk_dotnet_dir(app_dir / "dotnet")
    forbidden = [f for f in dotnet_files if _is_forbidden_debug_binary(f)]
    _require(not forbidden, f"forbidden debug/diagnostic binaries present in app/dotnet: {forbidden}")

    version = _detect_runtime_version(app_dir)
    selected_rels = list(_required_rel_paths(version))
    dotnet_file_set = {"dotnet/" + f for f in dotnet_files}
    for opt_rel in _optional_rel_paths(version):
        if opt_rel in dotnet_file_set:
            selected_rels.append(opt_rel)

    app_paths: dict[str, Path] = {}
    root_paths: dict[str, Path] = {}
    digests: dict[str, str] = {}
    for rel in sorted(selected_rels):
        app_file = _safe_child(app_dir, rel)
        root_rel = rel[len("dotnet/"):]
        root_file = _safe_child(dotnet_root, root_rel)
        app_sha = _sha256_file(app_file)
        root_sha = _sha256_file(root_file)
        _require(
            app_sha == root_sha,
            f"byte-for-byte mismatch between app and dotnet-root for {rel}: {app_sha} != {root_sha}",
        )
        app_paths[rel] = app_file
        root_paths[rel] = root_file
        digests[rel] = app_sha

    auth_subjects: dict[str, str] = {}
    if verify_authenticode:
        checked = _check_authenticode_batch([app_paths[rel] for rel in sorted(selected_rels)])
        for rel in sorted(selected_rels):
            auth_subjects[rel] = checked[app_paths[rel]][1]

    files_section: dict[str, dict] = {}
    for rel in sorted(selected_rels):
        entry: dict[str, object] = {
            "sha256": digests[rel],
            "allowedRuleIds": list(ALLOWED_RULE_IDS),
            "allowedPrefixes": _build_prefixes(version, rel, digests[rel]),
        }
        if verify_authenticode:
            entry["authenticodeSubject"] = auth_subjects[rel]
        files_section[rel] = entry

    manifest = {
        "schema": SCHEMA,
        "target": TARGET,
        "runtimeName": RUNTIME_NAME,
        "runtimeVersion": version,
        "vendor": VENDOR,
        "files": files_section,
    }
    encoded = _canonical_json(manifest)
    manifest_sha = _sha256_bytes(encoded)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    if out_path.exists():
        _reject_symlink(out_path)
    out_path.write_bytes(encoded)
    _require(_sha256_file(out_path) == manifest_sha, f"short write to {out_path}")
    return {
        "status": "GENERATED",
        "schema": SCHEMA,
        "manifest": str(out_path),
        "manifestSha256": manifest_sha,
        "runtimeVersion": version,
        "fileCount": len(files_section),
        "authenticodeVerified": verify_authenticode,
        "files": sorted(files_section),
    }


def verify(
    *,
    manifest_path: Path,
    pin: str,
    app_dir: Path,
    dotnet_root: Path,
    verify_authenticode: bool = False,
) -> dict:
    """Fail-closed verification of a pinned Windows CoreCLR runtime provenance manifest."""
    _require(isinstance(pin, str) and _HEX64_RE.fullmatch(pin) is not None, "invalid manifest SHA-256 pin")
    _reject_symlink(manifest_path)
    _require(manifest_path.is_file(), f"missing manifest file: {manifest_path}")
    _reject_symlink(app_dir)
    _require(app_dir.is_dir(), f"missing app directory: {app_dir}")
    _reject_symlink(dotnet_root)
    _require(dotnet_root.is_dir(), f"missing dotnet root: {dotnet_root}")

    raw = manifest_path.read_bytes()
    actual_pin = _sha256_bytes(raw)
    _require(actual_pin == pin, f"manifest SHA-256 pin mismatch: expected {pin}, got {actual_pin}")
    doc = _load_json_strict(raw, str(manifest_path))

    required_top = {"schema", "target", "runtimeName", "runtimeVersion", "vendor", "files"}
    _require(set(doc.keys()) == required_top, f"unexpected manifest keys: {sorted(doc.keys())}")
    _require(doc["schema"] == SCHEMA, f"unsupported schema: {doc['schema']!r}")
    _require(doc["target"] == TARGET, f"unexpected target: {doc['target']!r}")
    _require(doc["runtimeName"] == RUNTIME_NAME, f"unexpected runtimeName: {doc['runtimeName']!r}")
    version = doc["runtimeVersion"]
    _require(isinstance(version, str) and _VERSION_RE.fullmatch(version) is not None,
             f"invalid runtimeVersion: {version!r}")
    _require(doc["vendor"] == VENDOR, f"unexpected vendor: {doc['vendor']!r}")
    files_doc = doc["files"]
    _require(isinstance(files_doc, dict) and bool(files_doc), "manifest files map must be a non-empty object")

    dotnet_files = _walk_dotnet_dir(app_dir / "dotnet")
    forbidden = [f for f in dotnet_files if _is_forbidden_debug_binary(f)]
    _require(not forbidden, f"forbidden debug/diagnostic binaries present in app/dotnet: {forbidden}")

    detected_version = _detect_runtime_version(app_dir)
    _require(detected_version == version,
             f"runtime version mismatch: app has {detected_version}, manifest declares {version}")

    expected_required = set(_required_rel_paths(version))
    expected_optional = set(_optional_rel_paths(version))
    allowed_manifest_paths = expected_required | expected_optional
    manifest_paths = set(files_doc.keys())
    _require(len({p.casefold() for p in manifest_paths}) == len(manifest_paths), "ambiguous file keys in manifest")
    missing_required = sorted(expected_required - manifest_paths)
    _require(not missing_required, f"manifest missing required runtime binaries: {missing_required}")
    unexpected_paths = sorted(manifest_paths - allowed_manifest_paths)
    _require(not unexpected_paths, f"manifest contains unapproved or forbidden runtime entries: {unexpected_paths}")

    dotnet_file_set = {"dotnet/" + f for f in dotnet_files}
    for opt_rel in sorted(expected_optional):
        if opt_rel in dotnet_file_set:
            _require(opt_rel in manifest_paths, f"unpinned optional runtime binary present in app: {opt_rel}")

    app_paths: dict[str, Path] = {}
    verified_files: dict[str, dict] = {}
    for rel in sorted(files_doc):
        _require(rel.startswith("dotnet/"), f"runtime file must reside under dotnet/: {rel}")
        _require(not _is_forbidden_debug_binary(rel), f"forbidden binary listed in manifest: {rel}")
        entry = files_doc[rel]
        _require(isinstance(entry, dict), f"manifest entry for {rel} must be an object")
        _require(
            set(entry.keys()) <= {"sha256", "allowedRuleIds", "allowedPrefixes", "authenticodeSubject"},
            f"unexpected keys in manifest entry for {rel}: {sorted(entry.keys())}",
        )
        expected_sha = entry.get("sha256")
        _require(isinstance(expected_sha, str) and _HEX64_RE.fullmatch(expected_sha) is not None,
                 f"invalid sha256 for {rel}")
        rule_ids = entry.get("allowedRuleIds")
        _require(
            isinstance(rule_ids, list) and rule_ids == ALLOWED_RULE_IDS,
            f"invalid allowedRuleIds for {rel}: {rule_ids!r}",
        )
        prefixes = entry.get("allowedPrefixes")
        _require(
            prefixes == _build_prefixes(version, rel, expected_sha),
            f"invalid allowedPrefixes for {rel}: {prefixes!r}",
        )

        app_file = _safe_child(app_dir, rel)
        root_file = _safe_child(dotnet_root, rel[len("dotnet/"):])
        app_sha = _sha256_file(app_file)
        root_sha = _sha256_file(root_file)
        _require(app_sha == expected_sha, f"app binary digest mismatch for {rel}: {app_sha} != {expected_sha}")
        _require(root_sha == expected_sha, f"dotnet-root binary digest mismatch for {rel}: {root_sha} != {expected_sha}")
        app_paths[rel] = app_file
        verified_files[rel] = {"sha256": expected_sha}

    if verify_authenticode:
        checked = _check_authenticode_batch([app_paths[rel] for rel in sorted(app_paths)])
        for rel in sorted(app_paths):
            declared_subject = files_doc[rel].get("authenticodeSubject")
            _require(
                isinstance(declared_subject, str) and f"O={VENDOR}" in declared_subject,
                f"manifest missing valid authenticodeSubject for {rel}",
            )
            status, actual_subject = checked[app_paths[rel]]
            _require(
                actual_subject == declared_subject,
                f"Authenticode subject mismatch for {rel}: expected {declared_subject!r}, got {actual_subject!r}",
            )
            verified_files[rel]["authenticodeStatus"] = status
            verified_files[rel]["authenticodeSubject"] = actual_subject

    return {
        "status": "MATCHED",
        "schema": SCHEMA,
        "manifestPin": pin,
        "target": TARGET,
        "runtimeName": RUNTIME_NAME,
        "runtimeVersion": version,
        "vendor": VENDOR,
        "fileCount": len(verified_files),
        "authenticodeVerified": verify_authenticode,
        "notVerified": [] if verify_authenticode else ["authenticode"],
        "files": verified_files,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    sub = parser.add_subparsers(dest="command", required=True)

    gen = sub.add_parser("generate", help="generate a pinned Windows runtime provenance manifest", allow_abbrev=False)
    gen.add_argument("--dotnet-root", type=Path, required=True)
    gen.add_argument("--app", type=Path, required=True)
    gen.add_argument("--out", type=Path, required=True)
    gen.add_argument("--verify-authenticode", action="store_true")

    chk = sub.add_parser("verify", help="verify an app and dotnet-root against a pinned manifest", allow_abbrev=False)
    chk.add_argument("--manifest", type=Path, required=True)
    chk.add_argument("--pin", required=True)
    chk.add_argument("--app", type=Path, required=True)
    chk.add_argument("--dotnet-root", type=Path, required=True)
    chk.add_argument("--verify-authenticode", action="store_true")

    args = parser.parse_args(argv)
    try:
        if args.command == "generate":
            result = generate(
                dotnet_root=args.dotnet_root,
                app_dir=args.app,
                out_path=args.out,
                verify_authenticode=args.verify_authenticode,
            )
        else:
            result = verify(
                manifest_path=args.manifest,
                pin=args.pin,
                app_dir=args.app,
                dotnet_root=args.dotnet_root,
                verify_authenticode=args.verify_authenticode,
            )
    except (ValueError, OSError, TypeError, LookupError, RuntimeError, subprocess.SubprocessError) as exc:
        print(json.dumps({"status": "REJECTED", "error": str(exc)}, sort_keys=True))
        return 1
    print(json.dumps(result, sort_keys=True, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
