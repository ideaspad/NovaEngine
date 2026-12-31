"""Build paired Nova LIB catalogs with stable 16-slot texture tables."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from hashlib import sha256
import json
from pathlib import Path
import shutil
import struct
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
TARGETS = ("android", "windows", "web", "ios")
PROFILES = ("shipping", "development")


@dataclass(frozen=True)
class Theme:
    namespace: str
    names: tuple[str, ...]
    first_guid: int
    preview: str

    @property
    def slots(self):
        return {name: f"{self.first_guid + index:016x}" for index, name in enumerate(self.names)}


def header(spec):
    lines = ["#pragma once", f"#define NOVA_GAME_TEXTURE 0x{spec.slots[spec.names[0]]}ULL",
             "#define NOVA_GAME_TEXTURES { \\"]
    for name, guid in spec.slots.items():
        lines.append(f"    {{0x{guid}ULL, 0, 0, nova::resources::Kind::Texture}}, /* {name} */ \\")
    return ("\n".join(lines) + "\n}\n").encode("ascii")


def write(path, value):
    path.write_bytes((json.dumps(value, sort_keys=True, indent=2) + "\n").encode("utf-8"))


def source(spec, art, project, project_header, bridge):
    """Create editable material, identity and startup declarations outside the checkout."""
    from nova_baker import atlas
    from nova_baker.registry import Asset

    expected = {name + ".png" for name in spec.slots}
    actual = {p.name for p in art.iterdir()}
    if actual != expected:
        raise ValueError(f"{art} texture set mismatch: {sorted(actual ^ expected)}")
    folder = project / "art"
    folder.mkdir(parents=True)
    shutil.copyfile(project_header, project / "project.h")
    shutil.copyfile(bridge, project / "project.cpp")
    events = []
    for name, guid in spec.slots.items():
        key = f"{spec.namespace}:art/{name}"
        image = folder / f"{name}.png"
        shutil.copyfile(art / image.name, image)
        item = {"guid": guid, "key": key, "type": "Texture"}
        event = {"allocate": guid, "key": key}
        if name == spec.names[0]:
            data = Asset(guid, image.name, "Texture", image.read_bytes(), (), {})
            if atlas.texture(data) != struct.pack("<4sHH4B", b"NRG1", 1, 1, 255, 255, 255, 255):
                raise ValueError(f"{name}.png must be a single opaque white pixel")
        if name == spec.names[1]:
            with image.open("rb") as stream:
                head = stream.read(24)
            if len(head) < 24 or head[12:16] != b"IHDR":
                raise ValueError(f"{image} invalid PNG header")
            width, height = struct.unpack_from(">II", head, 16)
            item["import"] = {"slices": [{"localId": "1", "name": "full", "rect": [0, 0, width, height]}]}
            event["locals"] = ["1"]
        write(folder / f"{name}.png.meta", item)
        events.append(event)
    # The platform exports both packs. The optional hangar preview refers
    # to a full slot-1 slice instead of storing a second copy of its pixels.
    startup = [item["key"] for item in events]
    preview = f"{spec.namespace}:hangar/preview"
    events.append({"allocate": spec.preview, "key": preview, "locals": ["1"]})
    write(folder / "preview.json", {
        "guid": spec.preview, "key": preview, "type": "Prefab",
        "nodes": [{"localId": "1", "image": {"guid": spec.slots[spec.names[1]], "localId": "1"}}],
    })
    write(project / "assets.ids.json", {"events": events})
    write(project / "nova.project.json", {
        "application": {"language": "C++", "entry": "project.cpp", "sources": ["project.h"]},
        "host": "default", "namespace": spec.namespace,
        "modules": ["RuntimeCore", "Resources", "Scene", "Renderer2D"],
        "assetRoots": ["art"], "identityFiles": ["assets.ids.json"],
        "groups": {"startup": startup, "onDemand": [preview]},
    })


def generators(tools):
    for package, script in (("NovaModules", ROOT / "engine/bridges/registration/generate.py"),
                            ("NovaMetadata", ROOT / "tools/binding_generator/library_metadata.py")):
        prefix = tools / "share" / package
        prefix.mkdir(parents=True)
        shutil.copyfile(script, prefix / script.name)


def inventory(spec, folder, target, compatibility):
    from nova_baker.library_catalog import read_catalog

    catalog = read_catalog(folder, target=target, compatibility=compatibility)
    assets = catalog["assets"]
    if (set(assets) != {*spec.slots.values(), spec.preview} or assets[spec.preview]["type"] != "Prefab"
            or assets[spec.preview]["pack"] != "onDemand"):
        raise ValueError(f"{folder} unexpected asset inventory")
    result = {}
    for name, guid in spec.slots.items():
        row = assets[guid]
        if (row["type"] != "Texture" or row["key"] != f"{spec.namespace}:art/{name}"
                or row["pack"] != "startup" or bool(row["slices"]) != (name == spec.names[1])):
            raise ValueError(f"{folder} invalid startup texture {name}")
        result[name] = {k: row[k] for k in ("width", "height", "sha256")}
    return result


def cook_theme(spec, out, target, profile, theme):
    from nova_builder.library_project import build_project
    from nova_builder.platform import _ABI

    work = out / "build" / target / profile / theme
    receipt = build_project(out / "source" / theme, work, tools=out / "tools", target=target,
                            profile=profile, abi=_ABI[profile])
    if set(receipt["imports"]["misses"]) != {*spec.slots.values(), spec.preview}:
        raise ValueError(f"{work} expected a cold cook of every asset")
    folder = out / target / profile / theme
    shutil.copytree(work / receipt["directory"], folder)
    return receipt["delivery"]["sha256"], inventory(spec, folder, target, receipt["compatibility"])


def cook(spec, out, art, targets, profiles, jobs):
    from nova_builder.platform import _pair

    generators(out / "tools")
    bridge = ROOT / "sdk/csharp/Nova.Game.cpp"
    for theme in ("p", "q"):
        source(spec, art / theme, out / "source" / theme, out / "project.h", bridge)
    manifest = {"textures": spec.slots, "blocks": {}, "packages": {}, "header": sha256(header(spec)).hexdigest(),
                "sources": {path.relative_to(out).as_posix(): sha256(path.read_bytes()).hexdigest()
                            for path in sorted((out / "source").rglob("*")) if path.is_file()}}
    pairs = [(target, profile) for profile in profiles for target in targets]
    with ThreadPoolExecutor(max_workers=jobs) as pool:
        results = {(target, profile, theme): pool.submit(cook_theme, spec, out, target, profile, theme)
                   for target, profile in pairs for theme in ("p", "q")}
        for target, profile in pairs:
            dest = out / target / profile
            pins = {}
            for theme in ("p", "q"):
                pins[theme], blocks = results[target, profile, theme].result()
                if blocks != manifest["blocks"].setdefault(theme, blocks):
                    raise ValueError(f"{dest / theme} textures differ across targets or profiles")
            identity = _pair(dest / "p", pins["p"], dest / "q", pins["q"], target, profile)
            write(dest / "pins.json", pins)
            manifest["packages"][f"{target}/{profile}"] = identity
            print(target, profile, json.dumps(pins), flush=True)
    write(out / "manifest.json", manifest)


def main(spec, default_art, description):
    if len(spec.names) != 16 or len(spec.slots) != 16 or spec.preview in spec.slots.values():
        raise ValueError("Expected 16 distinct texture slots and a separate preview GUID")
    parser = argparse.ArgumentParser(description=description)
    parser.add_argument("--out", type=Path, required=True, help="new directory, or a new file for --header-only")
    parser.add_argument("--art", type=Path, default=default_art)
    parser.add_argument("--target", choices=TARGETS)
    parser.add_argument("--profile", choices=PROFILES)
    parser.add_argument("--jobs", type=int, choices=range(1, 17), default=1)
    parser.add_argument("--header-only", action="store_true")
    args = parser.parse_args()
    if args.header_only:
        with args.out.open("xb") as stream:
            stream.write(header(spec))
        return
    sys.path[:0] = [str(ROOT / "tools/asset_baker"), str(ROOT / "tools/project_builder")]
    out = args.out.resolve()
    out.mkdir(parents=True)
    (out / "project.h").write_bytes(header(spec))
    cook(spec, out, args.art.resolve(), [args.target] if args.target else TARGETS,
         [args.profile] if args.profile else PROFILES, args.jobs)
