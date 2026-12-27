"""Offline end-to-end iOS Metal integration tests for SPEC-010 (LBSHIP-02).

HOST CONTRACT ONLY / PASSED_OFFLINE_ONLY / MAC-HANDOFF-REQUIRED:
Exercises the real host-portable Python pipeline end-to-end on Windows/Linux
without claiming macOS/Xcode 27+ compilation, Apple signing, or physical
iPhone/iPad execution:
  1. Real `library_catalog.py` + `library_project.py` V05 content cooking for
     `target="ios"` (Target::Ios == 4 in NPK1 header byte 6) across P & Q
     revisions and development (ABI 1) / shipping (ABI 3) profiles.
  2. Real `platform.export(target="ios")` creating a relocated iOS kit pinning
     all workspace iOS shell/template/managed/builder files.
  3. Real `platform.build()` fail-closed `MAC-HANDOFF-REQUIRED` gate on
     non-macOS hosts, followed by a 4-cell `{development,shipping} x
     {native,managed}` build exercising real `platform_ios.py` layout/policy
     helpers (`inspect_macho_binary`, `check_info_plist`,
     `check_shipping_isolation`, `check_ipa_archive`) and real
     `templates/library/ios/Info.plist.in` placeholder expansion.
  4. Real `platform.verify()` + `verify_ipa.verify_package()` offline audits.
  5. Real `check_ios_matrix.audit_ios_matrix(..., check_templates=True)` +
     deterministic deployment `archive()` + macOS handoff checklist.
  6. Real `run_device.run_device()` (mocked `xcrun devicectl` iOS 18.2 Apple9)
     and `run_device.verify_signed_distribution_logs()` (iOS 15.8.3 Apple3)
     against the built packages, plus end-to-end negative & restore checks.
"""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile
import zlib

_HERE = Path(__file__).resolve().parent
_ROOT = _HERE.parents[3]
for _p in (
    _HERE,
    _ROOT / "tools/project_builder",
    _ROOT / "tools/asset_baker",
    _ROOT / "tests/library/build",
):
    _text = str(_p)
    if _text not in sys.path:
        sys.path.insert(0, _text)

from nova_baker import library_catalog
from nova_builder import library_project, platform, platform_ios
from project_fixture import BLADE, MAIN, PREVIEW, write_project

import check_ios_matrix as cim
import run_device as rd
import test_run_device as trd
import verify_ipa as vi


IOS_TARGET_CODE = 4
_PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"


def _sha_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _sha_file(path: Path) -> str:
    return _sha_bytes(path.read_bytes())


def _write_json(path: Path, value: object) -> str:
    path.parent.mkdir(parents=True, exist_ok=True)
    raw = json.dumps(value, allow_nan=False, sort_keys=True, separators=(",", ":")).encode("utf-8")
    path.write_bytes(raw)
    return _sha_bytes(raw)


def _make_solid_rgba_png(width: int, height: int, rgba: tuple[int, int, int, int]) -> bytes:
    """Emit a minimal valid 8-bit RGBA PNG for distinct V05 Q content revision."""
    def chunk(tag: bytes, payload: bytes) -> bytes:
        crc = zlib.crc32(tag + payload) & 0xFFFFFFFF
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    row = b"\x00" + (bytes(rgba) * width)
    idat = zlib.compress(row * height, level=6)
    return _PNG_SIGNATURE + chunk(b"IHDR", ihdr) + chunk(b"IDAT", idat) + chunk(b"IEND", b"")


def _stage_baker_tools(destination: Path) -> Path:
    for rel, source in (
        ("share/NovaModules/generate.py", "engine/bridges/registration/generate.py"),
        ("share/NovaMetadata/library_metadata.py", "tools/binding_generator/library_metadata.py"),
    ):
        dst = destination / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(_ROOT / source, dst)
    return destination


def _stage_fake_ios_sdk(root: Path, *, lang_build_id: str) -> tuple[Path, str]:
    sdk = root / "sdk"
    _write_json(
        sdk / "language/share/NovaLanguage/manifest.json",
        {
            "platform": "ios",
            "callConvention": "cdecl",
            "abiVersion": 1,
            "buildId": lang_build_id,
        },
    )
    for cs in ("Nova.Language.cs", "Nova.Language.g.cs"):
        (sdk / "language/share/NovaLanguage" / cs).write_text(f"// {cs}\n", encoding="utf-8")

    archives = (
        "graphics/metal/dev/lib/libnova_graphics.a",
        "graphics/metal/ship/lib/libnova_graphics.a",
        "language/lib/libnova_language.a",
        "ship/lib/libnova_halo.a",
        "resources/lib/libnova_world_resources.a",
        "world/lib/libnova_world.a",
        "resources/lib/libnova_resources.a",
        "runtime/lib/libnova_runtime.a",
    )
    for rel in archives:
        dest = sdk / rel
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(f"!<arch>\n{rel}\n".encode("ascii"))

    sdk_pin = _write_json(root / "sdk.json", platform._files(sdk))
    return sdk, sdk_pin


def _stage_fake_dotnet(root: Path) -> Path:
    dotnet_root = root / "dotnet-root"
    dotnet_exe = dotnet_root / ("dotnet.exe" if sys.platform == "win32" else "dotnet")
    dotnet_exe.parent.mkdir(parents=True, exist_ok=True)
    dotnet_exe.write_bytes(b"fake-dotnet-10-host")
    sdk_dir = dotnet_root / "sdk/10.0.100"
    for rel in (
        "MSBuild.dll",
        "Roslyn/bincore/csc.dll",
        "Roslyn/bincore/Microsoft.CodeAnalysis.CSharp.dll",
    ):
        target = sdk_dir / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(f"fake-{rel}".encode("ascii"))
    return dotnet_exe


def _stage_fake_mac_tools(root: Path) -> dict[str, Path]:
    bin_dir = root / "fake-mac-bin"
    bin_dir.mkdir(parents=True, exist_ok=True)
    tools = {}
    for name in ("cmake", "ninja", "xcodebuild", "xcrun"):
        p = bin_dir / name
        p.write_bytes(f"fake-{name}-27.0".encode("ascii"))
        tools[name] = p
    return tools


def _render_real_info_plist(template_path: Path, *, build_id: str) -> bytes:
    text = template_path.read_text(encoding="utf-8")
    replacements = {
        "@NOVA_IOS_BUNDLE_ID@": platform_ios.DEFAULT_BUNDLE_ID,
        "@NOVA_IOS_APP_VERSION@": platform_ios.DEFAULT_APP_VERSION,
        "@NOVA_IOS_BUILD_NUMBER@": platform_ios.DEFAULT_BUILD_NUMBER,
        "@NOVA_IOS_MIN_OS_VERSION@": platform_ios.IOS_MIN_VERSION_STR,
        "@NOVA_LIBRARY_BUILD_ID@": build_id,
        "@NOVA_IOS_BACKEND@": "metal",
    }
    for k, v in replacements.items():
        text = text.replace(k, v)
    return text.encode("utf-8")


def _build_arm64_macho(markers: list[bytes]) -> bytes:
    cmds = [
        struct.pack("<6I", vi.LC_BUILD_VERSION, 24, vi.PLATFORM_IOS, vi.IOS_MIN_VERSION_PACKED, 0x00130000, 0),
    ]
    for lib in (
        "/System/Library/Frameworks/Metal.framework/Metal",
        "/System/Library/Frameworks/QuartzCore.framework/QuartzCore",
        "/System/Library/Frameworks/UIKit.framework/UIKit",
        "/System/Library/Frameworks/Foundation.framework/Foundation",
        "/usr/lib/libSystem.B.dylib",
    ):
        raw_name = lib.encode("utf-8") + b"\x00"
        pad = (4 - (len(raw_name) % 4)) % 4
        cmdsize = 24 + len(raw_name) + pad
        cmds.append(struct.pack("<6I", vi.LC_LOAD_DYLIB, cmdsize, 24, 2, 0x00010000, 0x00010000) + raw_name + b"\x00" * pad)
    cmd_blob = b"".join(cmds)
    header = struct.pack("<8I", vi.MACHO_MAGIC_64, vi.CPU_TYPE_ARM64, 0, vi.MH_EXECUTE, len(cmds), len(cmd_blob), 0, 0)
    return header + cmd_blob + b"\x00" + b"\x00".join(markers) + b"\x00"


def _build_launch_log_for_real_receipt(receipt: dict, **kwargs) -> str:
    """Adapt test_run_device's mock log helper to bind the real cooked V05 content buildId."""
    raw = trd._build_valid_launch_logs(receipt, **kwargs)
    return raw.replace(_sha_bytes(b"ios-content-build"), receipt["content"]["p"]["buildId"])


class IosOfflineEndToEndTests(unittest.TestCase):
    """Real offline end-to-end chain: cook -> export -> build -> verify -> matrix -> mock device."""

    def _cook_real_v05_pq_for_target(
        self,
        work: Path,
        tools: Path,
        *,
        target: str = "ios",
    ) -> dict[str, dict[str, tuple[Path, str, dict]]]:
        """Cook real V05 P and Q revisions via library_project.build_project for dev & ship."""
        proj_p = write_project(work / f"v05_{target}_p")
        proj_q = write_project(work / f"v05_{target}_q")
        # Mutate art/blade.png in Q with a valid green 4x4 RGBA PNG so P and Q share
        # identical buildId & compatibility while producing distinct contentRevision & NBL1 blocks.
        (proj_q / "art/blade.png").write_bytes(_make_solid_rgba_png(4, 4, (0, 255, 0, 255)))

        cache = work / f"baker_cache_{target}"
        cooked: dict[str, dict[str, tuple[Path, str, dict]]] = {}
        for profile, abi in (("development", 1), ("shipping", 3)):
            cooked[profile] = {}
            for slot, proj in (("p", proj_p), ("q", proj_q)):
                out_dir = work / f"cooked_{target}_{profile}_{slot}"
                receipt = library_project.build_project(
                    proj,
                    out_dir,
                    target=target,
                    tools=tools,
                    cache=cache,
                    profile=profile,
                    abi=abi,
                )
                delivery_dir = out_dir / receipt["directory"]
                delivery_pin = _sha_file(delivery_dir / "delivery.json")
                # Verify real library_catalog.read_catalog & NPK1 target code byte
                cat = library_catalog.read_catalog(
                    delivery_dir,
                    target=target,
                    compatibility=receipt["compatibility"],
                )
                self.assertEqual(cat["target"], target)
                self.assertEqual(set(cat["assets"]), {BLADE, MAIN, PREVIEW})
                if target == "ios":
                    for pack_name in ("startup.pack", "onDemand.pack"):
                        raw = (delivery_dir / pack_name).read_bytes()
                        self.assertEqual(raw[:4], b"NPK1")
                        self.assertEqual(raw[6], IOS_TARGET_CODE)
                inspected = library_project.inspect_delivery(
                    delivery_dir,
                    target=target,
                    compatibility=receipt["compatibility"],
                    delivery_sha256=delivery_pin,
                )
                self.assertEqual(inspected["target"], target)
                self.assertEqual(inspected["profile"], profile)
                self.assertEqual(inspected["abi"], abi)
                cooked[profile][slot] = (delivery_dir, delivery_pin, receipt)
            # Confirm P and Q share compatibility/buildId but differ in contentRevision
            p_rec = cooked[profile]["p"][2]
            q_rec = cooked[profile]["q"][2]
            self.assertEqual(p_rec["compatibility"], q_rec["compatibility"])
            self.assertEqual(p_rec["buildId"], q_rec["buildId"])
            self.assertNotEqual(p_rec["contentRevision"], q_rec["contentRevision"])
        return cooked

    def _build_4cell_pipeline(
        self,
        root: Path,
        *,
        cooked_ios: dict[str, dict[str, tuple[Path, str, dict]]],
        game_project: Path,
        kit_dir: Path,
        kit_pin: str,
        lang_build_id: str,
        dotnet_exe: Path,
        mac_tools: dict[str, Path],
    ) -> list[tuple[Path, str]]:
        """Run real platform.build() for all 4 iOS Metal cells with real platform_ios policy checks."""
        real_subprocess_run = subprocess.run

        def fake_which(name: str, path: str | None = None) -> str | None:
            if name in mac_tools:
                return str(mac_tools[name])
            return shutil.which(name, path=path)

        def fake_run(cmd, *args, **kwargs):
            argv0 = str(cmd[0])
            if argv0 == str(dotnet_exe) and "--version" in cmd:
                return subprocess.CompletedProcess(cmd, 0, b"10.0.100\n", b"")
            if argv0 == str(mac_tools["xcodebuild"]) and "-version" in cmd:
                return subprocess.CompletedProcess(cmd, 0, b"Xcode 27.0\nBuild version 27A100\n", b"")
            return real_subprocess_run(cmd, *args, **kwargs)

        def fake_platform_ios_build(*, source: Path, sdk: Path, work: Path, output: Path,
                                    managed: bool, development: bool, build_id: str, options: dict) -> dict:
            # Render real Info.plist.in shipped inside the relocated kit
            plist_bytes = _render_real_info_plist(source / "ios/Info.plist.in", build_id=build_id)
            platform_ios.check_info_plist(plist_bytes, expected_build_id=build_id)

            # Build single-slice arm64 Mach-O embedding buildId + real cooked P & Q delivery pins
            p_deliv = _sha_file(output / "p/delivery.json")
            q_deliv = _sha_file(output / "q/delivery.json")
            markers = [
                build_id.encode("ascii"),
                p_deliv.encode("ascii"),
                q_deliv.encode("ascii"),
                f"e2e-{'dev' if development else 'ship'}-{'mgd' if managed else 'nat'}".encode("ascii"),
            ]
            if managed:
                markers.extend([b"Desktop.Game.Enter", b"Nova.IosHost"])
            exe_bytes = _build_arm64_macho(markers)
            macho_info = platform_ios.inspect_macho_binary(
                exe_bytes,
                expected_min_ios=platform_ios.IOS_MIN_VERSION_PACKED,
                require_system_frameworks=True,
            )

            # Materialize .app staging dir and run real platform_ios.check_shipping_isolation()
            stage_app = work / "NovaGame.app"
            stage_app.mkdir(parents=True)
            (stage_app / "Info.plist").write_bytes(plist_bytes)
            (stage_app / "NovaGame").write_bytes(exe_bytes)
            for slot in ("p", "q"):
                dst = stage_app / slot
                dst.mkdir(parents=True)
                for fname in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack"):
                    shutil.copyfile(output / slot / fname, dst / fname)

            link_map = work / "native/nova_ios_host.map"
            link_map.parent.mkdir(parents=True, exist_ok=True)
            map_body = f"# iOS Metal link map {build_id}\n_NovaIosStart\n_NovaIosTick\n"
            if development:
                map_body += "_NovaIosQueryObservation\n"
            link_map.write_text(map_body, encoding="utf-8")

            iso = platform_ios.check_shipping_isolation(
                stage_app,
                development=development,
                managed=managed,
                link_map=link_map,
            )
            self.assertTrue(iso["staticOnly"])

            # Package NovaGame.ipa and run real platform_ios.check_ipa_archive()
            ipa_path = output / "NovaGame.ipa"
            with zipfile.ZipFile(ipa_path, "w", compression=zipfile.ZIP_STORED) as zf:
                for file_path in sorted(stage_app.rglob("*")):
                    if file_path.is_file():
                        rel = file_path.relative_to(stage_app).as_posix()
                        zf.write(file_path, f"Payload/NovaGame.app/{rel}")
            ipa_info = platform_ios.check_ipa_archive(
                ipa_path,
                build_id=build_id,
                content_dir=output,
                development=development,
                managed=managed,
            )
            self.assertEqual(ipa_info["macho"]["cpuType"], "arm64")

            tier = "dev" if development else "ship"
            archive_rels = (
                f"graphics/metal/{tier}/lib/libnova_graphics.a",
                "language/lib/libnova_language.a",
                "ship/lib/libnova_halo.a",
                "resources/lib/libnova_world_resources.a",
                "world/lib/libnova_world.a",
                "resources/lib/libnova_resources.a",
                "runtime/lib/libnova_runtime.a",
            )
            archives = {rel: _sha_file(sdk / rel) for rel in archive_rels}
            return {
                "entry": "NovaGame.ipa",
                "backend": "metal",
                "languageBuildId": lang_build_id,
                "archives": archives,
                "map": "native/nova_ios_host.map",
                "macho": macho_info,
                "ipa": ipa_info,
            }

        built_packages: list[tuple[Path, str]] = []
        with (
            patch.object(platform, "_HERE", kit_dir),
            patch.object(platform_ios, "require_macos_host", return_value={"platform": "darwin", "arch": "arm64"}),
            patch.object(platform_ios, "build", side_effect=fake_platform_ios_build),
            patch.object(platform.shutil, "which", side_effect=fake_which),
            patch.object(platform.subprocess, "run", side_effect=fake_run),
        ):
            for profile in ("development", "shipping"):
                p_dir, p_pin, _ = cooked_ios[profile]["p"]
                q_dir, q_pin, _ = cooked_ios[profile]["q"]
                for language in ("native", "managed"):
                    out_dir = root / f"pkg_ios_{profile}_{language}"
                    kwargs = {}
                    if language == "managed":
                        kwargs["dotnet"] = dotnet_exe
                    res = platform.build(
                        kit_pin=kit_pin,
                        project=game_project,
                        base=p_dir,
                        base_pin=p_pin,
                        alternate=q_dir,
                        alternate_pin=q_pin,
                        language=language,
                        profile=profile,
                        out=out_dir,
                        jobs=2,
                        **kwargs,
                    )
                    receipt_pin = res["receipt"]
                    # Real platform.verify() on the newly built package
                    verified = platform.verify(package=out_dir, pin=receipt_pin)
                    self.assertEqual(verified["entry"], "NovaGame.ipa")
                    self.assertEqual(verified["buildId"], res["buildId"])
                    built_packages.append((out_dir, receipt_pin))
        return built_packages

    def test_01_full_offline_ios_end_to_end_pipeline(self):
        """Real cook -> export -> 4-cell build -> verify_ipa -> check_ios_matrix -> run_device mock."""
        with tempfile.TemporaryDirectory(prefix="nova-ios-e2e-") as tmp:
            root = Path(tmp)
            tools = _stage_baker_tools(root / "baker-tools")
            cooked_ios = self._cook_real_v05_pq_for_target(root, tools, target="ios")

            # Stage real 4-file game project from repo
            game_project = root / "game_project"
            shutil.copytree(_ROOT / "tests/library/platform/project", game_project)

            # Stage relocated iOS SDK and run REAL platform.export(target="ios")
            lang_build_id = _sha_bytes(b"ios-e2e-lang-sdk-v1")
            sdk, sdk_pin = _stage_fake_ios_sdk(root / "sdk-stage", lang_build_id=lang_build_id)
            kit_dir = root / "relocated-ios-kit"
            exported = platform.export(sdk=sdk, sdk_pin=sdk_pin, target="ios", out=kit_dir)
            self.assertEqual(exported["target"], "ios")
            kit_pin = exported["kit"]

            # Confirm real platform.build() fails closed on non-macOS BEFORE creating output
            if sys.platform != "darwin":
                fail_out = root / "should_not_exist"
                p_dir, p_pin, _ = cooked_ios["shipping"]["p"]
                q_dir, q_pin, _ = cooked_ios["shipping"]["q"]
                with patch.object(platform, "_HERE", kit_dir):
                    with self.assertRaisesRegex(platform_ios.IosHostRequirementError, "MAC-HANDOFF-REQUIRED"):
                        platform.build(
                            kit_pin=kit_pin,
                            project=game_project,
                            base=p_dir,
                            base_pin=p_pin,
                            alternate=q_dir,
                            alternate_pin=q_pin,
                            language="native",
                            profile="shipping",
                            out=fail_out,
                            jobs=2,
                        )
                self.assertFalse(fail_out.exists())

            # Build all 4 cells ({development,shipping} x {native,managed})
            dotnet_exe = _stage_fake_dotnet(root)
            mac_tools = _stage_fake_mac_tools(root)
            built_packages = self._build_4cell_pipeline(
                root,
                cooked_ios=cooked_ios,
                game_project=game_project,
                kit_dir=kit_dir,
                kit_pin=kit_pin,
                lang_build_id=lang_build_id,
                dotnet_exe=dotnet_exe,
                mac_tools=mac_tools,
            )
            self.assertEqual(len(built_packages), 4)

            # Stage 4: verify_ipa.py on all 4 built packages
            for pkg_dir, pin in built_packages:
                verdict = vi.verify_package(pkg_dir, pin)
                self.assertEqual(verdict["status"], "PASSED_OFFLINE_ONLY")
                self.assertEqual(verdict["deviceExecution"], "not_run")
                self.assertEqual(verdict["backend"], "metal")
                self.assertEqual(verdict["macho"]["cpuType"], "arm64")
                self.assertEqual(verdict["macho"]["platform"], "iPhoneOS")
                self.assertEqual(verdict["macho"]["minOS"], "15.0")
                self.assertEqual(verdict["infoPlist"]["minimumOSVersion"], "15.0")

            # Stage 5: check_ios_matrix.py with check_templates=True against real workspace templates!
            matrix_report = cim.audit_ios_matrix(
                kit_dir,
                kit_pin,
                built_packages,
                game_project,
                check_templates=True,
                repo_root=_ROOT,
            )
            self.assertEqual(matrix_report["schema"], cim.MATRIX_SCHEMA)
            self.assertEqual(matrix_report["status"], "PASSED_OFFLINE_ONLY")
            self.assertEqual(matrix_report["handoffStatus"], "MAC-HANDOFF-REQUIRED")
            self.assertEqual(matrix_report["deviceExecution"], "not_run")
            self.assertIs(matrix_report["releaseApproved"], False)
            self.assertEqual(matrix_report["matrix"]["verified"], 4)
            self.assertEqual(matrix_report["handoffChecklist"]["verifiedCells"], 4)
            self.assertEqual(matrix_report["handoffChecklist"]["hostContractReadiness"]["missing"], [])

            # Deterministic deployment archives for all 4 cells
            archive_dir = root / "deploy-archives"
            archives = cim.archive(matrix_report, built_packages, archive_dir)
            self.assertEqual(len(archives), 4)
            for key, meta in archives.items():
                zpath = archive_dir / meta["file"]
                self.assertTrue(zpath.is_file())
                self.assertEqual(_sha_file(zpath), meta["sha256"])

            # Stage 6a: run_device.py live mock devicectl (iOS 18.2 Apple9) on shipping native & managed cells
            for pkg_dir, pin in built_packages:
                receipt = json.loads((pkg_dir / "receipt.json").read_text(encoding="utf-8"))
                if receipt["profile"] != "shipping":
                    continue
                device_rec = trd._device_record()
                logs = [
                    _build_launch_log_for_real_receipt(receipt, launch_num=1),
                    _build_launch_log_for_real_receipt(
                        receipt,
                        launch_num=2,
                        include_touch_switch=False,
                        include_cancel=False,
                        include_rotate=False,
                        include_interruption=False,
                        include_pause_resume=False,
                        include_surface_recovery=False,
                    ),
                ]
                runner, calls = trd._make_mock_devicectl_runner(devices=[device_rec], launch_logs=logs)
                dev_report, _raw_log = rd.run_device(
                    package_dir=pkg_dir,
                    pin=pin,
                    udid=device_rec["identifier"],
                    runner=runner,
                    sleep_fn=lambda _s: None,
                    sys_platform="darwin",
                    machine="arm64",
                )
                self.assertEqual(dev_report["status"], "PASSED")
                self.assertTrue(dev_report["scenarios"]["cleanUninstall"])
                self.assertTrue(any("uninstall" in c for c in calls))

            # Stage 6b: run_device.py signed-distribution log check (iOS 15.8.3 Apple3 iPhone 6s)
            ship_native_dir, ship_native_pin = built_packages[2]
            ship_native_receipt = json.loads((ship_native_dir / "receipt.json").read_text(encoding="utf-8"))
            ios15_dev = trd._device_record(
                udid="00008000-0001583000000001",
                name="Nova iPhone 6s",
                marketing_name="iPhone 6s",
                product_type="iPhone8,1",
                os_version="15.8.3",
                cpu_name="arm64",
                gpu_family="Apple3",
            )
            ios15_logs_path = root / "ios15_signed.log"
            ios15_logs_path.write_text(
                _build_launch_log_for_real_receipt(
                    ship_native_receipt,
                    launch_num=1,
                    os_version="15.8.3",
                    gpu_family="Apple3",
                    device_name="Apple A9 GPU",
                )
                + _build_launch_log_for_real_receipt(
                    ship_native_receipt,
                    launch_num=2,
                    os_version="15.8.3",
                    gpu_family="Apple3",
                    device_name="Apple A9 GPU",
                    include_touch_switch=False,
                    include_cancel=False,
                    include_rotate=False,
                    include_interruption=False,
                    include_pause_resume=False,
                    include_surface_recovery=False,
                ),
                encoding="utf-8",
            )
            ios15_dev_json = root / "ios15_device.json"
            ios15_dev_json.write_text(json.dumps(ios15_dev), encoding="utf-8")
            ios15_res = rd.verify_captured_device_logs(
                package_dir=ship_native_dir,
                pin=ship_native_pin,
                logs_path=ios15_logs_path,
                device_json_path=ios15_dev_json,
                udid=ios15_dev["identifier"],
            )
            self.assertEqual(ios15_res["status"], "PASSED_LOG_VERIFY_ONLY")
            self.assertEqual(ios15_res["device"]["osVersion"], "15.8.3")

    def test_02_negative_cross_target_tamper_and_forbidden_devices_then_restore(self):
        """Cross-target cook, IPA asset tamper, shipping leak, and Simulator/Apple2 must fail closed."""
        with tempfile.TemporaryDirectory(prefix="nova-ios-e2e-neg-") as tmp:
            root = Path(tmp)
            tools = _stage_baker_tools(root / "baker-tools")
            cooked_ios = self._cook_real_v05_pq_for_target(root, tools, target="ios")
            cooked_android = self._cook_real_v05_pq_for_target(root, tools, target="android")

            game_project = root / "game_project"
            shutil.copytree(_ROOT / "tests/library/platform/project", game_project)
            lang_build_id = _sha_bytes(b"ios-e2e-neg-lang")
            sdk, sdk_pin = _stage_fake_ios_sdk(root / "sdk-stage", lang_build_id=lang_build_id)
            kit_dir = root / "relocated-ios-kit"
            kit_pin = platform.export(sdk=sdk, sdk_pin=sdk_pin, target="ios", out=kit_dir)["kit"]

            # 1. Cross-target mismatch: feeding android-cooked V05 content into iOS platform.build() fails closed
            a_p_dir, a_p_pin, _ = cooked_android["shipping"]["p"]
            a_q_dir, a_q_pin, _ = cooked_android["shipping"]["q"]
            with (
                patch.object(platform, "_HERE", kit_dir),
                patch.object(platform_ios, "require_macos_host", return_value={"platform": "darwin", "arch": "arm64"}),
            ):
                with self.assertRaisesRegex(ValueError, "wrong content target"):
                    platform.build(
                        kit_pin=kit_pin,
                        project=game_project,
                        base=a_p_dir,
                        base_pin=a_p_pin,
                        alternate=a_q_dir,
                        alternate_pin=a_q_pin,
                        language="native",
                        profile="shipping",
                        out=root / "bad_cross_target",
                        jobs=2,
                    )

            # Build clean 4-cell matrix for tamper/device negatives
            dotnet_exe = _stage_fake_dotnet(root)
            mac_tools = _stage_fake_mac_tools(root)
            built_packages = self._build_4cell_pipeline(
                root,
                cooked_ios=cooked_ios,
                game_project=game_project,
                kit_dir=kit_dir,
                kit_pin=kit_pin,
                lang_build_id=lang_build_id,
                dotnet_exe=dotnet_exe,
                mac_tools=mac_tools,
            )

            # 2. Tamper embedded q/onDemand.pack in shipping native IPA -> rejected by all 4 verifiers
            ship_dir, ship_pin = built_packages[2]
            ipa_path = ship_dir / "app/NovaGame.ipa"
            orig_ipa_bytes = ipa_path.read_bytes()
            tampered_ipa = root / "tampered.ipa"
            with zipfile.ZipFile(ipa_path, "r") as zin, zipfile.ZipFile(tampered_ipa, "w", zipfile.ZIP_STORED) as zout:
                for info in zin.infolist():
                    data = zin.read(info.filename)
                    if info.filename == "Payload/NovaGame.app/q/onDemand.pack":
                        data = data[:-1] + bytes([data[-1] ^ 0xFF])
                    zout.writestr(info, data)
            ipa_path.write_bytes(tampered_ipa.read_bytes())

            with self.assertRaises(ValueError):
                platform.verify(package=ship_dir, pin=ship_pin)
            with self.assertRaisesRegex(vi.IosVerifyError, "digest mismatch"):
                vi.verify_package(ship_dir, ship_pin)
            with self.assertRaisesRegex(cim.IosMatrixError, "offline package verification failed"):
                cim.audit_ios_matrix(kit_dir, kit_pin, built_packages, game_project, check_templates=True, repo_root=_ROOT)
            with self.assertRaises(rd.IosDeviceRunError):
                rd.pin_package(ship_dir, ship_pin)

            # Restore clean IPA -> matrix passes again
            ipa_path.write_bytes(orig_ipa_bytes)
            restored = cim.audit_ios_matrix(
                kit_dir, kit_pin, built_packages, game_project, check_templates=True, repo_root=_ROOT
            )
            self.assertEqual(restored["status"], "PASSED_OFFLINE_ONLY")

            # 3. Simulator and Apple2 (iPad mini 4 / iPad5,1) rejected by run_device even on clean package
            receipt = json.loads((ship_dir / "receipt.json").read_text(encoding="utf-8"))
            sim_dev = trd._device_record(reality="virtual", is_simulator=True, platform_name="iPhoneSimulator")
            sim_runner, _ = trd._make_mock_devicectl_runner(devices=[sim_dev], launch_logs=[])
            with self.assertRaises(rd.IosDeviceRunError):
                rd.run_device(
                    package_dir=ship_dir,
                    pin=ship_pin,
                    udid=sim_dev["identifier"],
                    runner=sim_runner,
                    sleep_fn=lambda _s: None,
                    sys_platform="darwin",
                    machine="arm64",
                )

            apple2_dev = trd._device_record(
                udid="00007000-0000A80000000004",
                name="iPad mini 4",
                marketing_name="iPad mini 4",
                product_type="iPad5,1",
                platform_name="iPadOS",
                os_version="15.8.3",
                cpu_name="arm64",
                gpu_family="Apple2",
            )
            apple2_logs_path = root / "apple2.log"
            apple2_logs_path.write_text(
                trd._build_valid_launch_logs(receipt, os_version="15.8.3", gpu_family="Apple2"),
                encoding="utf-8",
            )
            apple2_dev_json = root / "apple2_device.json"
            apple2_dev_json.write_text(json.dumps(apple2_dev), encoding="utf-8")
            with self.assertRaisesRegex(rd.IosDeviceRunError, "Apple2|iPad5,1|Apple3"):
                rd.verify_captured_device_logs(
                    package_dir=ship_dir,
                    pin=ship_pin,
                    logs_path=apple2_logs_path,
                    device_json_path=apple2_dev_json,
                    udid=apple2_dev["identifier"],
                )


if __name__ == "__main__":
    unittest.main()
