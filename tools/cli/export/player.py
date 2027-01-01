"""Export an independently movable Windows player from a verified SDK build."""
from __future__ import annotations

from hashlib import sha256
from pathlib import Path
import re
import shutil
from tempfile import TemporaryDirectory

if __package__:
    from ..install import sdk_manifest
    from ..install.build_game import plain_files, plain_path, verify_package
else:
    import sdk_manifest
    from build_game import plain_files, plain_path, verify_package


_NOTICES = ("licenses/THIRD_PARTY_NOTICES.md", "licenses/LICENSE-Godot.txt")


def _check_archives(receipt: dict) -> None:
    # Replay the installed builder's library selection. The app pins include
    # the kit, while the receipt reports the selected archives separately.
    from kit.nova_builder import platform, platform_windows

    kit = platform._read(platform._HERE / "kit.json", receipt["inputs"]["kit"])
    sdk = platform._HERE / "sdk"
    _, libraries = platform_windows._package_paths(sdk, managed=True, development=False)
    paths = [lib.relative_to(sdk).as_posix() for lib in libraries]
    expected = {name: kit["files"]["sdk/" + name] for name in paths}
    if not isinstance(receipt.get("archives"), dict):
        raise ValueError("missing Windows shipping archives")
    platform._match(receipt["archives"], expected, "Windows shipping archives")


def _check_runtime(app: Path, receipt: dict) -> None:
    # The platform verifier pins every file but treats dotnet/ as an opaque
    # subtree. Use the installed backend's own shipping exclusions and the
    # app-local framework's dependency list, without consulting a machine SDK.
    from kit.nova_builder.platform_windows import is_shipping_excluded_runtime_file

    tools = receipt["inputs"]["tools"]
    runtime = receipt["runtime"]
    version = runtime["version"]
    fxr = f"dotnet/host/fxr/{version}/hostfxr.dll"
    if (not re.fullmatch(r"10\.0\.\d+", version) or runtime["mode"] != "app-local-jit"
            or runtime["hostfxr"] != fxr or runtime["sdk"] != tools["dotnetSdk"]
            or version != tools["runtime"] or receipt["files"].get(fxr) != tools["hostfxr"]):
        raise ValueError("expected the app-local Windows .NET runtime selected at build time")
    config = "Game.runtimeconfig.json"
    settings = sdk_manifest._object(plain_path(app / config), receipt["files"][config])[0]["runtimeOptions"]
    if (settings["rollForward"] != "Disable"
            or settings["framework"] != {"name": "Microsoft.NETCore.App", "version": version}
            or settings["configProperties"]["System.Reflection.Metadata.MetadataUpdater.IsSupported"] is not False):
        raise ValueError("Game.runtimeconfig.json must pin the packaged framework and disable hot reload")

    folder = f"dotnet/shared/Microsoft.NETCore.App/{version}"
    manifest = f"{folder}/Microsoft.NETCore.App.deps.json"
    deps, _ = sdk_manifest._object(plain_path(app / manifest), receipt["files"][manifest])
    target = deps["runtimeTarget"]["name"]
    if target != ".NETCoreApp,Version=v10.0/win-x64":
        raise ValueError("expected the Windows x64 .NET 10 runtime")
    framework = deps["targets"][target][f"Microsoft.NETCore.App.Runtime.win-x64/{version}"]
    binaries = {name for name in framework["runtime"].keys() | framework["native"].keys()
                if not is_shipping_excluded_runtime_file(name)}
    if (not {"coreclr.dll", "clrjit.dll", "hostpolicy.dll", "System.Private.CoreLib.dll"} <= binaries
            or any(not re.fullmatch(r"[\w.+-]+\.dll", name) for name in binaries)):
        raise ValueError("invalid Windows runtime dependencies")
    names = binaries | {".version", "Microsoft.NETCore.App.deps.json", "Microsoft.NETCore.App.runtimeconfig.json"}
    expected = {fxr, "dotnet/LICENSE.txt", "dotnet/ThirdPartyNotices.txt"}
    expected.update(f"{folder}/{name}" for name in names)
    actual = {name for name in receipt["files"] if name.startswith("dotnet/")}
    if actual != expected:
        raise ValueError(f"missing or unexpected shipping runtime files: {sorted(actual ^ expected)[:3]}")


def check_player(package: Path, *, pin: str | None = None) -> None:
    """Apply shipping-only checks after verify_package has validated the pinned files."""
    try:
        receipt, _ = sdk_manifest._object(plain_path(package / "receipt.json"), pin)
        if (receipt["profile"] != "shipping" or receipt["language"] != "managed"
                or receipt["target"] != "windows" or "debugSymbols" in receipt["inputs"]):
            raise ValueError("player export requires a Windows managed shipping package")
        _check_archives(receipt)
        _check_runtime(package / "app", receipt)
    except (OSError, KeyError, TypeError, AttributeError, RecursionError) as error:
        raise ValueError(f"invalid shipping package at {package}: {error}") from error


def check_licenses(*, root: Path, package: Path) -> dict[str, str]:
    """Verify the two external notices separately from the platform app receipt."""
    try:
        package = plain_path(package)
        if {path.name for path in package.iterdir()} != {"app", "receipt.json", "licenses"}:
            raise ValueError(f"unexpected player layout at {package}")
        folder = plain_path(package / "licenses")
        if {f"licenses/{path.name}" for path in folder.iterdir()} != set(_NOTICES):
            raise ValueError(f"missing or unexpected license entries at {folder}")
        expected = {}
        for name in _NOTICES:
            data = plain_path(root / name).read_bytes()
            if not data:
                raise ValueError(f"empty SDK license: {name}")
            expected[name] = sha256(data).hexdigest()
        actual = {f"licenses/{name}": digest for name, digest in plain_files(folder).items()}
        if actual != expected:
            changed = sorted(name for name in expected.keys() | actual.keys() if expected.get(name) != actual.get(name))
            raise ValueError(f"missing, changed or unexpected player licenses: {changed[:3]}")
        return actual
    except OSError as error:
        raise ValueError(f"could not verify player licenses: {error}") from error


def _copy_player(root: Path, package: Path, stage: Path) -> None:
    # Only open regular files enumerated on disk. Never copy a build tree,
    # follow a junction, or interpret a receipt key as a filesystem path.
    pending = [package / "receipt.json", package / "app"]
    while pending:
        path = plain_path(pending.pop())
        if path.is_dir():
            pending.extend(path.iterdir())
            continue
        dest = stage / path.relative_to(package)
        dest.parent.mkdir(parents=True, exist_ok=True)
        with path.open("rb") as source, dest.open("xb") as target:
            shutil.copyfileobj(source, target)
    (stage / "licenses").mkdir()
    for name in _NOTICES:
        with plain_path(root / name).open("rb") as source, (stage / name).open("xb") as target:
            shutil.copyfileobj(source, target)


def export_player(*, root: Path, installation: dict, package: Path, pin: str, out: Path) -> dict:
    """Publish app/, licenses/ and the original receipt together, preserving the caller's pin."""
    try:
        root, package = plain_path(root), plain_path(package)
        if root.is_relative_to(package) or package.is_relative_to(root):
            raise ValueError("the SDK and input package must have separate roots")
        out = plain_path(out, missing=True)
        for source in (root, package):
            if out.is_relative_to(source) or source.is_relative_to(out):
                raise ValueError(f"player output overlaps input {source}")
        if out.exists():
            raise ValueError(f"player output already exists: {out}")

        verify_package(root=root, installation=installation, package=package, pin=pin)
        check_player(package, pin=pin)
        out.parent.mkdir(parents=True, exist_ok=True)
        with TemporaryDirectory(dir=out.parent, prefix=".nova-export-") as temp:
            stage = Path(temp) / "player"
            _copy_player(root, package, stage)
            result = verify_package(root=root, installation=installation, package=stage, pin=pin)
            check_player(stage, pin=pin)
            licenses = check_licenses(root=root, package=stage)
            for name, digest in licenses.items():
                if installation["files"].get(name) != digest:
                    raise ValueError(f"license differs from the verified installation: {name}")
            if plain_path(out, missing=True).exists():
                raise ValueError(f"player output already exists: {out}")
            stage.rename(out)
        return {**result, "package": str(out), "licenses": licenses}
    except (OSError, KeyError, TypeError, AttributeError) as error:
        raise ValueError(f"unable to export player to {out}: {error}") from error
