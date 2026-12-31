"""Pure-Python 3.11+ offline LBPORT-03 iOS managed probe & receipt verifier.

Validates:
  1. A managed iOS probe source directory (`--probe-dir`, e.g.
     `probes/library_managed/ios/`) for ADR-0031 & NativeAOT static compliance
     (`net10.0-ios`, `ios-arm64`, `SupportedOSPlatformVersion=15.0`,
     `PublishAot=true`, `UseInterpreter=false`, `PublishTrimmed=true`, static
     native linking with zero `.dylib`/dynamic frameworks, `Transport.Run()`,
     `[UnmanagedCallersOnly]`, stale-callback lifecycle contract, zero dynamic
     codegen/JIT, and honest `MAC-HANDOFF-REQUIRED` documentation).
  2. A pinned `nova.library.managed.ios.probe.v1` execution receipt (`--receipt`
     with optional `--pin`), enforcing physical iPhone/iPad metadata (rejecting
     Simulator, Apple2/pre-Apple3 devices, and iOS < 15.0), Xcode 27+, exact
     64-bit arm64 V04 transport-vector numeric parity (`vectors=22`,
     `pointerBits=64`, `batchBytes=48`, `resultBytes=12`, `staleCallbacks=0`,
     `callbacks=1`, distinct positive uint32 tokens), and pause/resume
     stale-callback rejection across native instances.

  3. Generate a v2 receipt from --metadata and --device-log with --emit-receipt.
     Replay v2 with --receipt and the original --device-log.

Running `--probe-dir` alone performs static host-contract checks only and emits
`status: "PASSED_OFFLINE_ONLY"`, `deviceExecution: "not_run"`, and
`macHandoffRequired: true`. Offline validation never substitutes for Apple
Silicon macOS / Xcode 27+ compilation or physical iPhone/iPad execution.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import plistlib
from xml.parsers.expat import ExpatError
from pathlib import Path, PurePosixPath
import re
import stat
import sys
from typing import Any
import xml.etree.ElementTree as ET


RECEIPT_SCHEMA = "nova.library.managed.ios.probe.v1"
LOG_RECEIPT_SCHEMA = "nova.library.managed.ios.probe.v2"
REPORT_SCHEMA = "nova.library.managed.ios.probe_check.v1"

EXPECTED_TASK = "LBPORT-03"
EXPECTED_TARGET = "ios"
EXPECTED_TFM = "net10.0-ios"
EXPECTED_RID = "ios-arm64"
EXPECTED_MIN_OS = "15.0"
MIN_IOS_TUPLE = (15, 0, 0)
MIN_XCODE_TUPLE = (27, 0, 0)

# V04 64-bit arm64 transport contract (probes/library_managed/shared/Transport.cs)
EXPECTED_V04_VECTORS = 22
EXPECTED_POINTER_BITS = 64
EXPECTED_BATCH_BYTES = 48
EXPECTED_RESULT_BYTES = 12
EXPECTED_STALE_CALLBACKS = 0
EXPECTED_LIVE_CALLBACKS = 1
_UINT32_MAX = 0xFFFFFFFF
_MAX_LOG_BYTES = 16 * 1024 * 1024

_HEX64_RE = re.compile(r"^[0-9a-f]{64}$")
_VERSION_RE = re.compile(r"^[1-9]\d{0,4}\.(?:0|[1-9]\d{0,2})(?:\.(?:0|[1-9]\d{0,2}))?$", re.ASCII)
_TOKEN_RE = re.compile(r"^([1-9]\d*)/([1-9]\d*)$", re.ASCII)
_V04_LINE_RE = re.compile(
    r"^V04 OK vectors=(\d+) staleCallbacks=(\d+) callbacks=(\d+) "
    r"pointerBits=(\d+) batch=(\d+) result=(\d+) "
    r"instance=([1-9]\d*)/([1-9]\d*)->([1-9]\d*)/([1-9]\d*)$",
    re.ASCII,
)
_APPLE_GPU_RE = re.compile(r"^Apple([1-9]\d*)$", re.ASCII)
_MD_LINK_RE = re.compile(r"\[[^\]\n]*\]\(([^)\s]+)\)")
_DRIVE_REL_RE = re.compile(r"^[A-Za-z]:(?![\\/])")

_PRODUCT_TYPE_RE = re.compile(r"(?:iPhone|iPad)[1-9]\d*,[1-9]\d*", re.ASCII)
_UDID_RE = re.compile(r"(?:[0-9A-Fa-f]{40}|[0-9A-Fa-f]{8}-[0-9A-Fa-f]{16})", re.ASCII)
_PRE_APPLE3_MODELS = frozenset({
    "iphone6,1", "iphone6,2",  # iPhone 5s (A7 / Apple1)
    *(f"ipad4,{n}" for n in range(1, 10)),  # iPad Air, mini 2 and mini 3 (A7 / Apple1)
    "ipad5,1",  # iPad mini 4 Wi-Fi (A8 / Apple2)
    "ipad5,2",  # iPad mini 4 Cellular (A8 / Apple2)
    "ipad5,3",  # iPad Air 2 Wi-Fi (A8X / Apple2)
    "ipad5,4",  # iPad Air 2 Cellular (A8X / Apple2)
    "iphone7,1",  # iPhone 6 Plus (A8 / Apple2)
    "iphone7,2",  # iPhone 6 (A8 / Apple2)
    "ipod7,1",  # iPod touch 6th gen (A8 / Apple2)
    "ipad mini 4",
})
_FORBIDDEN_CSHARP_DYNAMIC_TOKENS = (
    "System.Reflection.Emit",
    "DynamicMethod",
    "Assembly.LoadFrom",
    "Assembly.LoadFile",
    "AssemblyLoadContext.LoadFrom",
    "dlopen(",
    "dlsym(",
)
_FORBIDDEN_NATIVE_SUFFIXES = (".dylib", ".so", ".dll", ".framework", ".xcframework")


class IosProbeCheckError(ValueError):
    """Raised when an LBPORT-03 iOS probe directory or receipt fails verification."""


def _require(ok: bool, message: str) -> None:
    if not ok:
        raise IosProbeCheckError(message)


def _is_strict_int(value: Any) -> bool:
    return type(value) is int


def _is_strict_bool(value: Any) -> bool:
    return type(value) is bool


def _sha_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _parse_version_tuple(value: Any, label: str) -> tuple[int, int, int]:
    _require(
        isinstance(value, str) and _VERSION_RE.fullmatch(value.strip()) is not None,
        f"{label}: expected major.minor[.patch], got {value!r}",
    )
    parts = [int(p) for p in value.strip().split(".")]
    if len(parts) == 2:
        parts.append(0)
    major, minor, patch = parts
    _require(major <= 65535 and minor <= 255 and patch <= 255, f"{label}: version overflow {value!r}")
    return major, minor, patch


def _check_not_drive_relative(raw_path: Path | str, label: str) -> None:
    text = os.fspath(raw_path)
    _require(bool(text) and "\x00" not in text, f"{label}: invalid empty or NUL path")
    _require(_DRIVE_REL_RE.match(text) is None, f"{label}: Windows drive-relative path forbidden: {text!r}")
    # Also catch colon inside non-drive path segments (e.g. relative/C:foo)
    parts = Path(text).parts
    start = 1 if (parts and re.fullmatch(r"[A-Za-z]:[\\/]", parts[0])) else 0
    for seg in parts[start:]:
        _require(":" not in seg, f"{label}: colon/drive-relative segment forbidden: {text!r}")


def _check_plain_lstat(path: Path, label: str) -> None:
    try:
        attrs = path.lstat()
    except OSError as exc:
        raise IosProbeCheckError(f"{label}: cannot lstat {path}: {exc}") from exc
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)
    is_reparse = bool(getattr(attrs, "st_file_attributes", 0) & reparse_flag)
    _require(
        not stat.S_ISLNK(attrs.st_mode) and not is_reparse,
        f"{label}: symlink or reparse point forbidden at {path}",
    )


def check_safe_path(raw_path: Path | str, *, label: str, allow_missing_leaf: bool = False) -> Path:
    """Reject drive-relative paths and symlinks/NTFS reparse points BEFORE calling .resolve()."""
    _check_not_drive_relative(raw_path, label)
    path = Path(raw_path)
    if not path.is_absolute():
        abs_unres = Path(os.path.abspath(os.fspath(path)))
    else:
        abs_unres = path

    # Walk from root downward checking every existing path segment via lstat() before resolving.
    chain: list[Path] = []
    cur = abs_unres
    while True:
        chain.append(cur)
        if cur.parent == cur:
            break
        cur = cur.parent
    chain.reverse()

    if allow_missing_leaf:
        # Leaf itself must not exist (exclusive write) and must not be a dangling symlink.
        try:
            abs_unres.lstat()
        except FileNotFoundError:
            pass
        else:
            raise IosProbeCheckError(f"{label}: output path already exists or is a link: {raw_path}")
        for ancestor in chain[:-1]:
            if ancestor.exists() or _lstat_exists(ancestor):
                _check_plain_lstat(ancestor, label)
    else:
        for seg in chain:
            _require(_lstat_exists(seg), f"{label}: path does not exist: {raw_path}")
            _check_plain_lstat(seg, label)

    return abs_unres.resolve()


def _lstat_exists(path: Path) -> bool:
    try:
        path.lstat()
        return True
    except OSError:
        return False


def _load_strict_json(path: Path, *, label: str, pin: str | None = None) -> tuple[dict[str, Any], str]:
    resolved = check_safe_path(path, label=label)
    _require(resolved.is_file(), f"{label}: expected regular file at {path}")
    raw = resolved.read_bytes()
    actual_sha = _sha_bytes(raw)
    if pin is not None:
        _require(
            isinstance(pin, str) and _HEX64_RE.fullmatch(pin) is not None,
            f"{label}: invalid SHA-256 pin {pin!r}",
        )
        _require(actual_sha == pin, f"{label}: SHA-256 mismatch (expected {pin}, got {actual_sha})")

    def unique_pairs(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
        obj: dict[str, Any] = {}
        for k, v in pairs:
            if k in obj:
                raise IosProbeCheckError(f"{label}: duplicate JSON key {k!r}")
            obj[k] = v
        return obj

    def reject_constant(token: str) -> None:
        raise IosProbeCheckError(f"{label}: non-finite JSON constant {token!r} forbidden")

    try:
        parsed = json.loads(raw.decode("utf-8"), object_pairs_hook=unique_pairs, parse_constant=reject_constant)
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise IosProbeCheckError(f"{label}: invalid UTF-8 JSON: {exc}") from exc

    _require(isinstance(parsed, dict), f"{label}: JSON root must be an object")
    return parsed, actual_sha


def _strip_csharp_comments(source: str) -> str:
    """Strip // and /* ... */ comments while preserving string literals."""
    out: list[str] = []
    i = 0
    n = len(source)
    while i < n:
        ch = source[i]
        nxt = source[i + 1] if i + 1 < n else ""
        if ch == "/" and nxt == "/":
            i += 2
            while i < n and source[i] != "\n":
                i += 1
            continue
        if ch == "/" and nxt == "*":
            i += 2
            while i + 1 < n and not (source[i] == "*" and source[i + 1] == "/"):
                if source[i] == "\n":
                    out.append("\n")
                i += 1
            i += 2
            out.append(" ")
            continue
        if ch == "@" and nxt == '"':
            out.append('@"')
            i += 2
            while i < n:
                out.append(source[i])
                if source[i] == '"':
                    if i + 1 < n and source[i + 1] == '"':
                        out.append('"')
                        i += 2
                        continue
                    i += 1
                    break
                i += 1
            continue
        if ch in ('"', "'"):
            quote = ch
            out.append(ch)
            i += 1
            while i < n:
                c = source[i]
                out.append(c)
                if c == "\\" and i + 1 < n:
                    out.append(source[i + 1])
                    i += 2
                    continue
                i += 1
                if c == quote:
                    break
            continue
        out.append(ch)
        i += 1
    return "".join(out)


def _xml_local_tag(tag: str) -> str:
    return tag.rsplit("}", 1)[-1] if "}" in tag else tag


def _check_csproj(csproj_path: Path) -> dict[str, Any]:
    raw = csproj_path.read_bytes()
    try:
        root = ET.fromstring(raw.decode("utf-8"))
    except (UnicodeDecodeError, ET.ParseError) as exc:
        raise IosProbeCheckError(f"NovaIosProbe.csproj: XML parse error: {exc}") from exc

    _require(_xml_local_tag(root.tag) == "Project", "NovaIosProbe.csproj: root element must be <Project>")

    props: dict[str, str] = {}
    all_props: dict[str, list[str]] = {}
    compiles: list[str] = []
    manifests = []
    direct_pinvokes: list[str] = []
    native_refs: list[dict[str, str]] = []

    for child in root:
        tag = _xml_local_tag(child.tag)
        if tag == "PropertyGroup":
            cond = (child.attrib.get("Condition") or "").strip()
            for prop in child:
                pname = _xml_local_tag(prop.tag)
                pval = (prop.text or "").strip()
                all_props.setdefault(pname, []).append(pval)
                if not cond:
                    props[pname] = pval
        elif tag == "ItemGroup":
            for item in child:
                iname = _xml_local_tag(item.tag)
                inc = (item.attrib.get("Include") or "").strip()
                if iname == "Compile" and inc:
                    compiles.append(inc.replace("\\", "/"))
                elif iname == "None" and inc == "Info.plist" and not (
                        child.attrib.get("Condition") or item.attrib.get("Condition")):
                    manifests.append(item.attrib.get("LogicalName", inc))
                elif iname == "DirectPInvoke" and inc:
                    direct_pinvokes.append(inc)
                elif iname in ("NativeReference", "NativeFileReference"):
                    meta = {
                        _xml_local_tag(sub.tag): (sub.text or "").strip()
                        for sub in item
                    }
                    meta["Include"] = inc
                    meta["Tag"] = iname
                    native_refs.append(meta)

    _require(manifests == ["Info.plist"], "NovaIosProbe.csproj: expected one unconditional Info.plist")
    _require(
        props.get("TargetFramework") == EXPECTED_TFM,
        f"NovaIosProbe.csproj: TargetFramework must be {EXPECTED_TFM!r}, got {props.get('TargetFramework')!r}",
    )
    rid = props.get("RuntimeIdentifier", "")
    _require(
        "simulator" not in rid.lower() and rid == EXPECTED_RID,
        f"NovaIosProbe.csproj: RuntimeIdentifier must be {EXPECTED_RID!r} (simulator forbidden), got {rid!r}",
    )
    min_os = props.get("SupportedOSPlatformVersion", "")
    _require(
        min_os == EXPECTED_MIN_OS,
        f"NovaIosProbe.csproj: SupportedOSPlatformVersion must be {EXPECTED_MIN_OS!r} per ADR-0031, got {min_os!r}",
    )
    _require(
        props.get("OutputType") == "Exe",
        f"NovaIosProbe.csproj: OutputType must be 'Exe', got {props.get('OutputType')!r}",
    )
    _require(
        props.get("PublishAot", "").lower() == "true",
        f"NovaIosProbe.csproj: PublishAot must be 'true', got {props.get('PublishAot')!r}",
    )
    _require(
        props.get("UseInterpreter", "").lower() == "false",
        f"NovaIosProbe.csproj: UseInterpreter must be 'false' (interpreter/JIT forbidden), got {props.get('UseInterpreter')!r}",
    )
    _require(
        props.get("PublishTrimmed", "").lower() == "true",
        f"NovaIosProbe.csproj: PublishTrimmed must be 'true', got {props.get('PublishTrimmed')!r}",
    )
    _require(
        props.get("AllowUnsafeBlocks", "").lower() == "true",
        f"NovaIosProbe.csproj: AllowUnsafeBlocks must be 'true', got {props.get('AllowUnsafeBlocks')!r}",
    )

    # Reject any conditional or unconditional interpreter/Mono/simulator overrides.
    for val in all_props.get("UseInterpreter", []):
        _require(val.lower() == "false", f"NovaIosProbe.csproj: forbidden UseInterpreter={val!r}")
    for val in all_props.get("PublishAot", []):
        _require(val.lower() == "true", f"NovaIosProbe.csproj: forbidden PublishAot={val!r}")
    for val in all_props.get("MtouchInterpreter", []):
        _require(val.lower() in ("", "false", "none"), f"NovaIosProbe.csproj: forbidden MtouchInterpreter={val!r}")
    for val in all_props.get("RuntimeIdentifier", []):
        _require("simulator" not in val.lower(), f"NovaIosProbe.csproj: simulator RuntimeIdentifier forbidden: {val!r}")

    _require(
        any(c == "Program.cs" or c.endswith("/Program.cs") for c in compiles),
        f"NovaIosProbe.csproj: missing <Compile Include=\"Program.cs\" />; found {compiles}",
    )
    _require(
        any(c.endswith("shared/Transport.cs") or c == "Transport.cs" for c in compiles),
        f"NovaIosProbe.csproj: missing shared Transport.cs compile item; found {compiles}",
    )
    _require(
        {"nova_transport", "__Internal"}.issubset(direct_pinvokes),
        f"NovaIosProbe.csproj: missing static <DirectPInvoke> for nova_transport/__Internal; found {direct_pinvokes}",
    )
    _require(bool(native_refs), "NovaIosProbe.csproj: missing static <NativeReference>/<NativeFileReference>")
    for ref in native_refs:
        inc_low = ref["Include"].lower()
        for suf in _FORBIDDEN_NATIVE_SUFFIXES:
            _require(
                not inc_low.endswith(suf),
                f"NovaIosProbe.csproj: App Store static-only policy forbids dynamic reference {ref['Include']!r}",
            )
        if ref["Tag"] == "NativeReference":
            kind = ref.get("Kind", "")
            _require(
                kind.lower() == "static",
                f"NovaIosProbe.csproj: NativeReference {ref['Include']!r} must use Kind=Static, got {kind!r}",
            )

    return {
        "sha256": _sha_bytes(raw),
        "targetFramework": props["TargetFramework"],
        "runtimeIdentifier": rid,
        "supportedOSPlatformVersion": min_os,
        "publishAot": True,
        "useInterpreter": False,
        "publishTrimmed": True,
        "directPInvokes": sorted(set(direct_pinvokes)),
        "nativeReferenceCount": len(native_refs),
    }


def _check_program_cs(program_path: Path) -> dict[str, Any]:
    raw = program_path.read_bytes()
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise IosProbeCheckError(f"Program.cs: invalid UTF-8: {exc}") from exc

    code = _strip_csharp_comments(text)
    for token in ('[Register("ProbeSceneDelegate")]', "typeof(ProbeSceneDelegate)",
                  "class ProbeSceneDelegate : UIWindowSceneDelegate", "new UIWindow(windowScene)",
                  "WillConnect(", "DidBecomeActive(", "WillResignActive(", "DidDisconnect(",
                  "DidEnterBackground(", "OnBackground(", 'Report("scene background")',
                  "new UILongPressGestureRecognizer(", "AddGestureRecognizer("):
        _require(token in code, f"Program.cs: missing scene lifecycle binding {token!r}")
    _require("Transport.Run()" in code, "Program.cs: must invoke shared Transport.Run() for 22 V04 vectors")
    _require(
        "[UnmanagedCallersOnly" in code,
        "Program.cs: must declare [UnmanagedCallersOnly] callback for NativeAOT trimming safety",
    )
    for fn in ("NovaProbeOpen", "NovaProbeClose", "NovaProbeDispatch"):
        _require(
            re.search(rf"\b{fn}\b", code) is not None,
            f"Program.cs: missing stale-callback lifecycle probe symbol {fn}",
        )
    for forbidden in _FORBIDDEN_CSHARP_DYNAMIC_TOKENS:
        _require(
            forbidden not in code,
            f"Program.cs: forbidden dynamic codegen / dynamic library API {forbidden!r}",
        )

    return {
        "sha256": _sha_bytes(raw),
        "hasTransportRun": True,
        "hasUnmanagedCallersOnly": True,
        "hasLifecycleProbes": True,
    }


def _check_readme_md(readme_path: Path) -> dict[str, Any]:
    raw = readme_path.read_bytes()
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise IosProbeCheckError(f"README.md: invalid UTF-8: {exc}") from exc

    _require(
        "MAC-HANDOFF-REQUIRED" in text,
        "README.md: must explicitly declare MAC-HANDOFF-REQUIRED boundary",
    )
    _require("LBPORT-03" in text, "README.md: must reference LBPORT-03")
    _require(
        "ADR-0031" in text or "15.0" in text,
        "README.md: must reference ADR-0031 / iOS 15.0 baseline",
    )

    # Validate any local relative Markdown links in README.md outside fenced code blocks.
    in_fence = False
    links_checked = 0
    for line in text.splitlines():
        stripped = line.lstrip()
        if stripped.startswith(("```", "~~~")):
            in_fence = not in_fence
            continue
        if in_fence:
            continue
        for url in _MD_LINK_RE.findall(line):
            if url.startswith(("https://", "http://", "mailto:", "#")):
                continue
            raw_target = url.split("#", 1)[0]
            _require(
                bool(raw_target) and "\\" not in raw_target and not Path(raw_target).is_absolute(),
                f"README.md: invalid local link {url!r}",
            )
            target_path = (readme_path.parent / raw_target).resolve()
            _require(target_path.is_file(), f"README.md: broken relative link {url!r} -> {target_path}")
            links_checked += 1

    return {"sha256": _sha_bytes(raw), "relativeLinksChecked": links_checked}


def _check_scene(path: Path) -> dict[str, str]:
    _require(path.is_file(), "probe-dir: missing required file Info.plist")
    raw = path.read_bytes()
    try:
        manifest = plistlib.loads(raw)["UIApplicationSceneManifest"]
        configs = manifest["UISceneConfigurations"]["UIWindowSceneSessionRoleApplication"]
        _require(manifest["UIApplicationSupportsMultipleScenes"] is False
                 and isinstance(configs, list) and len(configs) == 1
                 and configs[0]["UISceneDelegateClassName"] == "ProbeSceneDelegate",
                 "Info.plist: expected one ProbeSceneDelegate application scene")
    except (KeyError, IndexError, TypeError, ValueError, ExpatError, plistlib.InvalidFileException) as exc:
        raise IosProbeCheckError(f"Info.plist: invalid application scene: {exc}") from exc
    return {"sha256": _sha_bytes(raw), "delegate": "ProbeSceneDelegate"}


def check_probe_dir(probe_dir: Path | str) -> dict[str, Any]:
    """Validate an LBPORT-03 iOS managed probe source directory offline."""
    resolved = check_safe_path(probe_dir, label="probe-dir")
    _require(resolved.is_dir(), f"probe-dir: not a directory: {probe_dir}")

    csproj_path = check_safe_path(resolved / "NovaIosProbe.csproj", label="NovaIosProbe.csproj")
    program_path = check_safe_path(resolved / "Program.cs", label="Program.cs")
    readme_path = check_safe_path(resolved / "README.md", label="README.md")

    for p, name in ((csproj_path, "NovaIosProbe.csproj"), (program_path, "Program.cs"), (readme_path, "README.md")):
        _require(p.is_file(), f"probe-dir: missing required file {name}")

    # Reject stray dynamic binaries inside the probe directory.
    for entry in sorted(resolved.rglob("*")):
        _check_plain_lstat(entry, f"probe-dir/{entry.name}")
        low = entry.name.lower()
        for suf in _FORBIDDEN_NATIVE_SUFFIXES:
            _require(not low.endswith(suf), f"probe-dir: forbidden dynamic artifact {entry.name!r}")

    return {
        "probeDir": resolved.name,
        "csproj": _check_csproj(csproj_path),
        "scene": _check_scene(check_safe_path(resolved / "Info.plist", label="Info.plist")),
        "program": _check_program_cs(program_path),
        "readme": _check_readme_md(readme_path),
    }


def _parse_token(value: Any, label: str) -> tuple[int, int]:
    if isinstance(value, str):
        m = _TOKEN_RE.fullmatch(value.strip())
        _require(m is not None, f"{label}: expected 'id/gen' positive uint32 token, got {value!r}")
        tid, tgen = int(m.group(1)), int(m.group(2))
    elif isinstance(value, list) and len(value) == 2 and all(_is_strict_int(x) for x in value):
        tid, tgen = value[0], value[1]
    else:
        raise IosProbeCheckError(f"{label}: expected 'id/gen' string or [id, gen] uint32 list, got {value!r}")
    _require(1 <= tid <= _UINT32_MAX and 1 <= tgen <= _UINT32_MAX,
             f"{label}: token components must be in 1..{_UINT32_MAX}, got {tid}/{tgen}")
    return tid, tgen


def parse_v04_line(line: str) -> dict[str, Any]:
    """Parse and strictly validate a 64-bit arm64 V04 Transport.cs output line."""
    _require(isinstance(line, str), f"transport outputLine must be str, got {type(line).__name__}")
    m = _V04_LINE_RE.fullmatch(line.strip())
    _require(m is not None, f"malformed V04 output line: {line!r}")

    vectors, stale_cb, live_cb, ptr_bits, batch_b, result_b = (int(m.group(i)) for i in range(1, 7))
    old_id, old_gen, new_id, new_gen = (int(m.group(i)) for i in range(7, 11))

    _require(vectors == EXPECTED_V04_VECTORS, f"V04 vectors must be {EXPECTED_V04_VECTORS}, got {vectors}")
    _require(stale_cb == EXPECTED_STALE_CALLBACKS, f"V04 staleCallbacks must be 0, got {stale_cb}")
    _require(live_cb == EXPECTED_LIVE_CALLBACKS, f"V04 callbacks must be 1, got {live_cb}")
    _require(ptr_bits == EXPECTED_POINTER_BITS, f"iOS arm64 pointerBits must be 64, got {ptr_bits}")
    _require(batch_b == EXPECTED_BATCH_BYTES, f"iOS arm64 sizeof(V04Batch) must be 48, got {batch_b}")
    _require(result_b == EXPECTED_RESULT_BYTES, f"iOS arm64 sizeof(V04Result) must be 12, got {result_b}")
    for comp_name, val in (("oldId", old_id), ("oldGen", old_gen), ("newId", new_id), ("newGen", new_gen)):
        _require(1 <= val <= _UINT32_MAX, f"V04 token {comp_name} out of uint32 range: {val}")
    _require(
        (old_id, old_gen) != (new_id, new_gen),
        f"V04 replacement token must differ from old token ({old_id}/{old_gen})",
    )
    return {
        "vectors": vectors,
        "staleCallbacks": stale_cb,
        "callbacks": live_cb,
        "pointerBits": ptr_bits,
        "batchBytes": batch_b,
        "resultBytes": result_b,
        "oldToken": [old_id, old_gen],
        "newToken": [new_id, new_gen],
    }


def read_device_log(path: Path | str, application_id: str) -> dict[str, Any]:
    """Read one complete foreground / pause / resume / shutdown capture from Program.cs."""
    _require(isinstance(application_id, str) and re.fullmatch(r"[A-Za-z0-9.-]+", application_id) is not None,
             "build.applicationId must identify the signed probe")
    resolved = check_safe_path(path, label="device-log")
    _require(resolved.is_file(), "device-log must be a regular file")
    with resolved.open("rb") as stream:
        raw = stream.read(_MAX_LOG_BYTES + 1)
    _require(len(raw) <= _MAX_LOG_BYTES, "device-log exceeds 16 MiB")
    messages = []
    pid = None
    for number, line in enumerate(raw.decode("utf-8-sig").splitlines(), 1):
        if "NOVA_LB03" not in line:
            continue
        match = re.search(r"\bNOVA_LB03 (\S+) ([1-9][0-9]{0,9}) (.+)$", line)
        _require(match is not None and line.count("NOVA_LB03") == 1, f"device-log:{number}: malformed probe line")
        bundle, process, message = match.groups()
        _require(bundle == application_id, f"device-log:{number}: unexpected application ID")
        _require(int(process) <= 0x7fffffff and pid in (None, int(process)),
                 f"device-log:{number}: invalid or changed process ID")
        pid = int(process)
        _require(not message.startswith("FAIL"), f"device-log:{number}: probe reported failure")
        _require(len(messages) < 9, f"device-log:{number}: extra probe record")
        messages.append(message)

    _require(len(messages) == 9 and messages[4] == "scene background",
             "device-log: expected a scene background event between pause and resume in one process")
    _require(re.fullmatch(r"create \.NET 10\.0\.[0-9]+(?:[-+]\S+)? Arm64 ptrBits=64", messages[0]) is not None,
             "device-log: expected .NET 10.0 arm64 create")
    observed = parse_lifecycle(messages[1:4] + messages[5:])
    return {
        "transport": observed["transport"],
        "lifecycle": observed["lifecycle"],
        "capture": {"pid": pid, "logSha256": _sha_bytes(raw), "resumedTransport": observed["resumedTransport"]},
    }


def parse_lifecycle(messages: list[str]) -> dict[str, Any]:
    """Validate the seven shared events after creation without asserting a platform or device."""
    _require(len(messages) == 7, "expected two transport passes and a complete lifecycle")
    first, ready, pause, second, resume, close, destroy = messages
    _require(destroy == "destroyed", "device-log: missing clean termination")
    start = re.fullmatch(r"ready V04 token=(\S+)", ready)
    end = re.fullmatch(r"resumed V04 token=(\S+) stale=0 callbacks=1 attempted=2 rejected=2", resume)
    _require(start is not None and end is not None, "device-log: invalid ready or resumed callback counts")
    initial, resumed = start.group(1), end.group(1)
    _require(pause == f"paused token={initial}" and close == f"paused token={resumed}",
             "device-log: pause token does not match the active instance")

    # Each Transport.Run opens and closes two instances before the controller opens its own.
    transport = dict(parse_v04_line(first), outputLine=first)
    restored = dict(parse_v04_line(second), outputLine=second)
    tokens = {_parse_token(initial, "ready"), _parse_token(resumed, "resumed")}
    for run in (transport, restored):
        tokens.update((tuple(run["oldToken"]), tuple(run["newToken"])))
    _require(len(tokens) == 6, "device-log: runtime token reused across V04 or lifecycle stages")
    return {
        "transport": transport,
        "lifecycle": {
            "paused": True, "resumed": True, "destroyed": True, "sameProcess": True,
            "initialToken": initial, "resumedToken": resumed,
            "staleReplaysAttempted": 2, "staleReplaysRejected": 2,
            "staleCallbacksDelivered": 0, "liveCallbacksDelivered": 1,
        },
        "resumedTransport": restored,
    }


def check_probe_receipt(receipt_path: Path | str, *, pin: str | None = None,
                        device_log: Path | str | None = None) -> dict[str, Any]:
    """Validate a legacy receipt or independently replay a log-backed receipt."""
    doc, receipt_sha = _load_strict_json(Path(receipt_path), label="receipt", pin=pin)
    _require((doc.get("schema") == LOG_RECEIPT_SCHEMA) == (device_log is not None),
             "v2 receipts require --device-log and only v2 receipts support log replay")
    if device_log is not None:
        build = doc.get("build")
        _require(isinstance(build, dict), "receipt.build must be an object")
        observed = read_device_log(device_log, build.get("applicationId"))
        for key, value in observed.items():
            # Python equality alone would allow true in place of 1.
            _require(json.dumps(doc.get(key), sort_keys=True) == json.dumps(value, sort_keys=True),
                     f"receipt.{key} disagrees with device-log")
    return _validate_receipt(doc, receipt_sha)


def _validate_receipt(doc: dict[str, Any], receipt_sha: str) -> dict[str, Any]:
    _require(
        doc.get("schema") in (RECEIPT_SCHEMA, LOG_RECEIPT_SCHEMA),
        f"receipt: unsupported schema {doc.get('schema')!r}",
    )
    _require(doc["schema"] == LOG_RECEIPT_SCHEMA or "capture" not in doc,
             "receipt.capture requires a v2 log-backed receipt")
    _require(doc.get("task") == EXPECTED_TASK, f"receipt: expected task {EXPECTED_TASK!r}, got {doc.get('task')!r}")
    _require(
        doc.get("target") == EXPECTED_TARGET,
        f"receipt: expected target {EXPECTED_TARGET!r}, got {doc.get('target')!r}",
    )

    # 1. Build configuration contract
    build = doc.get("build")
    _require(isinstance(build, dict), "receipt.build must be an object")
    _require(build.get("targetFramework") == EXPECTED_TFM,
             f"receipt.build.targetFramework must be {EXPECTED_TFM!r}")
    rid = build.get("runtimeIdentifier")
    _require(isinstance(rid, str) and "simulator" not in rid.lower() and rid == EXPECTED_RID,
             f"receipt.build.runtimeIdentifier must be {EXPECTED_RID!r} (simulator forbidden), got {rid!r}")
    _require(build.get("supportedOSPlatformVersion") == EXPECTED_MIN_OS,
             f"receipt.build.supportedOSPlatformVersion must be {EXPECTED_MIN_OS!r}")
    _require(_is_strict_bool(build.get("publishAot")) and build["publishAot"] is True,
             "receipt.build.publishAot must be boolean true")
    _require(_is_strict_bool(build.get("useInterpreter")) and build["useInterpreter"] is False,
             "receipt.build.useInterpreter must be boolean false")
    _require(_is_strict_bool(build.get("publishTrimmed")) and build["publishTrimmed"] is True,
             "receipt.build.publishTrimmed must be boolean true")
    _require(_is_strict_bool(build.get("staticOnly")) and build["staticOnly"] is True,
             "receipt.build.staticOnly must be boolean true")
    xcode_tuple = _parse_version_tuple(build.get("xcodeVersion"), "receipt.build.xcodeVersion")
    _require(
        xcode_tuple >= MIN_XCODE_TUPLE,
        f"receipt.build.xcodeVersion must be >= 27.0 per ADR-0031, got {build.get('xcodeVersion')!r}",
    )

    # 2. Physical device contract (strictly reject Simulator, Apple2, iOS < 15.0)
    device = doc.get("device")
    _require(isinstance(device, dict), "receipt.device must be an object")
    _require(_is_strict_bool(device.get("isPhysical")) and device["isPhysical"] is True,
             "receipt.device.isPhysical must be boolean true (simulator forbidden)")
    _require(_is_strict_bool(device.get("isSimulator")) and device["isSimulator"] is False,
             "receipt.device.isSimulator must be boolean false (simulator forbidden)")
    plat = device.get("platform")
    _require(
        isinstance(plat, str) and plat in ("iOS", "iPadOS") and "simulator" not in plat.lower(),
        f"receipt.device.platform must be 'iOS' or 'iPadOS' (simulator forbidden), got {plat!r}",
    )
    _require(device.get("architecture") == "arm64",
             f"receipt.device.architecture must be 'arm64', got {device.get('architecture')!r}")
    os_tuple = _parse_version_tuple(device.get("osVersion"), "receipt.device.osVersion")
    _require(
        os_tuple >= MIN_IOS_TUPLE,
        f"receipt.device.osVersion must be >= 15.0 per ADR-0031, got {device.get('osVersion')!r}",
    )
    model = device.get("modelIdentifier")
    _require(isinstance(model, str) and bool(model.strip()), "receipt.device.modelIdentifier must be non-empty string")
    model_low = model.strip().lower()
    _require("simulator" not in model_low and "x86" not in model_low,
             f"receipt.device.modelIdentifier indicates simulator: {model!r}")
    _require(model_low not in _PRE_APPLE3_MODELS,
             f"receipt.device.modelIdentifier {model!r} is a pre-Apple3 / Apple2 device rejected by ADR-0031")
    _require(_PRODUCT_TYPE_RE.fullmatch(model) is not None,
             "receipt.device.modelIdentifier must be the iPhone/iPad product type")
    gpu_family = device.get("gpuFamily")
    _require(isinstance(gpu_family, str), f"receipt.device.gpuFamily must be string, got {gpu_family!r}")
    gpu_match = _APPLE_GPU_RE.fullmatch(gpu_family.strip())
    _require(gpu_match is not None and int(gpu_match.group(1)) >= 3,
             f"receipt.device.gpuFamily must be Apple3 or later per ADR-0031, got {gpu_family!r}")
    udid = device.get("udid")
    _require(
        isinstance(udid, str) and _UDID_RE.fullmatch(udid) is not None and udid.strip("0-"),
        "receipt.device.udid must be a nonzero physical UDID (40 hex or 8-16 hex)",
    )

    # 3. V04 transport-vector numeric parity
    transport = doc.get("transport")
    _require(isinstance(transport, dict), "receipt.transport must be an object")
    for field, expected in (
        ("vectors", EXPECTED_V04_VECTORS),
        ("pointerBits", EXPECTED_POINTER_BITS),
        ("batchBytes", EXPECTED_BATCH_BYTES),
        ("resultBytes", EXPECTED_RESULT_BYTES),
        ("staleCallbacks", EXPECTED_STALE_CALLBACKS),
        ("callbacks", EXPECTED_LIVE_CALLBACKS),
    ):
        val = transport.get(field)
        _require(_is_strict_int(val) and val == expected,
                 f"receipt.transport.{field} must be strict int {expected}, got {val!r}")
    old_tok = _parse_token(transport.get("oldToken"), "receipt.transport.oldToken")
    new_tok = _parse_token(transport.get("newToken"), "receipt.transport.newToken")
    _require(old_tok != new_tok, "receipt.transport oldToken and newToken must be distinct")

    parsed_line = parse_v04_line(transport.get("outputLine"))
    _require(
        tuple(parsed_line["oldToken"]) == old_tok and tuple(parsed_line["newToken"]) == new_tok,
        "receipt.transport.outputLine instance tokens disagree with oldToken/newToken",
    )

    # 4. Lifecycle pause/resume & stale-callback rejection across native instances
    lifecycle = doc.get("lifecycle")
    _require(isinstance(lifecycle, dict), "receipt.lifecycle must be an object")
    for flag in ("paused", "resumed", "destroyed", "sameProcess"):
        _require(
            _is_strict_bool(lifecycle.get(flag)) and lifecycle[flag] is True,
            f"receipt.lifecycle.{flag} must be boolean true",
        )
    init_tok = _parse_token(lifecycle.get("initialToken"), "receipt.lifecycle.initialToken")
    res_tok = _parse_token(lifecycle.get("resumedToken"), "receipt.lifecycle.resumedToken")
    _require(init_tok != res_tok, "receipt.lifecycle initialToken and resumedToken must differ after pause/resume")

    attempted = lifecycle.get("staleReplaysAttempted")
    rejected = lifecycle.get("staleReplaysRejected")
    stale_delivered = lifecycle.get("staleCallbacksDelivered")
    live_delivered = lifecycle.get("liveCallbacksDelivered")
    _require(_is_strict_int(attempted) and attempted >= 2,
             f"receipt.lifecycle.staleReplaysAttempted must be int >= 2, got {attempted!r}")
    _require(_is_strict_int(rejected) and rejected == attempted,
             f"receipt.lifecycle.staleReplaysRejected ({rejected!r}) must equal staleReplaysAttempted ({attempted})")
    _require(_is_strict_int(stale_delivered) and stale_delivered == 0,
             f"receipt.lifecycle.staleCallbacksDelivered must be 0 (stale callback leaked), got {stale_delivered!r}")
    _require(_is_strict_int(live_delivered) and live_delivered == 1,
             f"receipt.lifecycle.liveCallbacksDelivered must be 1, got {live_delivered!r}")

    return {
        "schema": doc["schema"],
        **({"logSha256": doc["capture"]["logSha256"]} if doc["schema"] == LOG_RECEIPT_SCHEMA else {}),
        "receiptSha256": receipt_sha,
        "xcodeVersion": build["xcodeVersion"],
        "devicePlatform": plat,
        "deviceOSVersion": device["osVersion"],
        "deviceModel": model,
        "gpuFamily": gpu_family,
        "vectors": EXPECTED_V04_VECTORS,
        "staleCallbacksDelivered": 0,
        "liveCallbacksDelivered": 1,
    }


def run_check(
    *,
    probe_dir: Path | str | None = None,
    receipt: Path | str | None = None,
    pin: str | None = None,
    device_log: Path | str | None = None,
    metadata: Path | str | None = None,
    emit_receipt: Path | str | None = None,
) -> dict[str, Any]:
    """Run offline LBPORT-03 probe-dir and/or receipt checks and emit deterministic report."""
    _require(probe_dir is not None or receipt is not None or emit_receipt is not None,
             "specify --probe-dir, --receipt or --emit-receipt")
    _require((metadata is None) == (emit_receipt is None), "--metadata and --emit-receipt must be paired")
    _require(device_log is None or receipt is not None or emit_receipt is not None,
             "--device-log requires --receipt or --emit-receipt")
    if pin is not None:
        _require(receipt is not None, "--pin requires --receipt")

    probe_summary = check_probe_dir(probe_dir) if probe_dir is not None else None
    receipt_summary = None
    if emit_receipt is not None:
        _require(receipt is None and device_log is not None,
                 "--emit-receipt requires --device-log and cannot be combined with --receipt")
        info, _ = _load_strict_json(Path(metadata), label="metadata")
        _require(set(info) == {"build", "device"} and isinstance(info["build"], dict),
                 "metadata must contain only build and device")
        observed = read_device_log(device_log, info["build"].get("applicationId"))
        doc = {"schema": LOG_RECEIPT_SCHEMA, "task": EXPECTED_TASK, "target": EXPECTED_TARGET,
               **info, **observed}
        receipt_summary = _validate_receipt(doc, _sha_bytes(_encode_json(doc)))
        _write_exclusive_json(emit_receipt, doc)
    elif receipt is not None:
        receipt_summary = check_probe_receipt(receipt, pin=pin, device_log=device_log)

    return {
        "schema": REPORT_SCHEMA,
        "task": EXPECTED_TASK,
        "target": EXPECTED_TARGET,
        "status": "PASSED_OFFLINE_ONLY",
        "deviceExecution": "receipt_verified_offline" if receipt_summary is not None else "not_run",
        "macHandoffRequired": True,
        "probe": probe_summary,
        "receipt": receipt_summary,
    }


def _encode_json(payload: dict[str, Any]) -> bytes:
    return (json.dumps(payload, indent=2, sort_keys=True, allow_nan=False) + "\n").encode("utf-8")


def _write_exclusive_json(out_path: Path | str, payload: dict[str, Any]) -> Path:
    resolved = check_safe_path(out_path, label="out", allow_missing_leaf=True)
    resolved.parent.mkdir(parents=True, exist_ok=True)
    encoded = _encode_json(payload)
    with resolved.open("xb") as stream:
        stream.write(encoded)
    return resolved


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--probe-dir", type=Path, help="Path to probes/library_managed/ios directory")
    parser.add_argument("--receipt", type=Path, help="Path to an existing v1 or v2 receipt JSON")
    parser.add_argument("--device-log", type=Path, help="Single-process NOVA_LB03 device console log")
    parser.add_argument("--metadata", type=Path, help="Build and physical device metadata for a new receipt")
    parser.add_argument("--emit-receipt", type=Path, help="Exclusive output path for a new v2 receipt")
    parser.add_argument("--pin", help="Expected 64-hex SHA-256 digest of --receipt")
    parser.add_argument("--out", type=Path, help="Exclusive output path for JSON verification report")
    parser.add_argument("--json", action="store_true", help="Emit JSON output to stdout")
    args = parser.parse_args(argv)
    try:
        _require(args.emit_receipt is None or args.out is None, "use --out during replay, not receipt generation")
        report = run_check(probe_dir=args.probe_dir, receipt=args.receipt, pin=args.pin,
                           device_log=args.device_log, metadata=args.metadata, emit_receipt=args.emit_receipt)
        if args.out is not None:
            _write_exclusive_json(args.out, report)
    except (IosProbeCheckError, OSError, ValueError) as exc:
        if args.json:
            print(json.dumps({"ok": False, "error": str(exc)}, sort_keys=True), file=sys.stderr)
        else:
            print(f"LBPORT-03 iOS probe check failed: {exc}", file=sys.stderr)
        return 1

    if args.json or args.out is None:
        print(json.dumps(report, indent=2, sort_keys=True))
    else:
        print(f"OK LBPORT-03 check ({report['status']}, deviceExecution={report['deviceExecution']})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
