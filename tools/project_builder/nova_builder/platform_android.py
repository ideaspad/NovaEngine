"""Android arm64-v8a backend for the installed Nova library project builder.

Builds both pure C++ (no-VM NativeActivity) and C# CoreCLR (net10.0-android)
APKs for either GLES3 or Vulkan 1.1/1.3 from a relocated Android SDK.
"""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import zipfile

from .cmake_work import cmake_tool_root, cmake_work

_DEFAULT_ID = {"native": "org.novaengine.library.nativeapp", "managed": "org.novaengine.library"}
_GLES3_USES_FEATURE = '<uses-feature android:glEsVersion="0x00030000" android:required="true" />'
_VULKAN_USES_FEATURE = (
    '<uses-feature android:name="android.hardware.vulkan.version" '
    'android:version="0x401000" android:required="true" />'
)


def _require(ok: bool, message: str) -> None:
    if not ok:
        raise ValueError(message)


def application_id(language: str, value: str | None = None) -> str:
    if value is None:
        return _DEFAULT_ID[language]
    _require(isinstance(value, str) and len(value) <= 223
             and re.fullmatch(r"[A-Za-z][A-Za-z0-9_]*(?:\.[A-Za-z][A-Za-z0-9_]*)+", value),
             "invalid Android application ID")
    return value


def _find_tool(root: Path, *candidates: str) -> Path:
    for rel in candidates:
        p = root / rel
        if p.is_file():
            return p
    raise ValueError(f"missing Android tool under {root}: {candidates[0]}")


def _ndk_bin(ndk: Path) -> Path:
    host = "windows-x86_64" if sys.platform == "win32" else "linux-x86_64"
    return ndk / "toolchains/llvm/prebuilt" / host / "bin"


def _build_tools(android_sdk: Path) -> Path:
    bt_root = android_sdk / "build-tools"
    _require(bt_root.is_dir(), f"missing build-tools under {android_sdk}")
    versions = sorted([p for p in bt_root.iterdir() if p.is_dir()], key=lambda p: p.name)
    _require(bool(versions), f"no build-tools versions under {bt_root}")
    return versions[-1]


def _platform_jar(android_sdk: Path) -> Path:
    plat_root = android_sdk / "platforms"
    _require(plat_root.is_dir(), f"missing platforms under {android_sdk}")
    jars = sorted(plat_root.glob("android-*/android.jar"))
    _require(bool(jars), f"no android.jar under {plat_root}")
    return jars[-1]


_PASSWORD_OPTION = re.compile(
    r"-(?:storepass|keypass)(?::env|:file)?|--(?:ks|key)-pass|"
    r"[-/](?:p|property):AndroidSigning(?:Store|Key)Pass", re.IGNORECASE)


def _logged_command(command: list[str]) -> tuple[list[str], bool]:
    argv = list(command)
    sensitive = False
    for index, arg in enumerate(command):
        option, equals, _ = arg.partition("=")
        if not _PASSWORD_OPTION.fullmatch(option):
            continue
        sensitive = True
        if equals:
            argv[index] = option + "=<redacted>"
        elif index + 1 < len(argv):
            argv[index + 1] = "<redacted>"
    return argv, sensitive


def _invoke(work: Path, env: dict, label: str, command: list[str], cwd: Path | None = None) -> str:
    log = work / f"{label}.log"
    argv, sensitive = _logged_command(command)
    with log.open("xb") as out:
        # A signing tool can echo its arguments on either stream, even on failure.
        proc = subprocess.run(command, cwd=cwd or work, env=env,
                              stdout=subprocess.DEVNULL if sensitive else out, stderr=subprocess.STDOUT)
        if sensitive:
            out.write(f"Signing output withheld (exit {proc.returncode})\n".encode("ascii"))
    with (work / "commands.jsonl").open("a", encoding="utf-8") as stream:
        stream.write(json.dumps({
            "argv": argv,
            "cwd": str(cwd or work),
            "log": log.name,
            "returncode": proc.returncode,
        }) + "\n")
    if proc.returncode != 0:
        raise RuntimeError(f"{label} exited {proc.returncode}, see {log}")
    return log.read_text(encoding="utf-8-sig", errors="replace")


def _resources_prefix(sdk: Path, development: bool) -> Path:
    """Prefer shipping-stripped NovaResources (<sdk>/resources/ship) for Shipping builds when present."""
    if not development:
        ship = sdk / "resources/ship"
        if (ship / "lib/libnova_resources.a").is_file() and (ship / "lib/libnova_world_resources.a").is_file():
            return ship
    return sdk / "resources"


def _packages(sdk: Path, build_dir: Path, manifest: dict, backend: str, development: bool) -> dict:
    from .platform import _has_halo

    paths = (build_dir / "packages.txt").read_text(encoding="utf-8").splitlines()
    selected = [Path(name).resolve(strict=True) for name in paths[1:]]
    profile = "dev" if development else "ship"
    resources_dir = _resources_prefix(sdk, development)
    expected = [
        (sdk / f"graphics/{backend}/{profile}/lib/libnova_graphics.a").resolve(),
        (sdk / "language/lib/libnova_language.a").resolve(),
        (resources_dir / "lib/libnova_world_resources.a").resolve(),
        (sdk / "world/lib/libnova_world.a").resolve(),
        (resources_dir / "lib/libnova_resources.a").resolve(),
        (sdk / "runtime/lib/libnova_runtime.a").resolve(),
    ]
    if _has_halo(manifest):
        expected.insert(2, (sdk / "ship/lib/libnova_halo.a").resolve())
    _require(bool(paths) and paths[0] == manifest["buildId"] and selected == expected,
             "link inputs outside the selected Android SDK")
    sdk_resolved = sdk.resolve()
    return {p.relative_to(sdk_resolved).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest() for p in selected}


def _check_elf(readelf: Path, nm: Path, so_path: Path, backend: str, work: Path, env: dict) -> dict:
    dyn = _invoke(work, env, "elf-dynamic", [str(readelf), "-h", "-d", str(so_path)])
    _require("AArch64" in dyn, f"{so_path.name} is not an AArch64 ELF")
    needed = set(re.findall(r"Shared library:\s+\[([^\]]+)\]", dyn))
    _require("libandroid.so" in needed and "liblog.so" in needed, f"missing Android libs in {needed}")
    if backend == "vulkan":
        _require("libvulkan.so" in needed, f"Vulkan build must link libvulkan.so, got {needed}")
        _require("libGLESv3.so" not in needed and "libEGL.so" not in needed,
                 f"Vulkan build must not link GLES3/EGL: {needed}")
    else:
        _require("libGLESv3.so" in needed and "libEGL.so" in needed,
                 f"GLES3 build must link libGLESv3.so and libEGL.so, got {needed}")
        _require("libvulkan.so" not in needed, f"GLES3 build must not link libvulkan.so: {needed}")
    syms = _invoke(work, env, "elf-exports", [str(nm), "-D", "--defined-only", str(so_path)])
    for sym in ("NovaAndroidStart", "NovaAndroidState", "NovaAndroidInput", "NovaAndroidTick", "NovaAndroidStop"):
        _require(re.search(rf"\b{sym}\b", syms) is not None, f"missing exported symbol {sym}")
    return {"needed": sorted(needed), "soSha256": hashlib.sha256(so_path.read_bytes()).hexdigest()}


def _ensure_debug_keystore(work: Path, java_home: Path, env: dict) -> Path:
    ks = work / "debug.keystore"
    keytool = _find_tool(java_home / "bin", "keytool.exe", "keytool")
    _invoke(work, env, "keystore", [
        str(keytool), "-genkeypair", "-v",
        "-keystore", str(ks), "-storepass", "android", "-keypass", "android",
        "-alias", "androiddebugkey", "-keyalg", "RSA", "-keysize", "2048",
        "-validity", "365", "-dname", "CN=NovaAndroidDebug,O=NovaEngine,C=US",
    ])
    return ks


def _stage_assets(output: Path, assets: Path) -> None:
    # Copy only the verified runtime payload. Do not include development source maps.
    for slot in ("p", "q"):
        src = output / slot
        if slot == "q" and not src.exists():
            continue
        dst = assets / slot
        dst.mkdir(parents=True)
        for name in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack"):
            if name == "onDemand.pack" and not (src / name).exists():
                continue
            shutil.copyfile(src / name, dst / name)


def _package_native_apk(source: Path, work: Path, output: Path, so_path: Path, backend: str,
                        android_sdk: Path, java_home: Path, env: dict, *, app_id: str | None = None) -> Path:
    bt = _build_tools(android_sdk)
    jar = _platform_jar(android_sdk)
    aapt2 = _find_tool(bt, "aapt2.exe", "aapt2")
    zipalign = _find_tool(bt, "zipalign.exe", "zipalign")
    apksigner = _find_tool(bt, "apksigner.bat", "apksigner")

    manifest_text = (source / "android/AndroidManifest.xml").read_text(encoding="utf-8")
    if app_id is not None:
        original = f'package="{_DEFAULT_ID["native"]}"'
        _require(manifest_text.count(original) == 1, "unexpected package in AndroidManifest.xml")
        manifest_text = manifest_text.replace(original, f'package="{application_id("native", app_id)}"')
    _require(
        manifest_text.count(_GLES3_USES_FEATURE) == 1,
        "expected exactly one GLES3 <uses-feature> in AndroidManifest.xml",
    )
    if backend == "vulkan":
        replaced = manifest_text.replace(_GLES3_USES_FEATURE, _VULKAN_USES_FEATURE, 1)
        _require(
            replaced != manifest_text
            and _VULKAN_USES_FEATURE in replaced
            and _GLES3_USES_FEATURE not in replaced,
            "failed to replace GLES3 <uses-feature> with Vulkan <uses-feature> in AndroidManifest.xml",
        )
        manifest_text = replaced
    pkg_dir = work / "native-apk"
    pkg_dir.mkdir()
    manifest = pkg_dir / "AndroidManifest.xml"
    manifest.write_text(manifest_text, encoding="utf-8", newline="\n")

    assets = pkg_dir / "assets"
    _stage_assets(output, assets)

    unaligned = pkg_dir / "unaligned.apk"
    _invoke(work, env, "aapt2-link", [
        str(aapt2), "link",
        "--manifest", str(manifest),
        "-I", str(jar),
        # Windows aapt2 fails to enumerate a Unicode absolute -A directory.
        "-A", assets.name,
        "-o", str(unaligned),
    ], cwd=pkg_dir)

    with zipfile.ZipFile(unaligned, "a", compression=zipfile.ZIP_STORED) as zf:
        zf.write(so_path, "lib/arm64-v8a/libnova_android_host.so")

    aligned = pkg_dir / "aligned.apk"
    _invoke(work, env, "zipalign", [str(zipalign), "-f", "-p", "4", str(unaligned), str(aligned)])

    ks = _ensure_debug_keystore(work, java_home, env)
    signed = pkg_dir / "signed.apk"
    _invoke(work, env, "apksigner-sign", [
        str(apksigner), "sign",
        "--ks", str(ks), "--ks-pass", "pass:android",
        "--ks-key-alias", "androiddebugkey", "--key-pass", "pass:android",
        "--v1-signing-enabled", "true", "--v2-signing-enabled", "true", "--v3-signing-enabled", "true",
        "--out", str(signed), str(aligned),
    ])
    _invoke(work, env, "apksigner-verify", [str(apksigner), "verify", "--verbose", str(signed)])
    final_apk = output / "NovaGame.apk"
    shutil.copyfile(signed, final_apk)
    return final_apk


def _managed_manifest(backend: str, app_id: str | None = None) -> str:
    _require(backend in ("gles3", "vulkan"), f"unsupported Android backend: {backend}")
    package = application_id("managed", app_id)
    feature = _VULKAN_USES_FEATURE if backend == "vulkan" else _GLES3_USES_FEATURE
    return "\n".join([
        '<?xml version="1.0" encoding="utf-8"?>',
        '<manifest xmlns:android="http://schemas.android.com/apk/res/android"',
        f'    package="{package}"',
        '    android:versionCode="1"',
        '    android:versionName="1.0.0">',
        '  <uses-sdk android:minSdkVersion="29" android:targetSdkVersion="36" />',
        f'  {feature}',
        f'  <application android:label="{package}" android:allowBackup="false" />',
        '</manifest>',
        '',
    ])


def _package_managed_apk(source: Path, sdk: Path, work: Path, output: Path, so_path: Path,
                         options: dict, env: dict, backend: str | None = None,
                         development: bool = True) -> Path:
    resolved_backend = backend if backend is not None else options.get("backend", "gles3")
    _require(resolved_backend in ("gles3", "vulkan"), f"unsupported Android backend: {resolved_backend}")
    _require(type(development) is bool, "invalid Android development flag")

    proj_dir = work / "managed-app"
    (proj_dir / "sdk").mkdir(parents=True)
    shutil.copyfile(source / "managed/NovaAndroid.csproj", proj_dir / "NovaAndroid.csproj")
    shutil.copyfile(source / "managed/MainActivity.cs", proj_dir / "MainActivity.cs")
    from .platform import _stage_managed_project, _stage_managed_sdk
    _stage_managed_project(source / "project", proj_dir)
    _stage_managed_sdk(sdk, proj_dir / "sdk")

    manifest_path = proj_dir / "AndroidManifest.xml"
    package = application_id("managed", options.get("application_id"))
    manifest_text = _managed_manifest(resolved_backend, package)
    if resolved_backend == "vulkan":
        _require(_VULKAN_USES_FEATURE in manifest_text and _GLES3_USES_FEATURE not in manifest_text,
                 "managed Vulkan AndroidManifest.xml missing Vulkan <uses-feature>")
    else:
        _require(_GLES3_USES_FEATURE in manifest_text and _VULKAN_USES_FEATURE not in manifest_text,
                 "managed GLES3 AndroidManifest.xml missing GLES3 <uses-feature>")
    manifest_path.write_text(manifest_text, encoding="utf-8", newline="\n")

    content_stage = work / "managed-assets"
    _stage_assets(output, content_stage)

    publish_dir = work / "managed-publish"
    publish_dir.mkdir()
    android_home = work / "android-home"
    android_home.mkdir()
    dotnet = options["dotnet"]
    android_sdk = options["android_sdk"]
    java_home = options["java"]
    managed_env = dict(
        env,
        DOTNET_ROOT=str(dotnet.parent),
        ANDROID_USER_HOME=str(android_home),
        JAVA_TOOL_OPTIONS=f'-Duser.home="{work / "home"}"',
        PATH=os.pathsep.join([str(dotnet.parent), str(java_home / "bin"), env.get("PATH", "")]),
    )
    build_args = [
        "-c", "Release",
        "-t:SignAndroidPackage",
        "--disable-build-servers",
        "-p:AcceptAndroidSdkLicenses=false",
        f"-p:AndroidSdkDirectory={android_sdk}",
        f"-p:JavaSdkDirectory={java_home}",
        f"-p:NovaHostLibrary={so_path}",
        f"-p:NovaContentDir={content_stage}",
        f"-p:NovaBackend={resolved_backend}",
        f"-p:ApplicationId={package}",
        f"-p:NovaDevelopment={'true' if development else 'false'}",
        "-p:AndroidManifest=AndroidManifest.xml",
        f"-p:_ApkDebugKeyStore={work / 'debug.keystore'}",
        f"-p:OutputPath={publish_dir}{os.sep}",
        "-p:RestoreIgnoreFailedSources=true",
    ]
    if options.get("nuget_cache"):
        managed_env["NUGET_PACKAGES"] = str(options["nuget_cache"])
    # The Windows .NET Android targets pass absolute paths below the project
    # directory to aapt2 (APT2265). Only stage the small, generated project.
    # The SDK, native library, assets, published APK and logs stay in place.
    with cmake_work(work) as scratch:
        build_project = scratch / proj_dir.name
        if scratch != work:
            shutil.copytree(proj_dir, build_project)
        cmd = [str(dotnet), "build", str(build_project / "NovaAndroid.csproj"), *build_args]
        _invoke(work, managed_env, "dotnet-publish", cmd, cwd=build_project)
        apks = sorted(publish_dir.rglob("*-Signed.apk")) or sorted(publish_dir.rglob("*.apk"))
        _require(bool(apks), f"dotnet publish produced no APK in {publish_dir}")
        _require(len(apks) == 1, f"ambiguous APK outputs in {publish_dir}")
        if scratch != work:
            # Preserve the real restore, linker and R2R outputs for offline
            # provenance checks, with the same layout as the in-place build.
            _require((build_project / "obj").is_dir(), "dotnet build produced no intermediate outputs")
            shutil.copytree(build_project / "obj", proj_dir / "obj")

    final_apk = output / "NovaGame.apk"
    shutil.copyfile(apks[0], final_apk)
    bt = _build_tools(android_sdk)
    apksigner = _find_tool(bt, "apksigner.bat", "apksigner")
    _invoke(work, managed_env, "apksigner-verify", [str(apksigner), "verify", "--verbose", str(final_apk)])
    return final_apk


def build(*, source: Path, sdk: Path, work: Path, output: Path, managed: bool,
          development: bool, build_id: str, options: dict) -> dict:
    _require(type(managed) is bool and type(development) is bool, "invalid Android build flags")
    package = application_id("managed" if managed else "native", options.get("application_id"))
    _require(isinstance(build_id, str) and re.fullmatch("[0-9a-f]{64}", build_id) is not None, "invalid buildId")
    backend = options.get("backend", "gles3")
    _require(backend in ("gles3", "vulkan"), f"unsupported Android backend: {backend}")

    ndk = options["ndk"].resolve(strict=True)
    android_sdk = options["android_sdk"].resolve(strict=True)
    java_home = options["java"].resolve(strict=True)
    toolchain = ndk / "build/cmake/android.toolchain.cmake"
    _require(toolchain.is_file(), f"missing android.toolchain.cmake at {toolchain}")

    manifest = json.loads((sdk / "language/share/NovaLanguage/manifest.json").read_text(encoding="utf-8"))
    _require(manifest.get("platform") == "android" and manifest.get("abiVersion") == 1
             and manifest.get("callConvention") == "cdecl", "incompatible Android language SDK")

    temp = work / "temp"
    home = work / "home"
    temp.mkdir()
    home.mkdir()
    env = os.environ.copy()
    for name in ("CMAKE_PREFIX_PATH", "CMAKE_TOOLCHAIN_FILE", "CXXFLAGS", "LDFLAGS"):
        env.pop(name, None)
    env.update(
        HOME=str(home), USERPROFILE=str(home), APPDATA=str(home), LOCALAPPDATA=str(home),
        TMP=str(temp), TEMP=str(temp), JAVA_HOME=str(java_home), ANDROID_HOME=str(android_sdk),
        ANDROID_SDK_ROOT=str(android_sdk), DOTNET_CLI_HOME=str(home), DOTNET_NOLOGO="1",
        DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="1",
        MSBUILDDISABLENODEREUSE="1",
    )

    build_dir = work / "native"
    build_dir.mkdir()
    resources_dir = _resources_prefix(sdk, development)
    cmake_cmd = [
        "cmake", "-G", "Ninja",
        "-S", str(source / "android"),
        "-B", str(build_dir),
        "-DANDROID_ABI=arm64-v8a",
        "-DANDROID_PLATFORM=android-29",
        "-DCMAKE_BUILD_TYPE=Release",
        f"-DNOVA_LIBRARY_SDK={sdk}",
        f"-DNOVA_LIBRARY_BUILD_ID={build_id}",
        f"-DNOVA_LIBRARY_MANAGED={'ON' if managed else 'OFF'}",
        f"-DNOVA_LIBRARY_DEVELOPMENT={'ON' if development else 'OFF'}",
        f"-DNOVA_ANDROID_BACKEND={backend}",
    ]
    if resources_dir != sdk / "resources":
        cmake_cmd.append(f"-DNovaResources_DIR={(resources_dir / 'lib/cmake/NovaResources').as_posix()}")
    if not managed:
        cmake_cmd.append(f"-DNOVA_ANDROID_CONTENT_DIR={output.resolve()}")
    with cmake_work(work) as cwd, cmake_tool_root(work, ndk) as tools:
        cmake_cmd.append(f"-DCMAKE_TOOLCHAIN_FILE={tools / toolchain.relative_to(ndk)}")
        if tools != ndk:
            cmake_cmd.append(f'-DCMAKE_CXX_FLAGS:STRING="-ffile-prefix-map={tools.as_posix()}=./ndk"')
        _invoke(work, env, "cmake-configure", cmake_cmd, cwd=cwd)
        _invoke(work, env, "cmake-build", [
            "cmake", "--build", str(build_dir), "--parallel", str(options["jobs"]),
        ], cwd=cwd)

    so_path = build_dir / "libnova_android_host.so"
    _require(so_path.is_file(), f"missing compiled {so_path}")
    archives = _packages(sdk, build_dir, manifest, backend, development)

    ndk_bin = _ndk_bin(ndk)
    readelf = _find_tool(ndk_bin, "llvm-readelf.exe", "llvm-readelf")
    nm = _find_tool(ndk_bin, "llvm-nm.exe", "llvm-nm")
    elf_info = _check_elf(readelf, nm, so_path, backend, work, env)

    if managed:
        apk = _package_managed_apk(source, sdk, work, output, so_path, options, env,
                                   backend=backend, development=development)
    else:
        apk = _package_native_apk(source, work, output, so_path, backend, android_sdk, java_home, env, app_id=package)

    # Check the compiled manifest after any manifest merger or build property overrides.
    aapt = _find_tool(_build_tools(android_sdk), "aapt2.exe", "aapt2")
    badging = _invoke(work, env, "aapt2-badging", [str(aapt), "dump", "badging", str(apk)])
    _require(re.findall(r"^package: name='([^']+)'", badging, re.M) == [package], "APK manifest package mismatch")

    return {
        "entry": "NovaGame.apk",
        "signingMode": "debug",
        "backend": backend,
        "languageBuildId": manifest["buildId"],
        "archives": archives,
        "map": "native/nova_android_host.map",
        "elf": elf_info,
    }
