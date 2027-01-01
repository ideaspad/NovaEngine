"""Read the signed, single-game installation from a Windows archive, without loading it."""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import re
import stat
import zipfile

from signature import verify_signature


MANIFEST = "business/manifest.json"
SIGNATURE = "business/manifest.sig"
MODULE = "business/Game.Business.dll"
HOST = "Nova.Desktop.dll"
READER = "Nova.Assets.dll"
PREVIEW = "NovaDirectPreview.dll"
PROFILES = ("preview", "pack")
DLLS = ("Nova.Desktop", "Nova.Language", "Nova.Scene", "Nova.Assets", "Nova.SceneAssets",
        "Nova.Ui", "Nova.Effects", "Nova.Composition", "Game.Factory", "Game.Types",
        "SceneClient", "NovaSurface", "NovaEffects")


def require(test, reason):
    if not test:
        raise ValueError(reason)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def pin(value):
    require(isinstance(value, str) and re.fullmatch("[0-9a-f]{64}", value), "invalid SHA-256")
    return value


def canonical(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":"), allow_nan=False).encode()


def _unique(pairs):
    data = dict(pairs)
    require(len(data) == len(pairs), "duplicate JSON field")
    return data


def parse(raw):
    def bad(number):
        raise ValueError("invalid JSON number " + number)
    return json.loads(raw.decode("utf-8"), object_pairs_hook=_unique, parse_constant=bad)


def plain(path: Path):
    for part in (*reversed(path.parents), path):
        require(not (getattr(part.lstat(), "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT)
                and not part.is_symlink(), "reparse point: " + part.name)
    return path


def read(path, expected=None, limit=32 << 20):
    require(plain(path).is_file() and 0 < path.stat().st_size <= limit, "invalid file: " + path.name)
    raw = path.read_bytes()
    if expected is not None:
        require(sha(raw) == pin(expected), "changed: " + path.name)
    return raw


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def inventory(folder):
    """Inventory every file including extras. Reject redirectors before entering a subtree."""
    files = {}

    def walk(base, depth):
        require(depth <= 32, "directory depth")
        for item in base.iterdir():
            mode = item.lstat()
            require(not getattr(mode, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
                    and not stat.S_ISLNK(mode.st_mode), "redirected member: " + item.name)
            if stat.S_ISDIR(mode.st_mode):
                walk(item, depth + 1)
            else:
                require(stat.S_ISREG(mode.st_mode) and len(files) < 8192 and mode.st_nlink == 1,
                        "expected independent regular files")
                files[item.relative_to(folder).as_posix()] = digest(item)

    walk(plain(folder), 0)
    return files


def _portable(name):
    parts = name.split("/")
    reserved = os.path.isreserved if hasattr(os.path, "isreserved") else lambda p: Path(p).is_reserved()
    return (0 < len(name) <= 512 and all(p and not p.endswith((" ", ".")) and not os.path.isabs(p)
            and not any(c in p for c in '\\:*?"<>|') and not reserved(p) and p.isprintable()
            for p in parts))


def _unpack(path, name):
    """Only metadata is buffered. No ZIP path becomes a filesystem write."""
    files, meta = {}, {}
    total = 0
    wanted = {MANIFEST, SIGNATURE, "application.json", "declarations/nova.project.json",
              "declarations/application.json", "delivery/catalog.json", "art/delivery.json", "authoring.json"}
    prefix = name + "/"
    with zipfile.ZipFile(path) as archive:
        entries = archive.infolist()
        require(0 < len(entries) <= 8192, "unexpected member count")
        for row in entries:
            rel = row.filename[len(prefix):]
            total += row.file_size
            require(row.filename.startswith(prefix) and row.orig_filename == row.filename and _portable(rel)
                    and not stat.S_ISLNK(row.external_attr >> 16) and total <= (1 << 30)
                    and rel not in files, "invalid ZIP member")
            with archive.open(row) as stream:
                if rel in wanted:
                    require(0 < row.file_size <= 2 << 20, "metadata size")
                    meta[rel] = stream.read()
                    files[rel] = sha(meta[rel])
                else:
                    files[rel] = hashlib.file_digest(stream, "sha256").hexdigest()
    require(len({v.casefold() for v in files}) == len(files), "duplicate ZIP names")
    return files, meta


def _signed(files, meta, sdk_pin, trust_pin, profile):
    raw = meta[MANIFEST]
    manifest = parse(raw)
    base = manifest["baseline"]
    verify_signature(trust_pin, base["trust"], raw, meta[SIGNATURE])
    require(manifest["schema"] == "nova.business.v1" and manifest["version"] == "A"
            and manifest["entry"] == "Project.Game" and manifest["moduleSha256"] == files[MODULE],
            "not an installed business A")
    # The v1 issuer serializes baseline last in one pass. Hash its actual System.Text.Json
    # bytes, including escaped base64 characters, not a Python re-encoding.
    _, marker, suffix = raw.rpartition(b',"baseline":')
    require(marker and suffix.endswith(b"}") and sha(suffix[:-1]) == manifest["baselineSha256"]
            and parse(suffix[:-1]) == base, "signed baseline mismatch")
    require(base["target"] == "win-x64" and base["backend"] == "CoreCLR"
            and base["profile"] == profile and base["sdk"] == sdk_pin, "signed combination mismatch")
    require(base["files"] == {k: v for k, v in files.items() if k not in (MODULE, MANIFEST, SIGNATURE)}
            and {k for k in files if k.startswith("business/")} == {MODULE, MANIFEST, SIGNATURE},
            "signed dependency closure")
    return manifest


def _content(files, meta, profile, project, config, textures):
    slots = [k + ".png" for k in textures["slots"]]
    require(len(set(slots)) == len(slots) == 16 and config["firstGuid"] == textures["firstGuid"]
            and config["art"] == "art", "texture identity")
    if profile == "preview":
        author = parse(meta["authoring.json"])
        art = {k[4:]: v for k, v in files.items() if k.startswith("art/")}
        require(config["content"] == "project" and config["slots"] == slots
                and config["contentPin"] is None and config["buildId"] is None
                and set(art) == set(slots) and config["artPin"] == sha(canonical(art) + b"\n")
                and config["authoringPin"] == files["authoring.json"]
                and not any(k.startswith("delivery/") for k in files)
                and author["profile"] == profile and author["namespace"] == project
                and author["digest"] == files["project/types.json"], "preview content")
        require(all(files[k] == value for k, value in author["files"]["client"].items()
                    if k.endswith(".dll")), "preview client")
        return author["digest"]
    catalog = parse(meta["delivery/catalog.json"])
    art = parse(meta["art/delivery.json"])
    require(config["content"] == "delivery" and config["slots"] is None and "authoring.json" not in files
            and not any(k.casefold().startswith("project/") or
                        k.casefold().endswith((".png", ".cs", ".csproj", ".pdb", ".py")) for k in files)
            and config["contentPin"] == files["delivery/catalog.json"]
            and config["buildId"] == catalog["buildId"] == files["Game.Factory.dll"]
            and catalog["namespace"] == project and catalog["profile"] == art["profile"] == "shipping"
            and catalog["target"] == art["target"] == "windows" and art["linked"] is False
            and config["artPin"] == files["art/delivery.json"] and art["contentRevision"] == files["art/catalog.json"]
            and all(art["packs"][k]["sha256"] == files[f"art/{k}.pack"] for k in ("startup", "onDemand")),
            "pack content")
    return pin(catalog["declarations"]["sha256"])


def package(path, archive, name, profile, sdk_pin, trust_pin):
    require(re.fullmatch("[A-Za-z][A-Za-z0-9_-]{0,63}", name) and profile in PROFILES,
            "unexpected application or profile")
    require(archive["file"] == path.name == f"{name}-{profile}-win-x64.zip"
            and plain(path).stat().st_size == archive["bytes"] and digest(path) == pin(archive["pin"]),
            "archive identity")
    files, meta = _unpack(path, name)
    require(digest(path) == archive["pin"], "archive changed during verification")
    require(len(files) == archive["files"] and (PREVIEW in files) == (profile == "preview"), "archive layout")
    manifest = _signed(files, meta, sdk_pin, trust_pin, profile)
    baseline = manifest["baseline"]
    project = baseline["application"]
    app = parse(meta["declarations/application.json"])
    original = parse(meta["declarations/nova.project.json"])
    config = parse(meta["application.json"])
    require(project == app["namespace"] == original["namespace"] == config["project"]
            and app["name"] == name and original["application"]["project"] == name + ".csproj"
            and app["business"] == "A" and app["entry"] == manifest["entry"]
            and app["module"] == "Game.Business.dll" and config["sdkId"] == sdk_pin
            and config["profile"] == profile and app["width"] == config["width"]
            and app["height"] == config["height"], "application declarations")
    types = _content(files, meta, profile, project, config, original["textures"])
    runtime = baseline["runtime"]
    require(f"runtime/shared/Microsoft.NETCore.App/{runtime}/coreclr.dll" in files and
            f"runtime/host/fxr/{runtime}/hostfxr.dll" in files, "missing local runtime")
    libraries = {lib + ".dll": files[lib + ".dll"] for lib in DLLS}
    if profile == "preview":
        libraries[PREVIEW] = files[PREVIEW]
    identity = dict(project=project, name=name, profile=profile, target=baseline["target"],
                    sdkPin=sdk_pin, runtime=runtime, backend=baseline["backend"], version=manifest["version"],
                    entry=manifest["entry"], archive={k: archive[k] for k in ("file", "pin", "bytes", "files")},
                    executablePin=files[name + ".exe"], hostPin=files[HOST], modulePin=files[MODULE],
                    baselinePin=manifest["baselineSha256"], manifestPin=files[MANIFEST], signaturePin=files[SIGNATURE],
                    sourceRevision=pin(config["sourceRevision"]), typeDigest=types,
                    configurationPin=files["application.json"], declarationPin=files["declarations/application.json"],
                    projectPin=files["declarations/nova.project.json"], libraries=libraries,
                    runtimePin=sha(canonical({k: v for k, v in files.items() if k.startswith("runtime/")})),
                    contentPin=sha(canonical({k: v for k, v in files.items()
                                              if k.startswith(("art/", "project/", "delivery/"))})))
    return identity, files, config, original


def build_check(build, files, identity, config, original):
    require(build["schema"] == "nova.application.build.v1" and build["business"] == "A"
            and build["target"] == "windows-x64" and build["backend"] == "D3D12"
            and build["configuration"] == config and build["files"] == files, "build receipt")
    for k in ("sdkPin", "name", "project", "profile", "sourceRevision", "typeDigest",
              "hostPin", "modulePin", "manifestPin", "baselinePin", "archive"):
        require(identity[k] == build[k], "wrong build " + k)
    inputs = build["inputs"]
    require(sha(canonical(inputs)) == identity["sourceRevision"] and all(pin(v) for v in inputs.values())
            and inputs["Application/application.json"] == identity["declarationPin"]
            and inputs["nova.project.json"] == identity["projectPin"]
            and original["textures"]["themes"] == ["p", "q"], "source declarations")
    sources = sorted(k for k in inputs if k.startswith(("Scripts/", "Application/Game/", "Application/Badge/"))
                     and k.endswith(".cs"))
    require("Scripts/Game.cs" in sources and any(k.startswith("Application/Game/") for k in sources)
            and sorted(build["sources"]) == sources, "business source list")
    for slot in original["textures"]["slots"]:
        require(all(f"Assets/{t}/{slot}.png" in inputs for t in ("p", "q")), "missing source texture")
        if identity["profile"] == "preview":
            require(files[f"art/{slot}.png"] == inputs[f"Assets/p/{slot}.png"], "mixed source textures")
    return {k: pin(build[k]) for k in ("windowsPin", "runtimePin", "sessionPin", "presentationPin", "contentPin")}
