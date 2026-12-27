"""Offline Android APK CoreCLR footprint & shipping bloat auditor (LBSHIP-04).

Audits Android arm64-v8a APKs (and NovaAndroid.csproj policy) without external
tools or physical device execution:
- Computes exact per-category uncompressed/compressed byte footprints.
- Enforces shipping isolation of CoreCLR diagnostic libraries
  (`libmscordaccore.so`, `libmscordbi.so`), `.pdb` symbols, `sources.json`,
  and DWARF `.debug_*` sections in `libnova_android_host.so`.
- Verifies Development builds can preserve CoreCLR diagnostic libraries while
  Native builds embed zero CoreCLR/Mono/.dll payloads.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import stat
import struct
import sys
import xml.etree.ElementTree as ET
import zipfile

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import verify_apk as va

SHIPPING_FORBIDDEN_CORECLR_DIAG_LIBS = ("libmscordaccore.so", "libmscordbi.so")
SHIPPING_FORBIDDEN_CORECLR_DIAG_STEMS = ("libmscordaccore", "libmscordbi")
HOST_SO_ENTRY = "lib/arm64-v8a/libnova_android_host.so"
CORECLR_SO_ENTRY = "lib/arm64-v8a/libcoreclr.so"
_HEX64 = re.compile(r"^[0-9a-f]{64}$")


class ManagedFootprintError(ValueError):
    """Raised when an Android APK or project fails managed footprint checks."""


def _require(condition: bool, message: str) -> None:
    if not condition:
        raise ManagedFootprintError(message)


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _check_plain(path: Path) -> None:
    info = path.lstat()
    _require(
        not stat.S_ISLNK(info.st_mode)
        and not (getattr(info, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)),
        f"linked or reparse entry forbidden: {path}",
    )
    _require(stat.S_ISREG(info.st_mode) or stat.S_ISDIR(info.st_mode), f"unsupported entry type: {path}")


def elf64_section_names(elf_bytes: bytes) -> list[str]:
    """Return ELF64 little-endian AArch64 section header names (empty if no section table)."""
    _require(
        len(elf_bytes) >= 64
        and elf_bytes[:4] == b"\x7fELF"
        and elf_bytes[4] == 2
        and elf_bytes[5] == 1
        and elf_bytes[18:20] == b"\xb7\x00",
        "binary is not a 64-bit little-endian AArch64 ELF",
    )
    e_shoff = struct.unpack_from("<Q", elf_bytes, 40)[0]
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", elf_bytes, 58)
    if e_shoff == 0 or e_shnum == 0:
        return []
    _require(e_shentsize >= 64, f"invalid ELF64 e_shentsize: {e_shentsize}")
    table_end = e_shoff + e_shnum * e_shentsize
    _require(table_end <= len(elf_bytes), "truncated ELF64 section header table")
    _require(e_shstrndx < e_shnum, f"invalid ELF64 e_shstrndx {e_shstrndx} >= {e_shnum}")

    shstr_off_hdr = e_shoff + e_shstrndx * e_shentsize
    str_offset, str_size = struct.unpack_from("<QQ", elf_bytes, shstr_off_hdr + 24)
    _require(str_offset + str_size <= len(elf_bytes), "truncated ELF64 shstrtab section")
    shstr = elf_bytes[str_offset:str_offset + str_size]

    names: list[str] = []
    for idx in range(e_shnum):
        hdr_off = e_shoff + idx * e_shentsize
        sh_name = struct.unpack_from("<I", elf_bytes, hdr_off)[0]
        if sh_name >= len(shstr):
            continue
        nul = shstr.find(b"\x00", sh_name)
        raw_name = shstr[sh_name:] if nul < 0 else shstr[sh_name:nul]
        name = raw_name.decode("utf-8", errors="replace")
        if name:
            names.append(name)
    return names


def inspect_apk_footprint(
    apk_path: Path,
    *,
    profile: str,
    language: str,
    backend: str | None = None,
    expected_apk_sha: str | None = None,
    require_dev_diagnostics: bool = False,
) -> dict:
    """Compute exact Android APK footprint breakdown and evaluate shipping-bloat rules."""
    _require(profile in ("development", "shipping"), f"invalid profile: {profile!r}")
    _require(language in ("native", "managed"), f"invalid language: {language!r}")
    if backend is not None:
        _require(backend in ("gles3", "vulkan"), f"invalid backend: {backend!r}")
    _require(apk_path.exists() and apk_path.is_file(), f"missing APK: {apk_path}")
    _check_plain(apk_path)

    apk_bytes = apk_path.read_bytes()
    apk_sha = _sha(apk_bytes)
    if expected_apk_sha is not None:
        _require(_HEX64.fullmatch(expected_apk_sha) is not None, f"invalid APK digest pin: {expected_apk_sha!r}")
        _require(apk_sha == expected_apk_sha, f"APK digest mismatch: expected {expected_apk_sha}, got {apk_sha}")

    seen_names: set[str] = set()
    entries: list[dict] = []
    host_bytes: bytes | None = None

    with zipfile.ZipFile(apk_path, "r") as zf:
        for info in zf.infolist():
            name = info.filename
            _require(name not in seen_names, f"duplicate ZIP entry in APK: {name}")
            seen_names.add(name)
            raw = zf.read(info)
            if name == HOST_SO_ENTRY:
                host_bytes = raw
            entries.append({
                "name": name,
                "uncompressedBytes": len(raw),
                "compressedBytes": info.compress_size,
                "compression": "STORED" if info.compress_type == zipfile.ZIP_STORED else "DEFLATED",
                "sha256": _sha(raw),
            })

    _require(host_bytes is not None, f"APK missing {HOST_SO_ENTRY}")
    host_sections = elf64_section_names(host_bytes)
    host_debug_sections = sorted(s for s in host_sections if s.startswith(".debug"))

    other_abis = sorted(e["name"] for e in entries if e["name"].startswith("lib/") and not e["name"].startswith("lib/arm64-v8a/"))
    mono_libs = sorted(e["name"] for e in entries if "monosgen" in e["name"].lower())
    diag_entries = sorted(
        (e for e in entries if e["name"].startswith("lib/arm64-v8a/") and Path(e["name"]).name in SHIPPING_FORBIDDEN_CORECLR_DIAG_LIBS),
        key=lambda e: e["name"],
    )
    diag_names = {e["name"] for e in diag_entries}
    coreclr_runtime_entries = sorted(
        (e for e in entries if e["name"].startswith("lib/arm64-v8a/") and e["name"] != HOST_SO_ENTRY and e["name"] not in diag_names),
        key=lambda e: e["name"],
    )
    host_entry_rec = next(e for e in entries if e["name"] == HOST_SO_ENTRY)
    asset_entries = [e for e in entries if e["name"].startswith("assets/")]
    other_entries = [
        e for e in entries
        if not e["name"].startswith("lib/") and not e["name"].startswith("assets/")
    ]
    sources_json = sorted(e["name"] for e in entries if e["name"].endswith("sources.json"))
    pdb_entries = sorted(e["name"] for e in entries if e["name"].lower().endswith(".pdb"))
    dll_entries = sorted(e["name"] for e in entries if e["name"].lower().endswith(".dll"))

    def _summarize(group: list[dict]) -> dict:
        return {
            "count": len(group),
            "uncompressedBytes": sum(e["uncompressedBytes"] for e in group),
            "compressedBytes": sum(e["compressedBytes"] for e in group),
        }

    findings: list[dict] = []
    if other_abis:
        findings.append({
            "code": "non_arm64_abi",
            "severity": "error",
            "detail": f"unexpected non-arm64 libraries: {other_abis[:4]}",
            "bytes": sum(e["uncompressedBytes"] for e in entries if e["name"] in other_abis),
        })
    if mono_libs:
        findings.append({
            "code": "forbidden_mono_runtime",
            "severity": "error",
            "detail": f"Mono runtime forbidden in CoreCLR/native APK: {mono_libs}",
            "bytes": sum(e["uncompressedBytes"] for e in entries if e["name"] in mono_libs),
        })

    if language == "native":
        vm_entries = [
            e for e in entries
            if e["name"] in diag_names
            or e["name"] == CORECLR_SO_ENTRY
            or "coreclr" in e["name"].lower()
            or e["name"].lower().endswith(".dll")
        ]
        if vm_entries:
            findings.append({
                "code": "native_vm_contamination",
                "severity": "error",
                "detail": f"native no-VM APK embeds CLR/managed files: {[e['name'] for e in vm_entries[:5]]}",
                "bytes": sum(e["uncompressedBytes"] for e in vm_entries),
            })
    else:
        if CORECLR_SO_ENTRY not in seen_names:
            findings.append({
                "code": "missing_coreclr_runtime",
                "severity": "error",
                "detail": f"managed Android APK missing {CORECLR_SO_ENTRY}",
                "bytes": 0,
            })
        if profile == "shipping" and diag_entries:
            findings.append({
                "code": "shipping_coreclr_diag_bloat",
                "severity": "error",
                "detail": (
                    "shipping managed APK must exclude CoreCLR diagnostic libraries: "
                    + ", ".join(Path(e["name"]).name for e in diag_entries)
                ),
                "bytes": sum(e["uncompressedBytes"] for e in diag_entries),
                "compressedBytes": sum(e["compressedBytes"] for e in diag_entries),
                "files": [e["name"] for e in diag_entries],
            })
        if profile == "development" and require_dev_diagnostics:
            present_names = {Path(e["name"]).name for e in diag_entries}
            missing_diag = [lib for lib in SHIPPING_FORBIDDEN_CORECLR_DIAG_LIBS if lib not in present_names]
            if missing_diag:
                findings.append({
                    "code": "missing_dev_coreclr_diagnostics",
                    "severity": "error",
                    "detail": f"development managed APK missing expected CoreCLR diagnostic libraries: {missing_diag}",
                    "bytes": 0,
                })

    if profile == "shipping":
        if sources_json:
            findings.append({
                "code": "shipping_sources_json",
                "severity": "error",
                "detail": f"shipping APK must not contain sources.json: {sources_json}",
                "bytes": sum(e["uncompressedBytes"] for e in entries if e["name"] in sources_json),
            })
        if pdb_entries:
            findings.append({
                "code": "shipping_pdb_symbols",
                "severity": "error",
                "detail": f"shipping APK must not contain PDB symbols: {pdb_entries}",
                "bytes": sum(e["uncompressedBytes"] for e in entries if e["name"] in pdb_entries),
            })
        if host_debug_sections:
            findings.append({
                "code": "shipping_host_debug_sections",
                "severity": "error",
                "detail": f"shipping libnova_android_host.so retains DWARF debug sections: {host_debug_sections[:6]}",
                "bytes": host_entry_rec["uncompressedBytes"],
            })

    return {
        "schema": "nova.platform.android.managed_footprint.v1",
        "status": "PASSED_OFFLINE_ONLY" if not findings else "FAILED_OFFLINE_ONLY",
        "deviceExecution": "not_run",
        "profile": profile,
        "language": language,
        "backend": backend,
        "apkSha256": apk_sha,
        "totals": {
            "apkFileBytes": len(apk_bytes),
            "uncompressedBytes": sum(e["uncompressedBytes"] for e in entries),
            "compressedBytes": sum(e["compressedBytes"] for e in entries),
            "entryCount": len(entries),
            "nativeLibCount": sum(1 for e in entries if e["name"].startswith("lib/arm64-v8a/")),
        },
        "categories": {
            "hostLibrary": _summarize([host_entry_rec]),
            "coreClrRuntime": _summarize(coreclr_runtime_entries),
            "coreClrDiagnostics": _summarize(diag_entries),
            "assets": _summarize(asset_entries),
            "other": _summarize(other_entries),
        },
        "coreClrDiagnostics": {
            "files": [
                {
                    "name": e["name"],
                    "uncompressedBytes": e["uncompressedBytes"],
                    "compressedBytes": e["compressedBytes"],
                    "sha256": e["sha256"],
                }
                for e in diag_entries
            ],
            "uncompressedBytes": sum(e["uncompressedBytes"] for e in diag_entries),
            "compressedBytes": sum(e["compressedBytes"] for e in diag_entries),
            "developmentDiagnosticsPresent": {
                Path(e["name"]).name for e in diag_entries
            } == set(SHIPPING_FORBIDDEN_CORECLR_DIAG_LIBS),
        },
        "hostElfDebugSections": host_debug_sections,
        "dllCount": len(dll_entries),
        "findings": findings,
    }


def audit_package(
    package_dir: Path,
    pin: str,
    *,
    require_dev_diagnostics: bool = False,
    fail_on_findings: bool = True,
) -> dict:
    """Pin receipt.json and audit app/NovaGame.apk footprint & shipping bloat."""
    _require(package_dir.exists() and package_dir.is_dir(), f"missing package directory: {package_dir}")
    _check_plain(package_dir)
    pkg_resolved = package_dir.resolve(strict=True)
    try:
        receipt = va._load_receipt(pkg_resolved, pin)
    except va.AndroidVerifyError as exc:
        raise ManagedFootprintError(str(exc)) from exc

    apk_path = pkg_resolved / "app/NovaGame.apk"
    expected_apk_sha = receipt.get("files", {}).get("NovaGame.apk")
    report = inspect_apk_footprint(
        apk_path,
        profile=receipt["profile"],
        language=receipt["language"],
        backend=receipt["backend"],
        expected_apk_sha=expected_apk_sha,
        require_dev_diagnostics=require_dev_diagnostics,
    )
    report["buildId"] = receipt["buildId"]
    report["receiptPin"] = pin
    if fail_on_findings and report["findings"]:
        codes = ", ".join(f["code"] for f in report["findings"])
        raise ManagedFootprintError(
            f"Android APK footprint audit failed ({codes}): {report['findings'][0]['detail']}"
        )
    return report


def inspect_csproj_policy(csproj_path: Path) -> dict:
    """Verify NovaAndroid.csproj strips CoreCLR diagnostic libs in Shipping and keeps them in Development."""
    _require(csproj_path.exists() and csproj_path.is_file(), f"missing csproj: {csproj_path}")
    _check_plain(csproj_path)
    try:
        tree = ET.parse(csproj_path)
    except ET.ParseError as exc:
        raise ManagedFootprintError(f"invalid XML in {csproj_path}: {exc}") from exc
    root = tree.getroot()

    shipping_cond = "'$(NovaDevelopment)' != 'true'"
    excluded_stems: set[str] = set()
    for group in root.findall("ItemGroup"):
        if (group.attrib.get("Condition") or "").strip() == shipping_cond:
            for item in group.findall("_ExcludedNativeLibraries"):
                inc = (item.attrib.get("Include") or "").strip()
                if inc:
                    excluded_stems.add(inc)
    for stem in SHIPPING_FORBIDDEN_CORECLR_DIAG_STEMS:
        _require(stem in excluded_stems, f"{csproj_path} missing shipping _ExcludedNativeLibraries for {stem}")

    strip_targets = [
        t for t in root.findall("Target")
        if (t.attrib.get("Condition") or "").strip() == shipping_cond
        and "_IncludeNativeSystemLibraries" in (t.attrib.get("AfterTargets") or "")
    ]
    _require(bool(strip_targets), f"{csproj_path} missing shipping AfterTargets='_IncludeNativeSystemLibraries' strip target")
    target_xml = ET.tostring(strip_targets[0], encoding="unicode")
    for lib in SHIPPING_FORBIDDEN_CORECLR_DIAG_LIBS:
        _require(lib in target_xml, f"{csproj_path} shipping strip target missing {lib}")
    _require("FrameworkNativeLibrary" in target_xml, f"{csproj_path} shipping strip target must prune FrameworkNativeLibrary")

    debug_sym_props = [
        p for pg in root.findall("PropertyGroup")
        for p in pg.findall("AndroidIncludeDebugSymbols")
        if (p.attrib.get("Condition") or "").strip() == shipping_cond and (p.text or "").strip().lower() == "false"
    ]
    _require(bool(debug_sym_props), f"{csproj_path} must disable AndroidIncludeDebugSymbols in shipping")

    manifest_props = [
        p for pg in root.findall("PropertyGroup")
        for p in pg.findall("AndroidManifest")
        if "AndroidManifest.xml" in (p.text or "")
    ]
    _require(bool(manifest_props), f"{csproj_path} must wire AndroidManifest.xml when present")

    return {
        "schema": "nova.platform.android.csproj_policy.v1",
        "csproj": str(csproj_path.resolve()),
        "excludedStems": sorted(excluded_stems),
        "stripTarget": strip_targets[0].attrib.get("Name", ""),
        "shippingDisablesDebugSymbols": True,
        "manifestWired": True,
    }


def scan_packages_dir(root_dir: Path) -> dict:
    """Read-only scan of all Android packages containing receipt.json + app/NovaGame.apk under root_dir."""
    _require(root_dir.exists() and root_dir.is_dir(), f"missing scan directory: {root_dir}")
    _check_plain(root_dir)
    resolved = root_dir.resolve(strict=True)
    results: dict[str, dict] = {}
    for receipt_path in sorted(resolved.glob("*/receipt.json")):
        pkg_dir = receipt_path.parent
        if not (pkg_dir / "app/NovaGame.apk").is_file():
            continue
        pin = _sha(receipt_path.read_bytes())
        results[pkg_dir.name] = audit_package(pkg_dir, pin, fail_on_findings=False)
    return {
        "schema": "nova.platform.android.footprint_scan.v1",
        "deviceExecution": "not_run",
        "root": str(resolved),
        "packageCount": len(results),
        "packages": results,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--package", type=Path, help="pinned Android package directory containing receipt.json & app/")
    mode.add_argument("--scan-dir", type=Path, help="directory of Android packages to audit read-only")
    mode.add_argument("--csproj", type=Path, help="verify NovaAndroid.csproj shipping strip policy")
    parser.add_argument("--pin", help="expected lowercase 64-hex SHA-256 of receipt.json (required with --package)")
    parser.add_argument("--require-dev-diagnostics", action="store_true",
                        help="require libmscordaccore.so & libmscordbi.so in development managed APKs")
    parser.add_argument("--report-only", action="store_true",
                        help="emit JSON report even when findings are present (still exits 1 if findings exist)")
    args = parser.parse_args(argv)
    try:
        if args.csproj is not None:
            result = inspect_csproj_policy(args.csproj)
            print(json.dumps(result, indent=2, sort_keys=True))
            return 0
        if args.scan_dir is not None:
            result = scan_packages_dir(args.scan_dir)
            print(json.dumps(result, indent=2, sort_keys=True))
            has_findings = any(pkg["findings"] for pkg in result["packages"].values())
            return 1 if (has_findings and not args.report_only) else 0
        _require(bool(args.pin), "--pin is required with --package")
        result = audit_package(
            args.package,
            args.pin,
            require_dev_diagnostics=args.require_dev_diagnostics,
            fail_on_findings=not args.report_only,
        )
    except (ManagedFootprintError, OSError) as exc:
        print(f"Android managed footprint audit failed: {exc}", file=sys.stderr)
        return 1
    print(json.dumps(result, indent=2, sort_keys=True))
    return 1 if result["findings"] else 0


if __name__ == "__main__":
    raise SystemExit(main())
