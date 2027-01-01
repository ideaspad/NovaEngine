"""Seal a Windows SDK installation and check it without loading code from the kit.

The installation pin covers sdk.json. Its kitPin covers the platform export,
whose sdkSha256 covers the original desktop SDK inventory. All three identities
are independent of the installation prefix.
"""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import re
import stat


_ROOT_FILES = ("nova.py", "README.md", "tools/project_builder/nova_game.py",
               "tools/cli/install/sdk_manifest.py", "kit/kit.json")
_LANGUAGE = "sdk/language/share/NovaLanguage"
_HOST = {
    "nova_builder": "__init__.py cmake_work.py platform.py platform_windows.py",
    "src/coreclr": "coreclr_launcher.cpp coreclr_launcher.hpp",
    "src/shared": "application.cpp application.hpp content.cpp frame.cpp internal.hpp project.hpp world_objects.hpp",
    "src/windows": "CMakeLists.txt Game.csproj main.cpp window.cpp window.hpp",
    "sdk/modules/share/NovaModules": "generate.py",
    _LANGUAGE: ("Nova.Game.cpp Nova.Game.cs Nova.Language.cs Nova.Language.g.cs Nova.Spatial.cs "
                "Nova.UI.cs Nova.Vfx.cs abi.json generate.py manifest.json"),
}
# Packages, public headers and imported targets required by both host profiles
# and the standalone native consumer. Modules exports Services separately.
_GRAPHICS = ("Graphics", "graphics.hpp", "Graphics")
_RESOURCES = ("Resources", "resources.hpp resources_change.hpp world_resources_bridge.hpp", "Resources WorldResources")
_PACKAGES = {
    "runtime": ("Runtime", "frame.hpp runtime.hpp", "Runtime"),
    "world": ("World", "world.hpp world_draw.hpp world_prefab.hpp world_resources.hpp", "World"),
    "modules": ("Modules", "modules.hpp services.hpp", "Services"),
    "language": ("Language", "language.h language_host.hpp", "Language"),
    "coreclr": ("CoreClr", "coreclr.hpp", "CoreClr"),
    "graphics/dev": _GRAPHICS, "graphics/ship": _GRAPHICS,
    "resources": _RESOURCES, "resources/ship": _RESOURCES,
}
_NATIVE = {
    "runtime": _PACKAGES["runtime"],
    "resources": ("Resources", "resources.hpp resources_change.hpp", "Resources"),
    "direct": ("Direct", "direct.hpp", "Direct"),
}


def _check(ok, where, reason):
    if not ok:
        raise ValueError(f"{where}: {reason}")


def _canonical(obj):
    return json.dumps(obj, sort_keys=True, separators=(",", ":"), allow_nan=False).encode("utf-8")


def _pin(value, where):
    _check(isinstance(value, str) and re.fullmatch("[0-9a-f]{64}", value), where, "expected lowercase SHA-256")


def _object(path, pin=None):
    def unique(pairs):
        result = {}
        for key, value in pairs:
            if key in result:
                raise ValueError(f"duplicate key {key!r}")
            result[key] = value
        return result

    def invalid_constant(token):
        raise ValueError(f"non-finite number {token}")

    data = path.read_bytes()
    digest = hashlib.sha256(data).hexdigest()
    if pin is not None:
        _pin(pin, path)
        _check(digest == pin, path, "SHA-256 pin mismatch")
    try:
        value = json.loads(data.decode("utf-8"), object_pairs_hook=unique, parse_constant=invalid_constant)
    except (ValueError, RecursionError) as error:
        raise ValueError(f"{path}: invalid JSON ({error})") from error
    _check(isinstance(value, dict), path, "expected a JSON object")
    return value, digest


def _directory(path):
    info = path.lstat()
    _check(not stat.S_ISLNK(info.st_mode) and
           not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT,
           path, "linked entry or reparse point")
    if stat.S_ISDIR(info.st_mode):
        return True
    _check(stat.S_ISREG(info.st_mode) and info.st_nlink == 1, path, "not a regular file or hard-linked")
    return False


def _inventory(root):
    # Walk actual directory entries only. Manifest keys never become paths.
    _check(isinstance(root, Path), root, "expected SDK root Path")
    for directory in (*reversed(root.absolute().parents), root):
        _check(_directory(directory), directory, "expected SDK directory")
    files = {}
    pending = [root]
    while pending:
        directory = pending.pop()
        names = set()
        for path in sorted(directory.iterdir()):
            name = path.name.casefold()
            _check(name not in names and not name.endswith((" ", ".")) and
                   not re.fullmatch(r"(?:con|prn|aux|nul|com[1-9]|lpt[1-9])", name.split(".")[0]) and
                   not re.search(r'[<>:"/\\|?*\x00-\x1f]', name), path, "ambiguous Windows name")
            names.add(name)
            _check(name not in {"games", "samples", "tests", ".git", ".cache", "__pycache__", "nova.project.json"}
                   and not name.endswith((".pyc", ".pyo")) and not name.startswith("test_"),
                   path, "unexpected development input")
            _check("halo" not in name, path, "Halo is not part of this SDK")
            if _directory(path):
                pending.append(path)
                continue
            with path.open("rb") as stream:
                files[path.relative_to(root).as_posix()] = hashlib.file_digest(stream, "sha256").hexdigest()
    return files


def _match(actual, declared, path):
    _check(isinstance(declared, dict), path, "expected files object")
    for key, value in declared.items():
        _check(key in actual, path, f"missing or invalid file {key!r}")
        _check(actual[key] == value, path, f"SHA-256 mismatch for {key!r}")
    for key in actual:
        _check(key in declared, path, f"unexpected file {key!r}")


def _package_files(prefix, packages):
    for folder, (package, headers, targets) in packages.items():
        base = f"{prefix}/{folder}"
        cmake = f"{base}/lib/cmake/Nova{package}"
        yield f"{cmake}/Nova{package}Config.cmake"
        yield f"{cmake}/Nova{package}ConfigVersion.cmake"
        if package in ("CoreClr", "Language"):
            yield f"{cmake}/archive.sha256"
        if package == "Modules":
            yield f"{cmake}/NovaModulesTargets.cmake"
        for header in headers.split():
            yield f"{base}/include/nova/{header}"
        for target in targets.split():
            archive = "world_resources" if target == "WorldResources" else target.lower()
            yield f"{base}/lib/nova_{archive}.lib"
            yield f"{cmake}/Nova{target}Targets.cmake"
            yield f"{cmake}/Nova{target}Targets-release.cmake"


def _required_kit_files():
    yield "nova_platform.py"
    for folder, names in _HOST.items():
        for name in names.split():
            yield f"{folder}/{name}"
    yield from _package_files("sdk", _PACKAGES)


def _expect(path, *markers):
    try:
        lines = {line.strip() for line in path.read_text(encoding="utf-8").splitlines()}
    except UnicodeError as error:
        raise ValueError(f"{path}: invalid UTF-8 ({error})") from error
    for marker in markers:
        _check(marker in lines, path, f"expected {marker!r}")


def _versions(kit, sdk, build_id):
    folder = kit / _LANGUAGE
    path = folder / "manifest.json"
    language, _ = _object(path, sdk["language/share/NovaLanguage/manifest.json"])
    for field, expected in (("schema", 1), ("platform", "windows"), ("buildId", build_id),
                            ("abiDigest", sdk["language/share/NovaLanguage/abi.json"]),
                            ("callConvention", "cdecl"), ("abiVersion", 1), ("runtimeVersion", 2)):
        value = language.get(field)
        _check(type(value) is type(expected) and value == expected, path, f"wrong {field}")
    functions = language.get("functions")
    api = functions.get("Api") if isinstance(functions, dict) else None
    _check(isinstance(api, dict) and api, path, "missing language API")
    _check("haloVersion" not in language and not any(key.casefold().startswith("halo") for key in api),
           path, "unexpected Halo declarations")
    abi, _ = _object(folder / "abi.json", language["abiDigest"])
    for key in ("abiVersion", "runtimeVersion", "callConvention", "functions", "statusCodes", "records"):
        _check(key in abi and abi[key] == language.get(key), folder / "abi.json", f"wrong {key}")

    _expect(kit / "src/windows/Game.csproj", "<TargetFramework>net10.0</TargetFramework>")
    _expect(kit / "src/windows/CMakeLists.txt", "cmake_minimum_required(VERSION 3.24)")
    prefix = kit / "sdk"
    versions = {}
    for folder, (package, _, _) in _PACKAGES.items():
        version = "2.0.0" if package == "World" else "1.0.0"
        cmake = prefix / folder / "lib/cmake" / f"Nova{package}"
        _expect(cmake / f"Nova{package}ConfigVersion.cmake", f'set(PACKAGE_VERSION "{version}")')
        versions["Nova" + package] = version
        if package in ("Language", "CoreClr"):
            archive = f"{folder}/lib/nova_{folder}.lib"
            _expect(cmake / "archive.sha256", sdk[archive])
    _expect(prefix / "language/lib/cmake/NovaLanguage/NovaLanguageConfig.cmake",
            "set(NovaLanguage_HAS_HALO OFF)", f'set(NovaLanguage_BUILD_ID "{build_id}")')
    _expect(prefix / "coreclr/lib/cmake/NovaCoreClr/NovaCoreClrConfig.cmake",
            f'if(NOT NovaLanguage_BUILD_ID STREQUAL "{build_id}" OR',
            f'NOT _clr_language_hash STREQUAL "{sdk["language/lib/nova_language.lib"]}" OR')
    for graphics, resources, strip in (("dev", "resources", "OFF"), ("ship", "resources/ship", "ON")):
        _expect(prefix / f"graphics/{graphics}/lib/cmake/NovaGraphics/NovaGraphicsConfig.cmake",
                f"set(NovaGraphics_SHIPPING {strip})", 'set(NovaGraphics_BACKEND "d3d12")',
                "set(NovaGraphics_TRACE OFF)", "set(NovaGraphics_TESTS OFF)")
        _expect(prefix / f"{resources}/lib/cmake/NovaResources/NovaResourcesTargets.cmake",
                f'NOVA_RESOURCES_SHIPPING_STRIP "{strip}"')
    for module, dev, ship in (("graphics", "graphics/dev", "graphics/ship"),
                              ("resources", "resources", "resources/ship")):
        archive = f"/lib/nova_{module}.lib"
        _check(sdk[dev + archive] != sdk[ship + archive], kit / "sdk" / (ship + archive),
               "shipping archive matches development")
    return dict(packages=versions, languageAbi=language["abiVersion"], runtimeApi=language["runtimeVersion"],
                python="3.11+", dotnetTarget="net10.0", cmake="3.24+")


def _native(root, files, sdk):
    # This prefix is a separate, core-only link closure. Runtime is copied
    # from the platform SDK. Resources and Direct are built without World.
    required = set(_package_files("native-sdk", _NATIVE))
    for name in sorted(required):
        _check(name in files, root / name, "missing native component")
        if name.startswith("native-sdk/runtime/"):
            _check(files[name] == sdk[name.removeprefix("native-sdk/")], root / name, "wrong Runtime SDK")
        if name.endswith("ConfigVersion.cmake"):
            _expect(root / name, 'set(PACKAGE_VERSION "1.0.0")')
    for name in files:
        if name.startswith("native-sdk/"):
            _check(name in required, root / name, "unexpected native component")
    _expect(root / "native-sdk/resources/lib/cmake/NovaResources/NovaResourcesTargets.cmake",
            'NOVA_RESOURCES_SHIPPING_STRIP "ON"')
    return ["native-sdk/" + name for name in _NATIVE]


def _manifest(root, files, kit_pin):
    for name in _ROOT_FILES:
        _check(name in files, root / name, "missing SDK component")
    kit_root = root / "kit"
    path = kit_root / "kit.json"
    _pin(kit_pin, path)
    kit, digest = _object(path, kit_pin)
    _check(files["kit/kit.json"] == digest, path, "changed during verification")
    _check(kit.get("schema") == "nova.platform.kit.v1" and kit.get("target") == "windows",
           path, "expected nova.platform.kit.v1 for windows")
    payload = {k[4:]: v for k, v in files.items() if k.startswith("kit/") and k != "kit/kit.json"}
    _match(payload, kit.get("files"), path)
    for name in _required_kit_files():
        _check(name in payload, kit_root / name, "missing platform component")
    # The project preparer and the installed platform builder share these
    # sources. An older export can otherwise pass both inventories in isolation.
    for name in ("__init__.py", "cmake_work.py", "platform.py"):
        shared = "nova_builder/" + name
        tool = "tools/project_builder/" + shared
        if tool in files:
            _check(files[tool] == payload[shared], root / tool, f"differs from kit/{shared}")
    sdk = {k[4:]: v for k, v in payload.items() if k.startswith("sdk/")}
    sdk_pin = hashlib.sha256(_canonical(sdk)).hexdigest()
    _check(kit.get("sdkSha256") == sdk_pin, path, "sdkSha256 does not match kit/sdk")
    build_id = kit.get("languageBuildId")
    _pin(build_id, f"{path} languageBuildId")
    versions = _versions(kit_root, sdk, build_id)
    components = dict(common=["kit/sdk/runtime", "kit/sdk/world", "kit/sdk/modules"],
                      managed=["kit/sdk/language", "kit/sdk/coreclr"],
                      development=["kit/sdk/graphics/dev", "kit/sdk/resources"],
                      shipping=["kit/sdk/graphics/ship", "kit/sdk/resources/ship"],
                      host="kit/src/windows", language="kit/" + _LANGUAGE, tools="tools", backend="d3d12",
                      architecture="x64")
    if any(name.startswith("native-sdk/") for name in files):
        components["native"] = _native(root, files, sdk)
        versions["packages"]["NovaDirect"] = "1.0.0"
    return dict(schema="nova.windows.sdk.v1", target="windows", kitPin=kit_pin, sdkPin=sdk_pin,
                languageBuildId=build_id, versions=versions, components=components, files=files)


def create(root: Path, kit_pin: str) -> str:
    """Write sdk.json once in a fresh installation and return its SHA-256."""
    try:
        files = _inventory(root)
        path = root / "sdk.json"
        _check("sdk.json" not in files, path, "installation manifest already exists")
        data = _canonical(_manifest(root, files, kit_pin)) + b"\n"
        with path.open("xb") as output:
            output.write(data)
        return hashlib.sha256(data).hexdigest()
    except OSError as error:
        raise ValueError(f"{root}: {error}") from error


def verify(root: Path, pin: str | None = None) -> dict:
    """Read-only inventory check. Supply the release pin to check the manifest's identity."""
    try:
        files = _inventory(root)
        path = root / "sdk.json"
        _check("sdk.json" in files, path, "missing installation manifest")
        manifest, digest = _object(path, pin)
        _check(files.pop("sdk.json") == digest, path, "changed during verification")
        _match(files, manifest.get("files"), path)
        expected = _manifest(root, files, manifest.get("kitPin"))
        for key, value in expected.items():
            _check(_canonical(manifest.get(key)) == _canonical(value), path, f"wrong {key}")
        _check(manifest.keys() == expected.keys(), path, "unexpected manifest fields")
        return dict(manifest, installPin=digest)
    except OSError as error:
        raise ValueError(f"{root}: {error}") from error
