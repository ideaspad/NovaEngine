"""Offline unit, negative, and restore tests for LBSHIP-02 iOS .ipa/.app verifier."""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import plistlib
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import verify_ipa as vi


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _lc_build_version(platform_id: int = vi.PLATFORM_IOS,
                      minos: int = vi.IOS_MIN_VERSION_PACKED,
                      sdk_ver: int = 0x00130000) -> bytes:
    return struct.pack("<6I", vi.LC_BUILD_VERSION, 24, platform_id, minos, sdk_ver, 0)


def _lc_version_min_iphoneos(version_packed: int = vi.IOS_MIN_VERSION_PACKED,
                             sdk_ver: int = 0x00130000) -> bytes:
    return struct.pack("<4I", vi.LC_VERSION_MIN_IPHONEOS, 16, version_packed, sdk_ver)


def _lc_load_dylib(path: str, *, cmd: int = vi.LC_LOAD_DYLIB) -> bytes:
    name_bytes = path.encode("utf-8") + b"\x00"
    pad = (4 - (len(name_bytes) % 4)) % 4
    cmdsize = 24 + len(name_bytes) + pad
    header = struct.pack("<6I", cmd, cmdsize, 24, 2, 0x00010000, 0x00010000)
    return header + name_bytes + (b"\x00" * pad)


def _lc_rpath(path: str) -> bytes:
    name_bytes = path.encode("utf-8") + b"\x00"
    pad = (4 - (len(name_bytes) % 4)) % 4
    cmdsize = 12 + len(name_bytes) + pad
    return struct.pack("<3I", vi.LC_RPATH, cmdsize, 12) + name_bytes + (b"\x00" * pad)


def _fake_arm64_macho(payload_markers: list[bytes], *,
                      magic: int = vi.MACHO_MAGIC_64,
                      cputype: int = vi.CPU_TYPE_ARM64,
                      filetype: int = vi.MH_EXECUTE,
                      platform_id: int = vi.PLATFORM_IOS,
                      minos: int = vi.IOS_MIN_VERSION_PACKED,
                      sdk_ver: int = 0x00130000,
                      include_build_version: bool = True,
                      legacy_min_ios: int | None = None,
                      dylibs: list[str] | None = None,
                      dylib_cmd: int = vi.LC_LOAD_DYLIB,
                      rpath: str | None = None) -> bytes:
    commands: list[bytes] = []
    if include_build_version:
        commands.append(_lc_build_version(platform_id=platform_id, minos=minos, sdk_ver=sdk_ver))
    if legacy_min_ios is not None:
        commands.append(_lc_version_min_iphoneos(version_packed=legacy_min_ios, sdk_ver=sdk_ver))
    if rpath is not None:
        commands.append(_lc_rpath(rpath))
    if dylibs is None:
        dylibs = [
            "/System/Library/Frameworks/Metal.framework/Metal",
            "/System/Library/Frameworks/QuartzCore.framework/QuartzCore",
            "/System/Library/Frameworks/UIKit.framework/UIKit",
            "/System/Library/Frameworks/Foundation.framework/Foundation",
            "/usr/lib/libSystem.B.dylib",
        ]
    for lib in dylibs:
        commands.append(_lc_load_dylib(lib, cmd=dylib_cmd))

    cmd_blob = b"".join(commands)
    header = struct.pack("<8I", magic, cputype, 0, filetype, len(commands), len(cmd_blob), 0, 0)
    return header + cmd_blob + b"\x00" + b"\x00".join(payload_markers) + b"\x00"


def _make_info_plist(*,
                     executable: str = "NovaGame",
                     bundle_id: str = "org.novaengine.library",
                     min_os: str = "15.0",
                     package_type: str = "APPL",
                     requires_iphoneos: bool = True,
                     capabilities: list[str] | dict[str, bool] | None = None,
                     platform_name: str = "iphoneos",
                     supported_platforms: list[str] | None = None,
                     gpu_backend: str = "Metal",
                     build_id: str | None = None,
                     extra: dict | None = None,
                     fmt: plistlib.PlistFormat = plistlib.FMT_XML) -> bytes:
    data: dict = {
        "CFBundleExecutable": executable,
        "CFBundleIdentifier": bundle_id,
        "CFBundlePackageType": package_type,
        "MinimumOSVersion": min_os,
        "LSRequiresIPhoneOS": requires_iphoneos,
        "UIRequiredDeviceCapabilities": ["arm64", "metal"] if capabilities is None else capabilities,
        "DTPlatformName": platform_name,
        "CFBundleSupportedPlatforms": ["iPhoneOS"] if supported_platforms is None else supported_platforms,
        "NovaGpuBackend": gpu_backend,
    }
    if build_id is not None:
        data["NovaBuildId"] = build_id
    if extra:
        data.update(extra)
    return plistlib.dumps(data, fmt=fmt)


def _make_package(
    root: Path,
    *,
    profile: str = "shipping",
    language: str = "native",
    backend: str = "metal",
    pkg_format: str = "ipa",
    content_prefix: str = "",
    tag: str = "",
    plist_overrides: dict | None = None,
    plist_fmt: plistlib.PlistFormat = plistlib.FMT_XML,
    macho_bytes: bytes | None = None,
    macho_kwargs: dict | None = None,
    extra_bundle_entries: dict[str, bytes] | None = None,
    extra_ipa_entries: dict[str, bytes] | None = None,
    corrupt_asset: bool = False,
    leak_workspace_path: bool = False,
    leak_dev_hook: bool | bytes = False,
    leak_vm_marker: bytes | None = None,
    corrupt_pack_header: bool = False,
    omit_managed_marker: bool = False,
    receipt_overrides: dict | None = None,
    duplicate_receipt_key: bool = False,
    slots: str = "pq",
    on_demand: str = "pq",
    remove_content: str | None = None,
) -> tuple[Path, str]:
    suffix = f"_{tag}" if tag else ""
    pkg = root / f"pkg_ios_{pkg_format}_{profile}_{language}{suffix}"
    app = pkg / "app"
    revisions = {}
    files_map: dict[str, str] = {}
    for slot in slots:
        (app / slot).mkdir(parents=True)
        items = {"startup.pack": f"NPK1{slot}-ios-start".encode()}
        if corrupt_pack_header and slot == "p":
            items["startup.pack"] = b"BAD!p-ios-start"
        if slot in on_demand:
            items["onDemand.pack"] = f"NPK1{slot}-ios-ondemand".encode()
        packs = {name.removesuffix(".pack"): {"file": name, "sha256": _sha(raw), "size": len(raw)}
                 for name, raw in items.items()}
        items["catalog.json"] = json.dumps({"packs": packs}).encode()
        items["delivery.json"] = json.dumps({"slot": slot, "target": "ios", "packs": packs,
                                             "catalog": {"file": "catalog.json",
                                                         "sha256": _sha(items["catalog.json"])}}).encode()
        if remove_content and remove_content.startswith(slot + "/"):
            items.pop(remove_content[2:])
        revisions[slot] = items
        for name, raw in items.items():
            (app / slot / name).write_bytes(raw)
            files_map[f"{slot}/{name}"] = _sha(raw)
        if profile == "development":
            src_bytes = f'{{"slot":"{slot}","sources":[]}}'.encode("utf-8")
            (app / slot / "sources.json").write_bytes(src_bytes)
            files_map[f"{slot}/sources.json"] = _sha(src_bytes)

    build_id = _sha(f"ios-{pkg_format}-{backend}-{profile}-{language}-{tag}".encode())
    markers = [
        build_id.encode("ascii"),
        *(files_map[f"{slot}/delivery.json"].encode("ascii") for slot in slots),
    ]
    if language == "managed" and not omit_managed_marker:
        markers.append(b"Desktop.Game.Enter")
        markers.append(b"NovaIos")
    if leak_workspace_path:
        markers.append(b"F:/NovaEngine/engine/rendering/library/src/metal.mm")
    if leak_dev_hook:
        markers.append(leak_dev_hook if isinstance(leak_dev_hook, bytes) else b"novaInspect")
    if leak_vm_marker is not None:
        markers.append(leak_vm_marker)

    exe_bytes = macho_bytes if macho_bytes is not None else _fake_arm64_macho(markers, **(macho_kwargs or {}))
    plist_kw = {"build_id": build_id, "fmt": plist_fmt}
    if plist_overrides:
        plist_kw.update(plist_overrides)
    info_plist_bytes = _make_info_plist(**plist_kw)
    exe_name = plist_kw.get("executable", "NovaGame")

    bundle_files: dict[str, bytes] = {
        "Info.plist": info_plist_bytes,
        exe_name: exe_bytes,
    }
    for slot, items in revisions.items():
        for name, raw in items.items():
            data = (raw + b"X") if (corrupt_asset and slot == "q" and name == "onDemand.pack") else raw
            bundle_files[f"{content_prefix}{slot}/{name}"] = data
    if extra_bundle_entries:
        bundle_files.update(extra_bundle_entries)

    if pkg_format == "ipa":
        entry_name = "NovaGame.ipa"
        ipa_path = app / entry_name
        with zipfile.ZipFile(ipa_path, "w", compression=zipfile.ZIP_STORED) as zf:
            for rel, data in bundle_files.items():
                zf.writestr(f"Payload/NovaGame.app/{rel}", data)
            if extra_ipa_entries:
                for k, v in extra_ipa_entries.items():
                    zf.writestr(k, v)
        files_map[entry_name] = _sha(ipa_path.read_bytes())
    elif pkg_format == "app":
        entry_name = "NovaGame.app"
        app_bundle_dir = app / entry_name
        app_bundle_dir.mkdir()
        for rel, data in bundle_files.items():
            dest = app_bundle_dir / rel
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(data)
            files_map[f"{entry_name}/{rel}"] = _sha(data)
    else:
        raise ValueError(f"unsupported pkg_format {pkg_format}")

    receipt: dict = {
        "schema": "nova.platform.app.v1",
        "target": "ios",
        "backend": backend,
        "profile": profile,
        "language": language,
        "linked": True,
        "entry": entry_name,
        "buildId": build_id,
        "sdkBuildId": _sha(b"ios-lang-sdk"),
        "languageBuildId": _sha(b"ios-lang-sdk"),
        "content": {slot: {"delivery": files_map[f"{slot}/delivery.json"]} for slot in slots},
        "files": files_map,
    }
    if receipt_overrides:
        receipt.update(receipt_overrides)

    if duplicate_receipt_key:
        raw_text = json.dumps(receipt, sort_keys=True, separators=(",", ":"))
        raw_text = raw_text[:-1] + ',"target":"ios"}\n'
        raw_receipt = raw_text.encode("utf-8")
    else:
        raw_receipt = (json.dumps(receipt, sort_keys=True, separators=(",", ":")) + "\n").encode("utf-8")

    (pkg / "receipt.json").write_bytes(raw_receipt)
    return pkg, _sha(raw_receipt)


class IosPlatformOfflineTests(unittest.TestCase):
    def test_optional_revision_and_per_slot_pack_layout(self):
        with tempfile.TemporaryDirectory() as tmp:
            for fmt in ("ipa", "app"):
                for lang in ("native", "managed"):
                    for slots, demand in (("p", ""), ("p", "p"), ("pq", ""), ("pq", "q"), ("pq", "p")):
                        with self.subTest(fmt=fmt, lang=lang, slots=slots, demand=demand):
                            pkg, pin = _make_package(Path(tmp), pkg_format=fmt, language=lang, slots=slots,
                                                     on_demand=demand, tag=f"layout_{slots}_{demand}")
                            result = vi.verify_package(pkg, pin)
                            self.assertEqual(result["package"]["contentLayout"], ",".join(slots))

    def test_missing_claimed_pack_and_unrequested_alternate_fail(self):
        with tempfile.TemporaryDirectory() as tmp:
            for i, (options, message) in enumerate((
                (dict(slots="q"), "expected p"),
                (dict(remove_content="p/startup.pack"), "missing embedded"),
                (dict(remove_content="q/onDemand.pack"), "pack declarations"),
                (dict(slots="p", extra_bundle_entries={"q/delivery.json": b"{}"}), "unexpected embedded"),
                (dict(slots="p", extra_bundle_entries={"Q/startup.pack": b"NPK1"}), "unexpected embedded"),
                (dict(slots="p", on_demand="", extra_bundle_entries={"p/onDemand.pack": b"NPK1"}),
                 "unexpected embedded"),
            )):
                pkg, pin = _make_package(Path(tmp), tag=str(i), **options)
                with self.subTest(options=options), self.assertRaisesRegex(vi.IosVerifyError, message):
                    vi.verify_package(pkg, pin)

    def test_macho_command_sizes_and_metal_frameworks(self):
        valid = _fake_arm64_macho([])
        ncmds, size = struct.unpack_from("<2I", valid, 16)
        for offset, value, reason in ((16, ncmds - 1, "ncmds"), (32 + 20, 1, "tool list")):
            broken = bytearray(valid)
            struct.pack_into("<I", broken, offset, value)
            with self.assertRaisesRegex(vi.IosVerifyError, reason):
                vi.inspect_macho_arm64(broken)

        duplicate = bytearray(_fake_arm64_macho([], legacy_min_ios=vi.IOS_MIN_VERSION_PACKED))
        duplicate[32:32] = _lc_version_min_iphoneos()
        struct.pack_into("<2I", duplicate, 16, ncmds + 2, size + 32)
        with self.assertRaisesRegex(vi.IosVerifyError, "duplicate LC_VERSION_MIN_IPHONEOS"):
            vi.inspect_macho_arm64(duplicate)

        linked = vi.inspect_macho_arm64(valid)["linkedDylibs"]
        for framework in ("Metal", "UIKit", "Foundation", "QuartzCore"):
            with self.subTest(framework=framework):
                missing = [path for path in linked if not path.endswith("/" + framework)]
                with self.assertRaisesRegex(vi.IosVerifyError, "missing required system framework " + framework):
                    vi.inspect_macho_arm64(_fake_arm64_macho([], dylibs=missing))
        for path in ("/System/Library/PrivateFrameworks/Extra.framework/Extra", "/usr/lib/../other/Extra"):
            with self.assertRaisesRegex(vi.IosVerifyError, "non-system"):
                vi.inspect_macho_arm64(_fake_arm64_macho([], dylibs=[*linked, path]))
        self.assertEqual(vi.inspect_macho_arm64(valid)["platform"], "iPhoneOS")

    def test_valid_native_and_managed_ipa_and_app_packages(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for pkg_format in ("ipa", "app"):
                for profile in ("development", "shipping"):
                    for language in ("native", "managed"):
                        pkg, pin = _make_package(
                            root,
                            profile=profile,
                            language=language,
                            pkg_format=pkg_format,
                            plist_fmt=plistlib.FMT_BINARY if pkg_format == "app" else plistlib.FMT_XML,
                            content_prefix="assets/" if language == "managed" else "",
                        )
                        res = vi.verify_package(pkg, pin)
                        self.assertEqual(res["schema"], "nova.platform.ios.offline_verify.v1")
                        self.assertEqual(res["status"], "PASSED_OFFLINE_ONLY")
                        self.assertEqual(res["deviceExecution"], "not_run")
                        self.assertEqual(res["backend"], "metal")
                        self.assertEqual(res["profile"], profile)
                        self.assertEqual(res["language"], language)
                        self.assertEqual(res["package"]["format"], pkg_format)
                        self.assertEqual(res["macho"]["cpuType"], "arm64")
                        self.assertEqual(res["macho"]["platform"], "iPhoneOS")
                        self.assertEqual(res["macho"]["minOS"], "15.0")
                        self.assertEqual(res["infoPlist"]["minimumOSVersion"], "15.0")

    def test_negative_01_receipt_pin_mismatch_and_duplicate_key(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pkg, pin = _make_package(root, tag="pin")
            with self.assertRaisesRegex(vi.IosVerifyError, "digest mismatch"):
                vi.verify_package(pkg, "0" * 64)
            with self.assertRaisesRegex(vi.IosVerifyError, "invalid receipt pin"):
                vi.verify_package(pkg, "not-a-hex-pin")

            dup_pkg, dup_pin = _make_package(root, tag="dup", duplicate_receipt_key=True)
            with self.assertRaisesRegex(vi.IosVerifyError, "duplicate JSON key"):
                vi.verify_package(dup_pkg, dup_pin)

            # Restore: clean pin passes
            self.assertEqual(vi.verify_package(pkg, pin)["status"], "PASSED_OFFLINE_ONLY")

    def test_negative_02_non_metal_backend_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for bad_backend in ("gles3", "vulkan", "moltenvk"):
                pkg, pin = _make_package(root, backend=bad_backend, tag=bad_backend)
                with self.assertRaisesRegex(vi.IosVerifyError, "backend='metal'"):
                    vi.verify_package(pkg, pin)

    def test_negative_03_macho_wrong_magic_cpu_and_fat_binary_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # 32-bit Mach-O magic
            bad_magic = _fake_arm64_macho([b"x"], magic=0xFEEDFACE)
            pkg1, pin1 = _make_package(root, tag="magic32", macho_bytes=bad_magic)
            with self.assertRaisesRegex(vi.IosVerifyError, "0xfeedfacf"):
                vi.verify_package(pkg1, pin1)

            # x86_64 CPU_TYPE instead of ARM64
            bad_cpu = _fake_arm64_macho([b"x"], cputype=0x01000007)
            pkg2, pin2 = _make_package(root, tag="x86_64", macho_bytes=bad_cpu)
            with self.assertRaisesRegex(vi.IosVerifyError, "CPU_TYPE_ARM64"):
                vi.verify_package(pkg2, pin2)

            # Fat/universal Mach-O binary
            fat_bin = struct.pack(">I", 0xCAFEBABE) + b"\x00" * 64
            pkg3, pin3 = _make_package(root, tag="fat", macho_bytes=fat_bin)
            with self.assertRaisesRegex(vi.IosVerifyError, "fat/universal"):
                vi.verify_package(pkg3, pin3)

            # Non-executable Mach-O (MH_DYLIB=6)
            dylib_hdr = _fake_arm64_macho([b"x"], filetype=6)
            pkg4, pin4 = _make_package(root, tag="mhdylib", macho_bytes=dylib_hdr)
            with self.assertRaisesRegex(vi.IosVerifyError, "MH_EXECUTE"):
                vi.verify_package(pkg4, pin4)

    def test_negative_04_simulator_macho_and_legacy_version_cmd_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # PLATFORM_IOSSIMULATOR = 7
            pkg1, pin1 = _make_package(root, tag="sim", macho_kwargs={"platform_id": vi.PLATFORM_IOSSIMULATOR})
            with self.assertRaisesRegex(vi.IosVerifyError, "iPhoneSimulator"):
                vi.verify_package(pkg1, pin1)

            # Missing LC_BUILD_VERSION (legacy LC_VERSION_MIN_IPHONEOS only)
            pkg2, pin2 = _make_package(
                root, tag="legacy_cmd",
                macho_kwargs={"include_build_version": False, "legacy_min_ios": vi.IOS_MIN_VERSION_PACKED},
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "LC_BUILD_VERSION"):
                vi.verify_package(pkg2, pin2)

            # Mach-O minos 14.0 (< 15.0)
            pkg3, pin3 = _make_package(root, tag="minos14", macho_kwargs={"minos": 0x000E0000})
            with self.assertRaisesRegex(vi.IosVerifyError, "below ADR-0031 minimum 15.0"):
                vi.verify_package(pkg3, pin3)

    def test_negative_05_info_plist_minimum_os_and_capabilities_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # Below 15.0 (14.0)
            pkg1, pin1 = _make_package(root, tag="ios14", plist_overrides={"min_os": "14.0"})
            with self.assertRaisesRegex(vi.IosVerifyError, "below ADR-0031 minimum 15.0"):
                vi.verify_package(pkg1, pin1)

            # Above 15.0 baseline (17.0) rejected by 15.0 baseline check
            pkg2, pin2 = _make_package(root, tag="ios17", plist_overrides={"min_os": "17.0"})
            with self.assertRaisesRegex(vi.IosVerifyError, "MinimumOSVersion must be '15.0'"):
                vi.verify_package(pkg2, pin2)

            # Unexpanded template placeholder
            pkg3, pin3 = _make_package(root, tag="unexpanded", plist_overrides={"min_os": "$(IPHONEOS_DEPLOYMENT_TARGET)"})
            with self.assertRaisesRegex(vi.IosVerifyError, "unexpanded"):
                vi.verify_package(pkg3, pin3)

            # Missing metal device capability
            pkg4, pin4 = _make_package(root, tag="nometal", plist_overrides={"capabilities": ["arm64"]})
            with self.assertRaisesRegex(vi.IosVerifyError, "UIRequiredDeviceCapabilities"):
                vi.verify_package(pkg4, pin4)

            # Simulator DTPlatformName
            pkg5, pin5 = _make_package(root, tag="sim_plist", plist_overrides={"platform_name": "iphonesimulator"})
            with self.assertRaisesRegex(vi.IosVerifyError, "DTPlatformName"):
                vi.verify_package(pkg5, pin5)

    def test_negative_06_app_store_static_only_rejects_dylib_and_frameworks(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # Embedded .dylib in bundle
            pkg1, pin1 = _make_package(
                root, tag="dylib_file",
                extra_bundle_entries={"libcustom_plugin.dylib": b"dylib"},
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "static-only"):
                vi.verify_package(pkg1, pin1)

            # Embedded dynamic framework under Frameworks/
            pkg2, pin2 = _make_package(
                root, tag="framework_dir",
                extra_bundle_entries={"Frameworks/Foo.framework/Foo": b"fw"},
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "static-only"):
                vi.verify_package(pkg2, pin2)

            # Non-system @rpath dylib in Mach-O LC_LOAD_DYLIB
            pkg3, pin3 = _make_package(
                root, tag="rpath_dylib",
                macho_kwargs={
                    "dylibs": [
                        "/System/Library/Frameworks/Metal.framework/Metal",
                        "@rpath/libnova_plugin.dylib",
                    ]
                },
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "non-system dynamic library"):
                vi.verify_package(pkg3, pin3)

            # Forbidden OpenGLES framework linked in Mach-O
            pkg4, pin4 = _make_package(
                root, tag="opengles_dylib",
                macho_kwargs={
                    "dylibs": [
                        "/System/Library/Frameworks/OpenGLES.framework/OpenGLES",
                    ]
                },
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "forbidden dynamic library"):
                vi.verify_package(pkg4, pin4)

            # Forbidden LC_RPATH load command in Mach-O
            pkg5, pin5 = _make_package(
                root, tag="lc_rpath",
                macho_kwargs={"rpath": "@executable_path/Frameworks"},
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "LC_RPATH"):
                vi.verify_package(pkg5, pin5)

    def test_negative_07_forbidden_jit_and_shipping_debug_entitlements(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            jit_xcent = plistlib.dumps({"com.apple.security.cs.allow-jit": True})
            pkg1, pin1 = _make_package(
                root, profile="development", tag="jit",
                extra_bundle_entries={"archived-expanded-entitlements.xcent": jit_xcent},
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "allow-jit"):
                vi.verify_package(pkg1, pin1)

            debug_xcent = plistlib.dumps({"get-task-allow": True})
            pkg2, pin2 = _make_package(
                root, profile="shipping", tag="get_task_allow",
                extra_bundle_entries={"archived-expanded-entitlements.xcent": debug_xcent},
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "get-task-allow"):
                vi.verify_package(pkg2, pin2)

            # Same get-task-allow=True is allowed in development profile
            pkg3, pin3 = _make_package(
                root, profile="development", tag="dev_ent",
                extra_bundle_entries={"archived-expanded-entitlements.xcent": debug_xcent},
            )
            self.assertEqual(vi.verify_package(pkg3, pin3)["status"], "PASSED_OFFLINE_ONLY")

    def test_negative_08_native_no_vm_isolation(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # Native IPA embedding a .dll
            pkg1, pin1 = _make_package(
                root, language="native", tag="native_dll",
                extra_bundle_entries={"Game.dll": b"MZ"},
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "native no-VM"):
                vi.verify_package(pkg1, pin1)

            # Native IPA embedding .aotdata
            pkg2, pin2 = _make_package(
                root, language="native", tag="native_aot",
                extra_bundle_entries={"Game.aotdata": b"AOT"},
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "native no-VM"):
                vi.verify_package(pkg2, pin2)

            # Native Mach-O binary containing CoreCLR marker (with valid buildId & p/q digests)
            pkg3, pin3 = _make_package(
                root, language="native", tag="native_vm_sym",
                leak_vm_marker=b"libcoreclr",
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "VM marker 'libcoreclr'"):
                vi.verify_package(pkg3, pin3)

            # Native Mach-O binary containing Desktop.Game.Enter marker
            pkg4, pin4 = _make_package(
                root, language="native", tag="native_managed_entry",
                leak_vm_marker=b"Desktop.Game.Enter",
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "VM marker 'Desktop.Game.Enter'"):
                vi.verify_package(pkg4, pin4)

    def test_negative_09_managed_isolation_and_static_linking(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # Managed build missing any managed runtime/entry evidence (native masquerading as managed)
            pkg1, pin1 = _make_package(root, language="managed", tag="managed_missing", omit_managed_marker=True)
            with self.assertRaisesRegex(vi.IosVerifyError, "managed runtime/entry evidence"):
                vi.verify_package(pkg1, pin1)

            # Managed build trying to bundle dynamic libcoreclr.dylib must be rejected
            pkg2, pin2 = _make_package(
                root, language="managed", tag="managed_dylib",
                extra_bundle_entries={"libcoreclr.dylib": b"clr"},
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "static-only"):
                vi.verify_package(pkg2, pin2)

    def test_shared_ios_host_symbols_do_not_prove_managed_linkage(self):
        with tempfile.TemporaryDirectory() as tmp:
            for fmt in ("ipa", "app"):
                for tag, marker in (("export", b"_NovaIosStart"),
                                    ("native_audio", b"NovaIos: ambient audio category failed: %@")):
                    with self.subTest(fmt=fmt, marker=marker):
                        pkg, pin = _make_package(Path(tmp), language="managed", tag=tag, pkg_format=fmt,
                                                 omit_managed_marker=True, leak_vm_marker=marker)
                        with self.assertRaisesRegex(vi.IosVerifyError, "managed runtime/entry evidence"):
                            vi.verify_package(pkg, pin)
                        pkg, pin = _make_package(Path(tmp), language="native", tag=tag, pkg_format=fmt,
                                                 leak_vm_marker=marker)
                        self.assertEqual(vi.verify_package(pkg, pin)["language"], "native")
                pkg, pin = _make_package(Path(tmp), language="managed", tag="controller", pkg_format=fmt,
                                         omit_managed_marker=True, leak_vm_marker=b"NovaMetalViewController")
                self.assertEqual(vi.verify_package(pkg, pin)["language"], "managed")
                for marker in (b"NovaMetalViewController", b"Nova.Language"):
                    pkg, pin = _make_package(Path(tmp), language="native", tag=marker.decode(), pkg_format=fmt,
                                             leak_vm_marker=marker)
                    with self.assertRaisesRegex(vi.IosVerifyError, "VM marker"):
                        vi.verify_package(pkg, pin)

    def test_optional_plist_variant_matches_receipt(self):
        with tempfile.TemporaryDirectory() as tmp:
            expected = {"NovaLanguage": "managed", "NovaProfile": "shipping"}
            for fmt, plist_fmt in (("ipa", plistlib.FMT_XML), ("app", plistlib.FMT_BINARY)):
                for key, wrong in (("NovaProfile", "development"), ("NovaLanguage", "native")):
                    with self.subTest(fmt=fmt, key=key):
                        pkg, pin = _make_package(
                            Path(tmp), language="managed", tag=key, pkg_format=fmt, plist_fmt=plist_fmt,
                            plist_overrides={"extra": {**expected, key: wrong}},
                        )
                        with self.assertRaisesRegex(vi.IosVerifyError, key):
                            vi.verify_package(pkg, pin)
                pkg, pin = _make_package(Path(tmp), language="managed", tag="matching", pkg_format=fmt,
                                         plist_fmt=plist_fmt, plist_overrides={"extra": expected})
                self.assertEqual(vi.verify_package(pkg, pin)["profile"], "shipping")

    def test_negative_10_embedded_pq_content_digest_and_pack_header(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # Corrupted embedded q/onDemand.pack
            pkg1, pin1 = _make_package(root, tag="corrupt_q", corrupt_asset=True)
            with self.assertRaisesRegex(vi.IosVerifyError, "digest mismatch"):
                vi.verify_package(pkg1, pin1)

            # Invalid pack magic header (digest matches receipt, fails NPK1 check)
            bad_pkg, bad_pin = _make_package(
                root, tag="bad_npk",
                corrupt_pack_header=True,
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "NPK1"):
                vi.verify_package(bad_pkg, bad_pin)

            # Missing embedded buildId in Mach-O executable
            no_id_exe = _fake_arm64_macho([b"unrelated"])
            pkg_noid, pin_noid = _make_package(root, tag="no_build_id", macho_bytes=no_id_exe)
            with self.assertRaisesRegex(vi.IosVerifyError, "missing embedded application buildId"):
                vi.verify_package(pkg_noid, pin_noid)

    def test_negative_11_shipping_isolation_sources_paths_dev_hooks_and_dsym(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # sources.json in shipping IPA
            pkg1, pin1 = _make_package(
                root, profile="shipping", tag="ship_sources",
                extra_bundle_entries={"p/sources.json": b"{}"},
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "sources.json"):
                vi.verify_package(pkg1, pin1)

            # Leaked workspace path in Mach-O
            pkg2, pin2 = _make_package(
                root, profile="shipping", tag="ship_path",
                leak_workspace_path=True,
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "local workspace path"):
                vi.verify_package(pkg2, pin2)

            # Leaked dev hook symbol in Mach-O (novaInspect and NovaIosQueryObservation)
            pkg3, pin3 = _make_package(
                root, profile="shipping", tag="ship_dev_hook",
                leak_dev_hook=True,
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "development hook/symbol"):
                vi.verify_package(pkg3, pin3)

            pkg3b, pin3b = _make_package(
                root, profile="shipping", tag="ship_ios_dev_obs",
                leak_dev_hook=b"NovaIosQueryObservation",
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "NovaIosQueryObservation"):
                vi.verify_package(pkg3b, pin3b)

            # Embedded dSYM in shipping IPA
            pkg4, pin4 = _make_package(
                root, profile="shipping", tag="ship_dsym",
                extra_bundle_entries={"NovaGame.app.dSYM/Contents/Info.plist": b"<plist/>"},
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "dSYM"):
                vi.verify_package(pkg4, pin4)

    def test_negative_12_ipa_path_traversal_stray_entries_and_app_tamper(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # Stray entry outside Payload/NovaGame.app/
            pkg1, pin1 = _make_package(
                root, tag="stray",
                extra_ipa_entries={"Extra/evil.txt": b"hi"},
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "outside Payload/NovaGame.app/"):
                vi.verify_package(pkg1, pin1)

            # Path traversal entry in IPA
            pkg2, pin2 = _make_package(
                root, tag="traversal",
                extra_ipa_entries={"Payload/NovaGame.app/../../escape.txt": b"no"},
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "path traversal"):
                vi.verify_package(pkg2, pin2)

            # Tampered .app bundle file after receipt generation
            pkg3, pin3 = _make_package(root, pkg_format="app", tag="app_tamper")
            (pkg3 / "app/NovaGame.app/p/catalog.json").write_bytes(b'{"tampered":true}')
            with self.assertRaisesRegex(vi.IosVerifyError, "differ from receipt.json"):
                vi.verify_package(pkg3, pin3)

    def test_duplicate_and_aliased_ipa_entries(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            with self.assertWarnsRegex(UserWarning, "Duplicate name"):
                pkg, pin = _make_package(
                    root, tag="duplicate", extra_ipa_entries={"Payload/NovaGame.app/Info.plist": b"duplicate"}
                )
            with self.assertRaisesRegex(vi.IosVerifyError, "duplicate"):
                vi.verify_package(pkg, pin)
            for tag, rel, reason in (("case", "info.plist", "case-colliding"),
                                     ("directory", "NovaGame/", "duplicate"),
                                     ("slash", "p//catalog.json", "path traversal"),
                                     ("dot", "./Info.plist", "path traversal")):
                with self.subTest(tag=tag):
                    pkg, pin = _make_package(root, tag=tag, extra_ipa_entries={"Payload/NovaGame.app/" + rel: b""})
                    with self.assertRaisesRegex(vi.IosVerifyError, reason):
                        vi.verify_package(pkg, pin)
            pkg, pin = _make_package(root, tag="restored", extra_ipa_entries={"Payload/NovaGame.app/": b""})
            self.assertEqual(vi.verify_package(pkg, pin)["status"], "PASSED_OFFLINE_ONLY")

    def test_negative_13_raw_shader_source_and_restore_clean_package(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # Raw .metal source leaked into IPA
            bad_pkg, bad_pin = _make_package(
                root, profile="shipping", language="native", tag="raw_metal",
                extra_bundle_entries={"quad_metal.metal": b"vertex void v() {}"},
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "raw source/shader"):
                vi.verify_package(bad_pkg, bad_pin)

            # Clean restore passes for both IPA and .app
            ok_ipa, ok_ipa_pin = _make_package(root, profile="shipping", language="native", pkg_format="ipa", tag="restore_ipa")
            ok_app, ok_app_pin = _make_package(root, profile="shipping", language="managed", pkg_format="app", tag="restore_app")
            self.assertEqual(vi.verify_package(ok_ipa, ok_ipa_pin)["status"], "PASSED_OFFLINE_ONLY")
            self.assertEqual(vi.verify_package(ok_app, ok_app_pin)["status"], "PASSED_OFFLINE_ONLY")

    def test_negative_14_weak_reexport_dylib_and_identical_pq_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # Non-system LC_LOAD_WEAK_DYLIB must be rejected
            pkg1, pin1 = _make_package(
                root, tag="weak_dylib",
                macho_kwargs={
                    "dylibs": ["@executable_path/Frameworks/Custom.framework/Custom"],
                    "dylib_cmd": vi.LC_LOAD_WEAK_DYLIB,
                },
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "non-system dynamic library"):
                vi.verify_package(pkg1, pin1)

            # Identical p and q delivery digests must be rejected
            same_digest = _sha(b"same-rev")
            pkg2, pin2 = _make_package(
                root, tag="same_pq",
                receipt_overrides={"content": {"p": {"delivery": same_digest}, "q": {"delivery": same_digest}}},
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "distinct revisions"):
                vi.verify_package(pkg2, pin2)

            # Non-finite JSON constant (NaN) in receipt.json must be rejected
            pkg3, _ = _make_package(root, tag="nan_receipt")
            bad_raw = b'{"schema":"nova.platform.app.v1","bad":NaN}\n'
            (pkg3 / "receipt.json").write_bytes(bad_raw)
            with self.assertRaisesRegex(vi.IosVerifyError, "non-finite JSON"):
                vi.verify_package(pkg3, _sha(bad_raw))

            # Info.plist ADR-0031 policy drift (Xcode < 27.0 or dynamic plugins allowed)
            pkg4, pin4 = _make_package(
                root, tag="xcode26_plist",
                plist_overrides={"extra": {"NovaMinXcodeBaseline": "26.4"}},
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "NovaMinXcodeBaseline"):
                vi.verify_package(pkg4, pin4)

            pkg5, pin5 = _make_package(
                root, tag="dyn_policy_plist",
                plist_overrides={"extra": {"NovaPluginPolicy": "dynamic_allowed"}},
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "NovaPluginPolicy"):
                vi.verify_package(pkg5, pin5)

            # Windows drive-relative path entry inside IPA must be rejected
            pkg6, pin6 = _make_package(
                root, tag="drive_entry",
                extra_ipa_entries={"Payload/NovaGame.app/C:escape.txt": b"no"},
            )
            with self.assertRaisesRegex(vi.IosVerifyError, "unsafe archive entry"):
                vi.verify_package(pkg6, pin6)

    def test_verify_ipa_cli_exit_codes(self):
        script = _HERE / "verify_ipa.py"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pkg, pin = _make_package(root, profile="shipping", language="native", pkg_format="ipa", tag="cli")
            ok = subprocess.run(
                [sys.executable, "-B", str(script), "--package", str(pkg), "--pin", pin],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(ok.returncode, 0, ok.stderr)
            out = json.loads(ok.stdout)
            self.assertEqual(out["status"], "PASSED_OFFLINE_ONLY")
            self.assertEqual(out["deviceExecution"], "not_run")
            self.assertEqual(out["backend"], "metal")

            bad = subprocess.run(
                [sys.executable, "-B", str(script), "--package", str(pkg), "--pin", "f" * 64],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(bad.returncode, 1)
            self.assertIn("iOS offline verification failed", bad.stderr)


if __name__ == "__main__":
    unittest.main()
