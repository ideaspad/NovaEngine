"""Offline unit, negative, restore, and CLI tests for LBSHIP-02 4-cell iOS Metal matrix verifier."""
from __future__ import annotations

import hashlib
import json
import os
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

import check_ios_matrix as cim
import verify_ipa as vi


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _canonical(obj: object) -> bytes:
    return json.dumps(obj, allow_nan=False, sort_keys=True, separators=(",", ":")).encode("utf-8")


def _lc_build_version(platform_id: int = vi.PLATFORM_IOS,
                      minos: int = vi.IOS_MIN_VERSION_PACKED,
                      sdk_ver: int = 0x00130000) -> bytes:
    return struct.pack("<6I", vi.LC_BUILD_VERSION, 24, platform_id, minos, sdk_ver, 0)


def _lc_load_dylib(path: str) -> bytes:
    name_bytes = path.encode("utf-8") + b"\x00"
    pad = (4 - (len(name_bytes) % 4)) % 4
    cmdsize = 24 + len(name_bytes) + pad
    header = struct.pack("<6I", vi.LC_LOAD_DYLIB, cmdsize, 24, 2, 0x00010000, 0x00010000)
    return header + name_bytes + (b"\x00" * pad)


def _fake_arm64_macho(markers: list[bytes], *, dylibs: list[str] | None = None) -> bytes:
    cmds = [_lc_build_version()]
    if dylibs is None:
        dylibs = [
            "/System/Library/Frameworks/Metal.framework/Metal",
            "/System/Library/Frameworks/QuartzCore.framework/QuartzCore",
            "/System/Library/Frameworks/UIKit.framework/UIKit",
            "/System/Library/Frameworks/Foundation.framework/Foundation",
            "/usr/lib/libSystem.B.dylib",
        ]
    for lib in dylibs:
        cmds.append(_lc_load_dylib(lib))
    cmd_blob = b"".join(cmds)
    header = struct.pack("<8I", vi.MACHO_MAGIC_64, vi.CPU_TYPE_ARM64, 0, vi.MH_EXECUTE, len(cmds), len(cmd_blob), 0, 0)
    return header + cmd_blob + b"\x00" + b"\x00".join(markers) + b"\x00"


def _write_project(root: Path) -> tuple[Path, dict[str, str]]:
    proj = root / "game_project"
    proj.mkdir(parents=True)
    files = {
        "project.h": b"#pragma once\nint NovaProjectEntry();\n",
        "project.cpp": b'#include "project.h"\nint NovaProjectEntry() { return 0; }\n',
        "native.cpp": b'#include "project.h"\nint main() { return NovaProjectEntry(); }\n',
        "Game.cs": b"namespace Desktop { public static class Game { public static void Enter() {} } }\n",
    }
    digests = {}
    for name, raw in files.items():
        (proj / name).write_bytes(raw)
        digests[name] = _sha(raw)
    return proj, digests


def _write_kit(root: Path, *, tag: str = "kit1", alias_gfx: bool = False) -> tuple[Path, str, dict]:
    kit_dir = root / f"ios_{tag}"
    kit_dir.mkdir(parents=True)
    lang_build_id = _sha(f"ios-lang-{tag}".encode())
    sdk_sha = _sha(f"ios-sdk-{tag}".encode())

    dev_gfx = f"!<arch>\nmetal-dev-{tag}\n".encode()
    ship_gfx = dev_gfx if alias_gfx else f"!<arch>\nmetal-ship-{tag}\n".encode()

    entries: dict[str, bytes] = {
        "sdk/runtime/lib/libnova_runtime.a": f"!<arch>\nruntime-{tag}\n".encode(),
        "sdk/ship/lib/libnova_halo.a": f"!<arch>\nhalo-{tag}\n".encode(),
        "sdk/language/lib/libnova_language.a": f"!<arch>\nlanguage-{tag}\n".encode(),
        "sdk/world/lib/libnova_world.a": f"!<arch>\nworld-{tag}\n".encode(),
        "sdk/resources/lib/libnova_resources.a": f"!<arch>\nresources-{tag}\n".encode(),
        "sdk/resources/lib/libnova_world_resources.a": f"!<arch>\nworld_resources-{tag}\n".encode(),
        "sdk/graphics/metal/dev/lib/libnova_graphics.a": dev_gfx,
        "sdk/graphics/metal/ship/lib/libnova_graphics.a": ship_gfx,
        "src/shared/application.hpp": b"// shared app header\n",
        "src/ios/host.hpp": b"// ios host header\n",
        "src/ios/host.mm": b"// ios host impl\n",
        "src/ios/native_main.mm": b"// application entry\n",
        "src/ios/CMakeLists.txt": b"# ios template cmake\n",
        "src/ios/Info.plist.in": b"<plist/>\n",
        "src/managed/NovaIos.csproj": b"<Project/>\n",
        "src/managed/AppDelegate.cs": b"// app delegate\n",
    }
    file_digests: dict[str, str] = {}
    for rel, raw in entries.items():
        dest = kit_dir / rel
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(raw)
        file_digests[rel] = _sha(raw)

    kit_obj = {
        "schema": "nova.platform.kit.v1",
        "target": "ios",
        "sdkSha256": sdk_sha,
        "languageBuildId": lang_build_id,
        "files": file_digests,
    }
    raw_kit = _canonical(kit_obj) + b"\n"
    (kit_dir / "kit.json").write_bytes(raw_kit)
    return kit_dir, _sha(raw_kit), kit_obj


def _make_v05_slot(slot: str, profile: str, *, asset_variant: str = "std") -> tuple[dict[str, bytes], dict[str, str]]:
    abi = cim.ABI_BY_PROFILE[profile]
    compat = _sha(f"ios-compat-{profile}-{abi}".encode())
    header = b"NPK1" + bytes([0, 0, 4, 0]) + b"\x00" * 8 + bytes.fromhex(compat)
    assert len(header) == 48

    block_start = b"NBL1" + f"startup-{slot}-{asset_variant}".encode("utf-8")
    block_ondemand = b"NBL1" + f"ondemand-{slot}-{asset_variant}".encode("utf-8")
    startup_pack = header + block_start
    ondemand_pack = header + block_ondemand

    guid_s = "11111111-1111-1111-1111-111111111111"
    guid_o = "22222222-2222-2222-2222-222222222222"
    catalog = {
        "schema": "nova.library.catalog",
        "version": 1,
        "target": "ios",
        "compatibility": compat,
        "graph": {"startup": [guid_s], "onDemand": [guid_o]},
        "assets": {
            guid_s: {
                "key": "tex/swatch",
                "typeGuid": "aaaa-tex",
                "pack": "startup",
                "offset": len(header),
                "size": len(block_start),
                "sha256": _sha(block_start),
            },
            guid_o: {
                "key": "prefab/hero",
                "typeGuid": "bbbb-prefab",
                "pack": "onDemand",
                "offset": len(header),
                "size": len(block_ondemand),
                "sha256": _sha(block_ondemand),
            },
        },
        "packs": {
            "startup": {"file": "startup.pack", "size": len(startup_pack), "sha256": _sha(startup_pack)},
            "onDemand": {"file": "onDemand.pack", "size": len(ondemand_pack), "sha256": _sha(ondemand_pack)},
        },
    }
    catalog_raw = _canonical(catalog) + b"\n"
    revision = _sha(catalog_raw)
    build_plan = _sha(f"v05-plan-{profile}".encode())

    sources_raw = None
    delivery: dict = {
        "schema": "nova.library.delivery.v1",
        "linked": False,
        "target": "ios",
        "profile": profile,
        "abi": abi,
        "buildId": build_plan,
        "compatibility": compat,
        "contentRevision": revision,
        "catalog": {"file": "catalog.json", "sha256": revision},
        "packs": catalog["packs"],
    }
    if profile == "development":
        sources_obj = {
            "buildId": build_plan,
            "contentRevision": revision,
            "groups": catalog["graph"],
            "assets": {guid_s: "swatch.png", guid_o: "hero.prefab"},
        }
        sources_raw = _canonical(sources_obj) + b"\n"
        delivery["sourceMap"] = {"file": "sources.json", "sha256": _sha(sources_raw)}

    delivery_raw = _canonical(delivery) + b"\n"
    slot_files = {
        "delivery.json": delivery_raw,
        "catalog.json": catalog_raw,
        "startup.pack": startup_pack,
        "onDemand.pack": ondemand_pack,
    }
    if sources_raw is not None:
        slot_files["sources.json"] = sources_raw

    meta = {
        "delivery": _sha(delivery_raw),
        "buildId": build_plan,
        "compatibility": compat,
        "contentRevision": revision,
    }
    return slot_files, meta


def _make_ios_cell(
    root: Path,
    *,
    kit_dir: Path,
    kit_pin: str,
    kit: dict,
    project_dir: Path,
    project_digests: dict[str, str],
    profile: str,
    language: str,
    tag: str = "",
    asset_variant: str = "std",
    xcode_version: str = "27.0",
    dotnet_sdk: str = "10.0.100",
    extra_ipa_entries: dict[str, bytes] | None = None,
    leak_map_symbol: str | None = None,
    leak_shipping_path: bool = False,
    wrong_archive_tier: bool = False,
    omit_managed_marker: bool = False,
) -> tuple[Path, str]:
    suffix = f"_{tag}" if tag else ""
    pkg = root / f"ios_metal_{profile}_{language}{suffix}"
    src_dir = pkg / "src"
    work_dir = pkg / "work"
    app_dir = pkg / "app"
    src_dir.mkdir(parents=True)
    work_dir.mkdir(parents=True)
    (app_dir / "p").mkdir(parents=True)
    (app_dir / "q").mkdir(parents=True)

    p_files, p_meta = _make_v05_slot("p", profile, asset_variant=asset_variant)
    q_files, q_meta = _make_v05_slot("q", profile, asset_variant=asset_variant)
    content = {"p": p_meta, "q": q_meta}
    abi = cim.ABI_BY_PROFILE[profile]

    # Materialize src/ exactly matching kit src/* + project/* + generated/packages.hpp
    expected_sources: dict[str, str] = {}
    for k, v in kit["files"].items():
        if k.startswith("src/"):
            rel = k[4:]
            dest = src_dir / rel
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes((kit_dir / k).read_bytes())
            expected_sources[rel] = v
    for name, digest in project_digests.items():
        dest = src_dir / "project" / name
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes((project_dir / name).read_bytes())
        expected_sources["project/" + name] = digest
    header_bytes = cim._packages_header(content, abi).encode("ascii")
    (src_dir / "generated").mkdir(parents=True)
    (src_dir / "generated/packages.hpp").write_bytes(header_bytes)
    expected_sources["generated/packages.hpp"] = _sha(header_bytes)

    tools: dict[str, str] = {
        "backend": "metal",
        "cmake": _sha(b"cmake-3.31"),
        "ninja": _sha(b"ninja-1.12"),
        "xcodebuild": _sha(b"xcodebuild-27"),
        "xcrun": _sha(b"xcrun-27"),
        "xcodeVersion": xcode_version,
        "xcodeBuild": "27A100",
        "minimumOS": "15.0",
        "targetTriple": "arm64-apple-ios15.0",
    }
    if language == "managed":
        tools["dotnet"] = _sha(b"dotnet-10")
        tools["dotnetSdk"] = dotnet_sdk

    inputs = {
        "target": "ios",
        "language": language,
        "profile": profile,
        "abi": abi,
        "kit": kit_pin,
        "languageBuildId": kit["languageBuildId"],
        "sdkSha256": kit["sdkSha256"],
        "tools": tools,
        "project": project_digests,
        "sources": expected_sources,
        "content": content,
    }
    build_id = _sha(_canonical(inputs))

    # Materialize app/{p,q}
    files_map: dict[str, str] = {}
    for slot, items in (("p", p_files), ("q", q_files)):
        for name, raw in items.items():
            (app_dir / slot / name).write_bytes(raw)
            files_map[f"{slot}/{name}"] = _sha(raw)

    # Materialize work/native/nova_ios_host.map
    map_rel = "native/nova_ios_host.map"
    map_path = work_dir / map_rel
    map_path.parent.mkdir(parents=True, exist_ok=True)
    map_text = f"# Nova iOS Metal link map ({profile}/{language})\n_NovaIosStart\n_NovaIosTick\n"
    if leak_map_symbol:
        map_text += f"_{leak_map_symbol}\n"
    map_path.write_text(map_text, encoding="utf-8")
    map_sha = _sha(map_path.read_bytes())

    # Static archives
    tier = "dev" if profile == "development" else "ship"
    if wrong_archive_tier:
        tier = "ship" if tier == "dev" else "dev"
    archive_names = (
        "runtime/lib/libnova_runtime.a",
        "ship/lib/libnova_halo.a",
        "language/lib/libnova_language.a",
        "world/lib/libnova_world.a",
        "resources/lib/libnova_resources.a",
        "resources/lib/libnova_world_resources.a",
        f"graphics/metal/{tier}/lib/libnova_graphics.a",
    )
    archives = {name: kit["files"]["sdk/" + name] for name in archive_names}

    # Build NovaGame.ipa
    markers = [
        build_id.encode("ascii"),
        p_meta["delivery"].encode("ascii"),
        q_meta["delivery"].encode("ascii"),
        f"variant-{profile}-{language}-{tag}".encode("ascii"),
    ]
    if language == "managed" and not omit_managed_marker:
        markers.extend([b"Desktop.Game.Enter", b"Nova.IosHost"])
    if leak_shipping_path:
        markers.append(b"F:/NovaEngine/shells/ios/library/host.mm")
    exe_bytes = _fake_arm64_macho(markers)

    plist_bytes = plistlib.dumps({
        "CFBundleExecutable": "NovaGame",
        "CFBundleIdentifier": "org.novaengine.library",
        "CFBundlePackageType": "APPL",
        "MinimumOSVersion": "15.0",
        "LSRequiresIPhoneOS": True,
        "UIRequiredDeviceCapabilities": ["arm64", "metal"],
        "DTPlatformName": "iphoneos",
        "CFBundleSupportedPlatforms": ["iPhoneOS"],
        "NovaBuildId": build_id,
        "NovaGpuBackend": "metal",
        "NovaMinXcodeBaseline": "27.0",
        "NovaPluginPolicy": "static_only_no_dynamic_loading",
        "NovaJitPolicy": "strictly_forbidden_aot_only",
    })

    ipa_path = app_dir / "NovaGame.ipa"
    with zipfile.ZipFile(ipa_path, "w", compression=zipfile.ZIP_STORED) as zf:
        zf.writestr("Payload/NovaGame.app/Info.plist", plist_bytes)
        zf.writestr("Payload/NovaGame.app/NovaGame", exe_bytes)
        for slot, items in (("p", p_files), ("q", q_files)):
            for fname in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack"):
                zf.writestr(f"Payload/NovaGame.app/{slot}/{fname}", items[fname])
        if extra_ipa_entries:
            for k, v in extra_ipa_entries.items():
                zf.writestr(k, v)
    files_map["NovaGame.ipa"] = _sha(ipa_path.read_bytes())

    receipt = {
        "schema": "nova.platform.app.v1",
        "target": "ios",
        "backend": "metal",
        "language": language,
        "profile": profile,
        "linked": True,
        "entry": "NovaGame.ipa",
        "buildId": build_id,
        "sdkBuildId": kit["languageBuildId"],
        "languageBuildId": kit["languageBuildId"],
        "content": content,
        "inputs": inputs,
        "files": files_map,
        "archives": archives,
        "map": map_rel,
        "mapSha256": map_sha,
    }
    raw_receipt = _canonical(receipt) + b"\n"
    (pkg / "receipt.json").write_bytes(raw_receipt)
    return pkg, _sha(raw_receipt)


def _make_full_4cell_matrix(root: Path, *, tag: str = "m1") -> tuple[Path, Path, str, dict, dict, list[tuple[Path, str]]]:
    proj_dir, proj_digests = _write_project(root / f"proj_{tag}")
    kit_dir, kit_pin, kit = _write_kit(root / f"kit_{tag}", tag=tag)
    pkgs = []
    for profile in cim.PROFILES:
        for language in cim.LANGUAGES:
            pkgs.append(_make_ios_cell(
                root / f"builds_{tag}",
                kit_dir=kit_dir, kit_pin=kit_pin, kit=kit,
                project_dir=proj_dir, project_digests=proj_digests,
                profile=profile, language=language, tag=tag,
            ))
    return proj_dir, kit_dir, kit_pin, kit, proj_digests, pkgs


class IosMatrixOfflineTests(unittest.TestCase):
    def test_shipping_resources_require_both_archives_and_their_own_prefix(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder, legacy_pin, kit = _write_kit(Path(tmp))
            files = kit["files"]
            prefix = folder / "sdk/resources/ship"
            cim.kit_input(folder, legacy_pin, check_templates=False)
            prefix.mkdir()
            with self.assertRaisesRegex(cim.IosMatrixError, "shipping resources"):
                cim.kit_input(folder, legacy_pin, check_templates=False)

            def repin_and_check():
                kit["files"] = cim._collect_files(folder, exclude="kit.json")
                raw = _canonical(kit) + b"\n"
                (folder / "kit.json").write_bytes(raw)
                return cim.kit_input(folder, _sha(raw), check_templates=False)["files"]

            config = prefix / "lib/cmake/NovaResources/NovaResourcesConfig.cmake"
            config.parent.mkdir(parents=True)
            config.write_bytes(b"# shipping\n")
            libs = [prefix / f"lib/libnova_{role}.a" for role in ("resources", "world_resources")]
            for lib in libs:
                with self.assertRaisesRegex(cim.IosMatrixError, "shipping resources"):
                    repin_and_check()
                lib.write_bytes(b"!<arch>\nshipping " + lib.name.encode())
            split = repin_and_check()
            for path in [config, *libs]:
                with self.subTest(missing=path.name):
                    raw = path.read_bytes()
                    path.unlink()
                    with self.assertRaisesRegex(cim.IosMatrixError, "shipping resources"):
                        repin_and_check()
                    if path in libs:
                        path.touch()
                        with self.assertRaisesRegex(cim.IosMatrixError, "empty iOS shipping resources"):
                            repin_and_check()
                    path.write_bytes(raw)
                    self.assertEqual(repin_and_check(), split)

            for profile in cim.PROFILES:
                tier = "ship" if profile == "shipping" else "dev"
                right, wrong = ("resources/ship", "resources") if tier == "ship" else ("resources", "resources/ship")
                common = {key[4:]: value for key, value in files.items() if key.endswith(".a")
                          and not key.startswith("sdk/resources/") and
                          (not key.startswith("sdk/graphics/") or f"/{tier}/" in key)}
                for language in cim.LANGUAGES:
                    for first, second in ((wrong, wrong), (right, wrong), (wrong, right), (right, right)):
                        with self.subTest(profile=profile, language=language, first=first, second=second):
                            archives = dict(common)
                            for root, lib in zip((first, second), libs):
                                rel = f"{root}/lib/{lib.name}"
                                archives[rel] = split["sdk/" + rel]
                            if first == second == right:
                                cim.check_libraries(profile, language, archives, split)
                            else:
                                with self.assertRaisesRegex(cim.IosMatrixError, "wrong iOS static archive set"):
                                    cim.check_libraries(profile, language, archives, split)

    def test_valid_4cell_matrix_determinism_archive_and_handoff_checklist(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            proj_dir, kit_dir, kit_pin, _, _, pkgs = _make_full_4cell_matrix(root, tag="valid")
            out1 = root / "report1.json"
            out2 = root / "report2.json"
            arch_dir = root / "archives"
            handoff_out = root / "handoff.json"

            base_argv = [
                sys.executable, "-B", str(_HERE / "check_ios_matrix.py"),
                "--project", str(proj_dir),
                "--kit", str(kit_dir), kit_pin,
                "--skip-template-check",
            ]
            for folder, pin in pkgs:
                base_argv.extend(["--app", str(folder), pin])

            p1 = subprocess.run(
                [*base_argv, "--out", str(out1), "--handoff-out", str(handoff_out)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(p1.returncode, 0, p1.stderr)
            p2 = subprocess.run(
                [*base_argv, "--out", str(out2)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(p2.returncode, 0, p2.stderr)
            # Byte-identical canonical deterministic output across runs
            self.assertEqual(out1.read_bytes(), out2.read_bytes())

            report = json.loads(out1.read_text(encoding="utf-8"))
            self.assertEqual(report["schema"], cim.MATRIX_SCHEMA)
            self.assertEqual(report["status"], "PASSED_OFFLINE_ONLY")
            self.assertEqual(report["handoffStatus"], "MAC-HANDOFF-REQUIRED")
            self.assertEqual(report["deviceExecution"], "not_run")
            self.assertIs(report["releaseApproved"], False)
            self.assertEqual(report["matrix"]["verified"], 4)
            self.assertEqual(report["matrix"]["expected"], 4)
            self.assertEqual(
                sorted(report["builds"].keys()),
                [
                    "ios/metal/development/managed",
                    "ios/metal/development/native",
                    "ios/metal/shipping/managed",
                    "ios/metal/shipping/native",
                ],
            )
            self.assertEqual(report["builds"]["ios/metal/shipping/native"]["vmRuntime"], "none")
            self.assertEqual(report["builds"]["ios/metal/shipping/managed"]["vmRuntime"], "dotnet_ios_aot_static")
            self.assertTrue(report["builds"]["ios/metal/shipping/native"]["shippingIsolated"])
            self.assertFalse(report["builds"]["ios/metal/development/native"]["shippingIsolated"])

            checklist = json.loads(handoff_out.read_text(encoding="utf-8"))
            self.assertEqual(checklist["schema"], cim.HANDOFF_SCHEMA)
            self.assertEqual(checklist["status"], "MAC-HANDOFF-REQUIRED")
            self.assertEqual(checklist["offlineMatrixStatus"], "PASSED_OFFLINE_ONLY")
            self.assertEqual(checklist["deviceExecution"], "not_run")
            self.assertIs(checklist["releaseApproved"], False)
            self.assertEqual(checklist["verifiedCells"], 4)
            self.assertGreaterEqual(checklist["hostContractReadiness"]["presentCount"], 10)

            # Archive mode writes 4 verified deployment ZIPs
            out3 = root / "report3.json"
            p3 = subprocess.run(
                [*base_argv, "--out", str(out3), "--archive", str(arch_dir)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(p3.returncode, 0, p3.stderr)
            rep3 = json.loads(out3.read_text(encoding="utf-8"))
            self.assertEqual(len(rep3["archives"]), 4)
            for key, meta in rep3["archives"].items():
                zpath = arch_dir / meta["file"]
                self.assertTrue(zpath.is_file())
                self.assertEqual(_sha(zpath.read_bytes()), meta["sha256"])

    def test_handoff_only_cli_and_honest_pending_status(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "pre_mac_handoff.json"
            proc = subprocess.run(
                [sys.executable, "-B", str(_HERE / "check_ios_matrix.py"), "--handoff-only", "--out", str(out)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr)
            summary = json.loads(proc.stdout)
            self.assertEqual(summary["status"], "MAC-HANDOFF-REQUIRED")
            self.assertEqual(summary["offlineMatrixStatus"], "PENDING_MAC_BUILD")
            self.assertEqual(summary["deviceExecution"], "not_run")
            data = json.loads(out.read_text(encoding="utf-8"))
            self.assertEqual(data["verifiedCells"], 0)
            self.assertEqual(data["expectedCells"], 4)
            self.assertIs(data["releaseApproved"], False)
            self.assertTrue(data["openBlockers"])

    def test_negative_missing_or_duplicate_matrix_cells(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            proj_dir, kit_dir, kit_pin, _, _, pkgs = _make_full_4cell_matrix(root, tag="partial")
            # Missing 1 of 4 cells
            with self.assertRaisesRegex(cim.IosMatrixError, "missing iOS matrix builds"):
                cim.audit_ios_matrix(kit_dir, kit_pin, pkgs[:3], proj_dir, check_templates=False)
            # Duplicate cell
            with self.assertRaisesRegex(cim.IosMatrixError, "duplicate or unexpected"):
                cim.audit_ios_matrix(kit_dir, kit_pin, [pkgs[0], pkgs[0], pkgs[2], pkgs[3]], proj_dir, check_templates=False)

    def test_negative_mixed_kit_and_aliased_gfx_archives(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            proj_dir, kit_dir1, kit_pin1, kit1, proj_digests, pkgs = _make_full_4cell_matrix(root, tag="mix")
            kit_dir2, kit_pin2, kit2 = _write_kit(root / "kit_other", tag="other")
            foreign_cell = _make_ios_cell(
                root / "foreign",
                kit_dir=kit_dir2, kit_pin=kit_pin2, kit=kit2,
                project_dir=proj_dir, project_digests=proj_digests,
                profile="shipping", language="managed", tag="other",
            )
            with self.assertRaisesRegex(cim.IosMatrixError, "kit or application identity mismatch"):
                cim.audit_ios_matrix(kit_dir1, kit_pin1, [*pkgs[:3], foreign_cell], proj_dir, check_templates=False)

            # Kit aliasing dev and ship Metal graphics archives must be rejected
            bad_kit_dir, bad_kit_pin, _ = _write_kit(root / "kit_alias", tag="alias", alias_gfx=True)
            with self.assertRaisesRegex(cim.IosMatrixError, "aliases development and shipping"):
                cim.kit_input(bad_kit_dir, bad_kit_pin, check_templates=False)

    def test_negative_divergent_v05_assets_and_xcode26_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            proj_dir, kit_dir, kit_pin, kit, proj_digests, pkgs = _make_full_4cell_matrix(root, tag="v05")
            divergent = _make_ios_cell(
                root / "div_v05",
                kit_dir=kit_dir, kit_pin=kit_pin, kit=kit,
                project_dir=proj_dir, project_digests=proj_digests,
                profile="shipping", language="managed", tag="div", asset_variant="mutated",
            )
            with self.assertRaisesRegex(cim.IosMatrixError, "cooked V05 p/q assets differ"):
                cim.audit_ios_matrix(kit_dir, kit_pin, [*pkgs[:3], divergent], proj_dir, check_templates=False)

            # Xcode 26 rejected per ADR-0031
            x26 = _make_ios_cell(
                root / "x26",
                kit_dir=kit_dir, kit_pin=kit_pin, kit=kit,
                project_dir=proj_dir, project_digests=proj_digests,
                profile="shipping", language="native", tag="x26", xcode_version="26.4",
            )
            with self.assertRaisesRegex(cim.IosMatrixError, "Xcode >= 27.0"):
                cim.inspect_ios_package(x26[0], x26[1], kit_pin, kit, proj_digests)

            # Divergent managed toolchain (one managed cell on Xcode 28.0) rejected
            x28_sm = _make_ios_cell(
                root / "x28_sm",
                kit_dir=kit_dir, kit_pin=kit_pin, kit=kit,
                project_dir=proj_dir, project_digests=proj_digests,
                profile="shipping", language="managed", tag="x28_sm", xcode_version="28.0",
            )
            with self.assertRaisesRegex(cim.IosMatrixError, "different managed toolchain"):
                cim.audit_ios_matrix(kit_dir, kit_pin, [*pkgs[:3], x28_sm], proj_dir, check_templates=False)

            # Divergent native vs managed Xcode version (both managed cells on Xcode 28.0, native on 27.0) rejected
            x28_dm = _make_ios_cell(
                root / "x28_dm",
                kit_dir=kit_dir, kit_pin=kit_pin, kit=kit,
                project_dir=proj_dir, project_digests=proj_digests,
                profile="development", language="managed", tag="x28_dm", xcode_version="28.0",
            )
            with self.assertRaisesRegex(cim.IosMatrixError, "divergent native Xcode/iOS toolchain"):
                cim.audit_ios_matrix(
                    kit_dir, kit_pin, [pkgs[0], x28_dm, pkgs[2], x28_sm], proj_dir, check_templates=False,
                )

    def test_negative_shipping_link_map_leak_and_wrong_archive_tier(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            proj_dir, kit_dir, kit_pin, kit, proj_digests, pkgs = _make_full_4cell_matrix(root, tag="ship")
            # Shipping link map leaking NovaIosQueryObservation
            bad_map = _make_ios_cell(
                root / "bad_map",
                kit_dir=kit_dir, kit_pin=kit_pin, kit=kit,
                project_dir=proj_dir, project_digests=proj_digests,
                profile="shipping", language="native", tag="mapleak",
                leak_map_symbol="NovaIosQueryObservation",
            )
            with self.assertRaisesRegex(cim.IosMatrixError, "shipping link map"):
                cim.inspect_ios_package(bad_map[0], bad_map[1], kit_pin, kit, proj_digests)

            # Shipping build linking dev graphics archive
            bad_tier = _make_ios_cell(
                root / "bad_tier",
                kit_dir=kit_dir, kit_pin=kit_pin, kit=kit,
                project_dir=proj_dir, project_digests=proj_digests,
                profile="shipping", language="native", tag="wrongtier",
                wrong_archive_tier=True,
            )
            with self.assertRaisesRegex(cim.IosMatrixError, "wrong iOS static archive set"):
                cim.inspect_ios_package(bad_tier[0], bad_tier[1], kit_pin, kit, proj_digests)

            # Shipping IPA leaking local workspace path
            bad_path = _make_ios_cell(
                root / "bad_path",
                kit_dir=kit_dir, kit_pin=kit_pin, kit=kit,
                project_dir=proj_dir, project_digests=proj_digests,
                profile="shipping", language="managed", tag="pathleak",
                leak_shipping_path=True,
            )
            with self.assertRaisesRegex(cim.IosMatrixError, "local workspace path"):
                cim.inspect_ios_package(bad_path[0], bad_path[1], kit_pin, kit, proj_digests)

            # Clean 4-cell restore still passes
            res = cim.audit_ios_matrix(kit_dir, kit_pin, pkgs, proj_dir, check_templates=False)
            self.assertEqual(res["status"], "PASSED_OFFLINE_ONLY")

    def test_negative_static_only_dylib_and_managed_native_isolation(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            proj_dir, kit_dir, kit_pin, kit, proj_digests, _ = _make_full_4cell_matrix(root, tag="iso")
            # Embedded .dylib violates App Store static-only
            dylib_cell = _make_ios_cell(
                root / "dylib_cell",
                kit_dir=kit_dir, kit_pin=kit_pin, kit=kit,
                project_dir=proj_dir, project_digests=proj_digests,
                profile="development", language="native", tag="dylib",
                extra_ipa_entries={"Payload/NovaGame.app/libplugin.dylib": b"bad"},
            )
            with self.assertRaisesRegex(cim.IosMatrixError, "static-only"):
                cim.inspect_ios_package(dylib_cell[0], dylib_cell[1], kit_pin, kit, proj_digests)

            # Managed cell without managed runtime/entry proof rejected
            fake_managed = _make_ios_cell(
                root / "fake_managed",
                kit_dir=kit_dir, kit_pin=kit_pin, kit=kit,
                project_dir=proj_dir, project_digests=proj_digests,
                profile="shipping", language="managed", tag="nomgd",
                omit_managed_marker=True,
            )
            with self.assertRaisesRegex(cim.IosMatrixError, "managed runtime/entry evidence"):
                cim.inspect_ios_package(fake_managed[0], fake_managed[1], kit_pin, kit, proj_digests)

            # Tampered work/ link map rejected
            clean_cell = _make_ios_cell(
                root / "tamper_map",
                kit_dir=kit_dir, kit_pin=kit_pin, kit=kit,
                project_dir=proj_dir, project_digests=proj_digests,
                profile="development", language="native", tag="tmap",
            )
            (clean_cell[0] / "work/native/nova_ios_host.map").write_text("tampered\n", encoding="utf-8")
            with self.assertRaisesRegex(cim.IosMatrixError, "link map mismatch"):
                cim.inspect_ios_package(clean_cell[0], clean_cell[1], kit_pin, kit, proj_digests)

    def test_negative_output_overwrite_and_drive_relative_path(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            existing = root / "existing.json"
            existing.write_text("{}", encoding="utf-8")
            proc = subprocess.run(
                [sys.executable, "-B", str(_HERE / "check_ios_matrix.py"), "--handoff-only", "--out", str(existing)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(proc.returncode, 1)
            self.assertIn("already exists", proc.stderr)

            with self.assertRaisesRegex(cim.IosMatrixError, "unsafe relative path"):
                cim._validate_rel_posix("C:escape.txt", "test")

            # Real NTFS junction / symlink must be rejected BEFORE .resolve()
            real_dir = root / "real_target"
            real_dir.mkdir()
            link_dir = root / "junction_kit"
            created = False
            if sys.platform == "win32":
                mk = subprocess.run(
                    ["cmd", "/c", "mklink", "/J", str(link_dir), str(real_dir)],
                    capture_output=True, text=True, check=False,
                )
                created = mk.returncode == 0
            else:
                os.symlink(real_dir, link_dir)
                created = True
            if created:
                with self.assertRaisesRegex(cim.IosMatrixError, "symlink or reparse point"):
                    cim.kit_input(link_dir, "0" * 64, check_templates=False)

    def test_negative_duplicate_json_key_and_nan_in_kit(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            kit_dir, _, _ = _write_kit(root, tag="badjson")
            raw = (kit_dir / "kit.json").read_text(encoding="utf-8")
            dup_raw = (raw.strip()[:-1] + ',"target":"ios"}\n').encode("utf-8")
            (kit_dir / "kit.json").write_bytes(dup_raw)
            with self.assertRaisesRegex(cim.IosMatrixError, "duplicate JSON key"):
                cim.kit_input(kit_dir, _sha(dup_raw), check_templates=False)

            nan_raw = b'{"schema":"nova.platform.kit.v1","x":NaN}\n'
            (kit_dir / "kit.json").write_bytes(nan_raw)
            with self.assertRaisesRegex(cim.IosMatrixError, "non-finite JSON"):
                cim.kit_input(kit_dir, _sha(nan_raw), check_templates=False)


if __name__ == "__main__":
    unittest.main()
