"""Prepare two compatible LIB deliveries from a managed game's declared texture slots."""
from concurrent.futures import ThreadPoolExecutor
from hashlib import sha256
import json
from pathlib import Path
import shutil
import struct
from tempfile import TemporaryDirectory

from nova_baker import atlas
from nova_baker.library_catalog import read_catalog
from nova_baker.registry import Asset, MAX_FILE_BYTES, MAX_SOURCE_BYTES, _read_bounded
from nova_baker.source_index import _check_path
from .library_export import writable_output
from .library_project import _read, build_project
from .managed_game import THEMES, Manifest, language_root, validate_art
from .platform import _ABI, _pair


ROOT = Path(__file__).resolve().parents[3]
TARGETS = ("android", "windows", "web", "ios")
PROFILES = ("shipping", "development")


def _textures(project):
    return {name: f"{project.first_guid + index:016x}" for index, name in enumerate(project.slots)}


def texture_header(project: Manifest) -> bytes:
    """Keep the existing texture IDs and slot order in the native bridge."""
    textures = _textures(project)
    lines = ["#pragma once", f"#define NOVA_GAME_TEXTURE 0x{project.first_guid:016x}ULL",
             "#define NOVA_GAME_TEXTURES { \\"]
    for name, guid in textures.items():
        lines.append(f"    {{0x{guid}ULL, 0, 0, nova::resources::Kind::Texture}}, /* {name} */ \\")
    return ("\n".join(lines) + "\n}\n").encode("ascii")


def _write(path, value):
    path.write_bytes((json.dumps(value, sort_keys=True, indent=2) + "\n").encode("utf-8"))


def _source(project, art, destination, header, bridge):
    """Make the V05 content compiler's source tree only in the output directory."""
    folder = destination / "art"
    folder.mkdir(parents=True)
    (destination / "project.h").write_bytes(header)
    (destination / "project.cpp").write_bytes(bridge)
    events = []
    remaining = MAX_SOURCE_BYTES
    for slot, (name, guid) in enumerate(_textures(project).items()):
        key = f"{project.namespace}:art/{name}"
        image = folder / f"{name}.png"
        src = _check_path(art, image.name)
        raw = _read_bounded(src, remaining, MAX_SOURCE_BYTES, "source_budget", image.name)
        remaining -= len(raw)
        image.write_bytes(raw)
        item = {"guid": guid, "key": key, "type": "Texture"}
        event = {"allocate": guid, "key": key}
        if slot == 0:
            data = Asset(guid, image.name, "Texture", raw, (), {})
            if atlas.texture(data) != struct.pack("<4sHH4B", b"NRG1", 1, 1, 255, 255, 255, 255):
                raise ValueError(f"{name}.png must be a single opaque white pixel")
        if slot == 1:
            if len(raw) < 24 or raw[12:16] != b"IHDR":
                raise ValueError(f"{image} invalid PNG header")
            width, height = struct.unpack_from(">II", raw, 16)
            item["import"] = {"slices": [{"localId": "1", "name": "full", "rect": [0, 0, width, height]}]}
            event["locals"] = ["1"]
        _write(folder / f"{name}.png.meta", item)
        events.append(event)
    # The on-demand preview reuses a full slice of slot 1.
    startup = [item["key"] for item in events]
    preview = f"{project.namespace}:hangar/preview"
    events.append({"allocate": project.preview_guid, "key": preview, "locals": ["1"]})
    _write(folder / "preview.json", {
        "guid": project.preview_guid, "key": preview, "type": "Prefab",
        "nodes": [{"localId": "1", "image": {"guid": events[1]["allocate"], "localId": "1"}}],
    })
    _write(destination / "assets.ids.json", {"events": events})
    _write(destination / "nova.project.json", {
        "application": {"language": "C++", "entry": "project.cpp", "sources": ["project.h"]},
        "host": "default", "namespace": project.namespace,
        "modules": ["RuntimeCore", "Resources", "Scene", "Renderer2D"],
        "assetRoots": ["art"], "identityFiles": ["assets.ids.json"],
        "groups": {"startup": startup, "onDemand": [preview]},
    })


def _generators(tools):
    for package, script in (("NovaModules", ROOT / "engine/bridges/registration/generate.py"),
                            ("NovaMetadata", ROOT / "tools/binding_generator/library_metadata.py")):
        prefix = tools / "share" / package
        prefix.mkdir(parents=True)
        shutil.copyfile(script, prefix / script.name)


def _inventory(project, folder, target, compatibility):
    catalog = read_catalog(folder, target=target, compatibility=compatibility)
    assets = catalog["assets"]
    textures = _textures(project)
    if (set(assets) != {*textures.values(), project.preview_guid}
            or assets[project.preview_guid]["type"] != "Prefab"
            or assets[project.preview_guid]["pack"] != "onDemand"):
        raise ValueError(f"{folder} unexpected asset inventory")
    result = {}
    for slot, (name, guid) in enumerate(textures.items()):
        row = assets[guid]
        if (row["type"] != "Texture" or row["key"] != f"{project.namespace}:art/{name}"
                or row["pack"] != "startup" or bool(row["slices"]) != (slot == 1)):
            raise ValueError(f"{folder} invalid startup texture {name}")
        result[name] = {k: row[k] for k in ("width", "height", "sha256")}
    return result


def _cook_theme(project, out, target, profile, theme):
    work = out / "build" / target / profile / theme
    receipt = build_project(out / "source" / theme, work, tools=out / "tools", target=target,
                            profile=profile, abi=_ABI[profile])
    if set(receipt["imports"]["misses"]) != {*_textures(project).values(), project.preview_guid}:
        raise ValueError(f"{work} expected a cold cook of every asset")
    folder = out / target / profile / theme
    shutil.copytree(work / receipt["directory"], folder)
    return receipt["delivery"]["sha256"], _inventory(project, folder, target, receipt["compatibility"])


def _cook(project, out, art, bridge, pairs, jobs):
    _generators(out / "tools")
    header = texture_header(project)
    (out / "project.h").write_bytes(header)
    for theme in THEMES:
        _source(project, art / theme, out / "source" / theme, header, bridge)
    manifest = {"textures": _textures(project), "blocks": {}, "packages": {}, "header": sha256(header).hexdigest(),
                "sources": {path.relative_to(out).as_posix(): sha256(path.read_bytes()).hexdigest()
                            for path in sorted((out / "source").rglob("*")) if path.is_file()}}
    with ThreadPoolExecutor(max_workers=jobs) as pool:
        results = {(target, profile, theme): pool.submit(_cook_theme, project, out, target, profile, theme)
                   for target, profile in pairs for theme in THEMES}
        for target, profile in pairs:
            dest = out / target / profile
            pins = {}
            for theme in THEMES:
                pins[theme], blocks = results[target, profile, theme].result()
                if blocks != manifest["blocks"].setdefault(theme, blocks):
                    raise ValueError(f"{dest / theme} textures differ across targets or profiles")
            identity = _pair(dest / "p", pins["p"], dest / "q", pins["q"], target, profile)
            _write(dest / "pins.json", pins)
            manifest["packages"][f"{target}/{profile}"] = identity
    _write(out / "manifest.json", manifest)
    return manifest


def cook_project(project: Manifest, out: Path, target: str | None, profile: str | None, jobs: int, *,
                 language: Path | None = None, art: Path | None = None):
    """Publish only a complete set. A None target or profile selects all legacy combinations."""
    if (target is not None and target not in TARGETS) or (profile is not None and profile not in PROFILES):
        raise ValueError("Unknown target or profile")
    if type(jobs) is not int or not 1 <= jobs <= 16:
        raise ValueError("Expected 1 to 16 jobs")
    # The legacy --art override may supply a directory outside the source project.
    art = validate_art(project, art)
    language, sdk = language_root(language if language is not None else ROOT / "sdk/csharp", bridge_only=True)
    bridge = _read(language, "Nova.Game.cpp", MAX_FILE_BYTES)
    out = writable_output(out, ROOT)
    if out.exists():
        raise ValueError(f"Expected a new content directory: {out}")
    if any(out.is_relative_to(root) for root in (project.root, sdk, art)):
        raise ValueError("Choose a content directory outside the checkout, game, SDK and assets")
    targets = TARGETS if target is None else (target,)
    profiles = PROFILES if profile is None else (profile,)
    pairs = [(t, p) for p in profiles for t in targets]
    out.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=out.parent) as work:
        stage = Path(work) / "content"
        manifest = _cook(project, stage, art, bridge, pairs, jobs)
        if writable_output(out, ROOT) != out or out.exists():
            raise ValueError(f"Content directory changed during preparation: {out}")
        stage.rename(out)
    return manifest
