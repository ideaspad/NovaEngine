"""Cross-platform schema & security invariant test suite for SPEC-010 (LIB).

Tests manifest/receipt/pin validation, strict duplicate-key & non-finite
(NaN/Infinity) JSON rejection, pre-.resolve() symlink/reparse-point rejection,
and Windows drive-relative path traversal rejection across all five platform
verifier stacks:
  - Windows (`nova_builder.platform`, `windows/evidence.py`)
  - Web (`nova_builder.platform`, `check_matrix.py`)
  - Android (`nova_builder.platform`, `android/verify_apk.py`,
    `android/check_android_matrix.py`, `android/verify_vulkan_log.py`,
    `android/run_device.py`, `android/check_exception.py`)
  - iOS (`ios/verify_ipa.py`, `nova_builder.platform_ios`)
  - Mobile Web (`mobile_web/verify_mobile.py`, `mobile_web/check_screenshots.py`,
    `mobile_web/cdp_capture.py`)
  - Shared path containment (`nova_builder.path_safety`)

All tests run 100% offline with synthetic fixtures and never claim physical
device execution or release approval.
"""
from __future__ import annotations

import base64
import contextlib
import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import plistlib
import stat
import struct
import subprocess
import sys
import tempfile
import types
import unittest
from unittest.mock import patch
import zipfile
import zlib

_PLATFORM_DIR = Path(__file__).resolve().parent
_ROOT = _PLATFORM_DIR.parents[2]
_BUILDER_DIR = _ROOT / "tools/project_builder"
_WINDOWS_DIR = _PLATFORM_DIR / "windows"
_ANDROID_DIR = _PLATFORM_DIR / "android"
_IOS_DIR = _PLATFORM_DIR / "ios"
_MOBILE_WEB_DIR = _PLATFORM_DIR / "mobile_web"

for _p in (_BUILDER_DIR, _PLATFORM_DIR, _WINDOWS_DIR, _ANDROID_DIR, _IOS_DIR, _MOBILE_WEB_DIR):
    _s = str(_p)
    if _s not in sys.path:
        sys.path.insert(0, _s)

from nova_builder import path_safety, platform as builder, platform_ios
import check_android_matrix as android_matrix
import check_matrix as desktop_matrix
import check_screenshots
import cdp_capture
import evidence as win_evidence
import verify_apk as android_verify_apk
import verify_ipa as ios_verify_ipa
import verify_mobile as mobile_web_verify
import verify_vulkan_log as android_vulkan_log


def _load_module(name: str, path: Path) -> types.ModuleType:
    spec = importlib.util.spec_from_file_location(name, path)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


android_run_device = _load_module(
    "_xplat_android_run_device", _ANDROID_DIR / "run_device.py"
)
android_check_exception = _load_module(
    "_xplat_android_check_exception", _ANDROID_DIR / "check_exception.py"
)


# ---------------------------------------------------------------------------
# Shared fixture helpers
# ---------------------------------------------------------------------------


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _write_json(path: Path, obj: object) -> str:
    path.parent.mkdir(parents=True, exist_ok=True)
    raw = json.dumps(obj, sort_keys=True, separators=(",", ":")).encode("utf-8")
    path.write_bytes(raw)
    return _sha(raw)


def _cook_content(folder: Path, variant: bytes, *, target: str, profile: str = "development") -> str:
    folder.mkdir(parents=True, exist_ok=True)
    compatibility = "c" * 64
    packs = {}
    for group in ("startup", "onDemand"):
        name = f"{group}.pack"
        payload = b"NPK1" + bytes(12) + bytes.fromhex(compatibility) + variant
        (folder / name).write_bytes(payload)
        packs[group] = {"file": name, "sha256": _sha(payload), "size": len(payload)}
    revision = _write_json(
        folder / "catalog.json",
        {
            "target": target,
            "schema": "nova.library.catalog",
            "version": 1,
            "compatibility": compatibility,
            "packs": packs,
            "assets": {},
            "graph": {"groups": {}},
        },
    )
    delivery = {
        "schema": "nova.library.delivery.v1",
        "linked": False,
        "buildId": "b" * 64,
        "target": target,
        "compatibility": compatibility,
        "profile": profile,
        "abi": 1 if profile == "development" else 3,
        "contentRevision": revision,
        "catalog": {"file": "catalog.json", "sha256": revision},
        "packs": packs,
    }
    if profile == "development":
        src_pin = _write_json(
            folder / "sources.json",
            {"buildId": delivery["buildId"], "contentRevision": revision, "groups": {}, "assets": {}},
        )
        delivery["sourceMap"] = {"file": "sources.json", "sha256": src_pin}
    return _write_json(folder / "delivery.json", delivery)


def _make_windows_package(
    root: Path,
    name: str = "win_pkg",
    *,
    profile: str = "development",
    language: str = "native",
) -> tuple[Path, dict, str]:
    pkg = root / name
    app = pkg / "app"
    base_pin = _cook_content(app / "p", b"WINP", target="windows", profile=profile)
    alt_pin = _cook_content(app / "q", b"WINQ", target="windows", profile=profile)
    content = builder._pair(app / "p", base_pin, app / "q", alt_pin, "windows", profile)
    lang_id = "d" * 64
    inputs = {
        "target": "windows",
        "language": language,
        "profile": profile,
        "abi": 1 if profile == "development" else 3,
        "kit": "e" * 64,
        "languageBuildId": lang_id,
        "sdkSha256": "f" * 64,
        "tools": {},
        "project": {},
        "sources": {},
        "content": content,
    }
    build_id = _sha(builder._canonical(inputs))
    exe_payload = f"{build_id} {base_pin} {alt_pin} {lang_id}".encode("ascii")
    runtime = None
    if language == "managed":
        for fname in ("Game.dll", "Game.deps.json", "Game.runtimeconfig.json"):
            data = f"managed-{fname}".encode("ascii")
            (app / fname).write_bytes(data)
            exe_payload += hashlib.sha256(data).digest()
        hostfxr_rel = "dotnet/host/fxr/10.0.1/hostfxr.dll"
        coreclr_rel = "dotnet/shared/Microsoft.NETCore.App/10.0.1/coreclr.dll"
        for rel in (hostfxr_rel, coreclr_rel):
            p = app / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(f"PE-{rel}".encode("ascii"))
        runtime = {"mode": "app-local-jit", "version": "10.0.1", "sdk": "10.0.100", "hostfxr": hostfxr_rel}
    (app / "NovaGame.exe").write_bytes(exe_payload)
    receipt = {
        "schema": "nova.platform.app.v1",
        "target": "windows",
        "language": language,
        "profile": profile,
        "backend": "d3d12",
        "entry": "NovaGame.exe",
        "linked": True,
        "buildId": build_id,
        "sdkBuildId": lang_id,
        "languageBuildId": lang_id,
        "runtime": runtime,
        "content": content,
        "inputs": inputs,
        "files": builder._files(app),
        "archives": {},
        "map": "win.map",
        "mapSha256": "1" * 64,
    }
    pin = _write_json(pkg / "receipt.json", receipt)
    return pkg, receipt, pin


def _make_web_package(
    root: Path,
    name: str = "web_pkg",
    *,
    profile: str = "development",
    language: str = "native",
) -> tuple[Path, dict, str]:
    pkg = root / name
    app = pkg / "app"
    base_pin = _cook_content(app / "p", b"WEBP", target="web", profile=profile)
    alt_pin = _cook_content(app / "q", b"WEBQ", target="web", profile=profile)
    content = builder._pair(app / "p", base_pin, app / "q", alt_pin, "web", profile)
    lang_id = "d" * 64
    inputs = {
        "target": "web",
        "language": language,
        "profile": profile,
        "abi": 1 if profile == "development" else 3,
        "kit": "e" * 64,
        "languageBuildId": lang_id,
        "sdkSha256": "f" * 64,
        "tools": {},
        "project": {},
        "sources": {},
        "content": content,
    }
    build_id = _sha(builder._canonical(inputs))
    (app / "index.html").write_text("<html></html>", encoding="utf-8")
    (app / "main.js").write_text("// main", encoding="utf-8")
    (app / "bootstrap.js").write_text("// bootstrap", encoding="utf-8")
    ids = f"{build_id} {base_pin} {alt_pin}".encode("ascii")
    if language == "native":
        (app / "nova.js").write_text("// nova", encoding="utf-8")
        (app / "nova.wasm").write_bytes(b"\x00asm " + ids)
    else:
        fw = app / "_framework"
        fw.mkdir(parents=True, exist_ok=True)
        native_wasm = fw / "dotnet.native.abc123.wasm"
        browser_wasm = fw / "NovaBrowser.abc123.wasm"
        native_wasm.write_bytes(b"\x00asm " + ids)
        browser_wasm.write_bytes(b"managed-browser")
        manifest = [
            {
                "name": p.name,
                "hash": "sha256-" + base64.b64encode(hashlib.sha256(p.read_bytes()).digest()).decode("ascii"),
            }
            for p in (native_wasm, browser_wasm)
        ]
        (fw / "dotnet.js").write_text(json.dumps(manifest), encoding="utf-8")
    receipt = {
        "schema": "nova.platform.app.v1",
        "target": "web",
        "language": language,
        "profile": profile,
        "backend": "webgl2",
        "entry": "index.html",
        "linked": True,
        "buildId": build_id,
        "sdkBuildId": lang_id,
        "languageBuildId": lang_id,
        "content": content,
        "inputs": inputs,
        "files": builder._files(app),
        "archives": {},
        "map": "web.map",
        "mapSha256": "2" * 64,
    }
    pin = _write_json(pkg / "receipt.json", receipt)
    return pkg, receipt, pin


def _fake_arm64_elf(markers: list[bytes]) -> bytes:
    header = bytearray(64)
    header[0:4] = b"\x7fELF"
    header[4] = 2  # ELFCLASS64
    header[5] = 1  # ELFDATA2LSB
    header[18:20] = b"\xb7\x00"  # EM_AARCH64
    return bytes(header) + b"\x00" + b"\x00".join(markers) + b"\x00"


def _make_android_package(
    root: Path,
    name: str = "android_pkg",
    *,
    backend: str = "vulkan",
    profile: str = "shipping",
    language: str = "native",
    extra_apk_entries: dict[str, bytes] | None = None,
) -> tuple[Path, dict, str]:
    pkg = root / name
    app = pkg / "app"
    base_pin = _cook_content(app / "p", b"ANDP", target="android", profile=profile)
    alt_pin = _cook_content(app / "q", b"ANDQ", target="android", profile=profile)
    content = builder._pair(app / "p", base_pin, app / "q", alt_pin, "android", profile)
    lang_id = "d" * 64
    inputs = {
        "target": "android",
        "language": language,
        "profile": profile,
        "abi": 1 if profile == "development" else 3,
        "kit": "e" * 64,
        "languageBuildId": lang_id,
        "sdkSha256": "f" * 64,
        "tools": {"backend": backend},
        "project": {},
        "sources": {},
        "content": content,
    }
    build_id = _sha(builder._canonical(inputs))
    host_elf = _fake_arm64_elf([build_id.encode("ascii"), base_pin.encode("ascii"), alt_pin.encode("ascii")])
    apk = app / "NovaGame.apk"
    with zipfile.ZipFile(apk, "w", compression=zipfile.ZIP_STORED) as zf:
        zf.writestr("lib/arm64-v8a/libnova_android_host.so", host_elf)
        if language == "managed":
            zf.writestr("lib/arm64-v8a/libcoreclr.so", _fake_arm64_elf([b"coreclr"]))
        for slot in ("p", "q"):
            for fname in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack"):
                zf.write(app / slot / fname, f"assets/{slot}/{fname}")
        for k, v in (extra_apk_entries or {}).items():
            zf.writestr(k, v)
    receipt = {
        "schema": "nova.platform.app.v1",
        "target": "android",
        "language": language,
        "profile": profile,
        "backend": backend,
        "entry": "NovaGame.apk",
        "linked": True,
        "buildId": build_id,
        "sdkBuildId": lang_id,
        "languageBuildId": lang_id,
        "content": content,
        "inputs": inputs,
        "files": builder._files(app),
        "archives": {},
        "map": "android.map",
        "mapSha256": "3" * 64,
    }
    pin = _write_json(pkg / "receipt.json", receipt)
    return pkg, receipt, pin


def _lc_build_version(
    platform_id: int = ios_verify_ipa.PLATFORM_IOS,
    minos: int = ios_verify_ipa.IOS_MIN_VERSION_PACKED,
    sdk_ver: int = 0x00130000,
) -> bytes:
    return struct.pack("<6I", ios_verify_ipa.LC_BUILD_VERSION, 24, platform_id, minos, sdk_ver, 0)


def _lc_load_dylib(path: str) -> bytes:
    name_bytes = path.encode("utf-8") + b"\x00"
    pad = (4 - (len(name_bytes) % 4)) % 4
    cmdsize = 24 + len(name_bytes) + pad
    header = struct.pack("<6I", ios_verify_ipa.LC_LOAD_DYLIB, cmdsize, 24, 2, 0x00010000, 0x00010000)
    return header + name_bytes + (b"\x00" * pad)


def _fake_arm64_macho(
    markers: list[bytes],
    *,
    platform_id: int = ios_verify_ipa.PLATFORM_IOS,
    minos: int = ios_verify_ipa.IOS_MIN_VERSION_PACKED,
    dylibs: list[str] | None = None,
    rpath: str | None = None,
) -> bytes:
    cmds = [_lc_build_version(platform_id=platform_id, minos=minos)]
    if rpath is not None:
        nb = rpath.encode("utf-8") + b"\x00"
        pad = (4 - (len(nb) % 4)) % 4
        cmds.append(struct.pack("<3I", ios_verify_ipa.LC_RPATH, 12 + len(nb) + pad, 12) + nb + b"\x00" * pad)
    for lib in (
        dylibs
        if dylibs is not None
        else [
            "/System/Library/Frameworks/Metal.framework/Metal",
            "/System/Library/Frameworks/QuartzCore.framework/QuartzCore",
            "/System/Library/Frameworks/UIKit.framework/UIKit",
            "/System/Library/Frameworks/Foundation.framework/Foundation",
            "/usr/lib/libSystem.B.dylib",
        ]
    ):
        cmds.append(_lc_load_dylib(lib))
    blob = b"".join(cmds)
    hdr = struct.pack(
        "<8I",
        ios_verify_ipa.MACHO_MAGIC_64,
        ios_verify_ipa.CPU_TYPE_ARM64,
        0,
        ios_verify_ipa.MH_EXECUTE,
        len(cmds),
        len(blob),
        0,
        0,
    )
    return hdr + blob + b"\x00" + b"\x00".join(markers) + b"\x00"


def _make_ios_package(
    root: Path,
    name: str = "ios_pkg",
    *,
    profile: str = "shipping",
    language: str = "native",
    pkg_format: str = "ipa",
    extra_entries: dict[str, bytes] | None = None,
    symlink_zip_entry: str | None = None,
    macho_kwargs: dict | None = None,
    plist_overrides: dict | None = None,
) -> tuple[Path, dict, str]:
    pkg = root / name
    app = pkg / "app"
    base_pin = _cook_content(app / "p", b"IOSP", target="ios", profile=profile)
    alt_pin = _cook_content(app / "q", b"IOSQ", target="ios", profile=profile)
    build_id = _sha(f"ios-{name}-{profile}-{language}".encode("utf-8"))
    markers = [build_id.encode("ascii"), base_pin.encode("ascii"), alt_pin.encode("ascii")]
    if language == "managed":
        markers.append(b"Desktop.Game.Enter")
    macho = _fake_arm64_macho(markers, **(macho_kwargs or {}))
    plist_data = {
        "CFBundleExecutable": "NovaGame",
        "CFBundleIdentifier": "org.novaengine.library",
        "CFBundlePackageType": "APPL",
        "MinimumOSVersion": "15.0",
        "LSRequiresIPhoneOS": True,
        "UIRequiredDeviceCapabilities": ["arm64", "metal"],
        "DTPlatformName": "iphoneos",
        "CFBundleSupportedPlatforms": ["iPhoneOS"],
        "NovaGpuBackend": "Metal",
        "NovaBuildId": build_id,
    }
    if plist_overrides:
        plist_data.update(plist_overrides)
    plist_bytes = plistlib.dumps(plist_data, fmt=plistlib.FMT_XML)

    bundle_files: dict[str, bytes] = {
        "Info.plist": plist_bytes,
        "NovaGame": macho,
    }
    for slot in ("p", "q"):
        for fname in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack"):
            bundle_files[f"{slot}/{fname}"] = (app / slot / fname).read_bytes()

    files_map: dict[str, str] = {}
    for slot in ("p", "q"):
        for fname in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack"):
            files_map[f"{slot}/{fname}"] = _sha((app / slot / fname).read_bytes())

    if pkg_format == "ipa":
        entry = "NovaGame.ipa"
        ipa_path = app / entry
        with zipfile.ZipFile(ipa_path, "w", compression=zipfile.ZIP_STORED) as zf:
            for rel, raw in sorted(bundle_files.items()):
                zf.writestr(f"Payload/NovaGame.app/{rel}", raw)
            for k, v in sorted((extra_entries or {}).items()):
                zf.writestr(k, v)
            if symlink_zip_entry is not None:
                zi = zipfile.ZipInfo(symlink_zip_entry)
                zi.create_system = 3
                zi.external_attr = (stat.S_IFLNK | 0o777) << 16
                zf.writestr(zi, b"Info.plist")
        files_map[entry] = _sha(ipa_path.read_bytes())
    else:
        entry = "NovaGame.app"
        bundle_dir = app / entry
        for rel, raw in sorted(bundle_files.items()):
            dest = bundle_dir / rel
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(raw)
            files_map[f"{entry}/{rel}"] = _sha(raw)
        for rel, raw in sorted((extra_entries or {}).items()):
            dest = bundle_dir / rel
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(raw)
            files_map[f"{entry}/{rel}"] = _sha(raw)

    receipt = {
        "schema": "nova.platform.app.v1",
        "target": "ios",
        "backend": "metal",
        "profile": profile,
        "language": language,
        "linked": True,
        "entry": entry,
        "buildId": build_id,
        "sdkBuildId": "a" * 64,
        "languageBuildId": "a" * 64,
        "content": {
            "p": {"delivery": base_pin},
            "q": {"delivery": alt_pin},
        },
        "files": files_map,
    }
    pin = _write_json(pkg / "receipt.json", receipt)
    return pkg, receipt, pin


def _make_frozen_web_matrix(root: Path, name: str = "matrix.json") -> tuple[Path, dict, str]:
    kit = "1" * 64
    builds = {}
    for idx, key in enumerate(mobile_web_verify.REQUIRED_PACKAGES):
        _, profile, language = key.split("/")
        c_build = _sha(f"cbuild-{profile}".encode())
        compat = _sha(f"compat-{profile}".encode())
        p_rev = _sha(f"prev-{profile}".encode())
        q_rev = _sha(f"qrev-{profile}".encode())
        p_del = _sha(f"pdel-{profile}".encode())
        q_del = _sha(f"qdel-{profile}".encode())
        files = {
            "index.html": _sha(f"idx-{key}".encode()),
            "main.js": _sha(f"main-{key}".encode()),
            "bootstrap.js": _sha(f"boot-{key}".encode()),
            "p/delivery.json": p_del,
            "p/catalog.json": p_rev,
            "p/startup.pack": _sha(b"ps"),
            "p/onDemand.pack": _sha(b"po"),
            "q/delivery.json": q_del,
            "q/catalog.json": q_rev,
            "q/startup.pack": _sha(b"qs"),
            "q/onDemand.pack": _sha(b"qo"),
        }
        if language == "native":
            files["nova.wasm"] = _sha(f"wasm-{key}".encode())
            files["nova.js"] = _sha(f"njs-{key}".encode())
        else:
            files["_framework/dotnet.js"] = _sha(f"djs-{key}".encode())
        builds[key] = {
            "target": "web",
            "profile": profile,
            "language": language,
            "buildId": _sha(f"bid-{idx}-{key}".encode()),
            "receipt": _sha(f"rcp-{idx}-{key}".encode()),
            "kit": kit,
            "files": files,
            "content": {
                "p": {"buildId": c_build, "compatibility": compat, "contentRevision": p_rev, "delivery": p_del},
                "q": {"buildId": c_build, "compatibility": compat, "contentRevision": q_rev, "delivery": q_del},
            },
        }
    matrix = {"schema": "nova.platform.matrix.v1", "builds": builds}
    path = root / name
    pin = _write_json(path, matrix)
    return path, matrix, pin


def _make_swatch_png(width: int, height: int, *, center_rgb: tuple[int, int, int]) -> bytes:
    """Create a minimal valid RGBA8 PNG with dark border and centered swatch matching check_screenshots."""
    cx, cy = width / 2.0, height / 2.0
    half = min(width, height) / 2.0
    rows = bytearray()
    for y in range(height):
        rows.append(0)  # filter None
        for x in range(width):
            # Inner 45% square of min(w, h) gets center_rgb (covers +/-0.4*half); outer border stays black.
            dx = abs(x - cx) / half
            dy = abs(y - cy) / half
            if dx <= 0.45 and dy <= 0.45:
                r, g, b = center_rgb
            else:
                r, g, b = (0, 0, 0)
            rows.extend((r, g, b, 255))

    def chunk(ctype: bytes, data: bytes) -> bytes:
        crc = zlib.crc32(ctype + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + ctype + data + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    idat = zlib.compress(bytes(rows))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", idat) + chunk(b"IEND", b"")


def _make_screenshot_manifest(root: Path, name: str = "shots") -> tuple[Path, Path, dict, str]:
    base = root / name
    base.mkdir(parents=True, exist_ok=True)
    p_red = base / "portrait_red.png"
    l_green = base / "landscape_green.png"
    p_red.write_bytes(_make_swatch_png(80, 120, center_rgb=(255, 0, 0)))
    l_green.write_bytes(_make_swatch_png(120, 80, center_rgb=(0, 255, 0)))
    manifest = {
        "schema": "nova.platform.mobile_web.screenshots.v1",
        "browserTarget": "android-chrome",
        "packageKey": "web/shipping/native",
        "shots": [
            {
                "name": "portrait-red",
                "file": "portrait_red.png",
                "sha256": _sha(p_red.read_bytes()),
                "expectedColor": "red",
                "orientation": "portrait",
            },
            {
                "name": "landscape-green",
                "file": "landscape_green.png",
                "sha256": _sha(l_green.read_bytes()),
                "expectedColor": "green",
                "orientation": "landscape",
            },
        ],
    }
    mpath = base / "manifest.json"
    mpin = _write_json(mpath, manifest)
    return base, mpath, manifest, mpin


def _fake_lstat_for(target_path: Path, *, mode: int, file_attrs: int = 0):
    """Return a Path.lstat replacement that reports a symlink or Windows reparse point on target_path."""
    real_lstat = Path.lstat
    target_norm = os.path.normcase(str(target_path))

    def fake_lstat(self: Path, *args, **kwargs):
        if os.path.normcase(str(self)) == target_norm:
            return types.SimpleNamespace(
                st_mode=mode,
                st_file_attributes=file_attrs,
                st_size=0,
            )
        return real_lstat(self, *args, **kwargs)

    return fake_lstat


def _fake_os_lstat_for(target_path: Path, *, mode: int, file_attrs: int = 0, reparse_tag: int = 0):
    real_os_lstat = os.lstat
    target_norm = os.path.normcase(str(target_path))

    def fake_os_lstat(path, *args, **kwargs):
        if os.path.normcase(str(path)) == target_norm:
            return types.SimpleNamespace(
                st_mode=mode,
                st_file_attributes=file_attrs,
                st_reparse_tag=reparse_tag,
                st_size=0,
            )
        return real_os_lstat(path, *args, **kwargs)

    return fake_os_lstat


# ---------------------------------------------------------------------------
# 1. Cross-Platform Manifest / Receipt / Pin Validation
# ---------------------------------------------------------------------------


class CrossPlatformManifestAndPinTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_windows_receipt_pin_and_profile_language_isolation(self):
        for profile in ("development", "shipping"):
            for language in ("native", "managed"):
                pkg, _, pin = _make_windows_package(
                    self.root, f"win_{profile}_{language}", profile=profile, language=language
                )
                with self.subTest(profile=profile, language=language):
                    self.assertEqual(builder.verify(package=pkg, pin=pin)["entry"], "NovaGame.exe")
                    info = win_evidence.unpack(pkg, pin)
                    self.assertEqual(info["profile"], profile)
                    self.assertEqual(info["mode"], language)

        # Reject uppercase pin, wrong digest, wrong target, and variant_half on shipping/native
        pkg, receipt, pin = _make_windows_package(self.root, "win_neg", profile="shipping", language="native")
        with self.assertRaisesRegex(ValueError, "receipt pin"):
            win_evidence.unpack(pkg, pin.upper())
        with self.assertRaisesRegex(ValueError, "receipt pin"):
            win_evidence.unpack(pkg, "0" * 64)
        with self.assertRaisesRegex(ValueError, "half-opacity"):
            win_evidence.unpack(pkg, pin, variant_half=True)

        bad_target_pin = _write_json(pkg / "receipt.json", receipt | {"target": "web"})
        with self.assertRaisesRegex(ValueError, "unsupported package identity"):
            win_evidence.unpack(pkg, bad_target_pin)

        # Native package with stray dotnet/ artifact rejected
        (pkg / "app/dotnet/coreclr.dll").parent.mkdir(parents=True)
        (pkg / "app/dotnet/coreclr.dll").write_bytes(b"clr")
        re_pin = _write_json(pkg / "receipt.json", receipt | {"files": builder._files(pkg / "app")})
        with self.assertRaisesRegex(ValueError, "runtime in native package"):
            win_evidence.unpack(pkg, re_pin)

    def test_web_receipt_pin_and_managed_loader_integrity(self):
        for profile in ("development", "shipping"):
            for language in ("native", "managed"):
                pkg, _, pin = _make_web_package(
                    self.root, f"web_{profile}_{language}", profile=profile, language=language
                )
                with self.subTest(profile=profile, language=language):
                    res = builder.verify(package=pkg, pin=pin)
                    self.assertEqual(res["entry"], "index.html")
                    self.assertEqual(res["receipt"], pin)

        pkg, receipt, pin = _make_web_package(self.root, "web_neg", profile="shipping", language="managed")
        with self.assertRaisesRegex(ValueError, "digest mismatch"):
            builder.verify(package=pkg, pin=pin.upper())
        bad_backend_pin = _write_json(pkg / "receipt.json", receipt | {"backend": "vulkan"})
        with self.assertRaisesRegex(ValueError, "wrong application or entry"):
            builder.verify(package=pkg, pin=bad_backend_pin)

        # Tampering with _framework/dotnet.native.*.wasm without updating dotnet.js breaks loader check
        wasm = next((pkg / "app/_framework").glob("dotnet.native.*.wasm"))
        wasm.write_bytes(wasm.read_bytes() + b"tamper")
        re_pin = _write_json(pkg / "receipt.json", receipt | {"files": builder._files(pkg / "app")})
        with self.assertRaisesRegex(ValueError, "browser loader"):
            builder.verify(package=pkg, pin=re_pin)

    def test_android_receipt_pin_and_apk_isolation(self):
        for backend in ("gles3", "vulkan"):
            for profile in ("development", "shipping"):
                for language in ("native", "managed"):
                    pkg, _, pin = _make_android_package(
                        self.root,
                        f"and_{backend}_{profile}_{language}",
                        backend=backend,
                        profile=profile,
                        language=language,
                    )
                    with self.subTest(backend=backend, profile=profile, language=language):
                        self.assertEqual(builder.verify(package=pkg, pin=pin)["entry"], "NovaGame.apk")
                        verdict = android_verify_apk.verify_package(pkg, pin)
                        self.assertEqual(verdict["status"], "PASSED_OFFLINE_ONLY")
                        self.assertEqual(verdict["deviceExecution"], "not_run")

        # Uppercase pin, wrong backend, and GLES3/Vulkan DT_NEEDED cross-link rejection
        pkg, receipt, pin = _make_android_package(self.root, "and_neg", backend="vulkan", profile="shipping")
        with self.assertRaisesRegex(android_verify_apk.AndroidVerifyError, "invalid receipt pin"):
            android_verify_apk.verify_package(pkg, pin.upper())
        bad_backend_pin = _write_json(pkg / "receipt.json", receipt | {"backend": "metal"})
        with self.assertRaisesRegex(android_verify_apk.AndroidVerifyError, "unsupported backend"):
            android_verify_apk.verify_package(pkg, bad_backend_pin)
        with self.assertRaisesRegex(android_matrix.AndroidMatrixError, "no silent fallback"):
            android_matrix.check_backend_separation(
                "vulkan", ["libandroid.so", "liblog.so", "libvulkan.so", "libGLESv3.so"]
            )
        with self.assertRaisesRegex(android_matrix.AndroidMatrixError, "must not link Vulkan"):
            android_matrix.check_backend_separation(
                "gles3", ["libandroid.so", "liblog.so", "libGLESv3.so", "libEGL.so", "libvulkan.so"]
            )

    def test_ios_receipt_pin_ipa_and_app_bundle_invariants(self):
        for fmt in ("ipa", "app"):
            for profile in ("development", "shipping"):
                for language in ("native", "managed"):
                    pkg, _, pin = _make_ios_package(
                        self.root,
                        f"ios_{fmt}_{profile}_{language}",
                        profile=profile,
                        language=language,
                        pkg_format=fmt,
                    )
                    with self.subTest(fmt=fmt, profile=profile, language=language):
                        verdict = ios_verify_ipa.verify_package(pkg, pin)
                        self.assertEqual(verdict["status"], "PASSED_OFFLINE_ONLY")
                        self.assertEqual(verdict["deviceExecution"], "not_run")
                        self.assertEqual(verdict["backend"], "metal")

        # Uppercase pin, non-metal backend, simulator Mach-O, static-only .dylib, shipping sources.json
        pkg, receipt, pin = _make_ios_package(self.root, "ios_neg")
        with self.assertRaisesRegex(ios_verify_ipa.IosVerifyError, "invalid receipt pin"):
            ios_verify_ipa.verify_package(pkg, pin.upper())
        bad_backend_pin = _write_json(pkg / "receipt.json", receipt | {"backend": "vulkan"})
        with self.assertRaisesRegex(ios_verify_ipa.IosVerifyError, "backend='metal'"):
            ios_verify_ipa.verify_package(pkg, bad_backend_pin)

        sim_pkg, _, sim_pin = _make_ios_package(
            self.root, "ios_sim", macho_kwargs={"platform_id": ios_verify_ipa.PLATFORM_IOSSIMULATOR}
        )
        with self.assertRaisesRegex(ios_verify_ipa.IosVerifyError, "iPhoneSimulator"):
            ios_verify_ipa.verify_package(sim_pkg, sim_pin)

        dylib_pkg, _, dylib_pin = _make_ios_package(
            self.root, "ios_dylib", extra_entries={"Payload/NovaGame.app/Frameworks/Bad.dylib": b"dyn"}
        )
        with self.assertRaisesRegex(ios_verify_ipa.IosVerifyError, "static-only"):
            ios_verify_ipa.verify_package(dylib_pkg, dylib_pin)

        src_pkg, _, src_pin = _make_ios_package(
            self.root, "ios_ship_src", profile="shipping",
            extra_entries={"Payload/NovaGame.app/p/sources.json": b"{}"},
        )
        with self.assertRaisesRegex(ios_verify_ipa.IosVerifyError, "sources.json"):
            ios_verify_ipa.verify_package(src_pkg, src_pin)

    def test_mobile_web_frozen_matrix_and_screenshot_manifest_pinning(self):
        mpath, matrix, mpin = _make_frozen_web_matrix(self.root)
        loaded = mobile_web_verify.load_frozen_web_matrix(mpath, mpin)
        self.assertEqual(loaded["matrixPin"], mpin)
        self.assertEqual(set(loaded["builds"]), set(mobile_web_verify.REQUIRED_PACKAGES))

        # Uppercase pin, digest mismatch, and shipping sources.json rejected
        with self.assertRaisesRegex(mobile_web_verify.MobileWebError, "invalid sha256 pin"):
            mobile_web_verify.load_frozen_web_matrix(mpath, mpin.upper())
        with self.assertRaisesRegex(mobile_web_verify.MobileWebError, "digest mismatch"):
            mobile_web_verify.load_frozen_web_matrix(mpath, "0" * 64)

        bad_matrix = json.loads(json.dumps(matrix))
        bad_matrix["builds"]["web/shipping/native"]["files"]["p/sources.json"] = "9" * 64
        bad_path = self.root / "bad_matrix.json"
        bad_pin = _write_json(bad_path, bad_matrix)
        with self.assertRaisesRegex(mobile_web_verify.MobileWebError, "sources.json"):
            mobile_web_verify.load_frozen_web_matrix(bad_path, bad_pin)

        # Screenshot manifest passes cleanly and rejects tampered PNG pin
        base, smpath, _, smpin = _make_screenshot_manifest(self.root)
        res = check_screenshots.verify_screenshot_manifest(smpath, smpin, base_dir=base)
        self.assertEqual(res["status"], "PASSED")
        (base / "portrait_red.png").write_bytes(b"corrupted")
        with self.assertRaisesRegex(check_screenshots.ScreenshotError, "digest mismatch"):
            check_screenshots.verify_screenshot_manifest(smpath, smpin, base_dir=base)


# ---------------------------------------------------------------------------
# 2. Strict Duplicate-Key & Non-Finite (NaN / Infinity) JSON Rejection
# ---------------------------------------------------------------------------


class StrictJsonDuplicateKeyAndNonFiniteTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_duplicate_json_keys_rejected_across_all_five_platforms(self):
        # 1) Core builder._read (Windows / Web / Android)
        dup_core = self.root / "dup_core.json"
        dup_core.write_bytes(b'{"target":"windows","target":"web"}')
        with self.assertRaisesRegex(ValueError, "duplicate key"):
            builder._read(dup_core, _sha(dup_core.read_bytes()))

        # 2) Windows evidence.load & evidence.unpack
        win_pkg, _, _ = _make_windows_package(self.root, "win_dup")
        raw_win = (win_pkg / "receipt.json").read_bytes()
        dup_win_raw = raw_win.replace(b'"target":"windows"', b'"target":"windows","target":"windows"', 1)
        (win_pkg / "receipt.json").write_bytes(dup_win_raw)
        with self.assertRaisesRegex(ValueError, "duplicate key"):
            win_evidence.load(win_pkg / "receipt.json")
        with self.assertRaisesRegex(ValueError, "duplicate key"):
            win_evidence.unpack(win_pkg, _sha(dup_win_raw))

        # 3) Android verify_apk, check_android_matrix, verify_vulkan_log, run_device, check_exception
        and_pkg, _, _ = _make_android_package(self.root, "and_dup")
        raw_and = (and_pkg / "receipt.json").read_bytes()
        dup_and_raw = raw_and.replace(b'"target":"android"', b'"target":"android","target":"android"', 1)
        (and_pkg / "receipt.json").write_bytes(dup_and_raw)
        with self.assertRaisesRegex(android_verify_apk.AndroidVerifyError, "duplicate JSON key"):
            android_verify_apk.verify_package(and_pkg, _sha(dup_and_raw))
        with self.assertRaisesRegex(android_matrix.AndroidMatrixError, "duplicate JSON key"):
            android_matrix._unique_json_loads(dup_and_raw, "receipt.json")
        with self.assertRaisesRegex(android_run_device.AndroidDeviceRunError, "duplicate JSON key"):
            android_run_device._parse_json_unique('{"a":1,"a":2}', "test")
        dup_exc_file = self.root / "dup_exc.json"
        dup_exc_file.write_bytes(b'{"k":1,"k":2}')
        with self.assertRaisesRegex(android_check_exception.AndroidDiagnosticError, "duplicate JSON key"):
            android_check_exception._load_pinned_json(dup_exc_file, _sha(dup_exc_file.read_bytes()), "receipt")
        with self.assertRaisesRegex(android_vulkan_log.VulkanLogVerifyError, "duplicate JSON key"):
            android_vulkan_log.verify_vulkan_log('NOVA_VULKAN {"ready":true,"ready":true}\n')

        # 4) iOS verify_ipa
        ios_pkg, _, _ = _make_ios_package(self.root, "ios_dup")
        raw_ios = (ios_pkg / "receipt.json").read_bytes()
        dup_ios_raw = raw_ios.replace(b'"target":"ios"', b'"target":"ios","target":"ios"', 1)
        (ios_pkg / "receipt.json").write_bytes(dup_ios_raw)
        with self.assertRaisesRegex(ios_verify_ipa.IosVerifyError, "duplicate JSON key"):
            ios_verify_ipa.verify_package(ios_pkg, _sha(dup_ios_raw))

        # 5) Mobile Web verify_mobile, check_screenshots, cdp_capture
        mpath, _, _ = _make_frozen_web_matrix(self.root, "dup_matrix.json")
        dup_mat_raw = mpath.read_bytes().replace(
            b'"schema":"nova.platform.matrix.v1"',
            b'"schema":"nova.platform.matrix.v1","schema":"nova.platform.matrix.v1"',
            1,
        )
        mpath.write_bytes(dup_mat_raw)
        with self.assertRaisesRegex(mobile_web_verify.MobileWebError, "duplicate JSON key"):
            mobile_web_verify.load_frozen_web_matrix(mpath, _sha(dup_mat_raw))

        base, smpath, _, _ = _make_screenshot_manifest(self.root, "dup_shots")
        dup_shot_raw = smpath.read_bytes().replace(
            b'"browserTarget":"android-chrome"',
            b'"browserTarget":"android-chrome","browserTarget":"android-chrome"',
            1,
        )
        smpath.write_bytes(dup_shot_raw)
        with self.assertRaisesRegex(check_screenshots.ScreenshotError, "duplicate JSON key"):
            check_screenshots.verify_screenshot_manifest(smpath, _sha(dup_shot_raw), base_dir=base)

        with self.assertRaisesRegex(cdp_capture.CdpCaptureError, "duplicate JSON key"):
            cdp_capture._loads_strict_json('{"x":1,"x":2}', "cdp")

    def test_non_finite_json_constants_rejected_by_strict_parsers_and_canonicalizers(self):
        for token in ("NaN", "Infinity", "-Infinity"):
            with self.subTest(token=token):
                # iOS verify_ipa._load_receipt rejects non-finite constants anywhere in receipt.json
                ios_pkg, _, _ = _make_ios_package(self.root, f"ios_nf_{token}")
                raw = (ios_pkg / "receipt.json").read_bytes()
                injected = raw[:-1] + f',"extra":{token}}}'.encode("utf-8")
                (ios_pkg / "receipt.json").write_bytes(injected)
                with self.assertRaisesRegex(ios_verify_ipa.IosVerifyError, "non-finite JSON constant"):
                    ios_verify_ipa.verify_package(ios_pkg, _sha(injected))

                # Android verify_vulkan_log rejects non-finite constants in log JSON lines
                with self.assertRaisesRegex(android_vulkan_log.VulkanLogVerifyError, "non-standard JSON constant"):
                    android_vulkan_log.verify_vulkan_log(
                        f'NOVA_VULKAN {{"ready":true,"stage":{token}}}\n'
                    )

                # Mobile Web cdp_capture rejects non-finite constants
                with self.assertRaisesRegex(cdp_capture.CdpCaptureError, "non-standard JSON constant"):
                    cdp_capture._loads_strict_json(f'{{"value":{token}}}', "cdp")

        # Core platform._canonical / _publish and android check_exception._canonical reject NaN/Inf
        for bad_float in (float("nan"), float("inf"), float("-inf")):
            with self.subTest(bad_float=bad_float):
                with self.assertRaises(ValueError):
                    builder._canonical({"metric": bad_float})
                with self.assertRaises(ValueError):
                    builder._publish(self.root / f"pub_{bad_float}.json", {"metric": bad_float})
                with self.assertRaises(ValueError):
                    android_check_exception._canonical({"metric": bad_float})
                self.assertFalse(check_screenshots._is_number(bad_float))

    def test_non_finite_values_rejected_in_typed_fields_across_platforms(self):
        for token in ("NaN", "Infinity", "-Infinity"):
            with self.subTest(token=token):
                # Core platform._content rejects non-finite abi in delivery.json
                content_dir = self.root / f"content_nf_{token}"
                _cook_content(content_dir, b"NF", target="web", profile="development")
                raw_del = (content_dir / "delivery.json").read_bytes()
                bad_del = raw_del.replace(b'"abi":1', f'"abi":{token}'.encode("ascii"), 1)
                (content_dir / "delivery.json").write_bytes(bad_del)
                with self.assertRaises(ValueError):
                    builder._content(content_dir, _sha(bad_del), "web", "development")

                # Windows evidence.unpack rejects non-finite linked field
                win_pkg, _, _ = _make_windows_package(self.root, f"win_nf_{token}")
                bad_win = (win_pkg / "receipt.json").read_bytes().replace(
                    b'"linked":true', f'"linked":{token}'.encode("ascii"), 1
                )
                (win_pkg / "receipt.json").write_bytes(bad_win)
                with self.assertRaises(ValueError):
                    win_evidence.unpack(win_pkg, _sha(bad_win))

                # Android verify_apk rejects non-finite linked field
                and_pkg, _, _ = _make_android_package(self.root, f"and_nf_{token}")
                bad_and = (and_pkg / "receipt.json").read_bytes().replace(
                    b'"linked":true', f'"linked":{token}'.encode("ascii"), 1
                )
                (and_pkg / "receipt.json").write_bytes(bad_and)
                with self.assertRaises(android_verify_apk.AndroidVerifyError):
                    android_verify_apk.verify_package(and_pkg, _sha(bad_and))

                # Mobile Web check_screenshots rejects non-finite rect coordinate in manifest
                base, smpath, manifest, _ = _make_screenshot_manifest(self.root, f"shot_nf_{token}")
                raw_m = json.dumps(manifest).replace(
                    '"expectedColor": "red"',
                    f'"expectedColor": "red", "rect": {{"x": {token}, "y": 0, "width": 80, "height": 120}}',
                    1,
                ).encode("utf-8")
                smpath.write_bytes(raw_m)
                with self.assertRaises(check_screenshots.ScreenshotError):
                    check_screenshots.verify_screenshot_manifest(smpath, _sha(raw_m), base_dir=base)


# ---------------------------------------------------------------------------
# 3. Pre-.resolve() Symlink & Windows Reparse-Point Rejection
# ---------------------------------------------------------------------------


class PreResolveSymlinkAndReparsePointTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)

    def _symlink_and_reparse_cases(self, *, is_dir: bool) -> list[tuple[str, int, int]]:
        base_mode = (stat.S_IFDIR if is_dir else stat.S_IFREG) | 0o644
        cases = [("posix_symlink", stat.S_IFLNK | 0o777, 0)]
        if hasattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT"):
            cases.append(("windows_reparse_point", base_mode, self.reparse_flag))
        return cases

    def test_ios_verify_package_rejects_symlink_and_reparse_before_resolve(self):
        pkg, _, pin = _make_ios_package(self.root, "ios_pre_resolve")
        for label, mode, attrs in self._symlink_and_reparse_cases(is_dir=True):
            with self.subTest(case=label):
                def forbid_resolve(self_path, *args, **kwargs):
                    raise AssertionError(f"Path.resolve() was called before symlink/reparse check on {self_path}")

                with patch.object(Path, "lstat", _fake_lstat_for(pkg, mode=mode, file_attrs=attrs)), \
                        patch.object(Path, "resolve", forbid_resolve), \
                        self.assertRaisesRegex(ios_verify_ipa.IosVerifyError, "symlink or reparse"):
                    ios_verify_ipa.verify_package(pkg, pin)

        # Also reject symlink/reparse on receipt.json, app/, NovaGame.ipa, and ZIP symlink entry
        for target_path, is_dir in (
            (pkg / "receipt.json", False),
            (pkg / "app", True),
            (pkg / "app/NovaGame.ipa", False),
        ):
            for label, mode, attrs in self._symlink_and_reparse_cases(is_dir=is_dir):
                with self.subTest(target=target_path.name, case=label), \
                        patch.object(Path, "lstat", _fake_lstat_for(target_path, mode=mode, file_attrs=attrs)), \
                        self.assertRaisesRegex(ios_verify_ipa.IosVerifyError, "symlink or reparse"):
                    ios_verify_ipa.verify_package(pkg, pin)

        # Symlink stored inside IPA ZIP archive must be rejected
        zip_link_pkg, _, zip_link_pin = _make_ios_package(
            self.root, "ios_zip_link", symlink_zip_entry="Payload/NovaGame.app/link_entry"
        )
        with self.assertRaisesRegex(ios_verify_ipa.IosVerifyError, "symlink entry forbidden inside IPA"):
            ios_verify_ipa.verify_package(zip_link_pkg, zip_link_pin)

    def test_android_pin_package_and_vulkan_log_reject_symlink_and_reparse_before_resolve(self):
        pkg, _, pin = _make_android_package(self.root, "and_pre_resolve")
        for label, mode, attrs in self._symlink_and_reparse_cases(is_dir=True):
            with self.subTest(case=label):
                def forbid_resolve(self_path, *args, **kwargs):
                    raise AssertionError(f"Path.resolve() called before _check_plain on {self_path}")

                with patch.object(Path, "lstat", _fake_lstat_for(pkg, mode=mode, file_attrs=attrs)), \
                        patch.object(Path, "resolve", forbid_resolve), \
                        self.assertRaisesRegex(android_run_device.AndroidDeviceRunError, "symlink or reparse"):
                    android_run_device.pin_package(pkg, pin)

        # Android verify_vulkan_log CLI rejects symlink/reparse log file before reading
        log_file = self.root / "vulkan.log"
        log_file.write_text("NOVA_VULKAN {}\n", encoding="utf-8")
        for label, mode, attrs in self._symlink_and_reparse_cases(is_dir=False):
            err_buf = io.StringIO()
            with self.subTest(log_case=label), \
                    patch.object(Path, "lstat", _fake_lstat_for(log_file, mode=mode, file_attrs=attrs)), \
                    contextlib.redirect_stderr(err_buf):
                rc = android_vulkan_log.main(["--log", str(log_file)])
            self.assertEqual(rc, 1)
            self.assertIn("linked or reparse entry rejected", err_buf.getvalue())

    def test_mobile_web_screenshot_and_matrix_reject_symlink_and_reparse_before_resolve(self):
        base, smpath, _, smpin = _make_screenshot_manifest(self.root, "mw_pre_resolve")
        # 1) base_dir symlink/reparse rejected BEFORE base_dir.resolve()
        for label, mode, attrs in self._symlink_and_reparse_cases(is_dir=True):
            with self.subTest(target="base_dir", case=label):
                def forbid_resolve(self_path, *args, **kwargs):
                    raise AssertionError(f"Path.resolve() called before _check_plain on {self_path}")

                with patch.object(Path, "lstat", _fake_lstat_for(base, mode=mode, file_attrs=attrs)), \
                        patch.object(Path, "resolve", forbid_resolve), \
                        self.assertRaisesRegex(check_screenshots.ScreenshotError, "linked or reparse"):
                    check_screenshots.verify_screenshot_manifest(smpath, smpin, base_dir=base)

        # 2) manifest.json and shot PNG symlink/reparse rejected
        for target_path in (smpath, base / "portrait_red.png"):
            for label, mode, attrs in self._symlink_and_reparse_cases(is_dir=False):
                with self.subTest(target=target_path.name, case=label), \
                        patch.object(Path, "lstat", _fake_lstat_for(target_path, mode=mode, file_attrs=attrs)), \
                        self.assertRaisesRegex(check_screenshots.ScreenshotError, "linked or reparse"):
                    check_screenshots.verify_screenshot_manifest(smpath, smpin, base_dir=base)

        # 3) verify_mobile matrix.json symlink/reparse rejected
        mpath, _, mpin = _make_frozen_web_matrix(self.root, "mw_link_matrix.json")
        for label, mode, attrs in self._symlink_and_reparse_cases(is_dir=False):
            with self.subTest(target="matrix.json", case=label), \
                    patch.object(Path, "lstat", _fake_lstat_for(mpath, mode=mode, file_attrs=attrs)), \
                    self.assertRaisesRegex(mobile_web_verify.MobileWebError, "linked or reparse"):
                mobile_web_verify.load_frozen_web_matrix(mpath, mpin)

    def test_windows_web_and_core_builder_reject_symlink_and_reparse_payloads(self):
        win_pkg, _, win_pin = _make_windows_package(self.root, "win_reparse")
        web_pkg, _, web_pin = _make_web_package(self.root, "web_reparse")
        and_pkg, _, and_pin = _make_android_package(self.root, "and_reparse")

        # Windows evidence.unpack checks lstat/reparse on app/ and every payload entry
        exe_path = win_pkg / "app/NovaGame.exe"
        if hasattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT"):
            with patch.object(
                Path, "lstat", _fake_lstat_for(exe_path, mode=stat.S_IFREG | 0o644, file_attrs=self.reparse_flag)
            ), self.assertRaisesRegex(ValueError, "linked payload"):
                win_evidence.unpack(win_pkg, win_pin)
        with patch.object(Path, "is_symlink", lambda self_p: os.path.normcase(str(self_p)) == os.path.normcase(str(exe_path))), \
                self.assertRaisesRegex(ValueError, "linked payload"):
            win_evidence.unpack(win_pkg, win_pin)

        # Core nova_builder.platform.verify rejects symlink/reparse across Windows, Web, and Android
        for label, pkg, pin, target_file in (
            ("windows", win_pkg, win_pin, win_pkg / "app/NovaGame.exe"),
            ("web", web_pkg, web_pin, web_pkg / "app/index.html"),
            ("android", and_pkg, and_pin, and_pkg / "app/NovaGame.apk"),
        ):
            for mode_label, mode, attrs in self._symlink_and_reparse_cases(is_dir=False):
                with self.subTest(platform=label, mode=mode_label), \
                        patch.object(Path, "lstat", _fake_lstat_for(target_file, mode=mode, file_attrs=attrs)), \
                        self.assertRaisesRegex(ValueError, "linked entry"):
                    builder.verify(package=pkg, pin=pin)

    def test_path_safety_safe_join_rejects_component_symlink_or_junction_before_resolve(self):
        root_dir = (self.root / "safe_root").resolve()
        sub = root_dir / "sub"
        sub.mkdir(parents=True)
        leaf = sub / "item.json"
        leaf.write_text("{}", encoding="utf-8")

        # Intermediate directory junction/reparse rejected even when target stays inside root
        if hasattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT"):
            # Python 3.12+ checks the junction tag before the generic reparse attribute.
            tags = (0, stat.IO_REPARSE_TAG_MOUNT_POINT) if hasattr(stat, "IO_REPARSE_TAG_MOUNT_POINT") else (0,)
            for tag in tags:
                fake = _fake_os_lstat_for(sub, mode=stat.S_IFDIR | 0o755,
                                          file_attrs=self.reparse_flag, reparse_tag=tag)
                with self.subTest(tag=tag), patch.object(os, "lstat", fake), \
                        self.assertRaisesRegex(path_safety.PathTraversalError, "Symlink or junction rejected"):
                    path_safety.safe_join(root_dir, "sub/item.json")

        # Leaf symlink rejected
        with patch.object(Path, "is_symlink", lambda self_p: os.path.normcase(str(self_p)) == os.path.normcase(str(leaf))), \
                self.assertRaisesRegex(path_safety.PathTraversalError, "Symlink or junction rejected"):
            path_safety.safe_join(root_dir, "sub/item.json")

    def test_real_os_reparse_or_symlink_rejected_before_resolve(self):
        ios_pkg, _, ios_pin = _make_ios_package(self.root, "real_ios_target")
        and_pkg, _, and_pin = _make_android_package(self.root, "real_and_target")
        shot_base, shot_manifest, _, shot_pin = _make_screenshot_manifest(self.root, "real_shot_target")
        jail_root = (self.root / "real_jail").resolve()
        jail_real = jail_root / "real_sub"
        jail_real.mkdir(parents=True)
        (jail_real / "file.json").write_text("{}", encoding="utf-8")

        def make_link(link_path: Path, target_path: Path) -> bool:
            try:
                link_path.symlink_to(target_path, target_is_directory=True)
                return True
            except OSError:
                if sys.platform == "win32":
                    proc = subprocess.run(
                        ["cmd", "/c", "mklink", "/J", str(link_path), str(target_path)],
                        capture_output=True,
                        text=True,
                        check=False,
                    )
                    return proc.returncode == 0
                return False

        ios_link = self.root / "real_ios_link"
        and_link = self.root / "real_and_link"
        shot_link = self.root / "real_shot_link"
        jail_link = jail_root / "link_sub"
        if not make_link(ios_link, ios_pkg):
            self.skipTest("OS does not permit creating symlinks or NTFS junctions in temp dir")

        try:
            self.assertTrue(make_link(and_link, and_pkg))
            self.assertTrue(make_link(shot_link, shot_base))
            self.assertTrue(make_link(jail_link, jail_real))

            with self.assertRaisesRegex(ios_verify_ipa.IosVerifyError, "symlink or reparse"):
                ios_verify_ipa.verify_package(ios_link, ios_pin)
            with self.assertRaisesRegex(android_run_device.AndroidDeviceRunError, "symlink or reparse"):
                android_run_device.pin_package(and_link, and_pin)
            with self.assertRaisesRegex(check_screenshots.ScreenshotError, "linked or reparse"):
                check_screenshots.verify_screenshot_manifest(shot_manifest, shot_pin, base_dir=shot_link)
            with self.assertRaisesRegex(path_safety.PathTraversalError, "Symlink or junction rejected"):
                path_safety.safe_join(jail_root, "link_sub/file.json")
        finally:
            for link in (ios_link, and_link, shot_link, jail_link):
                if os.path.lexists(link):
                    try:
                        os.rmdir(link)
                    except OSError:
                        link.unlink(missing_ok=True)


# ---------------------------------------------------------------------------
# 4. Windows Drive-Relative & Path Traversal Rejection
# ---------------------------------------------------------------------------


class WindowsDriveRelativeAndPathTraversalTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    _DRIVE_AND_TRAVERSAL_VECTORS = (
        "C:foo.png",
        "c:p/delivery.json",
        "D:../escape.png",
        "Z:NovaGame.exe",
        "C:\\Windows\\win.ini",
        "C:/Windows/win.ini",
        "\\\\server\\share\\file.png",
        "//server/share/file.png",
        "/etc/passwd",
        "../escape.png",
        "sub/../../escape.png",
        "sub\\file.png",
        "file.png:ads_stream",
        "file\x00.png",
    )

    def test_path_safety_rejects_drive_relative_unc_traversal_reserved_and_case_collisions(self):
        base = self.root / "jail"
        base.mkdir()
        path_safety_bad = [v for v in self._DRIVE_AND_TRAVERSAL_VECTORS if v != "sub\\file.png"]
        for bad in (*path_safety_bad, "CON", "NUL.txt", "COM1", "LPT1", "trail.", "trail "):
            with self.subTest(bad=bad), self.assertRaises(path_safety.PathTraversalError):
                path_safety.safe_join(base, bad)

        for bad_id in ("C:app", "a/b", "a\\b", "..", "CON", "nul", "name.", "name ", "bad\x00id"):
            with self.subTest(bad_id=bad_id), self.assertRaises(path_safety.PathTraversalError):
                path_safety.validate_identifier(bad_id)

        # Valid safe join succeeds
        ok = path_safety.safe_join(base, "p/delivery.json")
        self.assertEqual(ok, (base / "p/delivery.json").resolve())

        # Case-insensitive & file-vs-dir collisions rejected
        with self.assertRaisesRegex(path_safety.PathTraversalError, "Case-insensitive collision"):
            path_safety.assert_no_case_collisions(["app/NovaGame.exe", "app/novagame.exe"])
        with self.assertRaisesRegex(path_safety.PathTraversalError, "Case-insensitive collision"):
            path_safety.assert_no_case_collisions(["p/catalog", "p/catalog/extra.json"])

    def test_mobile_web_screenshots_rejects_drive_relative_and_traversal_shot_paths(self):
        base, _, manifest, _ = _make_screenshot_manifest(self.root, "mw_trav")
        for bad in (*self._DRIVE_AND_TRAVERSAL_VECTORS, "./portrait_red.png"):
            with self.subTest(bad=bad):
                with self.assertRaises(check_screenshots.ScreenshotError):
                    check_screenshots._resolve_safe_shot_path(base, bad)

        # End-to-end via verify_screenshot_manifest with a drive-relative shot.file
        bad_manifest = json.loads(json.dumps(manifest))
        bad_manifest["shots"][0]["file"] = "C:portrait_red.png"
        mpath = base / "bad_manifest.json"
        mpin = _write_json(mpath, bad_manifest)
        with self.assertRaisesRegex(check_screenshots.ScreenshotError, "drive"):
            check_screenshots.verify_screenshot_manifest(mpath, mpin, base_dir=base)

    def test_ios_verifier_rejects_drive_relative_traversal_and_case_colliding_ipa_entries(self):
        for bad in (
            *self._DRIVE_AND_TRAVERSAL_VECTORS,
            "C:Payload/NovaGame.app/Info.plist",
            "Payload/NovaGame.app/../escape",
            "../Payload/NovaGame.app/Info.plist",
        ):
            with self.subTest(bad=bad), self.assertRaises(ios_verify_ipa.IosVerifyError):
                ios_verify_ipa._validate_archive_entry_name(bad)

        # Drive-relative entry inside an actual IPA archive
        pkg, _, pin = _make_ios_package(
            self.root, "ios_drive_entry", extra_entries={"C:Payload/NovaGame.app/evil.txt": b"x"}
        )
        with self.assertRaisesRegex(ios_verify_ipa.IosVerifyError, "unsafe archive entry path"):
            ios_verify_ipa.verify_package(pkg, pin)

        # Case-colliding entry inside an IPA archive
        pkg_case, _, pin_case = _make_ios_package(
            self.root, "ios_case_collide", extra_entries={"Payload/NovaGame.app/info.plist": b"dup"}
        )
        with self.assertRaisesRegex(ios_verify_ipa.IosVerifyError, "duplicate or case-colliding"):
            ios_verify_ipa.verify_package(pkg_case, pin_case)

        # Malicious CFBundleExecutable in Info.plist
        for bad_exe in ("../NovaGame", "sub/NovaGame", "sub\\NovaGame", "$(EXECUTABLE_NAME)", "@rpath/NovaGame"):
            pkg_exe, _, pin_exe = _make_ios_package(
                self.root,
                "ios_exe_" + _sha(bad_exe.encode())[:8],
                plist_overrides={"CFBundleExecutable": bad_exe},
            )
            with self.subTest(bad_exe=bad_exe), \
                    self.assertRaisesRegex(ios_verify_ipa.IosVerifyError, "CFBundleExecutable"):
                ios_verify_ipa.verify_package(pkg_exe, pin_exe)

    def test_mobile_web_matrix_and_http_responses_reject_traversal_and_drive_relative_paths(self):
        _, matrix, _ = _make_frozen_web_matrix(self.root, "base_m.json")
        for bad_rel in ("../evil.js", "/etc/passwd", "p/../../escape"):
            mutated = json.loads(json.dumps(matrix))
            mutated["builds"]["web/shipping/native"]["files"][bad_rel] = "a" * 64
            mpath = self.root / f"m_{_sha(bad_rel.encode())[:8]}.json"
            mpin = _write_json(mpath, mutated)
            with self.subTest(bad_rel=bad_rel), \
                    self.assertRaisesRegex(mobile_web_verify.MobileWebError, "invalid file path"):
                mobile_web_verify.load_frozen_web_matrix(mpath, mpin)

        expected_files = matrix["builds"]["web/shipping/native"]["files"]
        for bad_http_path in ("C:index.html", "C:\\index.html", "../index.html", "/index.html"):
            responses = [{"path": bad_http_path, "status": 200, "sha256": "a" * 64, "bytes": 10}]
            with self.subTest(bad_http_path=bad_http_path), \
                    self.assertRaisesRegex(mobile_web_verify.MobileWebError, "not in frozen"):
                mobile_web_verify._verify_http_responses(responses, expected_files, "shipping")

    def test_windows_web_and_android_core_reject_drive_relative_and_traversal_manifest_paths(self):
        # 1) delivery.json catalog/pack/sourceMap file descriptors reject drive-relative & traversal paths
        content_dir = self.root / "core_content_trav"
        _cook_content(content_dir, b"TR", target="android", profile="development")
        orig = json.loads((content_dir / "delivery.json").read_text(encoding="utf-8"))
        for bad_name in ("C:catalog.json", "../catalog.json", "C:\\catalog.json"):
            mutated = dict(orig, catalog={"file": bad_name, "sha256": orig["contentRevision"]})
            pin = _write_json(content_dir / "delivery.json", mutated)
            with self.subTest(catalog_file=bad_name), self.assertRaisesRegex(ValueError, "wrong catalog descriptor"):
                builder._content(content_dir, pin, "android", "development")

        for bad_src in ("C:sources.json", "../sources.json", "C:\\sources.json"):
            mutated = dict(orig, sourceMap={"file": bad_src, "sha256": orig["sourceMap"]["sha256"]})
            pin = _write_json(content_dir / "delivery.json", mutated)
            with self.subTest(source_file=bad_src), self.assertRaisesRegex(ValueError, "wrong source map"):
                builder._content(content_dir, pin, "android", "development")

        # 2) receipt["files"] with drive-relative or traversal keys rejected across Windows, Web, Android
        win_pkg, win_rec, _ = _make_windows_package(self.root, "win_drive_key")
        web_pkg, web_rec, _ = _make_web_package(self.root, "web_drive_key")
        and_pkg, and_rec, _ = _make_android_package(self.root, "and_drive_key")
        for label, pkg, rec, entry_key in (
            ("windows", win_pkg, win_rec, "NovaGame.exe"),
            ("web", web_pkg, web_rec, "index.html"),
            ("android", and_pkg, and_rec, "NovaGame.apk"),
        ):
            for bad_key in (f"C:{entry_key}", f"../{entry_key}", f"C:\\{entry_key}"):
                bad_files = dict(rec["files"])
                bad_files[bad_key] = bad_files.pop(entry_key)
                bad_pin = _write_json(pkg / "receipt.json", rec | {"files": bad_files})
                with self.subTest(platform=label, bad_key=bad_key), self.assertRaises(ValueError):
                    builder.verify(package=pkg, pin=bad_pin)

        # 3) Windows evidence.unpack rejects drive-relative key and check_modules rejects out-of-tree CoreCLR
        bad_win_files = dict(win_rec["files"])
        bad_win_files["C:NovaGame.exe"] = bad_win_files.pop("NovaGame.exe")
        bad_win_pin = _write_json(win_pkg / "receipt.json", win_rec | {"files": bad_win_files})
        with self.assertRaisesRegex(ValueError, "deployed files"):
            win_evidence.unpack(win_pkg, bad_win_pin)

        win_app = win_pkg / "app"
        for rogue_clr in ("C:coreclr.dll", "C:\\Windows\\System32\\coreclr.dll", str(self.root / "coreclr.dll")):
            with self.subTest(rogue_clr=rogue_clr), self.assertRaisesRegex(ValueError, "unexpected runtime source"):
                win_evidence.check_modules(
                    win_app,
                    "managed",
                    {
                        "novagame.exe": str(win_app / "NovaGame.exe"),
                        "d3d12.dll": "C:\\Windows\\System32\\d3d12.dll",
                        "dxgi.dll": "C:\\Windows\\System32\\dxgi.dll",
                        "coreclr.dll": rogue_clr,
                    },
                )

        # 4) Android verify_apk rejects non-arm64/traversal lib/ entries in APK
        bad_and_pkg, _, bad_and_pin = _make_android_package(
            self.root, "and_lib_trav", extra_apk_entries={"lib/../arm64-v8a/evil.so": b"x"}
        )
        with self.assertRaisesRegex(android_verify_apk.AndroidVerifyError, "non-arm64"):
            android_verify_apk.verify_package(bad_and_pkg, bad_and_pin)

        # 5) platform._fresh rejects output inside input directory
        with self.assertRaisesRegex(ValueError, "output inside input"):
            builder._fresh(win_pkg / "nested_out", win_pkg)

        # 6) iOS platform_ios shipping local-path scanner rejects Windows drive paths and POSIX home paths
        for leaked in (b"C:/Users/dev/project.cpp", b"D:\\NovaEngine\\src.mm", b"/Users/alice/work/main.mm"):
            with self.subTest(leaked=leaked), self.assertRaisesRegex(ValueError, "leaked local path"):
                platform_ios._scan_text_for_local_paths(leaked, "NovaGame")


if __name__ == "__main__":
    unittest.main()
