"""Offline unit, mock-macOS, negative, and restore tests for tests/library/platform/ios/build_sdk.py.

HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED:
These tests exercise host gating, ADR-0031 Xcode 27+ / iOS 15.0+ / iPhoneOS
validation, deterministic 8-component CMake plan generation, mocked Apple
Silicon macOS builds, static-only SDK verification, and sdk.json pinning
without claiming any real macOS, Xcode, or physical iOS device execution.
"""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

_HERE = Path(__file__).resolve().parent
_ROOT = _HERE.parents[3]
for _p in (_HERE, _ROOT / "tools/project_builder"):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import build_sdk as bs
from nova_builder import platform_ios


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _populate_fake_sdk(sdk: Path, *, platform: str = "ios", abi_version: int = 1,
                       call_convention: str = "cdecl",
                       build_id: str | None = None,
                       include_resources_ship: bool = True,
                       extra_files: dict[str, bytes] | None = None,
                       omit_files: set[str] | None = None) -> str:
    omit = omit_files or set()
    lang_build_id = build_id or _sha(b"nova-ios-language-sdk-v1")
    archives = bs.EXPECTED_SDK_ARCHIVES if include_resources_ship else bs.EXPECTED_BASE_SDK_ARCHIVES
    metadata = bs.REQUIRED_SDK_METADATA if include_resources_ship else bs.REQUIRED_BASE_SDK_METADATA
    for rel in archives:
        if rel in omit:
            continue
        p = sdk / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(b"!<arch>\n" + rel.encode("ascii") + b"\n")
    for rel in metadata:
        if rel in omit:
            continue
        p = sdk / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        if rel == "language/share/NovaLanguage/manifest.json":
            manifest = {
                "schema": "nova.language.sdk.v1",
                "platform": platform,
                "abiVersion": abi_version,
                "callConvention": call_convention,
                "buildId": lang_build_id,
            }
            p.write_bytes((json.dumps(manifest, sort_keys=True) + "\n").encode("utf-8"))
        elif rel.endswith("NovaGraphicsConfig.cmake"):
            shipping = "ON" if "/ship/" in rel else "OFF"
            p.write_text(f'set(NovaGraphics_BACKEND "metal")\nset(NovaGraphics_SHIPPING {shipping})\n', encoding="utf-8")
        else:
            p.write_text(f"# mock {rel}\n", encoding="utf-8")
    for rel, raw in (extra_files or {}).items():
        p = sdk / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(raw)
    return lang_build_id


def _make_mock_macos_env(
    *,
    xcode_version: str = "27.0",
    xcode_build: str = "27A100",
    sdk_path: str = "/Applications/Xcode.app/Contents/Developer/Platforms/iPhoneOS.platform/Developer/SDKs/iPhoneOS27.0.sdk",
    sdk_version: str = "27.0",
    sdk_build: str = "27A100",
    missing_tool: str | None = None,
    lang_platform: str = "ios",
    extra_sdk_files: dict[str, bytes] | None = None,
    omit_sdk_files: set[str] | None = None,
):
    recorded: list[tuple[str, list[str], dict[str, str]]] = []
    prefixes: dict[str, Path] = {}

    def fake_which(name: str, _path: str | None) -> str | None:
        if name == missing_tool:
            return None
        return f"/usr/bin/{name}"

    def fake_runner(work: Path, label: str, cmd: list[str], env: dict[str, str]) -> str:
        recorded.append((label, list(cmd), dict(env)))
        if label == "xcode-version":
            return f"Xcode {xcode_version}\nBuild version {xcode_build}\n"
        if label == "ios-sdk-path":
            return f"{sdk_path}\n"
        if label == "ios-sdk-version":
            return f"{sdk_version}\n"
        if label == "ios-sdk-build":
            return f"{sdk_build}\n"
        if label.startswith("xcrun-find-"):
            tool = cmd[-1]
            return f"/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/{tool}\n"
        if label.endswith("-cfg"):
            comp = label[:-4]
            for arg in cmd:
                if arg.startswith("-DCMAKE_INSTALL_PREFIX="):
                    prefixes[comp] = Path(arg.split("=", 1)[1])
            return "configured\n"
        if label.endswith("-build"):
            return "built\n"
        if label.endswith("-install"):
            comp = label[:-8]
            prefix = prefixes[comp]
            prefix.mkdir(parents=True, exist_ok=True)
            sdk_root = prefix.parents[2] if comp.startswith("graphics-") else prefix.parent
            if comp == "graphics-metal-ship":
                _populate_fake_sdk(
                    sdk_root,
                    platform=lang_platform,
                    extra_files=extra_sdk_files,
                    omit_files=omit_sdk_files,
                )
            return "installed\n"
        raise AssertionError(f"unexpected command label {label}: {cmd}")

    return fake_which, fake_runner, recorded


class IosSdkHostGateTests(unittest.TestCase):
    def test_require_macos_host_rejects_windows_linux_and_x86_mac(self):
        for plat, arch in (("win32", "amd64"), ("linux", "x86_64"), ("linux", "aarch64"), ("darwin", "x86_64")):
            with self.assertRaises(bs.IosSdkHostError) as ctx:
                bs.require_macos_host(host_platform=plat, host_arch=arch)
            self.assertIn(bs.MAC_HANDOFF_TAG, str(ctx.exception))

        ok = bs.require_macos_host(host_platform="darwin", host_arch="arm64")
        self.assertEqual(ok, {"platform": "darwin", "arch": "arm64"})
        ok2 = bs.require_macos_host(host_platform="darwin", host_arch="aarch64")
        self.assertEqual(ok2, {"platform": "darwin", "arch": "aarch64"})

    def test_build_fails_closed_on_windows_without_creating_output_dir(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "ios-sdk-out"
            with self.assertRaises(bs.IosSdkHostError) as ctx:
                bs.build_ios_sdk(out=out, host_platform="win32", host_arch="amd64")
            self.assertIn(bs.MAC_HANDOFF_TAG, str(ctx.exception))
            self.assertFalse(out.exists(), "fail-closed host gate must not create output dir")

    def test_rejects_output_inside_repo_and_existing_output(self):
        with self.assertRaises(bs.IosSdkValidationError):
            bs.build_ios_sdk(out=_ROOT / "build_should_fail", host_platform="darwin", host_arch="arm64")
        with tempfile.TemporaryDirectory() as tmp:
            existing = Path(tmp) / "already-there"
            existing.mkdir()
            with self.assertRaises(bs.IosSdkValidationError):
                bs.build_ios_sdk(out=existing, host_platform="darwin", host_arch="arm64")


class IosSdkAdr0031ValidationTests(unittest.TestCase):
    def test_xcode_27_baseline_accepts_27_and_rejects_26(self):
        self.assertEqual(bs.parse_xcode_version("27.0"), ("27.0", (27, 0, 0)))
        self.assertEqual(bs.parse_xcode_version("Xcode 27.1.2"), ("27.1.2", (27, 1, 2)))
        ver, tup, bld = bs.parse_xcodebuild_version_output("Xcode 27.0\nBuild version 27A5200a\n")
        self.assertEqual((ver, tup, bld), ("27.0", (27, 0, 0), "27A5200a"))

        for bad in ("26.9", "Xcode 26.0", "16.4"):
            with self.assertRaises(bs.IosSdkHostError) as ctx:
                bs.parse_xcode_version(bad)
            self.assertIn(bs.MAC_HANDOFF_TAG, str(ctx.exception))

        for malformed in ("", "Xcode twenty-seven", "27"):
            with self.assertRaises(bs.IosSdkValidationError):
                bs.parse_xcode_version(malformed)

    def test_min_os_and_iphoneos_sdk_path_guards(self):
        self.assertEqual(bs.validate_min_os("15.0"), "15.0")
        self.assertEqual(bs.validate_min_os("16.4"), "16.4")
        for bad_os in ("14.9", "13.0", "15", "abc"):
            with self.assertRaises(bs.IosSdkValidationError):
                bs.validate_min_os(bad_os)

        ok_sdk = "/Applications/Xcode.app/Contents/Developer/Platforms/iPhoneOS.platform/Developer/SDKs/iPhoneOS27.0.sdk"
        self.assertEqual(bs.validate_iphoneos_sdk_path(ok_sdk, check_exists=False), Path(ok_sdk))
        for bad_sdk in (
            "",
            "/Applications/Xcode.app/Contents/Developer/Platforms/iPhoneSimulator.platform/Developer/SDKs/iPhoneSimulator27.0.sdk",
            "/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX26.6.sdk",
            "iphonesimulator",
        ):
            with self.assertRaises(bs.IosSdkValidationError):
                bs.validate_iphoneos_sdk_path(bad_sdk, check_exists=False)

    def test_plan_sdk_steps_matches_template_and_builder_contract(self):
        with tempfile.TemporaryDirectory() as tmp:
            sdk = Path(tmp) / "sdk"
            steps = bs.plan_sdk_steps(
                repo_root=_ROOT,
                sdk=sdk,
                sysroot="/Applications/Xcode.app/Contents/Developer/Platforms/iPhoneOS.platform/Developer/SDKs/iPhoneOS27.0.sdk",
                min_os="15.0",
                xcode_version="27.0",
            )
            self.assertEqual(
                [s["name"] for s in steps],
                [
                    "runtime",
                    "modules",
                    "halo",
                    "language",
                    "world",
                    "resources",
                    "resources-ship",
                    "graphics-metal-dev",
                    "graphics-metal-ship",
                ],
            )
            for s in steps:
                self.assertTrue(s["source"].is_dir(), f"missing repo source dir: {s['source']}")
                args = s["cmakeArgs"]
                self.assertIn("-DCMAKE_SYSTEM_NAME=iOS", args)
                self.assertIn("-DCMAKE_OSX_ARCHITECTURES=arm64", args)
                self.assertIn("-DCMAKE_OSX_DEPLOYMENT_TARGET=15.0", args)
                self.assertIn("-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY", args)
                self.assertIn("-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF", args)
                self.assertIn("-DNOVA_XCODE_VERSION=27.0", args)
            res_dev = steps[5]
            res_ship = steps[6]
            self.assertEqual(res_dev["prefix"], sdk / "resources")
            self.assertIn("-DNOVA_RESOURCES_SHIPPING_STRIP=OFF", res_dev["cmakeArgs"])
            self.assertEqual(res_ship["prefix"], sdk / "resources/ship")
            self.assertIn("-DNOVA_RESOURCES_SHIPPING_STRIP=ON", res_ship["cmakeArgs"])

            dev_gfx = steps[-2]["cmakeArgs"]
            ship_gfx = steps[-1]["cmakeArgs"]
            self.assertIn("-DNOVA_GRAPHICS_METAL=ON", dev_gfx)
            self.assertIn("-DNOVA_SHIPPING=OFF", dev_gfx)
            self.assertIn("-DNOVA_GRAPHICS_TESTS=OFF", dev_gfx)
            self.assertIn("-DNOVA_GRAPHICS_TRACE=OFF", dev_gfx)
            self.assertIn(f"-DNovaResources_DIR={(sdk / 'resources/lib/cmake/NovaResources').as_posix()}", dev_gfx)
            self.assertIn("-DNOVA_GRAPHICS_METAL=ON", ship_gfx)
            self.assertIn("-DNOVA_SHIPPING=ON", ship_gfx)
            self.assertIn(f"-DNovaResources_DIR={(sdk / 'resources/ship/lib/cmake/NovaResources').as_posix()}", ship_gfx)

            # Verify simulator sysroot is rejected even in plan_sdk_steps
            with self.assertRaises(bs.IosSdkValidationError):
                bs.plan_sdk_steps(repo_root=_ROOT, sdk=sdk, sysroot="/Xcode/iPhoneSimulator27.0.sdk")

    def test_cross_check_with_ios_cmake_template(self):
        template = (_ROOT / "templates/library/ios/CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn("graphics/${NOVA_IOS_BACKEND}/${NOVA_PROFILE}/lib/cmake/NovaGraphics", template)
        self.assertIn('NovaGraphics_BACKEND STREQUAL "metal"', template)
        self.assertIn("${${package}_DIR}/${package}Config.cmake", template)
        for pkg in ("NovaRuntime", "NovaHalo", "NovaLanguage", "NovaWorld", "NovaResources", "NovaGraphics"):
            self.assertIn(f"set({pkg}_DIR ", template)

    def test_rejects_invalid_jobs_and_sdk_version_below_min_os(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for bad_jobs in (0, -2, True, False):
                with self.assertRaises(bs.IosSdkValidationError):
                    bs.build_ios_sdk(
                        out=root / f"jobs-{bad_jobs}", jobs=bad_jobs,
                        host_platform="darwin", host_arch="arm64",
                    )

            w, r, _ = _make_mock_macos_env(sdk_version="16.4")
            with self.assertRaises(bs.IosSdkValidationError):
                bs.build_ios_sdk(
                    out=root / "sdk-too-old", min_os="17.0",
                    host_platform="darwin", host_arch="arm64",
                    runner=r, which=w, check_sdk_exists=False,
                )

    def test_resolve_developer_dir_propagates_to_mock_build(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            xcode_app = root / "Xcode27.app"
            dev_dir = xcode_app / "Contents/Developer"
            dev_dir.mkdir(parents=True)
            self.assertEqual(bs.resolve_developer_dir(xcode_app), dev_dir.resolve())
            self.assertEqual(bs.resolve_developer_dir(dev_dir), dev_dir.resolve())

            out = root / "ios-sdk-xcode-opt"
            w, r, recorded = _make_mock_macos_env()
            res = bs.build_ios_sdk(
                out=out, xcode=xcode_app,
                host_platform="darwin", host_arch="arm64",
                runner=r, which=w, check_sdk_exists=False,
            )
            self.assertEqual(len(res["sdkPin"]), 64)
            cfg_calls = [item for item in recorded if item[0].endswith("-cfg")]
            self.assertEqual(len(cfg_calls), 9)
            for _label, _cmd, env in cfg_calls:
                self.assertEqual(env.get("DEVELOPER_DIR"), str(dev_dir.resolve()))


class IosSdkMockBuildAndVerifyTests(unittest.TestCase):
    def test_mock_apple_silicon_build_produces_pinned_sdk_and_verifies_offline(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "ios-sdk-1"
            fake_which, fake_runner, recorded = _make_mock_macos_env()
            res = bs.build_ios_sdk(
                out=out,
                jobs=4,
                min_os="15.0",
                host_platform="darwin",
                host_arch="arm64",
                runner=fake_runner,
                which=fake_which,
                check_sdk_exists=False,
            )
            self.assertEqual(res["files"], len(bs.EXPECTED_SDK_ARCHIVES) + len(bs.REQUIRED_SDK_METADATA))
            self.assertEqual(len(res["sdkPin"]), 64)
            self.assertEqual(res["resourcesShip"], "resources/ship")
            self.assertEqual(res["toolchain"]["xcodeVersion"], "27.0")
            self.assertEqual(res["toolchain"]["minimumOS"], "15.0")
            self.assertEqual(res["toolchain"]["targetTriple"], "arm64-apple-ios15.0")

            # Verify scrubbed env on every cmake invocation
            cmake_calls = [item for item in recorded if item[0].endswith("-cfg")]
            self.assertEqual(len(cmake_calls), 9)
            for _label, _cmd, env in cmake_calls:
                for scrubbed in bs.SCRUBBED_ENV_KEYS:
                    self.assertNotIn(scrubbed, env)

            # Verify sdk.json includes resources/ship entries
            sdk_json = json.loads((out / "sdk.json").read_text(encoding="utf-8"))
            for rel in bs.EXPECTED_RESOURCES_SHIP_ARCHIVES + bs.REQUIRED_RESOURCES_SHIP_METADATA:
                self.assertIn(rel, sdk_json)

            # Offline verifier accepts the pinned sdk.json
            verified = bs.verify_sdk_package(out, res["sdkPin"])
            self.assertEqual(verified["status"], "PASSED_OFFLINE_ONLY")
            self.assertEqual(verified["sdkPin"], res["sdkPin"])
            self.assertEqual(verified["languageBuildId"], res["languageBuildId"])
            self.assertTrue(verified["resourcesShip"])

            # Verify sdk_meta.json matches sdkPin and resourcesShip
            meta = json.loads((out / "sdk_meta.json").read_text(encoding="utf-8"))
            self.assertEqual(meta["schema"], "nova.platform.ios.sdk_meta.v1")
            self.assertEqual(meta["sdkPin"], res["sdkPin"])
            self.assertEqual(meta["resourcesShip"], "resources/ship")
            self.assertTrue(meta["staticOnly"])

    def test_mock_build_rejects_xcode_26_simulator_missing_tool_and_dynamic_leaks(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)

            # Xcode 26 rejected
            w, r, _ = _make_mock_macos_env(xcode_version="26.3")
            with self.assertRaises(bs.IosSdkHostError) as ctx:
                bs.build_ios_sdk(
                    out=root / "bad-xcode", host_platform="darwin", host_arch="arm64",
                    runner=r, which=w, check_sdk_exists=False,
                )
            self.assertIn(bs.MAC_HANDOFF_TAG, str(ctx.exception))

            # Simulator SDK rejected
            w, r, _ = _make_mock_macos_env(
                sdk_path="/Applications/Xcode.app/Contents/Developer/Platforms/iPhoneSimulator.platform/Developer/SDKs/iPhoneSimulator27.0.sdk"
            )
            with self.assertRaises(bs.IosSdkValidationError):
                bs.build_ios_sdk(
                    out=root / "bad-sim", host_platform="darwin", host_arch="arm64",
                    runner=r, which=w, check_sdk_exists=False,
                )

            # Missing required tool (ninja) rejected
            w, r, _ = _make_mock_macos_env(missing_tool="ninja")
            with self.assertRaises(bs.IosSdkHostError) as ctx2:
                bs.build_ios_sdk(
                    out=root / "bad-tool", host_platform="darwin", host_arch="arm64",
                    runner=r, which=w, check_sdk_exists=False,
                )
            self.assertIn(bs.MAC_HANDOFF_TAG, str(ctx2.exception))

            # Wrong NovaLanguage platform ("android" instead of "ios") rejected
            w, r, _ = _make_mock_macos_env(lang_platform="android")
            with self.assertRaises(bs.IosSdkValidationError):
                bs.build_ios_sdk(
                    out=root / "bad-lang", host_platform="darwin", host_arch="arm64",
                    runner=r, which=w, check_sdk_exists=False,
                )

            # Forbidden .dylib inside installed static SDK rejected
            w, r, _ = _make_mock_macos_env(extra_sdk_files={"runtime/lib/libbad.dylib": b"dylib"})
            with self.assertRaises(bs.IosSdkValidationError):
                bs.build_ios_sdk(
                    out=root / "bad-dylib", host_platform="darwin", host_arch="arm64",
                    runner=r, which=w, check_sdk_exists=False,
                )

            # Forbidden graphics_trace.hpp inside installed SDK rejected
            w, r, _ = _make_mock_macos_env(
                extra_sdk_files={"graphics/metal/ship/include/nova/graphics_trace.hpp": b"// forbidden"}
            )
            with self.assertRaises(bs.IosSdkValidationError):
                bs.build_ios_sdk(
                    out=root / "bad-trace", host_platform="darwin", host_arch="arm64",
                    runner=r, which=w, check_sdk_exists=False,
                )

            # Missing required archive rejected (both graphics and resources/ship)
            for omitted in (
                "graphics/metal/ship/lib/libnova_graphics.a",
                "resources/ship/lib/libnova_resources.a",
                "resources/ship/lib/libnova_world_resources.a",
                "resources/ship/lib/cmake/NovaResources/NovaResourcesConfig.cmake",
            ):
                w, r, _ = _make_mock_macos_env(omit_sdk_files={omitted})
                with self.subTest(omitted=omitted), self.assertRaises(bs.IosSdkValidationError):
                    bs.build_ios_sdk(
                        out=root / f"missing-{_sha(omitted.encode())[:8]}",
                        host_platform="darwin", host_arch="arm64",
                        runner=r, which=w, check_sdk_exists=False,
                    )

    def test_resources_ship_selection_and_backward_compatible_fallback(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)

            # 1. SDK WITH resources/ship: Shipping selects resources/ship, Dev selects resources
            split_out = root / "split-sdk"
            split_sdk = split_out / "sdk"
            lang_id = _populate_fake_sdk(split_sdk, include_resources_ship=True)
            self.assertEqual(
                platform_ios.resolve_resources_root(split_sdk, development=False),
                split_sdk / "resources/ship",
            )
            self.assertEqual(
                platform_ios.resolve_resources_root(split_sdk, development=True),
                split_sdk / "resources",
            )
            manifest = {"buildId": lang_id}
            bdir_ship = root / "build-ship"
            bdir_ship.mkdir()
            (bdir_ship / "packages.txt").write_text("\n".join([
                lang_id,
                str(split_sdk / "graphics/metal/ship/lib/libnova_graphics.a"),
                str(split_sdk / "language/lib/libnova_language.a"),
                str(split_sdk / "ship/lib/libnova_halo.a"),
                str(split_sdk / "resources/ship/lib/libnova_world_resources.a"),
                str(split_sdk / "world/lib/libnova_world.a"),
                str(split_sdk / "resources/ship/lib/libnova_resources.a"),
                str(split_sdk / "runtime/lib/libnova_runtime.a"),
            ]) + "\n", encoding="utf-8")
            pkgs_ship = platform_ios._packages(split_sdk, bdir_ship, manifest, development=False)
            self.assertIn("resources/ship/lib/libnova_resources.a", pkgs_ship)
            self.assertIn("resources/ship/lib/libnova_world_resources.a", pkgs_ship)
            self.assertNotIn("resources/lib/libnova_resources.a", pkgs_ship)

            # Unstripped resources in packages.txt MUST be rejected for Shipping when resources/ship exists
            bdir_bad = root / "build-ship-unstripped"
            bdir_bad.mkdir()
            (bdir_bad / "packages.txt").write_text("\n".join([
                lang_id,
                str(split_sdk / "graphics/metal/ship/lib/libnova_graphics.a"),
                str(split_sdk / "language/lib/libnova_language.a"),
                str(split_sdk / "ship/lib/libnova_halo.a"),
                str(split_sdk / "resources/lib/libnova_world_resources.a"),
                str(split_sdk / "world/lib/libnova_world.a"),
                str(split_sdk / "resources/lib/libnova_resources.a"),
                str(split_sdk / "runtime/lib/libnova_runtime.a"),
            ]) + "\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "outside the selected iOS SDK"):
                platform_ios._packages(split_sdk, bdir_bad, manifest, development=False)

            # Development build on split SDK MUST use unstripped resources
            bdir_dev = root / "build-dev"
            bdir_dev.mkdir()
            (bdir_dev / "packages.txt").write_text("\n".join([
                lang_id,
                str(split_sdk / "graphics/metal/dev/lib/libnova_graphics.a"),
                str(split_sdk / "language/lib/libnova_language.a"),
                str(split_sdk / "ship/lib/libnova_halo.a"),
                str(split_sdk / "resources/lib/libnova_world_resources.a"),
                str(split_sdk / "world/lib/libnova_world.a"),
                str(split_sdk / "resources/lib/libnova_resources.a"),
                str(split_sdk / "runtime/lib/libnova_runtime.a"),
            ]) + "\n", encoding="utf-8")
            pkgs_dev = platform_ios._packages(split_sdk, bdir_dev, manifest, development=True)
            self.assertIn("resources/lib/libnova_resources.a", pkgs_dev)
            self.assertNotIn("resources/ship/lib/libnova_resources.a", pkgs_dev)

            # 2. Legacy SDK WITHOUT resources/ship: Shipping falls back cleanly to sdk/resources
            legacy_out = root / "legacy-sdk"
            legacy_sdk = legacy_out / "sdk"
            legacy_lang_id = _populate_fake_sdk(legacy_sdk, include_resources_ship=False)
            legacy_files = bs.inventory_sdk(legacy_sdk)
            legacy_manifest_bytes = bs._canonical_json_bytes(legacy_files)
            (legacy_out / "sdk.json").write_bytes(legacy_manifest_bytes)
            legacy_pin = _sha(legacy_manifest_bytes)

            verified_legacy = bs.verify_sdk_package(legacy_out, legacy_pin)
            self.assertEqual(verified_legacy["status"], "PASSED_OFFLINE_ONLY")
            self.assertFalse(verified_legacy["resourcesShip"])
            with self.assertRaises(bs.IosSdkValidationError):
                bs.verify_sdk_package(legacy_out, legacy_pin, require_resources_ship=True)

            self.assertEqual(
                platform_ios.resolve_resources_root(legacy_sdk, development=False),
                legacy_sdk / "resources",
            )
            bdir_legacy = root / "build-legacy-ship"
            bdir_legacy.mkdir()
            (bdir_legacy / "packages.txt").write_text("\n".join([
                legacy_lang_id,
                str(legacy_sdk / "graphics/metal/ship/lib/libnova_graphics.a"),
                str(legacy_sdk / "language/lib/libnova_language.a"),
                str(legacy_sdk / "ship/lib/libnova_halo.a"),
                str(legacy_sdk / "resources/lib/libnova_world_resources.a"),
                str(legacy_sdk / "world/lib/libnova_world.a"),
                str(legacy_sdk / "resources/lib/libnova_resources.a"),
                str(legacy_sdk / "runtime/lib/libnova_runtime.a"),
            ]) + "\n", encoding="utf-8")
            pkgs_legacy = platform_ios._packages(legacy_sdk, bdir_legacy, {"buildId": legacy_lang_id}, development=False)
            self.assertIn("resources/lib/libnova_resources.a", pkgs_legacy)

            # 3. Partial/corrupt resources/ship MUST fail closed on Shipping
            partial_sdk = root / "partial-sdk/sdk"
            _populate_fake_sdk(
                partial_sdk,
                include_resources_ship=True,
                omit_files={"resources/ship/lib/libnova_world_resources.a"},
            )
            with self.assertRaisesRegex(ValueError, "incomplete shipping resources SDK"):
                platform_ios.resolve_resources_root(partial_sdk, development=False)
            with self.assertRaises(bs.IosSdkValidationError):
                bs.verify_installed_sdk(partial_sdk)

    def test_verify_sdk_package_tamper_and_restore(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "ios-sdk-tamper"
            w, r, _ = _make_mock_macos_env()
            res = bs.build_ios_sdk(
                out=out, host_platform="darwin", host_arch="arm64",
                runner=r, which=w, check_sdk_exists=False,
            )
            pin = res["sdkPin"]
            target_archive = out / "sdk/graphics/metal/ship/lib/libnova_graphics.a"
            original = target_archive.read_bytes()

            # Wrong pin rejected
            with self.assertRaises(bs.IosSdkValidationError):
                bs.verify_sdk_package(out, "0" * 64)

            # Tampered archive rejected
            target_archive.write_bytes(original + b"TAMPER")
            with self.assertRaises(bs.IosSdkValidationError):
                bs.verify_sdk_package(out, pin)

            # Restored archive passes cleanly
            target_archive.write_bytes(original)
            restored = bs.verify_sdk_package(out, pin)
            self.assertEqual(restored["status"], "PASSED_OFFLINE_ONLY")

            # Duplicate key in sdk.json rejected
            sdk_json = out / "sdk.json"
            orig_json = sdk_json.read_bytes()
            dup = b'{"a":"' + (b"1" * 64) + b'","a":"' + (b"1" * 64) + b'"}\n'
            sdk_json.write_bytes(dup)
            with self.assertRaises(bs.IosSdkValidationError):
                bs.verify_sdk_package(out, _sha(dup))
            # Non-finite JSON constant (NaN) rejected
            nan_json = b'{"bad":NaN}\n'
            sdk_json.write_bytes(nan_json)
            with self.assertRaises(bs.IosSdkValidationError):
                bs.verify_sdk_package(out, _sha(nan_json))
            sdk_json.write_bytes(orig_json)
            self.assertEqual(bs.verify_sdk_package(out, pin)["status"], "PASSED_OFFLINE_ONLY")

            # Embedded .framework directory inside sdk/ rejected
            fw_dir = out / "sdk/runtime/lib/Bad.framework"
            fw_dir.mkdir(parents=True)
            with self.assertRaises(bs.IosSdkValidationError):
                bs.inventory_sdk(out / "sdk")
            fw_dir.rmdir()
            self.assertEqual(bs.verify_sdk_package(out, pin)["status"], "PASSED_OFFLINE_ONLY")

    def test_rejects_reparse_junction_or_symlink(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            real_dir = root / "real"
            real_dir.mkdir()
            link_dir = root / "linked"
            created = False
            if sys.platform == "win32":
                proc = subprocess.run(
                    ["cmd", "/c", "mklink", "/J", str(link_dir), str(real_dir)],
                    capture_output=True, text=True, check=False,
                )
                created = proc.returncode == 0
            else:
                os.symlink(real_dir, link_dir)
                created = True
            self.assertTrue(created, "failed to create test junction/symlink")
            try:
                with self.assertRaises(bs.IosSdkValidationError):
                    bs.build_ios_sdk(
                        out=link_dir / "nested-out",
                        host_platform="darwin", host_arch="arm64",
                    )
                with self.assertRaises(bs.IosSdkValidationError):
                    bs.verify_sdk_package(link_dir, "a" * 64)
            finally:
                if link_dir.exists() or os.path.lexists(link_dir):
                    if sys.platform == "win32":
                        os.rmdir(link_dir)
                    else:
                        link_dir.unlink()

    def test_cli_plan_only_verify_only_and_fail_closed_build(self):
        script = _HERE / "build_sdk.py"

        # --plan-only works offline on Windows/Linux and reports honest MAC-HANDOFF-REQUIRED status
        plan_proc = subprocess.run(
            [sys.executable, "-B", str(script), "--plan-only"],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(plan_proc.returncode, 0, plan_proc.stderr)
        plan = json.loads(plan_proc.stdout)
        self.assertEqual(plan["schema"], "nova.platform.ios.sdk_plan.v1")
        self.assertEqual(plan["minimumOS"], "15.0")
        self.assertEqual(len(plan["steps"]), 9)
        if sys.platform != "darwin":
            self.assertIn(bs.MAC_HANDOFF_TAG, plan["status"])

        # Real build CLI fails closed on non-macOS with MAC-HANDOFF-REQUIRED
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "cli-build"
            if sys.platform != "darwin":
                proc = subprocess.run(
                    [sys.executable, "-B", str(script), "--out", str(out)],
                    capture_output=True, text=True, check=False,
                )
                self.assertEqual(proc.returncode, 1)
                self.assertIn(bs.MAC_HANDOFF_TAG, proc.stderr)
                self.assertFalse(out.exists())

            # --verify-only CLI verifies a pinned SDK cleanly and rejects bad pin
            w, r, _ = _make_mock_macos_env()
            built = bs.build_ios_sdk(
                out=out, host_platform="darwin", host_arch="arm64",
                runner=r, which=w, check_sdk_exists=False,
            )
            ok = subprocess.run(
                [sys.executable, "-B", str(script), "--verify-only", str(out), "--pin", built["sdkPin"]],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(ok.returncode, 0, ok.stderr)
            self.assertEqual(json.loads(ok.stdout)["status"], "PASSED_OFFLINE_ONLY")

            bad = subprocess.run(
                [sys.executable, "-B", str(script), "--verify-only", str(out), "--pin", "f" * 64],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(bad.returncode, 1)


if __name__ == "__main__":
    unittest.main()
