"""Verify a Windows application SDK without importing any modules from the installation."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import stat


MANIFEST = "application-sdk.json"
SCHEMA = "nova.application.sdk.v1"
FX = "10.0.16"
NET = "10.0.405"
FOLDER = "NovaApplicationSDK"
NATIVE = {"preview/NovaSurface.dll", "preview/NovaDirectPreview.dll", "pack/NovaSurface.dll"}
NOTICES = {"LICENSE-Godot.txt", "THIRD_PARTY_NOTICES.md"}
# Closed set of tool inputs. Adding a new bridge or source requires explicit installation.
TOOLS = {
    "README.md", "kit/verify.py", "source/Business.csproj", "source/project_source.py",
    "content/prepare.py", "build/application.py", "build/README.md",
    "signing/Issuer.csproj", "signing/Program.cs", "host/Nova.Desktop.csproj",
    "host/Entry.cs", "host/Config.cs", "host/Launcher.cs", "host/FrameLoop.cs",
    "host/boot/BusinessFormat.cs", "host/boot/BusinessStore.cs", "host/boot/BusinessBoot.cs",
    "host/dev/ApplicationHistory.cs", "host/dev/CommandHistory.cs",
    "host/window/SourceImages.cs", "host/window/Surface.Native.cs", "host/window/Surface.cs",
    "host/window/Viewport.cs", "host/window/WindowAccess.cs",
}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def canonical(data):
    return json.dumps(data, sort_keys=True, separators=(",", ":"), allow_nan=False).encode("utf-8")


def pin(raw):
    return hashlib.sha256(raw).hexdigest()


def check_pin(value):
    require(type(value) is str and re.fullmatch("[0-9a-f]{64}", value), "expected lowercase SHA-256")


def plain(path, folder=None):
    info = path.lstat()
    require(not stat.S_ISLNK(info.st_mode) and not getattr(info, "st_file_attributes", 0)
            & stat.FILE_ATTRIBUTE_REPARSE_POINT, f"linked path: {path}")
    directory = stat.S_ISDIR(info.st_mode)
    require(folder is None or folder == directory, f"wrong entry type: {path}")
    if not directory:
        require(stat.S_ISREG(info.st_mode) and info.st_nlink == 1 and info.st_size > 0,
                f"expected nonempty independent file: {path}")
    return directory


def location(path):
    path = Path(os.path.abspath(path))
    for parent in reversed(path.parents):
        if not os.path.lexists(parent):
            break
        plain(parent, True)
    return path


def destination(path, *roots):
    dest = location(path)
    require(not os.path.lexists(dest) and not any(dest.is_relative_to(location(p)) for p in roots),
            f"use a new directory outside the inputs: {dest}")
    markers = (".git", MANIFEST, "build.json", "sdk.json", "project-sdk.json", "nova.project.json",
               "runtime-sdk.json", "receipt.json", "session.json", "authoring.json")
    for parent in dest.parents:
        require(not any(os.path.lexists(parent / name) for name in markers),
                f"destination overlaps an installation or project: {parent}")
    return dest


def digest(path):
    plain(path, False)
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def valid_part(name):
    key = name.casefold()
    require(key and not key.endswith((" ", ".")) and not re.search(r'[<>:"/\\|?*\x00-\x1f]', key)
            and not re.fullmatch(r"con|prn|aux|nul|com[1-9¹²³]|lpt[1-9¹²³]", key.partition(".")[0]),
            f"ambiguous path: {name}")
    return key


def inventory(root):
    """Enumerate actual paths only. Never open a path taken from a received manifest."""
    root = location(root)
    plain(root, True)
    result, pending = {}, [root]
    while pending:
        parent = pending.pop()
        seen = set()
        for path in sorted(parent.iterdir()):
            key = valid_part(path.name)
            require(key not in seen, f"duplicate path: {path}")
            seen.add(key)
            if plain(path):
                pending.append(path)
            else:
                result[path.relative_to(root).as_posix()] = digest(path)
        require(seen, f"unexpected empty folder: {parent}")
    return result


def compare(actual, expected, label):
    require(type(expected) is dict, f"{label}: expected inventory")
    for name in sorted(expected.keys() - actual.keys()):
        raise ValueError(f"{label}: missing {name}")
    for name, value in actual.items():
        require(name in expected, f"{label}: unexpected {name}")
        require(expected[name] == value, f"{label}: changed {name}")


def document(path, expected_pin):
    check_pin(expected_pin)
    plain(path, False)
    data = path.read_bytes()
    require(pin(data) == expected_pin, f"wrong SHA-256: {path}")

    def unique(pairs):
        obj = dict(pairs)
        require(len(obj) == len(pairs), f"duplicate member: {path}")
        return obj

    result = json.loads(data.decode("utf-8"), object_pairs_hook=unique)
    require(type(result) is dict, f"expected object: {path}")
    return result


def group(files, name):
    prefix = name + "/"
    return {k[len(prefix):]: v for k, v in files.items() if k.startswith(prefix)}


def child(root, files, manifest, expected, schema):
    require(files.get(manifest) == expected, f"wrong {manifest} pin")
    doc = document(root / manifest, expected)
    require(doc["schema"] == schema, f"wrong {manifest} schema")
    compare({k: v for k, v in files.items() if k != manifest}, doc["files"], manifest)
    return doc


def verify(root, expected):
    root = location(root)
    plain(root, True)
    doc = document(root / MANIFEST, expected)
    require(doc.keys() == {"schema", "target", "sourcePin", "runtimePin", "componentPin", "files"} and
            doc["schema"] == SCHEMA and doc["target"] == "win-x64", "wrong SDK identity")
    files = inventory(root)
    require(files.pop(MANIFEST) == expected, "SDK changed during verification")
    compare(files, doc["files"], "application SDK")
    source = group(files, "NovaSDK")
    managed = group(files, "RuntimeSDK")
    windows = child(root / "NovaSDK", source, "sdk.json", doc["sourcePin"], "nova.windows.sdk.v1")
    runtime = child(root / "RuntimeSDK", managed, "runtime-sdk.json", doc["runtimePin"], "nova.runtime.sdk.v1")
    project = child(root / "RuntimeSDK/Authoring/ProjectSDK", group(managed, "Authoring/ProjectSDK"),
                    "project-sdk.json", runtime["projectPin"], "nova.project.sdk.v1")
    require(windows["target"] == "windows" and windows["components"]["architecture"] == "x64" and
            windows["components"]["backend"] == "d3d12" and windows["languageBuildId"] == project["languageBuildId"]
            and windows["kitPin"] == source["kit/kit.json"] and project["tools"] is True
            and runtime["sourcePin"] == project["sourcePin"] == doc["sourcePin"] and project["dotnet"] == NET
            and project["files"]["Nova.Scene.dll"] == runtime["scenePin"]
            and managed["Authoring/authoring.json"] == runtime["installPin"], "incompatible SDKs")

    notices, native, framework = (group(files, part) for part in ("licenses", "native", "runtime"))
    require(notices.keys() == NOTICES and notices == group(source, "licenses"), "wrong third-party notices")
    require(native.keys() == NATIVE | {"preview/NovaEffects.dll", "pack/NovaEffects.dll"}
            and native["preview/NovaEffects.dll"] == native["pack/NovaEffects.dll"]
            and native["preview/NovaSurface.dll"] != native["pack/NovaSurface.dll"], "wrong native profiles")
    base = f"shared/Microsoft.NETCore.App/{FX}/"
    fixed = {"LICENSE.txt", "ThirdPartyNotices.txt", f"host/fxr/{FX}/hostfxr.dll"}
    require({k for k in framework if not k.startswith(base)} == fixed and
            all(base + k in framework for k in ("coreclr.dll", "clrjit.dll", "hostpolicy.dll",
                                                "System.Private.CoreLib.dll")), "wrong local runtime")
    require(pin(canonical({"native": native, "runtime": framework})) == doc["componentPin"],
            "wrong component identity")
    tools = {k for k in files if k.split("/", 1)[0] not in {"NovaSDK", "RuntimeSDK", "licenses", "native", "runtime"}}
    require(tools == TOOLS, f"unexpected or missing application inputs: {sorted(tools ^ TOOLS)}")
    return dict(ok=True, pin=expected, sourcePin=doc["sourcePin"], runtimePin=doc["runtimePin"],
                componentPin=doc["componentPin"], fileCount=len(files) + 1)


class Once(argparse.Action):
    def __call__(self, parser, namespace, values, option_string=None):
        if getattr(namespace, self.dest, None) is not None:
            parser.error(f"repeated {option_string}")
        setattr(namespace, self.dest, values)


def cli(main):
    try:
        result = main()
    except (OSError, ValueError, TypeError, KeyError, RecursionError) as error:
        print(json.dumps(dict(ok=False, reason=str(error))))
        return 2
    print(json.dumps(result, sort_keys=True))
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--sdk", type=Path, action=Once)
    parser.add_argument("--sdk-pin", required=True, action=Once)
    args = parser.parse_args()
    return verify(args.sdk or Path(__file__).absolute().parents[1], args.sdk_pin)


if __name__ == "__main__":
    raise SystemExit(cli(main))
