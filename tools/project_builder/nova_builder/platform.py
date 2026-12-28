"""Build a target-specific game from a relocated SDK, project and two cooked revisions."""
from __future__ import annotations

import argparse
import base64
import hashlib
import importlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys

_HERE = Path(__file__).resolve().parents[1]
_PROJECT = {"project.h", "project.cpp", "native.cpp", "Game.cs"}
_COMMON = ("templates/library/shared", "shared",
           "application.cpp application.hpp project.hpp internal.hpp content.cpp frame.cpp")
_SOURCES = {
    "windows": (
        ("shells/windows_dx12/library", "windows", "main.cpp window.cpp window.hpp"),
        ("templates/library/windows", "windows", "Game.csproj CMakeLists.txt"),
        ("engine/modules/coreclr", "coreclr", "coreclr_launcher.hpp coreclr_launcher.cpp"),
    ),
    "web": (
        ("shells/web/library", "web", "host.cpp"),
        ("templates/library/web", "web", "index.html main.js native.js CMakeLists.txt"),
        ("engine/modules/managed/web", "managed", "NovaBrowser.csproj Browser.cs bootstrap.js opacity.cpp"),
    ),
    "android": (
        ("shells/android/library", "android", "host.cpp native_activity.cpp"),
        ("templates/library/android", "android", "CMakeLists.txt AndroidManifest.xml"),
        ("engine/modules/managed/android", "managed", "NovaAndroid.csproj MainActivity.cs"),
    ),
    "ios": (
        ("shells/ios/library", "ios", "host.hpp host.mm"),
        ("templates/library/ios", "ios", "CMakeLists.txt Info.plist.in"),
        ("engine/modules/managed/ios", "managed", "NovaIos.csproj AppDelegate.cs"),
    ),
}
_ENTRY = {"windows": ("NovaGame.exe", "d3d12"), "web": ("index.html", "webgl2"),
          "android": ("NovaGame.apk", "gles3"), "ios": ("NovaGame.ipa", "metal")}
_ANDROID_BACKENDS = ("gles3", "vulkan")
_IOS_BACKENDS = ("metal",)
_ABI = {"development": 1, "shipping": 3}
_LANGUAGES = ("native", "managed")


def _check(condition, message):
    if not condition:
        raise ValueError(message)


def _sha(file: Path) -> str:
    with file.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def _digest(value):
    return isinstance(value, str) and re.fullmatch("[0-9a-f]{64}", value) is not None


def _canonical(obj) -> bytes:
    return json.dumps(obj, allow_nan=False, sort_keys=True, separators=(",", ":")).encode("utf-8")


def _read(file: Path, pin: str) -> dict:
    def unique(pairs):
        obj = dict(pairs)
        _check(len(obj) == len(pairs), f"duplicate key in {file}")
        return obj

    data = file.read_bytes()
    _check(hashlib.sha256(data).hexdigest() == pin, f"digest mismatch for {file}")
    result = json.loads(data.decode("utf-8"), object_pairs_hook=unique)
    _check(isinstance(result, dict), f"expected an object in {file}")
    return result


def _publish(file: Path, obj: dict) -> str:
    pending = file.with_suffix(".pending")
    encoded = _canonical(obj) + b"\n"
    with pending.open("xb") as stream:
        stream.write(encoded)
    digest = hashlib.sha256(encoded).hexdigest()
    _check(_sha(pending) == digest, f"short write to {pending}")
    pending.rename(file)
    return digest


def _activate(folder, receipt):
    # app/ is the publication boundary. Never expose an executable under
    # that name until its complete receipt is on disk.
    manifest = folder / "receipt.json"
    pin = _publish(manifest, receipt)
    try:
        (folder / "staging").rename(folder / "app")
    except OSError:
        manifest.rename(folder / "receipt.pending")
        raise
    return pin


def _plain(path: Path):
    attrs = path.lstat()
    _check(not stat.S_ISLNK(attrs.st_mode) and
           not getattr(attrs, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT,
           f"linked entry at {path}")
    _check(stat.S_ISDIR(attrs.st_mode) or stat.S_ISREG(attrs.st_mode), f"unexpected entry at {path}")


def _files(directory: Path, *, exclude: str | None = None) -> dict:
    """Use actual directory entries, never relative names from a received manifest."""
    _plain(directory)
    result = {}

    def collect(base):
        for path in sorted(base.iterdir()):
            _plain(path)
            if path.is_dir():
                collect(path)
            else:
                name = path.relative_to(directory).as_posix()
                if name != exclude:
                    result[name] = _sha(path)

    collect(directory)
    _check(len({k.casefold() for k in result}) == len(result), f"ambiguous file names in {directory}")
    return result


def _match(actual, expected, folder):
    if actual != expected:
        bad = sorted(k for k in actual.keys() | expected.keys() if actual.get(k) != expected.get(k))
        raise ValueError(f"changed, missing or unexpected file in {folder}: {bad[:3]}")


def _fresh(output: Path, *inputs: Path) -> Path:
    dest = output.resolve()
    for path in inputs:
        _check(not dest.is_relative_to(path.resolve(strict=True)), f"output inside input {path}")
    output.mkdir(parents=True, exist_ok=False)
    return dest


def _templates(target):
    for origin, folder, files in (_COMMON, *_SOURCES[target]):
        for name in files.split():
            yield f"src/{folder}/{name}", _HERE.parents[1] / origin / name
    for name in ("nova_platform.py", "nova_builder/__init__.py", "nova_builder/platform.py",
                 f"nova_builder/platform_{target}.py"):
        yield name, _HERE / name


def _language(sdk, target, files):
    name = "language/share/NovaLanguage/manifest.json"
    meta = _read(sdk / name, files[name])
    _check(meta["platform"] == target and meta["callConvention"] == "cdecl"
           and meta["abiVersion"] == 1 and _digest(meta["buildId"]), "wrong language SDK")
    return meta["buildId"]


def export(*, sdk: Path, sdk_pin: str, target: str, out: Path) -> dict:
    """Bundle the installed public prefixes and exactly one platform's host sources."""
    files = _read(sdk.parent / "sdk.json", sdk_pin)
    _match(_files(sdk), files, sdk)
    language = _language(sdk, target, files)
    templates = dict(_templates(target))
    dest = _fresh(out, sdk, _HERE.parents[1])
    expected = {"sdk/" + k: v for k, v in files.items()}
    for name, origin in templates.items():
        _plain(origin)
        expected[name] = _sha(origin)
        (dest / name).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(origin, dest / name)
    shutil.copytree(sdk, dest / "sdk", copy_function=shutil.copyfile)
    _match(_files(dest), expected, dest)
    _match(_files(sdk), files, sdk)
    _check(_sha(sdk.parent / "sdk.json") == sdk_pin and
           all(_sha(p) == expected[k] for k, p in templates.items()), "inputs changed during export")
    kit = dict(schema="nova.platform.kit.v1", target=target, sdkSha256=sdk_pin,
               languageBuildId=language, files=expected)
    return dict(target=target, kit=_publish(dest / "kit.json", kit), files=len(expected))


def _kit(pin):
    kit = _read(_HERE / "kit.json", pin)
    _check(kit["schema"] == "nova.platform.kit.v1" and kit["target"] in _ENTRY, "wrong platform kit")
    _match(_files(_HERE, exclude="kit.json"), kit["files"], _HERE)
    return kit


def _content(folder: Path, pin: str, target: str, profile: str) -> dict:
    delivery = _read(folder / "delivery.json", pin)
    _check(delivery["schema"] == "nova.library.delivery.v1" and delivery["linked"] is False
           and delivery["target"] == target and delivery["profile"] == profile
           and type(delivery["abi"]) is int and delivery["abi"] == _ABI[profile],
           f"wrong content target, profile or ABI at {folder}")
    keys = ("buildId", "compatibility", "contentRevision")
    _check(all(_digest(delivery[key]) for key in keys), f"invalid content identities at {folder}")
    revision = delivery["contentRevision"]
    _check(delivery["catalog"] == dict(file="catalog.json", sha256=revision),
           f"wrong catalog descriptor at {folder}")
    files = _files(folder)
    catalog = _read(folder / "catalog.json", revision)
    _check(catalog["schema"] == "nova.library.catalog" and catalog["version"] == 1
           and catalog["target"] == target and catalog["compatibility"] == delivery["compatibility"]
           and delivery["packs"] == catalog["packs"] and set(delivery["packs"]) == {"startup", "onDemand"},
           f"incompatible catalog or pack set at {folder}")
    expected = {"delivery.json": pin, "catalog.json": revision}
    for group, pack in delivery["packs"].items():
        name = group + ".pack"
        expected[name] = pack["sha256"]
        _check(pack["file"] == name and type(pack["size"]) is int and (folder / name).stat().st_size == pack["size"],
               f"wrong pack descriptor at {folder / name}")
        with (folder / name).open("rb") as stream:
            header = stream.read(48)
        _check(header[:4] == b"NPK1" and header[16:].hex() == delivery["compatibility"],
               f"incompatible pack at {folder / name}")
    if profile == "development":
        source = "sources.json"
        expected[source] = delivery["sourceMap"]["sha256"]
        _check(delivery["sourceMap"]["file"] == source, f"wrong source map at {folder}")
        mapping = _read(folder / source, expected[source])
        _check(mapping["buildId"] == delivery["buildId"] and mapping["contentRevision"] == revision
               and mapping["groups"] == catalog["graph"]["groups"]
               and set(mapping["assets"]) == set(catalog["assets"]), f"unrelated source map at {folder}")
    else:
        _check("sourceMap" not in delivery, f"source map forbidden in shipping at {folder}")
    _match(files, expected, folder)
    return dict(delivery=pin, **{k: delivery[k] for k in keys})


def _pair(base, base_pin, alternate, alternate_pin, target, profile):
    p = _content(base, base_pin, target, profile)
    q = _content(alternate, alternate_pin, target, profile)
    _check(p["buildId"] == q["buildId"] and p["compatibility"] == q["compatibility"]
           and p["contentRevision"] != q["contentRevision"], "expected two distinct compatible content revisions")
    return {"p": p, "q": q}


def _header(contents, abi):
    rows = [f'    {{"{name}", "{item["compatibility"]}",\n     "{item["delivery"]}"}},'
            for name, item in contents.items()]
    return "\n".join(['#pragma once', '#include "application.hpp"', "", "namespace nova::app {",
                      f"inline constexpr uint32_t kAbi = {abi};", "inline constexpr Package kPackages[2] = {",
                      *rows, "};", "} // namespace nova::app", ""])


def _tools(target, managed, options):
    if target == "ios":
        from . import platform_ios
        platform_ios.require_macos_host()
    paths = {"cmake": "cmake", "ninja": "ninja"}
    if target == "windows":
        paths.update(compiler="cl", linker="link", inspector="dumpbin")
    files = {}
    for key, name in paths.items():
        found = shutil.which(name)
        _check(found, f"missing tool {name} for {target}")
        files[key] = _sha(Path(found))
        if key == "compiler":
            for component in ("c1xx.dll", "c2.dll"):
                files[component] = _sha(Path(found).with_name(component))
    if managed:
        # The dotnet host is shared across SDK patches. Identify the SDK
        # selected in the build tree, including its actual C# compiler.
        host = options["dotnet"]
        probe = options["probe"]
        env = dict(os.environ, DOTNET_ROOT=str(host.parent), DOTNET_CLI_HOME=str(probe),
                   DOTNET_NOLOGO="1", DOTNET_CLI_TELEMETRY_OPTOUT="1",
                   DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true")
        version = subprocess.run([host, "--version"], cwd=probe, env=env, stdout=subprocess.PIPE)
        sdk = version.stdout.decode("utf-8-sig").strip()
        _check(version.returncode == 0 and re.fullmatch(r"10\.0\.\d+", sdk), "expected a .NET 10 SDK")
        files.update(dotnet=_sha(host), dotnetSdk=sdk)
        for name in ("MSBuild.dll", "Roslyn/bincore/csc.dll", "Roslyn/bincore/Microsoft.CodeAnalysis.CSharp.dll"):
            files[name] = _sha(host.parent / "sdk" / sdk / name)
        if target == "windows":
            from .platform_windows import _runtime
            runtime, fxr, framework = _runtime(host.parent)
            files.update(runtime=runtime, hostfxr=_sha(host.parent / fxr),
                         framework=hashlib.sha256(_canonical(_files(host.parent / framework))).hexdigest())
    if target == "web":
        em = options["emscripten"]
        files["em++"] = _sha(em / ("em++.bat" if sys.platform == "win32" else "em++"))
        files["emcc"] = _sha(em / "emcc.py")
        for tool in ("clang++", "wasm-ld", "wasm-opt"):
            binary = em.parent / "bin" / (tool + ".exe" if sys.platform == "win32" else tool)
            if binary.is_file():
                files[tool] = _sha(binary)
        files["node"] = _sha(options["build_node"])
        files["toolchain"] = _sha(em / "cmake/Modules/Platform/Emscripten.cmake")
        _check(options["cache"].is_dir(), "missing Emscripten cache")
        if managed:
            _check(options["feed"].is_dir(), "missing local .NET Web feed")
            files["feed"] = hashlib.sha256(_canonical(_files(options["feed"]))).hexdigest()
    if target == "android":
        ndk = options["ndk"]
        files["ndkToolchain"] = _sha(ndk / "build/cmake/android.toolchain.cmake")
        android_sdk = options["android_sdk"]
        bt_versions = sorted(p for p in (android_sdk / "build-tools").iterdir() if p.is_dir())
        _check(bool(bt_versions), "missing Android build-tools")
        bt = bt_versions[-1]
        aapt2 = bt / ("aapt2.exe" if sys.platform == "win32" else "aapt2")
        files["aapt2"] = _sha(aapt2)
        files["backend"] = options.get("backend", "gles3")
    if target == "ios":
        from . import platform_ios
        probe_env = os.environ.copy()
        xcode = options.get("xcode")
        if xcode is not None:
            dev_dir = xcode / "Contents/Developer" if (xcode / "Contents/Developer").is_dir() else xcode
            _check(dev_dir.is_dir(), f"invalid Xcode developer directory: {xcode}")
            probe_env["DEVELOPER_DIR"] = str(dev_dir)
        xcodebuild = shutil.which("xcodebuild", path=probe_env.get("PATH"))
        xcrun = shutil.which("xcrun", path=probe_env.get("PATH"))
        _check(xcodebuild, "missing tool xcodebuild for ios")
        _check(xcrun, "missing tool xcrun for ios")
        files["xcodebuild"] = _sha(Path(xcodebuild))
        files["xcrun"] = _sha(Path(xcrun))
        ver = subprocess.run([xcodebuild, "-version"], env=probe_env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        _check(ver.returncode == 0, "xcodebuild -version failed for ios")
        xcode_ver, _, xcode_build = platform_ios.parse_xcodebuild_version_output(
            ver.stdout.decode("utf-8-sig", errors="replace")
        )
        files["xcodeVersion"] = xcode_ver
        files["xcodeBuild"] = xcode_build
        files["backend"] = "metal"
        files["minimumOS"] = platform_ios.IOS_MIN_VERSION_STR
        files["targetTriple"] = platform_ios.TARGET_TRIPLE
    return files


def _linked_image(app: Path, receipt: dict):
    """Catch a stale link or mixed publish tree before freezing its file list."""
    target = receipt["target"]
    windows = target == "windows"
    managed = receipt["language"] == "managed"
    if target == "android":
        import zipfile
        apk = app / "NovaGame.apk"
        _check(apk.is_file(), "missing NovaGame.apk")
        with zipfile.ZipFile(apk, "r") as zf:
            names = set(zf.namelist())
            _check("lib/arm64-v8a/libnova_android_host.so" in names, "missing arm64 host shared library in APK")
            payload = zf.read("lib/arm64-v8a/libnova_android_host.so")
            identifiers = [receipt["buildId"], *(entry["delivery"] for entry in receipt["content"].values())]
            _check(all(key.encode("ascii") in payload for key in identifiers),
                   "Android host library does not match application or content identity")
            for slot in ("p", "q"):
                for fname in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack"):
                    asset_name = f"assets/{slot}/{fname}"
                    _check(asset_name in names, f"missing {asset_name} in APK")
                    _check(hashlib.sha256(zf.read(asset_name)).hexdigest() == receipt["files"][f"{slot}/{fname}"],
                           f"APK asset mismatch for {asset_name}")
            if receipt["profile"] == "shipping":
                _check(not any(n.endswith("sources.json") for n in names), "shipping APK contains sources.json")
            if managed:
                _check("lib/arm64-v8a/libcoreclr.so" in names, "managed Android APK missing libcoreclr.so")
            else:
                _check("lib/arm64-v8a/libcoreclr.so" not in names and not any(n.endswith(".dll") for n in names),
                       "native Android APK must not embed CoreCLR or managed assemblies")
        return
    if target == "ios":
        import zipfile
        from . import platform_ios
        ipa = app / "NovaGame.ipa"
        _check(ipa.is_file(), "missing NovaGame.ipa")
        with zipfile.ZipFile(ipa, "r") as zf:
            names = set(zf.namelist())
            plist_entry = "Payload/NovaGame.app/Info.plist"
            exe_entry = "Payload/NovaGame.app/NovaGame"
            _check(plist_entry in names, "missing Payload/NovaGame.app/Info.plist in IPA")
            _check(exe_entry in names, "missing Payload/NovaGame.app/NovaGame in IPA")
            plist_bytes = zf.read(plist_entry)
            platform_ios.check_info_plist(plist_bytes, expected_build_id=receipt["buildId"])
            payload = zf.read(exe_entry)
            platform_ios.inspect_macho_binary(
                payload,
                expected_min_ios=platform_ios.IOS_MIN_VERSION_PACKED,
                require_system_frameworks=True,
            )
            identifiers = [receipt["buildId"], *(entry["delivery"] for entry in receipt["content"].values())]
            _check(all(key.encode("ascii") in payload for key in identifiers),
                   "iOS host executable does not match application or content identity")
            for slot in ("p", "q"):
                for fname in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack"):
                    asset_name = f"Payload/NovaGame.app/{slot}/{fname}"
                    _check(asset_name in names, f"missing {asset_name} in IPA")
                    _check(hashlib.sha256(zf.read(asset_name)).hexdigest() == receipt["files"][f"{slot}/{fname}"],
                           f"IPA asset mismatch for {asset_name}")
            for entry in sorted(names):
                if entry.endswith("/"):
                    continue
                low = entry.lower()
                rel = entry[len("Payload/NovaGame.app/"):] if entry.startswith("Payload/NovaGame.app/") else entry
                rel_low = rel.lower()
                _check(
                    not rel_low.startswith("frameworks/")
                    and ".framework/" not in low
                    and ".xcframework/" not in low
                    and not any(low.endswith(sfx) for sfx in platform_ios.FORBIDDEN_BUNDLE_SUFFIXES),
                    f"iOS IPA violates App Store static-only policy: {entry}",
                )
            if receipt["profile"] == "shipping":
                _check(not any(n.lower().endswith("sources.json") for n in names),
                       "shipping IPA contains sources.json")
                for sym in platform_ios.FORBIDDEN_SHIPPING_SYMBOLS:
                    _check(sym.encode("ascii") not in payload,
                           f"shipping IPA contains forbidden development symbol {sym}")
                platform_ios._scan_text_for_local_paths(payload, exe_entry)
                platform_ios._scan_text_for_local_paths(plist_bytes, plist_entry)
            if managed:
                managed_markers = (
                    b"Desktop.Game.Enter", b"Nova.IosHost", b"NovaMetalView",
                    b"NovaIos", b"System.Private.CoreLib", b"Microsoft.iOS", b"Nova.Language",
                )
                has_marker = any(m in payload for m in managed_markers)
                has_aot = any(n.lower().endswith((".dll", ".aotdata")) for n in names)
                _check(has_marker or has_aot, "managed iOS IPA missing managed runtime or entry evidence")
            else:
                _check(
                    not any(
                        n.lower().endswith((".dll", ".aotdata"))
                        or "coreclr" in n.lower()
                        or "monosgen" in n.lower()
                        for n in names
                    ),
                    "native iOS IPA must not embed managed assemblies or VM runtimes",
                )
        return
    if windows:
        binary = app / "NovaGame.exe"
    elif not managed:
        binary = app / "nova.wasm"
    else:
        runtime = app / "_framework"
        loader = (runtime / "dotnet.js").read_text("utf-8")
        images = {}
        for stem in ("dotnet.native", "NovaBrowser"):
            matches = list(runtime.glob(stem + ".*.wasm"))
            _check(len(matches) == 1, f"missing or ambiguous {stem} payload")
            name = matches[0].name
            digest = bytes.fromhex(receipt["files"]["_framework/" + name])
            integrity = "sha256-" + base64.b64encode(digest).decode("ascii")
            pattern = r'"name"\s*:\s*"' + re.escape(name) + r'"\s*,\s*"hash"\s*:\s*"' + re.escape(integrity) + '"'
            _check(re.search(pattern, loader), f"browser loader does not match {name}")
            images[stem] = matches[0]
        binary = images["dotnet.native"]
    payload = binary.read_bytes()
    identifiers = [receipt["buildId"], *(entry["delivery"] for entry in receipt["content"].values())]
    if windows:
        identifiers.append(receipt["languageBuildId"])
        if managed:
            for name in ("Game.dll", "Game.deps.json", "Game.runtimeconfig.json"):
                _check(bytes.fromhex(receipt["files"][name]) in payload, f"Windows loader does not match {name}")
    _check(all(key.encode("ascii") in payload for key in identifiers),
           f"linked program does not match the application or its content: {binary.name}")


def _deployment(app: Path, receipt: dict):
    target, profile, language = (receipt[k] for k in ("target", "profile", "language"))
    _check(target in _ENTRY and profile in _ABI and language in _LANGUAGES, "invalid application variant")
    expected_entry, expected_backend = _ENTRY[target]
    valid_backend = (receipt["backend"] in _ANDROID_BACKENDS) if target == "android" else (receipt["backend"] == expected_backend)
    _check(receipt["schema"] == "nova.platform.app.v1" and receipt["linked"] is True
           and receipt["entry"] == expected_entry and valid_backend, "wrong application or entry")
    inputs = receipt["inputs"]
    _check(receipt["buildId"] == hashlib.sha256(_canonical(inputs)).hexdigest()
           and (inputs["target"], inputs["profile"], inputs["language"], inputs["abi"]) ==
           (target, profile, language, _ABI[profile]) and inputs["content"] == receipt["content"]
           and _digest(receipt["sdkBuildId"]) and receipt["sdkBuildId"] == receipt["languageBuildId"]
           and inputs["languageBuildId"] == receipt["languageBuildId"], "application identity mismatch")
    _match(_files(app), receipt["files"], app)
    content = receipt["content"]
    actual = _pair(app / "p", content["p"]["delivery"], app / "q", content["q"]["delivery"], target, profile)
    _check(actual == content, "content mismatch")
    paths = {name for name in receipt["files"] if not name.startswith(("p/", "q/"))}
    required = {receipt["entry"]}
    managed = language == "managed"
    if target == "windows":
        if managed:
            required.update(("Game.dll", "Game.deps.json", "Game.runtimeconfig.json", receipt["runtime"]["hostfxr"]))
            paths = {name for name in paths if not name.startswith("dotnet/")}
            paths.add(receipt["runtime"]["hostfxr"])
    elif target in ("android", "ios"):
        pass
    else:
        required.update(("main.js", "bootstrap.js"))
        if managed:
            required.add("_framework/dotnet.js")
            _check(sum(name.startswith("_framework/dotnet.native.") and name.endswith(".wasm")
                       for name in paths) == 1, "wrong browser-wasm runtime")
            paths = {name for name in paths if not name.startswith("_framework/") or name == "_framework/dotnet.js"}
        else:
            required.update(("nova.js", "nova.wasm"))
    _check(paths == required and all(name in receipt["files"] and (app / name).stat().st_size
                                     for name in required), "unexpected application layout")
    _linked_image(app, receipt)


def verify(*, package: Path, pin: str) -> dict:
    receipt = _read(package / "receipt.json", pin)
    _deployment(package / "app", receipt)
    return dict(receipt=pin, buildId=receipt["buildId"], files=len(receipt["files"]), entry=receipt["entry"])


def build(*, kit_pin: str, project: Path, base: Path, base_pin: str, alternate: Path,
          alternate_pin: str, language: str, profile: str, out: Path, jobs: int, **paths) -> dict:
    kit = _kit(kit_pin)
    target = kit["target"]
    managed = language == "managed"
    _check(language in _LANGUAGES and profile in _ABI and jobs > 0, "invalid application options")
    required = (["dotnet"] if managed else [])
    if target == "web":
        required += ["emscripten", "cache", "build_node"]
        if managed:
            required.append("feed")
    elif target == "android":
        required += ["ndk", "android_sdk", "java"]
    options = {"jobs": jobs}
    if target == "android":
        backend_name = paths.get("backend") or "gles3"
        _check(backend_name in _ANDROID_BACKENDS, f"unsupported Android backend {backend_name}")
        options["backend"] = backend_name
        if paths.get("nuget_cache"):
            options["nuget_cache"] = paths["nuget_cache"].resolve(strict=True)
    elif target == "ios":
        from . import platform_ios
        backend_name = paths.get("backend") or "metal"
        _check(backend_name in _IOS_BACKENDS,
               f"unsupported iOS backend {backend_name} (ADR-0031 permits metal only)")
        options["backend"] = backend_name
        for opt_path in ("xcode", "nuget_cache", "provisioning_profile", "entitlements"):
            if paths.get(opt_path):
                options[opt_path] = Path(paths[opt_path]).resolve(strict=True)
        for opt_str in ("bundle_id", "app_version", "build_number", "signing_identity"):
            if paths.get(opt_str):
                options[opt_str] = str(paths[opt_str])
    for name in required:
        _check(paths.get(name), f"missing --{name.replace('_', '-')}")
        options[name] = paths[name].resolve(strict=True)
    if target == "ios":
        from . import platform_ios
        platform_ios.require_macos_host()
    project_files = _files(project)
    _check(project_files.keys() == _PROJECT, f"expected project files {sorted(_PROJECT)}")
    content = _pair(base, base_pin, alternate, alternate_pin, target, profile)
    dest = _fresh(out, _HERE, project, base, alternate, *(options[name] for name in required))
    if managed:
        options["probe"] = dest / "tool-check"
        options["probe"].mkdir()
    tools = _tools(target, managed, options)
    source, work, staging = dest / "src", dest / "work", dest / "staging"
    work.mkdir()
    shutil.copytree(_HERE / "src", source)
    shutil.copytree(project, source / "project")
    shutil.copytree(base, staging / "p")
    shutil.copytree(alternate, staging / "q")
    _check(_pair(staging / "p", base_pin, staging / "q", alternate_pin, target, profile) == content,
           "content changed during copy")
    abi = _ABI[profile]
    header = _header(content, abi).encode("ascii")
    (source / "generated").mkdir()
    (source / "generated/packages.hpp").write_bytes(header)
    expected = {name[4:]: digest for name, digest in kit["files"].items() if name.startswith("src/")}
    expected.update({"project/" + name: digest for name, digest in project_files.items()})
    expected["generated/packages.hpp"] = hashlib.sha256(header).hexdigest()
    _match(_files(source), expected, source)
    inputs = dict(target=target, language=language, profile=profile, abi=abi, kit=kit_pin,
                  languageBuildId=kit["languageBuildId"], sdkSha256=kit["sdkSha256"], tools=tools,
                  project=project_files, sources=expected, content=content)
    build_id = hashlib.sha256(_canonical(inputs)).hexdigest()
    backend = importlib.import_module(f".platform_{target}", __package__)
    result = backend.build(source=source, sdk=_HERE / "sdk", work=work, output=staging, managed=managed,
                           development=profile == "development", build_id=build_id, options=options)
    _check(result.pop("buildId", build_id) == build_id and result["languageBuildId"] == kit["languageBuildId"],
           "backend returned a different build identity")
    _check(result["archives"] and all(_digest(v) and kit["files"].get("sdk/" + k) == v
                                      for k, v in result["archives"].items()), "wrong link inputs")
    link_map = (work / result["map"]).resolve(strict=True)
    _check(link_map.is_relative_to(work) and link_map.stat().st_size, "missing link map")
    if managed and target == "windows":
        runtime = result["runtime"]
        framework = staging / "dotnet/shared/Microsoft.NETCore.App" / tools["runtime"]
        source_framework = _files(options["dotnet"].parent / "shared/Microsoft.NETCore.App" / tools["runtime"])
        expected_framework = backend.expected_framework_files(source_framework, development=profile == "development")
        _check(runtime["version"] == tools["runtime"] and runtime["sdk"] == tools["dotnetSdk"]
               and _sha(staging / runtime["hostfxr"]) == tools["hostfxr"]
               and hashlib.sha256(_canonical(source_framework)).hexdigest() == tools["framework"]
               and _files(framework) == expected_framework,
               "packaged CoreCLR differs from the selected toolchain")
    _kit(kit_pin)
    _match(_files(project), project_files, project)
    _match(_files(source), expected, source)
    _check(_pair(base, base_pin, alternate, alternate_pin, target, profile) == content
           and _tools(target, managed, options) == tools, "inputs changed during compilation")
    receipt = dict(schema="nova.platform.app.v1", target=target, language=language, profile=profile, linked=True,
                   buildId=build_id, sdkBuildId=kit["languageBuildId"], content=content, inputs=inputs,
                   files=_files(staging), mapSha256=_sha(link_map), **result)
    _deployment(staging, receipt)
    pin = _activate(dest, receipt)
    return dict(receipt=pin, buildId=build_id, files=len(receipt["files"]), entry=receipt["entry"])


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    commands = parser.add_subparsers(dest="operation", required=True)
    pack = commands.add_parser("export", help="install one target SDK and its templates", allow_abbrev=False)
    pack.add_argument("--target", required=True, choices=_ENTRY)
    pack.add_argument("--sdk", required=True, type=Path, help="public SDK directory, adjacent to sdk.json")
    pack.add_argument("--sdk-pin", required=True, help="SHA-256 of sdk.json")
    pack.add_argument("--out", required=True, type=Path)
    app = commands.add_parser("build", help="run the installed tool in a fresh output directory", allow_abbrev=False)
    app.add_argument("--kit-pin", required=True, help="SHA-256 of the installed kit.json")
    app.add_argument("--project", required=True, type=Path)
    for name in ("base", "alternate"):
        app.add_argument("--" + name, type=Path, required=True)
        app.add_argument("--" + name + "-pin", required=True, help="SHA-256 of delivery.json")
    app.add_argument("--profile", required=True, choices=_ABI)
    app.add_argument("--language", required=True, choices=_LANGUAGES)
    app.add_argument("--jobs", type=int, default=2)
    for tool in ("dotnet", "emscripten", "cache", "build-node", "feed", "ndk", "android-sdk", "java",
                 "nuget-cache", "xcode", "provisioning-profile", "entitlements"):
        app.add_argument("--" + tool, type=Path)
    for ios_opt in ("bundle-id", "app-version", "build-number", "signing-identity"):
        app.add_argument("--" + ios_opt)
    app.add_argument("--backend", choices=_ANDROID_BACKENDS, default=None)
    app.add_argument("--out", type=Path, required=True)
    check = commands.add_parser("verify", help="verify an application against a saved receipt", allow_abbrev=False)
    check.add_argument("--package", type=Path, required=True)
    check.add_argument("--pin", required=True, help="SHA-256 recorded by build")
    options = vars(parser.parse_args(argv))
    operation = options.pop("operation")
    try:
        result = {"export": export, "build": build, "verify": verify}[operation](**options)
    except (OSError, ValueError, RuntimeError, KeyError, TypeError) as error:
        print(json.dumps(dict(operation=operation, error=str(error))), file=sys.stderr)
        return 1
    print(json.dumps(result, sort_keys=True))
    return 0
