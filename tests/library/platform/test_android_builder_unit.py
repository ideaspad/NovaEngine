"""Offline unit and negative tests for Android target support in nova_builder.

Covers platform.py and platform_android.py without requiring an Android NDK,
Android SDK, JDK, or .NET toolchain on the host:
  - export/build/CLI argument validation and Android kit template isolation
  - GLES3 vs Vulkan backend separation (tools, CMake args, archives, ELF NEEDED
    libraries, AndroidManifest.xml hardware feature selection, buildId identity)
  - platform._linked_image & _deployment checks (APK buildId/delivery embedding,
    shipping sources.json rejection, native no-VM vs managed CoreCLR enforcement,
    and per-asset SHA-256 digest verification)
  - relocated Android kit export -> build -> verify and input-drift rejection
"""
from __future__ import annotations

import contextlib
import hashlib
import io
import json
from pathlib import Path
import shutil
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

_ROOT = Path(__file__).resolve().parents[3]
_BUILDER = _ROOT / "tools/project_builder"
if str(_BUILDER) not in sys.path:
    sys.path.insert(0, str(_BUILDER))

from nova_builder import platform, platform_android


def _sha_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _write_json(path: Path, value: object) -> str:
    path.parent.mkdir(parents=True, exist_ok=True)
    data = json.dumps(value, sort_keys=True, separators=(",", ":")).encode("utf-8")
    path.write_bytes(data)
    return _sha_bytes(data)


def _cook_content(folder: Path, variant: bytes, *, target: str = "android",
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


def _make_android_sdk_tree(root: Path, *, lang_platform: str = "android",
                           call_convention: str = "cdecl", abi_version: int = 1,
                           lang_build_id: str = "a" * 64) -> tuple[Path, str]:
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
        "graphics/gles3/dev/lib/libnova_graphics.a",
        "graphics/gles3/ship/lib/libnova_graphics.a",
        "graphics/vulkan/dev/lib/libnova_graphics.a",
        "graphics/vulkan/ship/lib/libnova_graphics.a",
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


def _make_fake_toolchains(root: Path) -> dict[str, Path]:
    tools_root = root / "toolchains"
    ndk = tools_root / "ndk"
    toolchain_cmake = ndk / "build/cmake/android.toolchain.cmake"
    toolchain_cmake.parent.mkdir(parents=True, exist_ok=True)
    toolchain_cmake.write_text("# fake android toolchain\n", encoding="utf-8")

    ndk_bin = platform_android._ndk_bin(ndk)
    ndk_bin.mkdir(parents=True, exist_ok=True)
    for tool in ("llvm-readelf.exe", "llvm-readelf", "llvm-nm.exe", "llvm-nm"):
        (ndk_bin / tool).write_bytes(b"stub-" + tool.encode("ascii"))

    android_sdk = tools_root / "android-sdk"
    for ver in ("34.0.0", "35.0.0"):
        bt = android_sdk / "build-tools" / ver
        bt.mkdir(parents=True, exist_ok=True)
        for name in ("aapt2.exe", "aapt2", "zipalign.exe", "zipalign", "apksigner.bat", "apksigner"):
            (bt / name).write_bytes(f"stub-{ver}-{name}".encode("ascii"))
    for api in ("android-34", "android-35"):
        jar = android_sdk / "platforms" / api / "android.jar"
        jar.parent.mkdir(parents=True, exist_ok=True)
        jar.write_bytes(f"jar-{api}".encode("ascii"))

    java = tools_root / "jdk"
    (java / "bin").mkdir(parents=True, exist_ok=True)
    for name in ("keytool.exe", "keytool"):
        (java / "bin" / name).write_bytes(b"stub-keytool")

    dotnet_dir = tools_root / "dotnet"
    dotnet_dir.mkdir(parents=True, exist_ok=True)
    dotnet = dotnet_dir / ("dotnet.exe" if sys.platform == "win32" else "dotnet")
    dotnet.write_bytes(b"stub-dotnet")

    nuget = tools_root / "nuget-cache"
    nuget.mkdir(parents=True, exist_ok=True)

    host_bin = tools_root / "host-bin"
    host_bin.mkdir(parents=True, exist_ok=True)
    cmake = host_bin / ("cmake.exe" if sys.platform == "win32" else "cmake")
    ninja = host_bin / ("ninja.exe" if sys.platform == "win32" else "ninja")
    cmake.write_bytes(b"stub-cmake")
    ninja.write_bytes(b"stub-ninja")

    return dict(
        ndk=ndk,
        android_sdk=android_sdk,
        java=java,
        dotnet=dotnet,
        nuget_cache=nuget,
        cmake=cmake,
        ninja=ninja,
    )


def _make_project(folder: Path) -> Path:
    folder.mkdir(parents=True, exist_ok=True)
    for name in ("project.h", "project.cpp", "native.cpp", "Game.cs"):
        (folder / name).write_text(f"// {name}\n", encoding="utf-8")
    return folder


def _arm64_host(build_id: str, base_pin: str, alt_pin: str) -> bytes:
    header = bytearray(64)
    header[:7] = b"\x7fELF\x02\x01\x01"
    header[16:20] = b"\x03\x00\xb7\x00"  # ET_DYN, EM_AARCH64
    return bytes(header) + f" {build_id} {base_pin} {alt_pin}".encode("ascii")


def _build_android_deployment(
    root: Path,
    name: str,
    *,
    backend: str = "gles3",
    profile: str = "development",
    language: str = "native",
    host_payload: bytes | None = None,
    extra_apk_entries: dict[str, bytes] | None = None,
    omit_apk_entries: set[str] | None = None,
    override_apk_entries: dict[str, bytes] | None = None,
    include_apk: bool = True,
) -> tuple[Path, Path, dict, str]:
    pkg = root / name
    app = pkg / "app"
    p_dir, q_dir = app / "p", app / "q"
    base_pin = _cook_content(p_dir, b"ALPHA", target="android", profile=profile)
    alt_pin = _cook_content(q_dir, b"BETA", target="android", profile=profile)
    content = platform._pair(p_dir, base_pin, q_dir, alt_pin, "android", profile)

    lang_build_id = "d" * 64
    inputs = dict(
        target="android",
        language=language,
        profile=profile,
        abi=1 if profile == "development" else 3,
        kit="e" * 64,
        languageBuildId=lang_build_id,
        sdkSha256="f" * 64,
        tools=dict(backend=backend),
        project={},
        sources={},
        content=content,
    )
    build_id = _sha_bytes(platform._canonical(inputs))

    if include_apk:
        omit = set(omit_apk_entries or ())
        overrides = dict(override_apk_entries or {})
        default_host = _arm64_host(build_id, base_pin, alt_pin)
        entries: dict[str, bytes] = {
            "lib/arm64-v8a/libnova_android_host.so": default_host if host_payload is None else host_payload,
        }
        if language == "managed":
            entries["lib/arm64-v8a/libcoreclr.so"] = b"\x7fELF-coreclr"
            entries["assemblies/Game.dll"] = b"MZ-managed-game"
        for slot in ("p", "q"):
            for fname in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack"):
                entries[f"assets/{slot}/{fname}"] = (app / slot / fname).read_bytes()
        entries.update(overrides)
        if extra_apk_entries:
            entries.update(extra_apk_entries)
        for key in omit:
            entries.pop(key, None)

        apk_path = app / "NovaGame.apk"
        with zipfile.ZipFile(apk_path, "w", compression=zipfile.ZIP_STORED) as zf:
            for arcname, raw in sorted(entries.items()):
                zf.writestr(arcname, raw)

    receipt = dict(
        schema="nova.platform.app.v1",
        target="android",
        language=language,
        profile=profile,
        backend=backend,
        entry="NovaGame.apk",
        linked=True,
        buildId=build_id,
        sdkBuildId=lang_build_id,
        languageBuildId=lang_build_id,
        content=content,
        inputs=inputs,
        files=platform._files(app),
        archives={},
        map="native/nova_android_host.map",
        mapSha256="1" * 64,
    )
    receipt_pin = _write_json(pkg / "receipt.json", receipt)
    return pkg, app, receipt, receipt_pin


def _sample_readelf(needed: list[str], *, arch: str = "AArch64") -> str:
    lines = [
        "ELF Header:",
        f"  Machine:                           {arch}",
        "Dynamic section:",
    ]
    for lib in needed:
        lines.append(f"  0x0000000000000001 (NEEDED)             Shared library: [{lib}]")
    return "\n".join(lines) + "\n"


def _sample_nm(symbols: list[str]) -> str:
    return "\n".join(f"0000000000001000 T {sym}" for sym in symbols) + "\n"


_REQUIRED_EXPORTS = [
    "NovaAndroidStart",
    "NovaAndroidState",
    "NovaAndroidInput",
    "NovaAndroidTick",
    "NovaAndroidStop",
]


class AndroidExportAndArgumentValidationTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_export_android_bundles_only_android_templates_and_metadata(self):
        sdk, sdk_pin = _make_android_sdk_tree(self.root)
        kit = self.root / "kit-android"
        result = platform.export(sdk=sdk, sdk_pin=sdk_pin, target="android", out=kit)
        self.assertEqual(result["target"], "android")
        meta = platform._read(kit / "kit.json", result["kit"])
        self.assertEqual(meta["schema"], "nova.platform.kit.v1")
        self.assertEqual(meta["target"], "android")
        self.assertEqual(meta["sdkSha256"], sdk_pin)
        self.assertEqual(meta["languageBuildId"], "a" * 64)

        file_keys = set(meta["files"])
        for expected in (
            "nova_platform.py",
            "nova_builder/__init__.py",
            "nova_builder/platform.py",
            "nova_builder/platform_android.py",
            "nova_builder/cmake_work.py",
            "src/android/host.cpp",
            "src/android/native_activity.cpp",
            "src/android/CMakeLists.txt",
            "src/android/AndroidManifest.xml",
            "src/managed/NovaAndroid.csproj",
            "src/managed/MainActivity.cs",
            "src/shared/application.cpp",
            "sdk/language/share/NovaLanguage/manifest.json",
        ):
            self.assertIn(expected, file_keys)
        for forbidden in (
            "nova_builder/platform_windows.py",
            "nova_builder/platform_web.py",
            "src/windows/main.cpp",
            "src/web/host.cpp",
            "src/coreclr/coreclr_launcher.cpp",
        ):
            self.assertNotIn(forbidden, file_keys)

    def test_export_rejects_bad_pin_and_mismatched_language_manifest(self):
        sdk, sdk_pin = _make_android_sdk_tree(self.root / "bad-pin")
        with self.assertRaisesRegex(ValueError, "digest mismatch"):
            platform.export(sdk=sdk, sdk_pin="0" * 64, target="android", out=self.root / "out-bad-pin")

        cases = [
            ("wrong-platform", dict(lang_platform="windows")),
            ("wrong-cc", dict(call_convention="stdcall")),
            ("wrong-abi", dict(abi_version=2)),
            ("bad-build-id", dict(lang_build_id="not-a-sha256")),
        ]
        for label, kwargs in cases:
            case_root = self.root / label
            case_sdk, case_pin = _make_android_sdk_tree(case_root, **kwargs)
            with self.subTest(label=label), self.assertRaisesRegex(ValueError, "wrong language SDK"):
                platform.export(sdk=case_sdk, sdk_pin=case_pin, target="android", out=case_root / "kit")

    def test_build_argument_validation_for_android_required_tools_and_backend(self):
        sdk, sdk_pin = _make_android_sdk_tree(self.root / "sdk-src")
        kit = self.root / "kit"
        exported = platform.export(sdk=sdk, sdk_pin=sdk_pin, target="android", out=kit)
        project = _make_project(self.root / "project")
        p_dir, q_dir = self.root / "p", self.root / "q"
        base_pin = _cook_content(p_dir, b"P", target="android", profile="development")
        alt_pin = _cook_content(q_dir, b"Q", target="android", profile="development")
        tools = _make_fake_toolchains(self.root)

        base_kwargs = dict(
            kit_pin=exported["kit"],
            project=project,
            base=p_dir,
            base_pin=base_pin,
            alternate=q_dir,
            alternate_pin=alt_pin,
            language="native",
            profile="development",
            jobs=2,
            ndk=tools["ndk"],
            android_sdk=tools["android_sdk"],
            java=tools["java"],
            backend="gles3",
        )

        with patch.object(platform, "_HERE", kit):
            # Missing each required Android native tool
            for missing in ("ndk", "android_sdk", "java"):
                kwargs = dict(base_kwargs)
                kwargs.pop(missing)
                expected_flag = "--" + missing.replace("_", "-")
                with self.subTest(missing=missing), self.assertRaisesRegex(ValueError, f"missing {expected_flag}"):
                    platform.build(out=self.root / f"out-miss-{missing}", **kwargs)

            # Managed Android requires --dotnet in addition to ndk/android_sdk/java
            managed_kwargs = dict(base_kwargs, language="managed")
            with self.assertRaisesRegex(ValueError, "missing --dotnet"):
                platform.build(out=self.root / "out-miss-dotnet", **managed_kwargs)

            # Unsupported Android backends
            for bad_backend in ("d3d12", "webgl2", "metal", "gles2", "VULKAN"):
                with self.subTest(bad_backend=bad_backend), \
                        self.assertRaisesRegex(ValueError, "unsupported Android backend"):
                    platform.build(out=self.root / f"out-bad-{bad_backend}", **(base_kwargs | dict(backend=bad_backend)))

            # Invalid language / profile / jobs
            for key, bad_val in (("language", "rust"), ("profile", "release"), ("jobs", 0), ("jobs", -1)):
                with self.subTest(key=key, bad_val=bad_val), \
                        self.assertRaisesRegex(ValueError, "invalid application options"):
                    platform.build(out=self.root / f"out-opt-{key}-{bad_val}", **(base_kwargs | {key: bad_val}))

            # Non-existent NDK / nuget_cache path fails strict resolution
            with self.assertRaises(FileNotFoundError):
                platform.build(out=self.root / "out-no-ndk", **(base_kwargs | dict(ndk=self.root / "missing-ndk")))
            with self.assertRaises(FileNotFoundError):
                platform.build(
                    out=self.root / "out-no-nuget",
                    **(base_kwargs | dict(nuget_cache=self.root / "missing-nuget")),
                )

            # Wrong project file set
            bad_proj = self.root / "bad-project"
            bad_proj.mkdir()
            (bad_proj / "native.cpp").write_text("// only one\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "expected project files"):
                platform.build(out=self.root / "out-bad-proj", **(base_kwargs | dict(project=bad_proj)))

            # Cross-target content (windows content fed into android kit)
            win_p, win_q = self.root / "win_p", self.root / "win_q"
            win_p_pin = _cook_content(win_p, b"WP", target="windows", profile="development")
            win_q_pin = _cook_content(win_q, b"WQ", target="windows", profile="development")
            with self.assertRaisesRegex(ValueError, "wrong content target"):
                platform.build(
                    out=self.root / "out-win-content",
                    **(base_kwargs | dict(base=win_p, base_pin=win_p_pin, alternate=win_q, alternate_pin=win_q_pin)),
                )

    def test_cli_main_export_and_build_argument_parsing(self):
        sdk, sdk_pin = _make_android_sdk_tree(self.root / "cli-sdk")
        kit = self.root / "cli-kit"
        stdout, stderr = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
            rc = platform.main([
                "export", "--target", "android",
                "--sdk", str(sdk), "--sdk-pin", sdk_pin, "--out", str(kit),
            ])
        self.assertEqual(rc, 0, stderr.getvalue())
        exported = json.loads(stdout.getvalue())
        self.assertEqual(exported["target"], "android")

        # Bad --backend rejected by argparse choices
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as cm:
            platform.main([
                "build", "--kit-pin", exported["kit"], "--project", str(self.root),
                "--base", str(self.root), "--base-pin", "0" * 64,
                "--alternate", str(self.root), "--alternate-pin", "1" * 64,
                "--profile", "shipping", "--language", "native",
                "--backend", "unknown", "--out", str(self.root / "out"),
            ])
        self.assertEqual(cm.exception.code, 2)

        # Metal is a valid iOS choice, but must fail for the installed Android kit.
        stderr_buf = io.StringIO()
        with patch.object(platform, "_HERE", kit), contextlib.redirect_stderr(stderr_buf):
            rc = platform.main([
                "build", "--kit-pin", exported["kit"], "--project", str(self.root),
                "--base", str(self.root), "--base-pin", "0" * 64,
                "--alternate", str(self.root), "--alternate-pin", "1" * 64,
                "--profile", "shipping", "--language", "native",
                "--backend", "metal", "--out", str(self.root / "out"),
            ])
        self.assertEqual(rc, 1)
        self.assertIn("unsupported Android backend metal", json.loads(stderr_buf.getvalue())["error"])

        # Valid --backend vulkan passes parser, reaches build() and returns structured JSON error on missing --ndk
        stderr_buf = io.StringIO()
        with patch.object(platform, "_HERE", kit), contextlib.redirect_stderr(stderr_buf):
            rc = platform.main([
                "build", "--kit-pin", exported["kit"], "--project", str(self.root),
                "--base", str(self.root), "--base-pin", "0" * 64,
                "--alternate", str(self.root), "--alternate-pin", "1" * 64,
                "--profile", "shipping", "--language", "native",
                "--application-id", "com.example.game", "--backend", "vulkan", "--out", str(self.root / "out"),
            ])
        self.assertEqual(rc, 1)
        err = json.loads(stderr_buf.getvalue())
        self.assertEqual(err["operation"], "build")
        self.assertIn("missing --ndk", err["error"])

    def test_platform_tools_android_records_backend_and_latest_build_tools(self):
        tools = _make_fake_toolchains(self.root)

        def fake_which(name: str) -> str | None:
            return {"cmake": str(tools["cmake"]), "ninja": str(tools["ninja"])}.get(name)

        with patch.object(shutil, "which", side_effect=fake_which):
            gles_info = platform._tools(
                "android", False,
                dict(ndk=tools["ndk"], android_sdk=tools["android_sdk"], backend="gles3"),
            )
            vk_info = platform._tools(
                "android", False,
                dict(ndk=tools["ndk"], android_sdk=tools["android_sdk"], backend="vulkan"),
            )
        self.assertEqual(gles_info["backend"], "gles3")
        self.assertEqual(vk_info["backend"], "vulkan")
        self.assertEqual(gles_info["ndkToolchain"], vk_info["ndkToolchain"])
        # Must select latest build-tools version (35.0.0 over 34.0.0)
        aapt2_name = "aapt2.exe" if sys.platform == "win32" else "aapt2"
        expected_aapt2 = _sha_bytes((tools["android_sdk"] / "build-tools/35.0.0" / aapt2_name).read_bytes())
        self.assertEqual(gles_info["aapt2"], expected_aapt2)
        self.assertNotEqual(gles_info, vk_info)

        # Empty build-tools directory must fail
        empty_sdk = self.root / "empty-android-sdk"
        (empty_sdk / "build-tools").mkdir(parents=True)
        with patch.object(shutil, "which", side_effect=fake_which), \
                self.assertRaisesRegex(ValueError, "missing Android build-tools"):
            platform._tools("android", False, dict(ndk=tools["ndk"], android_sdk=empty_sdk, backend="gles3"))


class AndroidBackendSeparationUnitTests(unittest.TestCase):
    def test_application_id_defaults_and_unsafe_values(self):
        self.assertEqual(platform_android.application_id("native"), "org.novaengine.library.nativeapp")
        self.assertEqual(platform_android.application_id("managed"), "org.novaengine.library")
        for value in ("", "game", "com.1app", "com..game", ".com.app", "com.game.", "com.x-y", "com.x\n",
                      'com.app" other="x', "com.app;Other=true", "org." + "x" * 220, True):
            with self.subTest(value=value), self.assertRaisesRegex(ValueError, "application ID"):
                platform_android.application_id("native", value)
            with self.assertRaisesRegex(ValueError, "application ID"):
                platform_android._managed_manifest("gles3", value)

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_platform_android_build_rejects_invalid_flags_and_inputs(self):
        sdk, _ = _make_android_sdk_tree(self.root / "sdk-val")
        tools = _make_fake_toolchains(self.root)
        work = self.root / "work"
        out = self.root / "out"
        src = self.root / "src"
        for d in (work, out, src):
            d.mkdir()
        valid_id = "9" * 64
        base = dict(
            source=src,
            sdk=sdk,
            work=work,
            output=out,
            managed=False,
            development=True,
            build_id=valid_id,
            options=dict(ndk=tools["ndk"], android_sdk=tools["android_sdk"], java=tools["java"], jobs=2, backend="gles3"),
        )

        # Non-bool flags
        for bad in (dict(managed=1), dict(development="yes")):
            with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "invalid Android build flags"):
                platform_android.build(**(base | bad))

        # Invalid buildId formats
        for bad_id in ("", "A" * 64, "9" * 63, "9" * 65, "g" * 64):
            with self.subTest(bad_id=bad_id), self.assertRaisesRegex(ValueError, "invalid buildId"):
                platform_android.build(**(base | dict(build_id=bad_id)))

        # Unsupported backend
        with self.assertRaisesRegex(ValueError, "unsupported Android backend"):
            platform_android.build(**(base | dict(options=base["options"] | dict(backend="metal"))))

        # Missing android.toolchain.cmake
        bad_ndk = self.root / "no-toolchain-ndk"
        bad_ndk.mkdir()
        with self.assertRaisesRegex(ValueError, "missing android.toolchain.cmake"):
            platform_android.build(**(base | dict(options=base["options"] | dict(ndk=bad_ndk))))

        # Incompatible language manifest
        bad_sdk, _ = _make_android_sdk_tree(self.root / "web-sdk", lang_platform="web")
        with self.assertRaisesRegex(ValueError, "incompatible Android language SDK"):
            platform_android.build(**(base | dict(sdk=bad_sdk)))

    def test_packages_enforces_backend_and_profile_archive_separation(self):
        sdk, _ = _make_android_sdk_tree(self.root)
        manifest = {"buildId": "a" * 64}

        for backend in ("gles3", "vulkan"):
            for development in (True, False):
                profile = "dev" if development else "ship"
                build_dir = self.root / f"build_{backend}_{profile}"
                build_dir.mkdir()
                ordered = [
                    sdk / f"graphics/{backend}/{profile}/lib/libnova_graphics.a",
                    sdk / "language/lib/libnova_language.a",
                    sdk / "ship/lib/libnova_halo.a",
                    sdk / "resources/lib/libnova_world_resources.a",
                    sdk / "world/lib/libnova_world.a",
                    sdk / "resources/lib/libnova_resources.a",
                    sdk / "runtime/lib/libnova_runtime.a",
                ]
                (build_dir / "packages.txt").write_text(
                    "\n".join([manifest["buildId"], *(str(p) for p in ordered)]) + "\n",
                    encoding="utf-8",
                )
                with self.subTest(backend=backend, profile=profile):
                    archives = platform_android._packages(sdk, build_dir, manifest, backend, development)
                    self.assertEqual(len(archives), 7)
                    self.assertIn(f"graphics/{backend}/{profile}/lib/libnova_graphics.a", archives)
                    other_backend = "vulkan" if backend == "gles3" else "gles3"
                    self.assertNotIn(f"graphics/{other_backend}/{profile}/lib/libnova_graphics.a", archives)

                    # Cross-backend archive must be rejected
                    with self.assertRaisesRegex(ValueError, "link inputs outside"):
                        platform_android._packages(sdk, build_dir, manifest, other_backend, development)

                    # Cross-profile archive must be rejected
                    with self.assertRaisesRegex(ValueError, "link inputs outside"):
                        platform_android._packages(sdk, build_dir, manifest, backend, not development)

                    # Wrong manifest buildId must be rejected
                    with self.assertRaisesRegex(ValueError, "link inputs outside"):
                        platform_android._packages(sdk, build_dir, {"buildId": "0" * 64}, backend, development)

                    # A generic Language kit must not link a stray legacy archive.
                    generic = dict(manifest, functions={"Api": {"batch": ["Status"]}}, descriptionVersion=1)
                    with self.assertRaisesRegex(ValueError, "link inputs outside"):
                        platform_android._packages(sdk, build_dir, generic, backend, development)
                    (build_dir / "packages.txt").write_text(
                        "\n".join([generic["buildId"], *(str(p) for p in ordered if p.name != "libnova_halo.a")]),
                        encoding="utf-8",
                    )
                    without_halo = platform_android._packages(sdk, build_dir, generic, backend, development)
                    self.assertEqual(archives.keys() - {"ship/lib/libnova_halo.a"}, without_halo.keys())
                    with self.assertRaisesRegex(ValueError, "link inputs outside"):
                        platform_android._packages(sdk, build_dir, manifest, backend, development)

    def test_check_elf_enforces_gles3_vs_vulkan_separation_and_abi_exports(self):
        so = self.root / "libnova_android_host.so"
        so.write_bytes(b"\x7fELF-fake-aarch64")
        work = self.root / "work"
        work.mkdir()
        readelf = self.root / "llvm-readelf"
        nm = self.root / "llvm-nm"

        def run_check(backend: str, needed: list[str], *, arch: str = "AArch64",
                      exports: list[str] = _REQUIRED_EXPORTS) -> dict:
            def fake_invoke(_w, _e, label, _cmd, cwd=None):
                if label == "elf-dynamic":
                    return _sample_readelf(needed, arch=arch)
                if label == "elf-exports":
                    return _sample_nm(exports)
                raise AssertionError(f"unexpected label {label}")

            with patch.object(platform_android, "_invoke", side_effect=fake_invoke):
                return platform_android._check_elf(readelf, nm, so, backend, work, {})

        # Valid GLES3
        gles_info = run_check("gles3", ["libandroid.so", "liblog.so", "libGLESv3.so", "libEGL.so", "libc.so"])
        self.assertEqual(gles_info["soSha256"], _sha_bytes(so.read_bytes()))
        self.assertIn("libGLESv3.so", gles_info["needed"])
        self.assertNotIn("libvulkan.so", gles_info["needed"])

        # Valid Vulkan
        vk_info = run_check("vulkan", ["libandroid.so", "liblog.so", "libvulkan.so", "libc.so"])
        self.assertIn("libvulkan.so", vk_info["needed"])
        self.assertNotIn("libGLESv3.so", vk_info["needed"])
        self.assertNotIn("libEGL.so", vk_info["needed"])

        # Non-AArch64 architecture rejected
        with self.assertRaisesRegex(ValueError, "not an AArch64 ELF"):
            run_check("gles3", ["libandroid.so", "liblog.so", "libGLESv3.so", "libEGL.so"], arch="X86-64")

        # Missing base Android libs
        for base_lib in ("libandroid.so", "liblog.so"):
            libs = [x for x in ("libandroid.so", "liblog.so", "libvulkan.so") if x != base_lib]
            with self.subTest(missing_base=base_lib), self.assertRaisesRegex(ValueError, "missing Android libs"):
                run_check("vulkan", libs)

        # GLES3 linking libvulkan.so rejected
        with self.assertRaisesRegex(ValueError, "GLES3 build must not link libvulkan.so"):
            run_check("gles3", ["libandroid.so", "liblog.so", "libGLESv3.so", "libEGL.so", "libvulkan.so"])

        # GLES3 missing libGLESv3.so or libEGL.so rejected
        for missing_gles in ("libGLESv3.so", "libEGL.so"):
            libs = [x for x in ("libandroid.so", "liblog.so", "libGLESv3.so", "libEGL.so") if x != missing_gles]
            with self.subTest(missing_gles=missing_gles), \
                    self.assertRaisesRegex(ValueError, "GLES3 build must link"):
                run_check("gles3", libs)

        # Vulkan missing libvulkan.so rejected
        with self.assertRaisesRegex(ValueError, "Vulkan build must link libvulkan.so"):
            run_check("vulkan", ["libandroid.so", "liblog.so"])

        # Vulkan linking libGLESv3.so or libEGL.so rejected
        for forbidden_vk in ("libGLESv3.so", "libEGL.so"):
            with self.subTest(forbidden_vk=forbidden_vk), \
                    self.assertRaisesRegex(ValueError, "Vulkan build must not link GLES3/EGL"):
                run_check("vulkan", ["libandroid.so", "liblog.so", "libvulkan.so", forbidden_vk])

        # Missing any required exported symbol rejected
        for sym in _REQUIRED_EXPORTS:
            reduced = [s for s in _REQUIRED_EXPORTS if s != sym]
            with self.subTest(missing_sym=sym), self.assertRaisesRegex(ValueError, f"missing exported symbol {sym}"):
                run_check("vulkan", ["libandroid.so", "liblog.so", "libvulkan.so"], exports=reduced)

    def test_package_native_apk_manifest_feature_separation_and_sources_exclusion(self):
        tools = _make_fake_toolchains(self.root)
        real_manifest = (_ROOT / "templates/library/android/AndroidManifest.xml").read_text(encoding="utf-8")

        for backend in ("gles3", "vulkan"):
            case_root = self.root / f"重定位 SDK native_{backend}"
            source = case_root / "src"
            (source / "android").mkdir(parents=True)
            (source / "android/AndroidManifest.xml").write_text(real_manifest, encoding="utf-8")
            work = case_root / "work"
            output = case_root / "output"
            work.mkdir()
            # Development content includes sources.json on disk, which native APK packaging must exclude.
            _cook_content(output / "p", b"P1", target="android", profile="development")
            _cook_content(output / "q", b"Q1", target="android", profile="development")
            so_path = work / "libnova_android_host.so"
            so_path.write_bytes(b"\x7fELF-host-" + backend.encode("ascii"))

            calls: list[tuple[str, list[str]]] = []

            def fake_invoke(_w, _e, label, cmd, cwd=None):
                calls.append((label, list(cmd)))
                if label == "aapt2-link":
                    out_apk = Path(cmd[cmd.index("-o") + 1])
                    self.assertEqual(cwd, work / "native-apk")
                    self.assertEqual(cmd[cmd.index("-A") + 1], "assets")
                    assets_dir = cwd / cmd[cmd.index("-A") + 1]
                    with zipfile.ZipFile(out_apk, "w", compression=zipfile.ZIP_STORED) as zf:
                        zf.writestr("AndroidManifest.xml", Path(cmd[cmd.index("--manifest") + 1]).read_bytes())
                        for item in sorted(assets_dir.rglob("*")):
                            if item.is_file():
                                zf.write(item, "assets/" + item.relative_to(assets_dir).as_posix())
                elif label == "zipalign":
                    shutil.copyfile(Path(cmd[-2]), Path(cmd[-1]))
                elif label == "keystore":
                    Path(cmd[cmd.index("-keystore") + 1]).write_bytes(b"fake-keystore")
                elif label == "apksigner-sign":
                    shutil.copyfile(Path(cmd[-1]), Path(cmd[cmd.index("--out") + 1]))
                elif label == "apksigner-verify":
                    pass
                else:
                    raise AssertionError(f"unexpected label {label}")
                return "ok"

            app_id = "com.example.orchard" if backend == "vulkan" else None
            with self.subTest(backend=backend), patch.object(platform_android, "_invoke", side_effect=fake_invoke):
                apk = platform_android._package_native_apk(
                    source, work, output, so_path, backend, tools["android_sdk"], tools["java"], {},
                    app_id=app_id,
                )

            self.assertEqual(apk, output / "NovaGame.apk")
            self.assertEqual(
                [label for label, _ in calls],
                ["aapt2-link", "zipalign", "keystore", "apksigner-sign", "apksigner-verify"],
            )
            patched = (work / "native-apk/AndroidManifest.xml").read_text(encoding="utf-8")
            expected = app_id or "org.novaengine.library.nativeapp"
            self.assertIn(f'package="{expected}"', patched)
            self.assertEqual((source / "android/AndroidManifest.xml").read_text(encoding="utf-8"), real_manifest)
            if backend == "vulkan":
                self.assertIn('android.hardware.vulkan.version', patched)
                self.assertIn('0x401000', patched)
                self.assertNotIn("glEsVersion", patched)
            else:
                self.assertIn('android:glEsVersion="0x00030000"', patched)
                self.assertNotIn("android.hardware.vulkan.version", patched)

            with zipfile.ZipFile(apk, "r") as zf:
                names = set(zf.namelist())
                self.assertIn("lib/arm64-v8a/libnova_android_host.so", names)
                self.assertEqual(zf.read("lib/arm64-v8a/libnova_android_host.so"), so_path.read_bytes())
                self.assertFalse(any(n.endswith("sources.json") for n in names))
                for slot in ("p", "q"):
                    for fname in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack"):
                        self.assertIn(f"assets/{slot}/{fname}", names)

    def test_package_managed_apk_invokes_dotnet_and_selects_signed_apk(self):
        tools = _make_fake_toolchains(self.root)
        sdk, _ = _make_android_sdk_tree(self.root / "managed-sdk")
        helpers = ("Nova.UI.cs", "Nova.Vfx.cs", "Nova.Spatial.cs")
        for name in helpers:
            (sdk / "language/share/NovaLanguage" / name).write_text(f"// {name}\n", encoding="utf-8")
        source = self.root / "managed-src"
        (source / "managed").mkdir(parents=True)
        (source / "project").mkdir(parents=True)
        (source / "managed/NovaAndroid.csproj").write_text("<Project />\n", encoding="utf-8")
        (source / "managed/MainActivity.cs").write_text("// MainActivity\n", encoding="utf-8")
        (source / "project/Game.cs").write_text("// Game\n", encoding="utf-8")
        work = self.root / "托管 managed-work"
        output = self.root / "managed-output"
        work.mkdir()
        _cook_content(output / "p", b"MP", target="android", profile="development")
        _cook_content(output / "q", b"MQ", target="android", profile="development")
        so_path = work / "libnova_android_host.so"
        so_path.write_bytes(b"\x7fELF-managed-host")

        seen: list[tuple[str, list[str], dict]] = []
        build_dirs: list[Path] = []

        def fake_invoke(_w, env, label, cmd, cwd=None):
            seen.append((label, list(cmd), dict(env)))
            if label == "dotnet-publish":
                build_dirs.append(cwd)
                self.assertTrue((cwd / "NovaAndroid.csproj").is_file())
                for name in helpers:
                    self.assertEqual((cwd / "sdk" / name).read_text(encoding="utf-8"), f"// {name}\n")
                (cwd / "obj").mkdir()
                (cwd / "obj/project.assets.json").write_bytes(b"restore-evidence")
                publish = work / "managed-publish"
                (publish / "app-unsigned.apk").write_bytes(b"unsigned")
                (publish / "app-Signed.apk").write_bytes(b"signed-apk-bytes")
            elif label == "apksigner-verify":
                pass
            else:
                raise AssertionError(f"unexpected label {label}")
            return "ok"

        opts = dict(
            application_id="com.example.horizon",
            dotnet=tools["dotnet"],
            android_sdk=tools["android_sdk"],
            java=tools["java"],
            nuget_cache=tools["nuget_cache"],
        )
        with patch.object(platform_android, "_invoke", side_effect=fake_invoke):
            apk = platform_android._package_managed_apk(source, sdk, work, output, so_path, opts, {})

        self.assertEqual(apk.read_bytes(), b"signed-apk-bytes")
        self.assertEqual([label for label, _, _ in seen], ["dotnet-publish", "apksigner-verify"])
        dotnet_cmd, dotnet_env = seen[0][1], seen[0][2]
        self.assertIn("-t:SignAndroidPackage", dotnet_cmd)
        self.assertIn("-p:ApplicationId=com.example.horizon", dotnet_cmd)
        manifest = (work / "managed-app/AndroidManifest.xml").read_text(encoding="utf-8")
        self.assertIn('package="com.example.horizon"', manifest)
        self.assertIn(f"-p:NovaHostLibrary={so_path}", dotnet_cmd)
        self.assertEqual(dotnet_env.get("NUGET_PACKAGES"), str(tools["nuget_cache"]))
        self.assertFalse((work / "managed-assets/p/sources.json").exists())
        self.assertTrue((work / "managed-app/sdk/Nova.Language.g.cs").is_file())
        self.assertEqual((work / "managed-app/obj/project.assets.json").read_bytes(), b"restore-evidence")
        if sys.platform == "win32":
            self.assertTrue(str(build_dirs[0]).isascii())
            self.assertFalse(build_dirs[0].exists())

        # Empty publish directory must fail
        work2 = self.root / "托管 managed-work-empty"
        work2.mkdir()
        with patch.object(platform_android, "_invoke", return_value="ok"), \
                self.assertRaisesRegex(ValueError, "produced no APK"):
            platform_android._package_managed_apk(source, sdk, work2, output, so_path, opts, {})

        def ambiguous(_w, env, label, cmd, cwd=None):
            build_dirs.append(cwd)
            for name in ("one", "two"):
                (work3 / f"managed-publish/{name}-Signed.apk").write_bytes(b"apk")

        work3 = self.root / "托管 managed-work-ambiguous"
        work3.mkdir()
        with patch.object(platform_android, "_invoke", side_effect=ambiguous), \
                self.assertRaisesRegex(ValueError, "ambiguous APK"):
            platform_android._package_managed_apk(source, sdk, work3, output, so_path, opts, {})
        if sys.platform == "win32":
            self.assertFalse(build_dirs[-1].exists())

    def test_platform_android_build_orchestration_scrubs_env_and_passes_backend_flag(self):
        sdk, _ = _make_android_sdk_tree(self.root / "orch-sdk")
        tools = _make_fake_toolchains(self.root)
        real_manifest = (_ROOT / "templates/library/android/AndroidManifest.xml").read_text(encoding="utf-8")

        for backend, managed, development in (
            ("gles3", False, True),
            ("vulkan", False, False),
            ("vulkan", True, True),
        ):
            case = self.root / f"orch_{backend}_{managed}_{development}"
            source = case / "src"
            (source / "android").mkdir(parents=True)
            (source / "android/AndroidManifest.xml").write_text(real_manifest, encoding="utf-8")
            (source / "managed").mkdir(parents=True)
            (source / "managed/NovaAndroid.csproj").write_text("<Project />\n", encoding="utf-8")
            (source / "managed/MainActivity.cs").write_text("// MainActivity\n", encoding="utf-8")
            (source / "project").mkdir(parents=True)
            (source / "project/Game.cs").write_text("// Game\n", encoding="utf-8")
            work = case / "work"
            output = case / "output"
            work.mkdir()
            profile = "development" if development else "shipping"
            _cook_content(output / "p", b"OP", target="android", profile=profile)
            _cook_content(output / "q", b"OQ", target="android", profile=profile)

            captured_configure: dict[str, object] = {}
            prof_dir = "dev" if development else "ship"
            expected_archives = [
                sdk / f"graphics/{backend}/{prof_dir}/lib/libnova_graphics.a",
                sdk / "language/lib/libnova_language.a",
                sdk / "ship/lib/libnova_halo.a",
                sdk / "resources/lib/libnova_world_resources.a",
                sdk / "world/lib/libnova_world.a",
                sdk / "resources/lib/libnova_resources.a",
                sdk / "runtime/lib/libnova_runtime.a",
            ]

            def fake_invoke(_w, env, label, cmd, cwd=None):
                if label == "cmake-configure":
                    captured_configure["cmd"] = list(cmd)
                    captured_configure["env"] = dict(env)
                elif label == "cmake-build":
                    native_dir = work / "native"
                    (native_dir / "libnova_android_host.so").write_bytes(b"\x7fELF-compiled")
                    (native_dir / "nova_android_host.map").write_bytes(b"link-map")
                    (native_dir / "packages.txt").write_text(
                        "\n".join(["a" * 64, *(str(p) for p in expected_archives)]) + "\n",
                        encoding="utf-8",
                    )
                elif label == "elf-dynamic":
                    libs = (["libandroid.so", "liblog.so", "libvulkan.so"] if backend == "vulkan"
                            else ["libandroid.so", "liblog.so", "libGLESv3.so", "libEGL.so"])
                    return _sample_readelf(libs)
                elif label == "elf-exports":
                    return _sample_nm(_REQUIRED_EXPORTS)
                elif label == "aapt2-badging":
                    self.assertEqual(cmd[1:], ["dump", "badging", str(output / "NovaGame.apk")])
                    package = "org.novaengine.library" if managed else "org.novaengine.library.nativeapp"
                    return f"package: name='{package}' versionCode='1'"
                elif label == "aapt2-link":
                    with zipfile.ZipFile(Path(cmd[cmd.index("-o") + 1]), "w") as zf:
                        zf.writestr("AndroidManifest.xml", b"<manifest/>")
                elif label == "zipalign":
                    shutil.copyfile(Path(cmd[-2]), Path(cmd[-1]))
                elif label == "keystore":
                    Path(cmd[cmd.index("-keystore") + 1]).write_bytes(b"ks")
                elif label == "apksigner-sign":
                    shutil.copyfile(Path(cmd[-1]), Path(cmd[cmd.index("--out") + 1]))
                elif label == "dotnet-publish":
                    (cwd / "obj").mkdir()
                    (cwd / "obj/project.assets.json").write_bytes(b"restore-evidence")
                    (work / "managed-publish/app-Signed.apk").write_bytes(b"managed-apk")
                elif label == "apksigner-verify":
                    pass
                else:
                    raise AssertionError(f"unexpected label {label}")
                return "ok"

            with self.subTest(backend=backend, managed=managed, development=development), \
                    patch.dict("os.environ", {"CMAKE_PREFIX_PATH": "/poison", "LDFLAGS": "-lpoison"}), \
                    patch.object(platform_android, "_invoke", side_effect=fake_invoke):
                res = platform_android.build(
                    source=source,
                    sdk=sdk,
                    work=work,
                    output=output,
                    managed=managed,
                    development=development,
                    build_id="7" * 64,
                    options=dict(
                        ndk=tools["ndk"],
                        android_sdk=tools["android_sdk"],
                        java=tools["java"],
                        dotnet=tools["dotnet"],
                        jobs=4,
                        backend=backend,
                    ),
                )

            self.assertEqual(res["entry"], "NovaGame.apk")
            self.assertEqual(res["signingMode"], "debug")
            self.assertEqual(res["backend"], backend)
            self.assertEqual(res["languageBuildId"], "a" * 64)
            self.assertEqual(res["map"], "native/nova_android_host.map")
            self.assertEqual(len(res["archives"]), 7)
            cfg_cmd = captured_configure["cmd"]
            cfg_env = captured_configure["env"]
            self.assertNotIn("CMAKE_PREFIX_PATH", cfg_env)
            self.assertNotIn("LDFLAGS", cfg_env)
            self.assertIn("-DANDROID_ABI=arm64-v8a", cfg_cmd)
            self.assertIn(f"-DNOVA_ANDROID_BACKEND={backend}", cfg_cmd)
            self.assertIn(f"-DNOVA_LIBRARY_MANAGED={'ON' if managed else 'OFF'}", cfg_cmd)
            self.assertIn(f"-DNOVA_LIBRARY_DEVELOPMENT={'ON' if development else 'OFF'}", cfg_cmd)

    def test_helper_lookup_errors(self):
        empty = self.root / "empty-sdk"
        empty.mkdir()
        with self.assertRaisesRegex(ValueError, "missing build-tools"):
            platform_android._build_tools(empty)
        (empty / "build-tools").mkdir()
        with self.assertRaisesRegex(ValueError, "no build-tools versions"):
            platform_android._build_tools(empty)
        with self.assertRaisesRegex(ValueError, "missing platforms"):
            platform_android._platform_jar(empty)
        (empty / "platforms").mkdir()
        with self.assertRaisesRegex(ValueError, "no android.jar"):
            platform_android._platform_jar(empty)
        with self.assertRaisesRegex(ValueError, "missing Android tool"):
            platform_android._find_tool(empty, "missing.exe", "missing")

    def test_invoke_logs_commands_and_raises_on_nonzero_exit(self):
        work = self.root / "invoke-work"
        work.mkdir()
        out = platform_android._invoke(
            work, {}, "ok-step", [sys.executable, "-c", "print('hello-android')"],
        )
        self.assertIn("hello-android", out)
        self.assertTrue((work / "ok-step.log").is_file())

        with self.assertRaisesRegex(RuntimeError, "fail-step exited 7"):
            platform_android._invoke(
                work, {}, "fail-step", [sys.executable, "-c", "import sys; print('boom'); sys.exit(7)"],
            )
        records = [
            json.loads(line)
            for line in (work / "commands.jsonl").read_text(encoding="utf-8").splitlines()
        ]
        self.assertEqual(len(records), 2)
        self.assertEqual(records[0]["returncode"], 0)
        self.assertEqual(records[1]["returncode"], 7)
        self.assertEqual(records[1]["log"], "fail-step.log")

    def test_platform_android_build_rejects_missing_compiled_host_so(self):
        sdk, _ = _make_android_sdk_tree(self.root / "no-so-sdk")
        tools = _make_fake_toolchains(self.root)
        source = self.root / "no-so-src"
        (source / "android").mkdir(parents=True)
        work = self.root / "no-so-work"
        output = self.root / "no-so-out"
        work.mkdir()
        output.mkdir()

        with patch.object(platform_android, "_invoke", return_value="ok"), \
                self.assertRaisesRegex(ValueError, "missing compiled"):
            platform_android.build(
                source=source,
                sdk=sdk,
                work=work,
                output=output,
                managed=False,
                development=True,
                build_id="8" * 64,
                options=dict(
                    ndk=tools["ndk"],
                    android_sdk=tools["android_sdk"],
                    java=tools["java"],
                    jobs=2,
                    backend="gles3",
                ),
            )


class AndroidLinkedImageAndDeploymentTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_all_eight_valid_android_variants_pass_linked_image_and_verify(self):
        for backend in ("gles3", "vulkan"):
            for profile in ("development", "shipping"):
                for language in ("native", "managed"):
                    name = f"ok_{backend}_{profile}_{language}"
                    pkg, app, receipt, pin = _build_android_deployment(
                        self.root, name, backend=backend, profile=profile, language=language,
                    )
                    with self.subTest(variant=name):
                        platform._linked_image(app, receipt)
                        platform._deployment(app, receipt)
                        verified = platform.verify(package=pkg, pin=pin)
                        self.assertEqual(verified["receipt"], pin)
                        self.assertEqual(verified["buildId"], receipt["buildId"])
                        self.assertEqual(verified["entry"], "NovaGame.apk")

    def test_linked_image_rejects_missing_apk_or_missing_host_so(self):
        _, app_no_apk, receipt_no_apk, _ = _build_android_deployment(
            self.root, "no_apk", include_apk=False,
        )
        with self.assertRaisesRegex(ValueError, "missing NovaGame.apk"):
            platform._linked_image(app_no_apk, receipt_no_apk)

        _, app_no_so, receipt_no_so, _ = _build_android_deployment(
            self.root, "no_host_so", omit_apk_entries={"lib/arm64-v8a/libnova_android_host.so"},
        )
        with self.assertRaisesRegex(ValueError, "missing arm64 host shared library"):
            platform._linked_image(app_no_so, receipt_no_so)

    def test_linked_image_enforces_build_id_and_both_delivery_pins_in_host_so(self):
        # Build a reference deployment to grab exact IDs, then drop one ID at a time.
        _, _, ref_receipt, _ = _build_android_deployment(self.root, "ref_ids")
        bid = ref_receipt["buildId"]
        p_pin = ref_receipt["content"]["p"]["delivery"]
        q_pin = ref_receipt["content"]["q"]["delivery"]

        cases = [
            ("missing_build_id", f"{p_pin} {q_pin}".encode("ascii")),
            ("missing_p_delivery", f"{bid} {q_pin}".encode("ascii")),
            ("missing_q_delivery", f"{bid} {p_pin}".encode("ascii")),
            ("wrong_build_id_char", f"{'0' * 64} {p_pin} {q_pin}".encode("ascii")),
            ("empty_host", b"\x7fELF"),
        ]
        for label, payload in cases:
            _, app, receipt, _ = _build_android_deployment(
                self.root, label, host_payload=payload,
            )
            with self.subTest(label=label), self.assertRaisesRegex(
                ValueError, "Android host library does not match application or content identity",
            ):
                platform._linked_image(app, receipt)

    def test_linked_image_rejects_shipping_sources_json_in_apk(self):
        for bad_entry in ("assets/p/sources.json", "assets/q/sources.json", "nested/sources.json"):
            _, app, receipt, _ = _build_android_deployment(
                self.root,
                "ship_src_" + bad_entry.replace("/", "_"),
                profile="shipping",
                backend="vulkan",
                extra_apk_entries={bad_entry: b"{}"},
            )
            with self.subTest(bad_entry=bad_entry), self.assertRaisesRegex(
                ValueError, "shipping APK contains sources.json",
            ):
                platform._linked_image(app, receipt)

        # Development APK is allowed to carry sources.json without triggering the shipping rule.
        _, dev_app, dev_receipt, _ = _build_android_deployment(
            self.root, "dev_with_sources", profile="development",
            extra_apk_entries={"assets/p/sources.json": b"{}"},
        )
        platform._linked_image(dev_app, dev_receipt)

    def test_linked_image_enforces_native_no_vm_vs_managed_coreclr(self):
        # Native APK with libcoreclr.so must fail
        _, app_clr, rec_clr, _ = _build_android_deployment(
            self.root, "native_with_coreclr", language="native", profile="shipping",
            extra_apk_entries={"lib/arm64-v8a/libcoreclr.so": b"\x7fELF-clr"},
        )
        with self.assertRaisesRegex(ValueError, "native Android APK must not embed CoreCLR or managed assemblies"):
            platform._linked_image(app_clr, rec_clr)

        # Native APK with any .dll must fail
        _, app_dll, rec_dll, _ = _build_android_deployment(
            self.root, "native_with_dll", language="native", profile="development",
            extra_apk_entries={"assemblies/Game.dll": b"MZ-assembly"},
        )
        with self.assertRaisesRegex(ValueError, "native Android APK must not embed CoreCLR or managed assemblies"):
            platform._linked_image(app_dll, rec_dll)

        # Managed APK missing libcoreclr.so must fail
        _, app_no_clr, rec_no_clr, _ = _build_android_deployment(
            self.root, "managed_missing_coreclr", language="managed", profile="shipping",
            omit_apk_entries={"lib/arm64-v8a/libcoreclr.so"},
        )
        with self.assertRaisesRegex(ValueError, "managed Android APK missing libcoreclr.so"):
            platform._linked_image(app_no_clr, rec_no_clr)

    def test_linked_image_rejects_missing_or_tampered_apk_assets(self):
        all_assets = [
            f"assets/{slot}/{fname}"
            for slot in ("p", "q")
            for fname in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack")
        ]
        # Missing each asset
        for asset in all_assets:
            tag = "miss_" + asset.replace("/", "_").replace(".", "_")
            _, app, receipt, _ = _build_android_deployment(
                self.root, tag, backend="vulkan", omit_apk_entries={asset},
            )
            with self.subTest(missing=asset), self.assertRaisesRegex(ValueError, f"missing {asset}"):
                platform._linked_image(app, receipt)

        # Tampered digest for each asset inside APK while on-disk app/{p,q} stays intact
        for asset in all_assets:
            tag = "tamper_" + asset.replace("/", "_").replace(".", "_")
            _, app, receipt, _ = _build_android_deployment(
                self.root, tag, backend="gles3", override_apk_entries={asset: b"tampered-bytes"},
            )
            with self.subTest(tampered=asset), self.assertRaisesRegex(ValueError, f"APK asset mismatch for {asset}"):
                platform._linked_image(app, receipt)

    def test_linked_image_checks_architecture_inside_arm64_directory(self):
        _, app, _, _ = _build_android_deployment(self.root, "reference")
        with zipfile.ZipFile(app / "NovaGame.apk") as archive:
            host = archive.read("lib/arm64-v8a/libnova_android_host.so")
        for offset, value in ((4, 1), (5, 2), (18, 0x3E)):
            other = bytearray(host)
            other[offset] = value
            pkg, _, _, pin = _build_android_deployment(self.root, f"host_{offset}", host_payload=bytes(other))
            with self.subTest(offset=offset), self.assertRaisesRegex(ValueError, "AArch64 ELF"):
                platform.verify(package=pkg, pin=pin)

    def test_android_deployment_matches_backend_and_abi_type(self):
        _, app, receipt, _ = _build_android_deployment(self.root, "variant", backend="vulkan")
        with self.assertRaisesRegex(ValueError, "application identity mismatch"):
            platform._deployment(app, receipt | dict(backend="gles3"))
        for value in (True, 1.0):
            inputs = receipt["inputs"] | dict(abi=value)
            other = receipt | dict(inputs=inputs, buildId=_sha_bytes(platform._canonical(inputs)))
            with self.subTest(abi=value), self.assertRaisesRegex(ValueError, "application identity mismatch"):
                platform._deployment(app, other)

    def test_rejects_ambiguous_apk_members_and_mixed_runtimes(self):
        for index, (language, path, reason) in enumerate((
            ("native", "assets/p/STARTUP.pack", "duplicate package member"),
            ("native", "assets/./p/startup.pack", "invalid package member"),
            ("native", "classes.dex", "native no-VM"),
            ("native", "assemblies/Game.DLL", "native no-VM"),
            ("managed", "lib/x86/libcoreclr.so", "only arm64-v8a"),
            ("managed", "lib/arm64-v8a/libmonosgen-2.0.so", "mix Mono and CoreCLR"),
        )):
            pkg, _, _, pin = _build_android_deployment(
                self.root, f"invalid_{index}", language=language, extra_apk_entries={path: b"other"},
            )
            with self.subTest(path=path), self.assertRaisesRegex(ValueError, reason):
                platform.verify(package=pkg, pin=pin)

    def test_deployment_rejects_invalid_android_backend_entry_or_extra_files(self):
        _, app, receipt, _ = _build_android_deployment(self.root, "deploy_checks", backend="vulkan")

        # Invalid backend on Android
        for bad_backend in ("d3d12", "webgl2", "metal", ""):
            with self.subTest(bad_backend=bad_backend), self.assertRaisesRegex(ValueError, "wrong application or entry"):
                platform._deployment(app, receipt | dict(backend=bad_backend))

        # Wrong entry filename
        with self.assertRaisesRegex(ValueError, "wrong application or entry"):
            platform._deployment(app, receipt | dict(entry="NovaGame.exe"))

        # Extra unexpected file in app/ layout
        extra = app / "stray.txt"
        extra.write_text("stray", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "unexpected application layout"):
            platform._deployment(app, receipt | dict(files=platform._files(app)))

        # Non-zip corrupted APK must fail _linked_image
        _, bad_zip_app, bad_zip_rec, _ = _build_android_deployment(self.root, "bad_zip_apk")
        (bad_zip_app / "NovaGame.apk").write_bytes(b"not-a-zip-archive")
        with self.assertRaises(zipfile.BadZipFile):
            platform._linked_image(bad_zip_app, bad_zip_rec)

        # Shipping Android content with a stray sources.json must fail _content
        ship_dir = self.root / "ship_content_stray"
        ship_pin = _cook_content(ship_dir, b"S1", target="android", profile="shipping")
        platform._content(ship_dir, ship_pin, "android", "shipping")
        (ship_dir / "sources.json").write_text("{}", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "unexpected file"):
            platform._content(ship_dir, ship_pin, "android", "shipping")


class AndroidEndToEndRelocatedKitTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_relocated_android_kit_builds_distinct_gles3_and_vulkan_packages_and_rejects_drift(self):
        sdk, sdk_pin = _make_android_sdk_tree(self.root / "sdk-src")
        kit = self.root / "kit"
        exported = platform.export(sdk=sdk, sdk_pin=sdk_pin, target="android", out=kit)
        moved_kit = kit.rename(self.root / "relocated android kit")

        project = _make_project(self.root / "project")
        p_dir, q_dir = self.root / "p", self.root / "q"
        base_pin = _cook_content(p_dir, b"REV1", target="android", profile="shipping")
        alt_pin = _cook_content(q_dir, b"REV2", target="android", profile="shipping")
        tools = _make_fake_toolchains(self.root)

        def fake_which(name: str) -> str | None:
            return {"cmake": str(tools["cmake"]), "ninja": str(tools["ninja"])}.get(name)

        def fake_android_build(*, source, sdk, work, output, managed, development, build_id, options):
            self.assertTrue((source / "generated/packages.hpp").is_file())
            backend = options["backend"]
            map_path = work / "native/nova_android_host.map"
            map_path.parent.mkdir(parents=True, exist_ok=True)
            map_path.write_bytes(b"android-map-" + backend.encode("ascii"))
            apk = output / "NovaGame.apk"
            host_bytes = _arm64_host(build_id, base_pin, alt_pin)
            with zipfile.ZipFile(apk, "w", compression=zipfile.ZIP_STORED) as zf:
                zf.writestr("lib/arm64-v8a/libnova_android_host.so", host_bytes)
                for slot in ("p", "q"):
                    for fname in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack"):
                        zf.write(output / slot / fname, f"assets/{slot}/{fname}")
            prof_dir = "dev" if development else "ship"
            arch_rel = f"graphics/{backend}/{prof_dir}/lib/libnova_graphics.a"
            return dict(
                entry="NovaGame.apk",
                backend=backend,
                languageBuildId="a" * 64,
                archives={arch_rel: _sha_bytes((sdk / arch_rel).read_bytes())},
                map="native/nova_android_host.map",
                elf={"needed": ["libandroid.so", "liblog.so"], "soSha256": _sha_bytes(host_bytes)},
            )

        common_args = dict(
            kit_pin=exported["kit"],
            project=project,
            base=p_dir,
            base_pin=base_pin,
            alternate=q_dir,
            alternate_pin=alt_pin,
            language="native",
            profile="shipping",
            jobs=2,
            ndk=tools["ndk"],
            android_sdk=tools["android_sdk"],
            java=tools["java"],
        )

        with patch.object(platform, "_HERE", moved_kit), \
                patch.object(shutil, "which", side_effect=fake_which), \
                patch("nova_builder.platform_android.build", side_effect=fake_android_build) as mock_build:
            gles_out = self.root / "out-gles3"
            default_out = self.root / "out-default"
            vk_out = self.root / "out-vulkan"
            gles_res = platform.build(out=gles_out, backend="gles3", **common_args)
            default_res = platform.build(out=default_out, **common_args)
            vk_res = platform.build(out=vk_out, backend="vulkan", **common_args)

            # Omitting backend defaults deterministically to gles3 (same buildId),
            # while vulkan produces a distinct buildId and receipt backend.
            self.assertEqual(default_res["buildId"], gles_res["buildId"])
            self.assertNotEqual(gles_res["buildId"], vk_res["buildId"])
            self.assertEqual(gles_res, platform.verify(package=gles_out, pin=gles_res["receipt"]))
            self.assertEqual(default_res, platform.verify(package=default_out, pin=default_res["receipt"]))
            self.assertEqual(vk_res, platform.verify(package=vk_out, pin=vk_res["receipt"]))
            self.assertEqual(json.loads((gles_out / "receipt.json").read_text("utf-8"))["backend"], "gles3")
            self.assertEqual(json.loads((default_out / "receipt.json").read_text("utf-8"))["backend"], "gles3")
            self.assertEqual(json.loads((vk_out / "receipt.json").read_text("utf-8"))["backend"], "vulkan")

            identities = {}
            for name in ("com.example.orchard", "com.example.horizon", "org.novaengine.library.nativeapp"):
                custom = self.root / name
                result = platform.build(out=custom, application_id=name, **common_args)
                identities[name] = result["buildId"]
                self.assertEqual(mock_build.call_args.kwargs["options"]["application_id"], name)
                self.assertEqual(result, platform.verify(package=custom, pin=result["receipt"]))
                row = json.loads((custom / "receipt.json").read_bytes())
                self.assertEqual(row["applicationId"], name)
                self.assertEqual(row["inputs"]["applicationId"], name)
                row["applicationId"] = "com.example.other"
                with self.assertRaisesRegex(ValueError, "application ID mismatch"):
                    platform._deployment(custom / "app", row)
            self.assertEqual(len(set(identities.values())), 3)
            self.assertEqual(identities["org.novaengine.library.nativeapp"], default_res["buildId"])

            # Tampering with activated APK fails verify()
            (vk_out / "app/NovaGame.apk").write_bytes(b"corrupted-apk")
            with self.assertRaisesRegex(ValueError, "changed"):
                platform.verify(package=vk_out, pin=vk_res["receipt"])

            # Backend returning a forged archive outside kit SDK must be rejected without activating app/
            def bad_archive_build(**kwargs):
                res = fake_android_build(**kwargs)
                res["archives"] = {"graphics/vulkan/ship/lib/libnova_graphics.a": "0" * 64}
                return res

            mock_build.side_effect = bad_archive_build
            bad_out = self.root / "out-bad-archive"
            with self.assertRaisesRegex(ValueError, "wrong link inputs"):
                platform.build(out=bad_out, backend="vulkan", **common_args)
            self.assertFalse((bad_out / "app").exists())
            self.assertFalse((bad_out / "receipt.json").exists())

            # Project input drift during compilation must abort publication
            def drifting_build(**kwargs):
                res = fake_android_build(**kwargs)
                (project / "native.cpp").write_text("// mutated mid-build\n", encoding="utf-8")
                return res

            mock_build.side_effect = drifting_build
            drift_out = self.root / "out-drift"
            with self.assertRaisesRegex(ValueError, "changed"):
                platform.build(out=drift_out, backend="gles3", **common_args)
            self.assertFalse((drift_out / "app").exists())
            self.assertFalse((drift_out / "receipt.json").exists())


if __name__ == "__main__":
    unittest.main()
