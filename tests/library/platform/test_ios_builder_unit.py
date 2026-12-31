"""Offline unit and negative tests for iOS Metal target support in nova_builder.

Covers platform.py, platform_ios.py, and library_project.py without requiring
macOS, Xcode 27+, iPhoneOS SDK, or physical iOS hardware (HOST CONTRACT ONLY /
MAC-HANDOFF-REQUIRED):
  - export/build/CLI argument validation and iOS kit template isolation
  - fail-closed MAC-HANDOFF-REQUIRED enforcement on non-macOS / non-arm64 hosts
  - platform._tools('ios', ...) Xcode 27+ enforcement (rejects Xcode 26)
  - platform._linked_image & _deployment checks (single-slice arm64 Mach-O,
    Info.plist MinimumOSVersion=15.0 + arm64/metal, static-only App Store rule,
    native no-VM vs managed isolation, embedded p/q digests, shipping isolation)
  - relocated iOS kit export -> build (mocked Apple Silicon macOS) -> verify
    and input-drift / forged-archive rejection
  - library_project.py Target::Ios ('ios') planning, identity, and mocked baker
    publication / delivery inspection isolated from library_catalog.py
"""
from __future__ import annotations

import contextlib
import hashlib
import io
import json
from pathlib import Path
import plistlib
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

_ROOT = Path(__file__).resolve().parents[3]
_BUILDER = _ROOT / "tools/project_builder"
_BAKER = _ROOT / "tools/asset_baker"
for _p in (_BUILDER, _BAKER):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

from nova_baker.registry import CookError, canonical
from nova_builder import library_project, platform, platform_ios


def _sha_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _write_json(path: Path, value: object) -> str:
    path.parent.mkdir(parents=True, exist_ok=True)
    data = json.dumps(value, sort_keys=True, separators=(",", ":")).encode("utf-8")
    path.write_bytes(data)
    return _sha_bytes(data)


def _cook_content(folder: Path, variant: bytes, *, target: str = "ios",
                  profile: str = "development") -> str:
    folder.mkdir(parents=True, exist_ok=True)
    compatibility = "c" * 64
    packs = {}
    for group in ("startup", "onDemand"):
        name = group + ".pack"
        payload = b"NPK1" + bytes(12) + bytes.fromhex(compatibility) + variant
        (folder / name).write_bytes(payload)
        packs[group] = dict(file=name, sha256=_sha_bytes(payload), size=len(payload))
    revision = _write_json(
        folder / "catalog.json",
        dict(
            target=target,
            schema="nova.library.catalog",
            version=1,
            compatibility=compatibility,
            packs=packs,
            assets={},
            graph=dict(groups={}),
        ),
    )
    delivery = dict(
        schema="nova.library.delivery.v1",
        linked=False,
        buildId="b" * 64,
        target=target,
        compatibility=compatibility,
        profile=profile,
        abi=1 if profile == "development" else 3,
        contentRevision=revision,
        catalog=dict(file="catalog.json", sha256=revision),
        packs=packs,
    )
    if profile == "development":
        source_pin = _write_json(
            folder / "sources.json",
            dict(buildId=delivery["buildId"], contentRevision=revision, groups={}, assets={}),
        )
        delivery["sourceMap"] = dict(file="sources.json", sha256=source_pin)
    return _write_json(folder / "delivery.json", delivery)


def _make_ios_sdk_tree(
    root: Path,
    *,
    lang_platform: str = "ios",
    call_convention: str = "cdecl",
    abi_version: int = 1,
    lang_build_id: str = "a" * 64,
) -> tuple[Path, str]:
    sdk = root / "sdk"
    manifest = sdk / "language/share/NovaLanguage/manifest.json"
    _write_json(
        manifest,
        dict(
            platform=lang_platform,
            callConvention=call_convention,
            abiVersion=abi_version,
            buildId=lang_build_id,
        ),
    )
    for cs_name in ("Nova.Language.cs", "Nova.Language.g.cs"):
        (sdk / "language/share/NovaLanguage" / cs_name).write_text(f"// {cs_name}\n", encoding="utf-8")

    archive_rels = [
        "graphics/metal/dev/lib/libnova_graphics.a",
        "graphics/metal/ship/lib/libnova_graphics.a",
        "language/lib/libnova_language.a",
        "ship/lib/libnova_halo.a",
        "resources/lib/libnova_world_resources.a",
        "world/lib/libnova_world.a",
        "resources/lib/libnova_resources.a",
        "runtime/lib/libnova_runtime.a",
    ]
    for rel in archive_rels:
        path = sdk / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(f"!<arch>\n{rel}\n".encode("ascii"))

    sdk_pin = _write_json(root / "sdk.json", platform._files(sdk))
    return sdk, sdk_pin


def _make_project(folder: Path) -> Path:
    folder.mkdir(parents=True, exist_ok=True)
    for name in ("project.h", "project.cpp", "native.cpp", "Game.cs"):
        (folder / name).write_text(f"// {name}\n", encoding="utf-8")
    return folder


def _make_arm64_macho(
    payload_markers: list[bytes],
    *,
    magic: int = platform_ios.MACHO_MAGIC_64,
    cputype: int = platform_ios.MACHO_CPU_TYPE_ARM64,
    platform_id: int = platform_ios.MACHO_PLATFORM_IOS,
    minos: int = platform_ios.IOS_MIN_VERSION_PACKED,
    sdk_ver: int = 0x001B0000,
    include_build_version: bool = True,
    dylibs: list[str] | None = None,
    rpaths: list[str] | None = None,
) -> bytes:
    cmds = bytearray()
    ncmds = 0
    if include_build_version:
        cmds += struct.pack("<6I", platform_ios.MACHO_LC_BUILD_VERSION, 24, platform_id, minos, sdk_ver, 0)
        ncmds += 1
    if dylibs is None:
        dylibs = [
            "/System/Library/Frameworks/Metal.framework/Metal",
            "/System/Library/Frameworks/UIKit.framework/UIKit",
            "/System/Library/Frameworks/Foundation.framework/Foundation",
            "/System/Library/Frameworks/QuartzCore.framework/QuartzCore",
            "/usr/lib/libSystem.B.dylib",
        ]
    for dylib in dylibs:
        enc = dylib.encode("utf-8") + b"\x00"
        size = (24 + len(enc) + 3) & ~3
        pad = size - (24 + len(enc))
        cmds += struct.pack("<6I", platform_ios.MACHO_LC_LOAD_DYLIB, size, 24, 2, 0x00010000, 0x00010000)
        cmds += enc + bytes(pad)
        ncmds += 1
    for rpath in rpaths or ():
        enc = rpath.encode("utf-8") + b"\x00"
        size = (12 + len(enc) + 3) & ~3
        pad = size - (12 + len(enc))
        cmds += struct.pack("<3I", platform_ios.MACHO_LC_RPATH, size, 12) + enc + bytes(pad)
        ncmds += 1
    header = struct.pack("<8I", magic, cputype, 0, 2, ncmds, len(cmds), 0, 0)
    return header + bytes(cmds) + b"\x00" + b"\x00".join(payload_markers) + b"\x00"


def _make_info_plist(
    *,
    build_id: str,
    executable: str = "NovaGame",
    min_os: str = "15.0",
    capabilities: list[str] | None = None,
    package_type: str = "APPL",
    requires_iphoneos: bool = True,
    gpu_backend: str = "metal",
    extra: dict | None = None,
) -> bytes:
    obj: dict = {
        "CFBundlePackageType": package_type,
        "CFBundleExecutable": executable,
        "CFBundleIdentifier": "org.novaengine.library",
        "CFBundleShortVersionString": "1.0.0",
        "CFBundleVersion": "1",
        "LSRequiresIPhoneOS": requires_iphoneos,
        "MinimumOSVersion": min_os,
        "UIRequiredDeviceCapabilities": ["arm64", "metal"] if capabilities is None else capabilities,
        "NovaBuildId": build_id,
        "NovaGpuBackend": gpu_backend,
    }
    if extra:
        obj.update(extra)
    return plistlib.dumps(obj, fmt=plistlib.FMT_XML, sort_keys=True)


def _build_ios_deployment(
    root: Path,
    name: str,
    *,
    profile: str = "development",
    language: str = "native",
    host_payload: bytes | None = None,
    extra_markers: list[bytes] | None = None,
    plist_bytes: bytes | None = None,
    extra_ipa_entries: dict[str, bytes] | None = None,
    omit_ipa_entries: set[str] | None = None,
    override_ipa_entries: dict[str, bytes] | None = None,
    include_ipa: bool = True,
    include_managed_marker: bool = True,
    macho_kwargs: dict | None = None,
) -> tuple[Path, Path, dict, str]:
    pkg = root / name
    app = pkg / "app"
    p_dir, q_dir = app / "p", app / "q"
    base_pin = _cook_content(p_dir, b"IOS-ALPHA", target="ios", profile=profile)
    alt_pin = _cook_content(q_dir, b"IOS-BETA", target="ios", profile=profile)
    content = platform._pair(p_dir, base_pin, q_dir, alt_pin, "ios", profile)

    lang_build_id = "d" * 64
    inputs = dict(
        target="ios",
        language=language,
        profile=profile,
        abi=1 if profile == "development" else 3,
        kit="e" * 64,
        languageBuildId=lang_build_id,
        sdkSha256="f" * 64,
        tools=dict(backend="metal", minimumOS="15.0", targetTriple="arm64-apple-ios15.0"),
        project={},
        sources={},
        content=content,
    )
    build_id = _sha_bytes(platform._canonical(inputs))

    if include_ipa:
        omit = set(omit_ipa_entries or ())
        overrides = dict(override_ipa_entries or {})
        markers = [build_id.encode("ascii"), base_pin.encode("ascii"), alt_pin.encode("ascii")]
        if language == "managed" and include_managed_marker:
            markers.append(b"Desktop.Game.Enter")
        if extra_markers:
            markers.extend(extra_markers)
        exe_bytes = _make_arm64_macho(markers, **(macho_kwargs or {})) if host_payload is None else host_payload
        entries: dict[str, bytes] = {
            "Payload/NovaGame.app/Info.plist": (
                _make_info_plist(build_id=build_id) if plist_bytes is None else plist_bytes
            ),
            "Payload/NovaGame.app/NovaGame": exe_bytes,
            "Payload/NovaGame.app/PkgInfo": b"APPL????",
        }
        for slot in ("p", "q"):
            for fname in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack"):
                entries[f"Payload/NovaGame.app/{slot}/{fname}"] = (app / slot / fname).read_bytes()
        entries.update(overrides)
        if extra_ipa_entries:
            entries.update(extra_ipa_entries)
        for key in omit:
            entries.pop(key, None)

        ipa_path = app / "NovaGame.ipa"
        with zipfile.ZipFile(ipa_path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
            for arcname, raw in sorted(entries.items()):
                zf.writestr(arcname, raw)

    files = platform._files(app)
    receipt = dict(
        schema="nova.platform.app.v1",
        target="ios",
        language=language,
        profile=profile,
        linked=True,
        entry="NovaGame.ipa",
        backend="metal",
        buildId=build_id,
        sdkBuildId=lang_build_id,
        languageBuildId=lang_build_id,
        content=content,
        inputs=inputs,
        files=files,
        archives={"graphics/metal/ship/lib/libnova_graphics.a": "1" * 64},
        map="native/nova_ios_host.map",
        mapSha256="2" * 64,
    )
    receipt_pin = platform._publish(pkg / "receipt.json", receipt)
    return pkg, app, receipt, receipt_pin


class IosPlatformExportAndFailClosedTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_export_ios_bundles_only_ios_templates_and_metadata(self):
        sdk, sdk_pin = _make_ios_sdk_tree(self.root / "sdk-src")
        kit_out = self.root / "ios-kit"
        res = platform.export(sdk=sdk, sdk_pin=sdk_pin, target="ios", out=kit_out)
        self.assertEqual(res["target"], "ios")

        kit = json.loads((kit_out / "kit.json").read_text(encoding="utf-8"))
        self.assertEqual(kit["schema"], "nova.platform.kit.v1")
        self.assertEqual(kit["target"], "ios")
        self.assertEqual(kit["sdkSha256"], sdk_pin)
        self.assertEqual(kit["languageBuildId"], "a" * 64)

        bundled = set(kit["files"])
        expected_files = {
            "nova_platform.py",
            "nova_builder/__init__.py",
            "nova_builder/platform.py",
            "nova_builder/platform_ios.py",
            "src/ios/host.hpp",
            "src/ios/host.mm",
            "src/ios/CMakeLists.txt",
            "src/ios/Info.plist.in",
            "src/managed/NovaIos.csproj",
            "src/managed/AppDelegate.cs",
            "src/shared/application.cpp",
            "src/shared/application.hpp",
            "src/shared/content.cpp",
            "src/shared/frame.cpp",
        }
        self.assertTrue(expected_files <= bundled, f"missing {sorted(expected_files - bundled)}")
        for forbidden in (
            "nova_builder/platform_android.py",
            "nova_builder/platform_windows.py",
            "nova_builder/platform_web.py",
            "src/android/host.cpp",
            "src/windows/main.cpp",
            "src/web/host.cpp",
        ):
            self.assertNotIn(forbidden, bundled)

    def test_export_ios_rejects_wrong_pin_or_incompatible_language_sdk(self):
        sdk, sdk_pin = _make_ios_sdk_tree(self.root / "bad-pin")
        with self.assertRaisesRegex(ValueError, "digest mismatch"):
            platform.export(sdk=sdk, sdk_pin="0" * 64, target="ios", out=self.root / "out-bad-pin")

        for tag, kwargs in (
            ("android_lang", dict(lang_platform="android")),
            ("windows_lang", dict(lang_platform="windows")),
            ("bad_abi", dict(abi_version=2)),
            ("bad_cc", dict(call_convention="stdcall")),
        ):
            case_sdk, case_pin = _make_ios_sdk_tree(self.root / f"bad-{tag}", **kwargs)
            with self.subTest(tag=tag), self.assertRaisesRegex(ValueError, "wrong language SDK"):
                platform.export(sdk=case_sdk, sdk_pin=case_pin, target="ios", out=self.root / f"out-{tag}")

    def test_build_ios_fails_closed_with_mac_handoff_required_on_non_macos(self):
        sdk, sdk_pin = _make_ios_sdk_tree(self.root / "sdk-src")
        kit_out = self.root / "kit"
        packed = platform.export(sdk=sdk, sdk_pin=sdk_pin, target="ios", out=kit_out)
        project = _make_project(self.root / "game")
        p_dir, q_dir = self.root / "p", self.root / "q"
        p_pin = _cook_content(p_dir, b"A", target="ios", profile="shipping")
        q_pin = _cook_content(q_dir, b"B", target="ios", profile="shipping")
        out_dir = self.root / "out-win"

        with patch.object(platform, "_HERE", kit_out), patch.object(platform_ios.sys, "platform", "win32"):
            with self.assertRaises(platform_ios.IosHostRequirementError) as cm:
                platform.build(
                    kit_pin=packed["kit"],
                    project=project,
                    base=p_dir,
                    base_pin=p_pin,
                    alternate=q_dir,
                    alternate_pin=q_pin,
                    language="native",
                    profile="shipping",
                    jobs=2,
                    out=out_dir,
                )
        self.assertIn("MAC-HANDOFF-REQUIRED", str(cm.exception))
        # Fail closed cleanly without creating a partial output directory.
        self.assertFalse(out_dir.exists())

    def test_build_ios_cli_main_export_and_fail_closed_json_error(self):
        sdk, sdk_pin = _make_ios_sdk_tree(self.root / "cli-sdk")
        kit = self.root / "cli-kit"
        stdout, stderr = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
            rc = platform.main([
                "export", "--target", "ios",
                "--sdk", str(sdk), "--sdk-pin", sdk_pin, "--out", str(kit),
            ])
        self.assertEqual(rc, 0, stderr.getvalue())
        exported = json.loads(stdout.getvalue())
        self.assertEqual(exported["target"], "ios")

        # Omitting --backend defaults cleanly to metal and fails closed on non-macOS with MAC-HANDOFF-REQUIRED
        err_buf = io.StringIO()
        with patch.object(platform, "_HERE", kit), patch.object(platform_ios.sys, "platform", "win32"), \
                contextlib.redirect_stderr(err_buf):
            rc = platform.main([
                "build", "--kit-pin", exported["kit"], "--project", str(self.root),
                "--base", str(self.root), "--base-pin", "0" * 64,
                "--alternate", str(self.root), "--alternate-pin", "1" * 64,
                "--profile", "shipping", "--language", "native",
                "--out", str(self.root / "cli-out"),
            ])
        self.assertEqual(rc, 1)
        err = json.loads(err_buf.getvalue())
        self.assertEqual(err["operation"], "build")
        self.assertIn("MAC-HANDOFF-REQUIRED", err["error"])

        # Explicit Metal and the default must reach exactly the same host check.
        metal = io.StringIO()
        with patch.object(platform, "_HERE", kit), patch.object(platform_ios.sys, "platform", "win32"), \
                contextlib.redirect_stderr(metal):
            rc = platform.main([
                "build", "--kit-pin", exported["kit"], "--project", str(self.root),
                "--base", str(self.root), "--base-pin", "0" * 64,
                "--alternate", str(self.root), "--alternate-pin", "1" * 64,
                "--profile", "shipping", "--language", "native",
                "--backend", "metal", "--out", str(self.root / "cli-out"),
            ])
        self.assertEqual(rc, 1)
        self.assertEqual(json.loads(metal.getvalue()), err)

        # Passing an Android backend (--backend vulkan) to an iOS kit is rejected immediately
        err_buf2 = io.StringIO()
        with patch.object(platform, "_HERE", kit), contextlib.redirect_stderr(err_buf2):
            rc2 = platform.main([
                "build", "--kit-pin", exported["kit"], "--project", str(self.root),
                "--base", str(self.root), "--base-pin", "0" * 64,
                "--alternate", str(self.root), "--alternate-pin", "1" * 64,
                "--profile", "shipping", "--language", "native",
                "--backend", "vulkan", "--out", str(self.root / "cli-out-vk"),
            ])
        self.assertEqual(rc2, 1)
        err2 = json.loads(err_buf2.getvalue())
        self.assertIn("unsupported iOS backend vulkan", err2["error"])

    def test_build_ios_argument_validation_for_backend_and_managed_dotnet(self):
        sdk, sdk_pin = _make_ios_sdk_tree(self.root / "sdk-args")
        kit = self.root / "kit-args"
        packed = platform.export(sdk=sdk, sdk_pin=sdk_pin, target="ios", out=kit)
        project = _make_project(self.root / "game")
        p_dir, q_dir = self.root / "p", self.root / "q"
        p_pin = _cook_content(p_dir, b"A", target="ios", profile="development")
        q_pin = _cook_content(q_dir, b"B", target="ios", profile="development")

        common = dict(
            kit_pin=packed["kit"],
            project=project,
            base=p_dir,
            base_pin=p_pin,
            alternate=q_dir,
            alternate_pin=q_pin,
            profile="development",
            jobs=2,
        )
        with patch.object(platform, "_HERE", kit):
            for bad_backend in ("gles3", "vulkan", "d3d12", "webgl2", "moltenvk"):
                with self.subTest(bad_backend=bad_backend), \
                        self.assertRaisesRegex(ValueError, "unsupported iOS backend"):
                    platform.build(
                        out=self.root / f"out-{bad_backend}",
                        language="native",
                        backend=bad_backend,
                        **common,
                    )
            with self.assertRaisesRegex(ValueError, "missing --dotnet"):
                platform.build(out=self.root / "out-no-dotnet", language="managed", **common)

    def test_platform_tools_ios_enforces_host_and_xcode_27_plus(self):
        with patch.object(platform_ios.sys, "platform", "win32"):
            with self.assertRaises(platform_ios.IosHostRequirementError) as cm:
                platform._tools("ios", False, {})
            self.assertIn("MAC-HANDOFF-REQUIRED", str(cm.exception))

        with patch.object(platform_ios.sys, "platform", "darwin"), \
                patch.object(platform_ios.py_platform, "machine", return_value="x86_64"):
            with self.assertRaises(platform_ios.IosHostRequirementError) as cm:
                platform._tools("ios", False, {})
            self.assertIn("MAC-HANDOFF-REQUIRED", str(cm.exception))

        # Mock Apple Silicon macOS with stub tools
        bin_dir = self.root / "mac-bin"
        bin_dir.mkdir()
        stubs = {}
        for name in ("cmake", "ninja", "xcodebuild", "xcrun"):
            p = bin_dir / name
            p.write_bytes(f"stub-{name}".encode("ascii"))
            stubs[name] = str(p)

        def fake_which(name: str, path: str | None = None) -> str | None:
            return stubs.get(name)

        xcode27 = subprocess.CompletedProcess(["xcodebuild", "-version"], 0, b"Xcode 27.1\nBuild version 27B12\n")
        xcode26 = subprocess.CompletedProcess(["xcodebuild", "-version"], 0, b"Xcode 26.4\nBuild version 26D90\n")

        with patch.object(platform_ios.sys, "platform", "darwin"), \
                patch.object(platform_ios.py_platform, "machine", return_value="arm64"), \
                patch.object(shutil, "which", side_effect=fake_which):
            with patch.object(subprocess, "run", return_value=xcode27):
                info = platform._tools("ios", False, {})
            self.assertEqual(info["backend"], "metal")
            self.assertEqual(info["minimumOS"], "15.0")
            self.assertEqual(info["targetTriple"], "arm64-apple-ios15.0")
            self.assertEqual(info["xcodeVersion"], "27.1")
            self.assertEqual(info["xcodeBuild"], "27B12")
            self.assertEqual(info["xcodebuild"], _sha_bytes(b"stub-xcodebuild"))
            self.assertEqual(info["xcrun"], _sha_bytes(b"stub-xcrun"))

            # Xcode 26 must be rejected per ADR-0031
            with patch.object(subprocess, "run", return_value=xcode26):
                with self.assertRaises(platform_ios.IosHostRequirementError) as cm:
                    platform._tools("ios", False, {})
                self.assertIn("MAC-HANDOFF-REQUIRED", str(cm.exception))


class IosLinkedImageAndDeploymentTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_valid_ios_deployments_across_all_four_variants(self):
        for profile in ("development", "shipping"):
            for language in ("native", "managed"):
                with self.subTest(profile=profile, language=language):
                    pkg, app, receipt, pin = _build_ios_deployment(
                        self.root, f"ok_{profile}_{language}", profile=profile, language=language
                    )
                    platform._deployment(app, receipt)
                    verified = platform.verify(package=pkg, pin=pin)
                    self.assertEqual(verified["entry"], "NovaGame.ipa")
                    self.assertEqual(verified["buildId"], receipt["buildId"])

    def test_ipa_and_receipt_agree_on_managed_evidence(self):
        for name, language, marker, reason in (
            ("common", "managed", b"_NovaIosStart\0NovaIos audio", "missing managed runtime"),
            ("native", "native", b"_NovaIosStart\0NovaIos audio", None),
            ("managed", "managed", b"NovaMetalView", None),
            ("mixed", "native", b"NovaMetalView", "must not embed managed"),
        ):
            package, app, receipt, pin = _build_ios_deployment(
                self.root, name, language=language, include_managed_marker=False, extra_markers=[marker],
            )
            checks = [
                lambda: platform.verify(package=package, pin=pin),
                lambda: platform_ios.check_ipa_archive(
                    app / "NovaGame.ipa", build_id=receipt["buildId"], content_dir=app,
                    development=True, managed=language == "managed",
                ),
            ]
            for index, check in enumerate(checks):
                with self.subTest(name=name, check=index):
                    if reason:
                        with self.assertRaisesRegex(ValueError, reason):
                            check()
                    else:
                        check()

    def test_ipa_rejects_duplicate_member_and_conflicting_plist_fields(self):
        _, app, receipt, _ = _build_ios_deployment(self.root, "base")
        for field, value in (("NovaProfile", "shipping"), ("NovaLanguage", "managed")):
            raw = _make_info_plist(build_id=receipt["buildId"], extra={field: value})
            _, other, rec, _ = _build_ios_deployment(self.root, field, plist_bytes=raw)
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, field):
                platform._linked_image(other, rec)
        with zipfile.ZipFile(app / "NovaGame.ipa", "a") as archive:
            archive.writestr("Payload/NovaGame.app/INFO.PLIST", b"ambiguous")
        with self.assertRaisesRegex(ValueError, "duplicate package member"):
            platform._linked_image(app, receipt)

    def test_macho_requires_executable_and_complete_load_commands(self):
        base = _make_arm64_macho([b"spare bytes"])
        for offset, value, reason in (
            (12, 6, "MH_EXECUTE"),
            (16, 1, "sizeofcmds"),
            (52, 1, "tool count"),
        ):
            data = bytearray(base)
            struct.pack_into("<I", data, offset, value)
            with self.subTest(offset=offset), self.assertRaisesRegex(ValueError, reason):
                platform_ios.inspect_macho_binary(data)
        legacy = struct.pack("<4I", platform_ios.MACHO_LC_VERSION_MIN_IPHONEOS, 16,
                             platform_ios.IOS_MIN_VERSION_PACKED, 0x001B0000)
        data = bytearray(base[:32] + legacy * 2 + base[32:])
        count, size = struct.unpack_from("<II", data, 16)
        struct.pack_into("<II", data, 16, count + 2, size + len(legacy) * 2)
        with self.assertRaisesRegex(ValueError, "duplicate LC_VERSION_MIN_IPHONEOS"):
            platform_ios.inspect_macho_binary(data)

    def test_linked_image_rejects_macho_and_plist_violations(self):
        # Fat binary
        _, app_fat, rec_fat, _ = _build_ios_deployment(
            self.root, "fat", host_payload=struct.pack(">I", 0xCAFEBABE) + bytes(64)
        )
        with self.assertRaisesRegex(ValueError, "fat/universal Mach-O"):
            platform._linked_image(app_fat, rec_fat)

        # Simulator Mach-O (PLATFORM_IOSSIMULATOR=7)
        _, app_sim, rec_sim, _ = _build_ios_deployment(
            self.root, "sim", macho_kwargs=dict(platform_id=platform_ios.MACHO_PLATFORM_IOSSIMULATOR)
        )
        with self.assertRaisesRegex(ValueError, "iPhoneSimulator"):
            platform._linked_image(app_sim, rec_sim)

        # iOS 14.0 minos (< 15.0)
        _, app_old, rec_old, _ = _build_ios_deployment(
            self.root, "ios14", macho_kwargs=dict(minos=0x000E0000)
        )
        with self.assertRaisesRegex(ValueError, "below ADR-0031 minimum 15.0"):
            platform._linked_image(app_old, rec_old)

        # Non-system @rpath dylib
        _, app_rpath, rec_rpath, _ = _build_ios_deployment(
            self.root,
            "rpath_dylib",
            macho_kwargs=dict(dylibs=[
                "/System/Library/Frameworks/Metal.framework/Metal",
                "/System/Library/Frameworks/UIKit.framework/UIKit",
                "/System/Library/Frameworks/Foundation.framework/Foundation",
                "/System/Library/Frameworks/QuartzCore.framework/QuartzCore",
                "@rpath/libplugin.dylib",
            ]),
        )
        with self.assertRaisesRegex(ValueError, "forbidden dynamic library"):
            platform._linked_image(app_rpath, rec_rpath)

        # OpenGLES / MoltenVK forbidden on iOS
        _, app_gles, rec_gles, _ = _build_ios_deployment(
            self.root,
            "opengles",
            macho_kwargs=dict(dylibs=[
                "/System/Library/Frameworks/Metal.framework/Metal",
                "/System/Library/Frameworks/UIKit.framework/UIKit",
                "/System/Library/Frameworks/Foundation.framework/Foundation",
                "/System/Library/Frameworks/QuartzCore.framework/QuartzCore",
                "/System/Library/Frameworks/OpenGLES.framework/OpenGLES",
            ]),
        )
        with self.assertRaisesRegex(ValueError, "forbidden dynamic library"):
            platform._linked_image(app_gles, rec_gles)

        # LC_RPATH forbidden
        _, app_lcrp, rec_lcrp, _ = _build_ios_deployment(
            self.root, "lc_rpath", macho_kwargs=dict(rpaths=["@executable_path/Frameworks"])
        )
        with self.assertRaisesRegex(ValueError, "LC_RPATH"):
            platform._linked_image(app_lcrp, rec_lcrp)

        # Info.plist MinimumOSVersion < 15.0
        bad_plist = _make_info_plist(build_id="0" * 64, min_os="14.5")
        _, app_pl, rec_pl, _ = _build_ios_deployment(self.root, "bad_plist", plist_bytes=bad_plist)
        with self.assertRaisesRegex(ValueError, "MinimumOSVersion"):
            platform._linked_image(app_pl, rec_pl)

    def test_linked_image_enforces_static_only_vm_and_shipping_isolation(self):
        # App Store static-only: reject .dylib and embedded Frameworks/
        for tag, extra in (
            ("dylib", {"Payload/NovaGame.app/libplugin.dylib": b"bad"}),
            ("framework", {"Payload/NovaGame.app/Frameworks/Bad.framework/Bad": b"bad"}),
            ("metal_src", {"Payload/NovaGame.app/quad.metal": b"kernel void f(){}"}),
        ):
            _, app, rec, _ = _build_ios_deployment(self.root, f"static_{tag}", extra_ipa_entries=extra)
            with self.subTest(tag=tag), self.assertRaisesRegex(ValueError, "static-only"):
                platform._linked_image(app, rec)

        # Native no-VM must reject .dll / CoreCLR / Mono
        _, app_dll, rec_dll, _ = _build_ios_deployment(
            self.root, "native_dll", language="native",
            extra_ipa_entries={"Payload/NovaGame.app/Game.dll": b"MZ"},
        )
        with self.assertRaisesRegex(ValueError, "must not embed managed assemblies"):
            platform._linked_image(app_dll, rec_dll)

        # Managed must carry managed runtime/entry evidence
        _, app_no_mgd, rec_no_mgd, _ = _build_ios_deployment(
            self.root, "managed_no_marker", language="managed", include_managed_marker=False,
        )
        with self.assertRaisesRegex(ValueError, "missing managed runtime or entry evidence"):
            platform._linked_image(app_no_mgd, rec_no_mgd)

        # Shipping isolation: sources.json, dev symbol, local path
        _, app_src, rec_src, _ = _build_ios_deployment(
            self.root, "ship_sources", profile="shipping",
            extra_ipa_entries={"Payload/NovaGame.app/p/sources.json": b"{}"},
        )
        with self.assertRaisesRegex(ValueError, "sources.json"):
            platform._linked_image(app_src, rec_src)

        _, app_sym, rec_sym, _ = _build_ios_deployment(
            self.root, "ship_dev_sym", profile="shipping", extra_markers=[b"novaInspect"],
        )
        with self.assertRaisesRegex(ValueError, "forbidden development symbol"):
            platform._linked_image(app_sym, rec_sym)

        _, app_path, rec_path, _ = _build_ios_deployment(
            self.root, "ship_local_path", profile="shipping",
            extra_markers=[b"F:/NovaEngine/engine/src.cpp"],
        )
        with self.assertRaisesRegex(ValueError, "leaked local path"):
            platform._linked_image(app_path, rec_path)

        # Tampered bundled content digest
        _, app_tamper, rec_tamper, _ = _build_ios_deployment(
            self.root, "tamper_q",
            override_ipa_entries={"Payload/NovaGame.app/q/onDemand.pack": b"tampered"},
        )
        with self.assertRaisesRegex(ValueError, "IPA asset mismatch"):
            platform._linked_image(app_tamper, rec_tamper)

        # Missing buildId inside Mach-O binary
        _, app_noid, rec_noid, _ = _build_ios_deployment(
            self.root, "missing_build_id", host_payload=_make_arm64_macho([b"unrelated"]),
        )
        with self.assertRaisesRegex(ValueError, "application or content identity"):
            platform._linked_image(app_noid, rec_noid)

        # Clean restore verifies cleanly
        ok_pkg, ok_app, ok_rec, ok_pin = _build_ios_deployment(
            self.root, "clean_restore", profile="shipping", language="native"
        )
        self.assertEqual(platform.verify(package=ok_pkg, pin=ok_pin)["entry"], "NovaGame.ipa")

    def test_deployment_rejects_wrong_ios_backend_or_entry(self):
        _, app, receipt, _ = _build_ios_deployment(self.root, "deploy_bad", profile="shipping")
        for bad_backend in ("gles3", "vulkan", "d3d12", "webgl2", ""):
            with self.subTest(bad_backend=bad_backend), self.assertRaisesRegex(ValueError, "wrong application or entry"):
                platform._deployment(app, receipt | dict(backend=bad_backend))
        with self.assertRaisesRegex(ValueError, "wrong application or entry"):
            platform._deployment(app, receipt | dict(entry="NovaGame.apk"))


class IosRelocatedKitIntegrationTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_relocated_ios_kit_build_verify_and_drift_rejection_with_mocked_macos(self):
        sdk, sdk_pin = _make_ios_sdk_tree(self.root / "sdk-src")
        kit_src = self.root / "kit-src"
        packed = platform.export(sdk=sdk, sdk_pin=sdk_pin, target="ios", out=kit_src)
        relocated = kit_src.rename(self.root / "relocated-ios-kit")

        project = _make_project(self.root / "game")
        p_ship, q_ship = self.root / "p-ship", self.root / "q-ship"
        p_ship_pin = _cook_content(p_ship, b"SHIP-A", target="ios", profile="shipping")
        q_ship_pin = _cook_content(q_ship, b"SHIP-B", target="ios", profile="shipping")

        def fake_ios_build(*, source, sdk, work, output, managed, development, build_id, options):
            self.assertTrue((source / "generated/packages.hpp").is_file())
            self.assertEqual(options["backend"], "metal")
            map_path = work / "native/nova_ios_host.map"
            map_path.parent.mkdir(parents=True, exist_ok=True)
            map_path.write_bytes(b"ios-link-map\n")

            p_del = _sha_bytes((output / "p/delivery.json").read_bytes())
            q_del = _sha_bytes((output / "q/delivery.json").read_bytes())
            markers = [build_id.encode("ascii"), p_del.encode("ascii"), q_del.encode("ascii")]
            if managed:
                markers.append(b"Desktop.Game.Enter")
            exe_bytes = _make_arm64_macho(markers)
            plist_bytes = _make_info_plist(build_id=build_id)

            ipa_path = output / "NovaGame.ipa"
            with zipfile.ZipFile(ipa_path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
                zf.writestr("Payload/NovaGame.app/Info.plist", plist_bytes)
                zf.writestr("Payload/NovaGame.app/NovaGame", exe_bytes)
                zf.writestr("Payload/NovaGame.app/PkgInfo", b"APPL????")
                for slot in ("p", "q"):
                    for fn in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack"):
                        zf.writestr(f"Payload/NovaGame.app/{slot}/{fn}", (output / slot / fn).read_bytes())

            prof_dir = "dev" if development else "ship"
            arch_rel = f"graphics/metal/{prof_dir}/lib/libnova_graphics.a"
            return dict(
                entry="NovaGame.ipa",
                backend="metal",
                languageBuildId="a" * 64,
                archives={arch_rel: _sha_bytes((sdk / arch_rel).read_bytes())},
                map="native/nova_ios_host.map",
            )

        common_args = dict(
            kit_pin=packed["kit"],
            project=project,
            base=p_ship,
            base_pin=p_ship_pin,
            alternate=q_ship,
            alternate_pin=q_ship_pin,
            language="native",
            profile="shipping",
            jobs=2,
        )

        with patch.object(platform, "_HERE", relocated), \
                patch.object(platform_ios, "require_macos_host", return_value={"platform": "darwin", "arch": "arm64"}), \
                patch.object(platform, "_tools", return_value={"backend": "metal", "xcodeVersion": "27.1"}), \
                patch.object(platform_ios, "build", side_effect=fake_ios_build) as mock_build:
            ok_out = self.root / "out-ok"
            res = platform.build(out=ok_out, **common_args)
            self.assertEqual(res["entry"], "NovaGame.ipa")
            self.assertEqual(res, platform.verify(package=ok_out, pin=res["receipt"]))
            self.assertEqual(json.loads((ok_out / "receipt.json").read_text("utf-8"))["backend"], "metal")

            # Forged archive outside kit SDK must fail without activating app/
            def bad_archive_build(**kwargs):
                r = fake_ios_build(**kwargs)
                r["archives"] = {"graphics/metal/ship/lib/libnova_graphics.a": "f" * 64}
                return r

            mock_build.side_effect = bad_archive_build
            bad_out = self.root / "out-bad-archive"
            with self.assertRaisesRegex(ValueError, "wrong link inputs"):
                platform.build(out=bad_out, **common_args)
            self.assertFalse((bad_out / "app").exists())
            self.assertFalse((bad_out / "receipt.json").exists())

            # Source drift during build must fail without activating app/
            def drifting_build(**kwargs):
                r = fake_ios_build(**kwargs)
                (project / "native.cpp").write_text("// mutated during build\n", encoding="utf-8")
                return r

            mock_build.side_effect = drifting_build
            drift_out = self.root / "out-drift"
            with self.assertRaisesRegex(ValueError, "changed"):
                platform.build(out=drift_out, **common_args)
            self.assertFalse((drift_out / "app").exists())


class LibraryProjectIosTargetTests(unittest.TestCase):
    """Tests Target::Ios ('ios') support in library_project.py with baker calls isolated."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def _make_tools_prefix(self) -> Path:
        tools = self.root / "tools"
        reg_src = _ROOT / "engine/extension/registration/generate.py"
        if not reg_src.is_file():
            matches = list(_ROOT.rglob("NovaModules/generate.py"))
            reg_src = matches[0] if matches else (_ROOT / "tools/module_registry/generate.py")
        meta_src = _ROOT / "tools/binding_generator/library_metadata.py"
        if not reg_src.is_file():
            # Locate generate.py containing `def resolve(` under engine/ or tools/
            for cand in sorted((_ROOT / "engine").rglob("generate.py")) + sorted((_ROOT / "tools").rglob("generate.py")):
                if "def resolve(" in cand.read_text(encoding="utf-8", errors="ignore"):
                    reg_src = cand
                    break
        (tools / "share/NovaModules").mkdir(parents=True)
        (tools / "share/NovaMetadata").mkdir(parents=True)
        shutil.copyfile(reg_src, tools / "share/NovaModules/generate.py")
        shutil.copyfile(meta_src, tools / "share/NovaMetadata/library_metadata.py")
        return tools

    def _make_minimal_project(self) -> Path:
        proj = self.root / "proj"
        (proj / "src").mkdir(parents=True)
        (proj / "assets").mkdir(parents=True)
        (proj / "src/main.cpp").write_text("int main() { return 0; }\n", encoding="utf-8")
        _write_json(
            proj / "nova.project.json",
            {
                "namespace": "demo",
                "application": {"language": "C++", "entry": "src/main.cpp"},
                "host": "default",
                "modules": ["RuntimeCore", "Resources", "Scene", "Renderer2D"],
                "assetRoots": ["assets"],
                "groups": {"startup": [], "onDemand": []},
            },
        )
        return proj

    def test_application_and_identity_accept_ios_and_reject_unknown_targets(self):
        proj = {
            "application": {"language": "C++", "entry": "src/main.cpp"},
            "host": "default",
            "modules": ["RuntimeCore"],
        }
        for valid in ("windows", "web", "android", "ios"):
            app = library_project._application(proj, valid)
            self.assertEqual(app["entry"], "src/main.cpp")

        for bad in ("macos", "ohos", "IOS", "iphoneos", ""):
            with self.subTest(bad=bad), self.assertRaises(CookError) as cm:
                library_project._application(proj, bad)
            self.assertEqual(cm.exception.diagnostic["code"], "unsupported_target")

        base_receipt = {
            "profile": "shipping",
            "abi": 3,
            "target": "ios",
            "linked": False,
            "contentRevision": "a" * 64,
            "buildId": "b" * 64,
            "compatibility": "c" * 64,
        }
        self.assertTrue(library_project._identity(base_receipt))
        self.assertFalse(library_project._identity(base_receipt | {"target": "macos"}))
        self.assertFalse(library_project._identity(base_receipt | {"target": "IOS"}))
        self.assertFalse(library_project._identity(base_receipt | {"linked": True}))

    def test_plan_project_ios_produces_distinct_identity_from_other_targets(self):
        tools = self._make_tools_prefix()
        proj = self._make_minimal_project()

        ios_dev = library_project.plan_project(proj, target="ios", tools=tools, profile="development", abi=1)
        ios_ship = library_project.plan_project(proj, target="ios", tools=tools, profile="shipping", abi=3)
        and_dev = library_project.plan_project(proj, target="android", tools=tools, profile="development", abi=1)
        win_dev = library_project.plan_project(proj, target="windows", tools=tools, profile="development", abi=1)

        self.assertEqual(ios_dev["target"], "ios")
        self.assertEqual(ios_dev["profile"], "development")
        self.assertEqual(ios_dev["abi"], 1)
        self.assertNotEqual(ios_dev["compatibility"], and_dev["compatibility"])
        self.assertNotEqual(ios_dev["compatibility"], win_dev["compatibility"])
        self.assertNotEqual(ios_dev["compatibility"], ios_ship["compatibility"])
        self.assertNotEqual(ios_dev["buildId"], and_dev["buildId"])

    def test_build_project_and_inspect_delivery_ios_with_isolated_baker_mock(self):
        tools = self._make_tools_prefix()
        proj = self._make_minimal_project()
        out_dir = self.root / "cooked-ios"

        def fake_write_catalog(directory, index, graph, *, target, compatibility,
                               descriptions=None, normalized=None, cache=None):
            self.assertEqual(target, "ios")
            pack_bytes = b"NPK1" + struct.pack("<HBBII", 1, 4, 1, 0, 0) + bytes.fromhex(compatibility) + bytes(32)
            (directory / "startup.pack").write_bytes(pack_bytes)
            catalog = {
                "schema": "nova.library.catalog",
                "version": 1,
                "target": target,
                "compatibility": compatibility,
                "graph": graph,
                "assets": {},
                "packs": {
                    "startup": {
                        "file": "startup.pack",
                        "size": len(pack_bytes),
                        "sha256": _sha_bytes(pack_bytes),
                    }
                },
            }
            (directory / "catalog.json").write_bytes(canonical(catalog))
            return catalog

        def fake_read_catalog(directory, *, startup_only=False, target=None, compatibility=None):
            catalog = json.loads((Path(directory) / "catalog.json").read_bytes().decode("utf-8"))
            if target is not None and catalog["target"] != target:
                raise CookError("catalog_mismatch", path="catalog.json", field="target")
            if compatibility is not None and catalog["compatibility"] != compatibility:
                raise CookError("catalog_mismatch", path="catalog.json", field="compatibility")
            return catalog

        with patch.object(library_project, "write_catalog", side_effect=fake_write_catalog), \
                patch.object(library_project, "read_catalog", side_effect=fake_read_catalog):
            receipt = library_project.build_project(
                proj, out_dir, target="ios", tools=tools, profile="shipping", abi=3
            )
            self.assertEqual(receipt["target"], "ios")
            self.assertEqual(receipt["profile"], "shipping")
            self.assertEqual(receipt["abi"], 3)
            self.assertNotIn("sourceMap", receipt)

            inspected = library_project.inspect_project(out_dir)
            self.assertEqual(inspected["target"], "ios")

            content_dir = out_dir / receipt["directory"]
            delivery = library_project.inspect_delivery(
                content_dir,
                target="ios",
                compatibility=receipt["compatibility"],
                delivery_sha256=receipt["delivery"]["sha256"],
            )
            self.assertEqual(delivery["target"], "ios")

            # Cross-target pin mismatch must fail closed
            with self.assertRaises(CookError) as cm:
                library_project.inspect_delivery(content_dir, target="android")
            self.assertEqual(cm.exception.diagnostic["code"], "delivery_mismatch")


if __name__ == "__main__":
    unittest.main()
