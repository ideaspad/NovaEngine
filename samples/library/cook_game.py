"""Create a new single-version Nova LIB texture project and cook its startup pack.

The UTF-8 manifest lists 1 to 16 slots in GameFrame.Draw order, starting at 0.
Example: {"namespace":"garden","textures":["leaf.png",{"key":"tile","file":"art/T.png"}]}
PNG paths are relative to the manifest. A string declares its stem as the key.
Use lowercase letters, digits, '_' and '-' for namespaces and keys. For an
existing identity supply "guid" (a nonzero 16-digit lowercase hex string)
on an object. Otherwise the initial GUID is allocated by qualified key.
Keep the generated source/ declarations and identity history for further
edits. This bootstrap command does not migrate or overwrite existing projects.

Copy project.h into the application. Pass <target>/<profile>/p as --base and
the corresponding pins.json "p" digest as --base-pin to the platform builder.
Omit alternate arguments. This command produces content only.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
from hashlib import file_digest, sha256
import json
from pathlib import Path
import re
import shutil
import sys


ROOT = Path(__file__).resolve().parents[2]
TARGETS = ("android", "windows", "web", "ios")
PROFILES = ("shipping", "development")


def write(path, value):
    path.write_bytes((json.dumps(value, indent=2, ensure_ascii=False) + "\n").encode("utf-8"))


def checksum(path):
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def identifier(text, field):
    if not isinstance(text, str) or not re.fullmatch("[a-z0-9_-]+", text):
        raise ValueError(f"{field} must match [a-z0-9_-]+")
    return text


def load_manifest(path):
    from nova_baker.registry import MAX_FILE_BYTES, MAX_MANIFEST_BYTES, MAX_SOURCE_BYTES, document
    from nova_baker.source_index import _check_path

    with path.open("rb") as stream:
        raw = stream.read(MAX_MANIFEST_BYTES + 1)
    if len(raw) > MAX_MANIFEST_BYTES:
        raise ValueError("manifest too large")
    data = document(raw.removeprefix(b"\xef\xbb\xbf"), str(path))
    if set(data) != {"namespace", "textures"}:
        raise ValueError("expected namespace and textures")
    namespace = identifier(data["namespace"], "namespace")
    textures = data["textures"]
    if not isinstance(textures, list) or not 1 <= len(textures) <= 16:
        raise ValueError("expected 1 to 16 ordered textures")
    slots = []
    keys, guids = set(), set()
    total = 0
    for index, spec in enumerate(textures):
        field = f"textures[{index}]"
        if isinstance(spec, str):
            spec = {"key": Path(spec).stem, "file": spec}
        if not isinstance(spec, dict) or not {"key", "file"} <= spec.keys() <= {"key", "file", "guid"}:
            raise ValueError(f"{field} must be a PNG path or a key/file object with optional guid")
        name = identifier(spec["key"], field + ".key")
        key = f"{namespace}:art/{name}"
        guid = spec.get("guid", sha256(key.encode("ascii")).hexdigest()[:16])
        if not isinstance(guid, str) or not re.fullmatch("[0-9a-f]{16}", guid) or not int(guid, 16):
            raise ValueError(f"{field} invalid guid")
        if key in keys or guid in guids:
            raise ValueError(f"{field} duplicate key or guid")
        keys.add(key)
        guids.add(guid)
        image = _check_path(path.parent, spec["file"])
        if image.suffix.lower() != ".png" or not image.is_file():
            raise ValueError(f"{field} missing PNG: {image}")
        size = image.stat().st_size
        total += size
        if size > MAX_FILE_BYTES or total > MAX_SOURCE_BYTES:
            raise ValueError(f"{field} exceeds Baker source limits")
        slots.append({"key": key, "guid": guid, "file": spec["file"], "sha256": checksum(image)})
    return namespace, slots


def header(slots):
    lines = ["#pragma once", f"#define NOVA_GAME_TEXTURE 0x{slots[0]['guid']}ULL",
             "#define NOVA_GAME_TEXTURES { \\"]
    for slot in slots:
        lines.append(f"    {{0x{slot['guid']}ULL, 0, 0, nova::resources::Kind::Texture}}, \\")
    return ("\n".join(lines) + "\n}\n").encode("ascii")


def create_project(root, namespace, slots, out):
    source = out / "source"
    art = source / "art"
    art.mkdir(parents=True)
    (out / "project.h").write_bytes(header(slots))
    shutil.copyfile(out / "project.h", source / "project.h")
    shutil.copyfile(ROOT / "sdk/csharp/Nova.Game.cpp", source / "project.cpp")
    events = []
    for slot in slots:
        guid, key = slot["guid"], slot["key"]
        image = art / (guid + ".png")
        shutil.copyfile(root / slot["file"], image)
        if checksum(image) != slot["sha256"]:
            raise ValueError(f"changed PNG: {slot['file']}")
        write(art / (image.name + ".meta"), {"key": key, "guid": guid, "type": "Texture"})
        events.append({"allocate": guid, "key": key})
    write(source / "assets.ids.json", {"events": events})
    write(source / "nova.project.json", {
        "application": {"language": "C++", "entry": "project.cpp", "sources": ["project.h"]},
        "host": "default", "namespace": namespace,
        "modules": ["RuntimeCore", "Resources", "Scene", "Renderer2D"],
        "assetRoots": ["art"], "identityFiles": ["assets.ids.json"],
        "groups": {"startup": [slot["key"] for slot in slots]},
    })
    for package, script in (("NovaModules", ROOT / "engine/bridges/registration/generate.py"),
                            ("NovaMetadata", ROOT / "tools/binding_generator/library_metadata.py")):
        prefix = out / "tools/share" / package
        prefix.mkdir(parents=True)
        shutil.copyfile(script, prefix / script.name)


def cook(out, slots, target, profile):
    from nova_builder.library_project import build_project, inspect_delivery
    from nova_builder.platform import _ABI

    work = out / "build" / target / profile
    receipt = build_project(out / "source", work, target=target, tools=out / "tools",
                            profile=profile, abi=_ABI[profile])
    pin = receipt["delivery"]["sha256"]
    folder = out / target / profile / "p"
    shutil.copytree(work / receipt["directory"], folder)
    delivery = inspect_delivery(folder, target=target, compatibility=receipt["compatibility"], delivery_sha256=pin)
    if delivery["profile"] != profile or delivery["abi"] != _ABI[profile] or set(delivery["packs"]) != {"startup"}:
        raise ValueError(f"{folder} unexpected profile or pack set")
    assets = json.loads((folder / "catalog.json").read_bytes())["assets"]
    if set(assets) != {slot["guid"] for slot in slots}:
        raise ValueError(f"{folder} unexpected asset set")
    hashes = []
    for slot in slots:
        row = assets[slot["guid"]]
        if row["type"] != "Texture" or row["pack"] != "startup" or row["key"] != slot["key"] or row["slices"]:
            raise ValueError(f"{folder} wrong texture for {slot['key']}")
        hashes.append(row["sha256"])
    return pin, hashes


def build(args):
    manifest = args.manifest.resolve(strict=True)
    namespace, slots = load_manifest(manifest)
    out = args.out.resolve()
    out.mkdir(parents=True)
    create_project(manifest.parent, namespace, slots, out)
    targets = (args.target,) if args.target else TARGETS
    profiles = (args.profile,) if args.profile else PROFILES
    pairs = [(t, p) for p in profiles for t in targets]
    report = {"namespace": namespace, "textures": slots, "header": checksum(out / "project.h"), "packages": {}}
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        tasks = {(t, p): pool.submit(cook, out, slots, t, p) for t, p in pairs}
        for (target, profile), task in tasks.items():
            pin, hashes = task.result()
            if hashes != report.setdefault("blocks", hashes):
                raise ValueError(f"{target}/{profile} inconsistent texture blocks")
            report["packages"][f"{target}/{profile}"] = {"p": pin}
    # Publish pins only after every requested delivery passes readback.
    if load_manifest(manifest) != (namespace, slots):
        raise ValueError("input changed while cooking")
    for name, pins in report["packages"].items():
        write(out / name / "pins.json", pins)
        print(name, json.dumps(pins), flush=True)
    write(out / "manifest.json", report)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True, help="new directory")
    parser.add_argument("--target", choices=TARGETS)
    parser.add_argument("--profile", choices=PROFILES)
    parser.add_argument("--jobs", type=int, choices=range(1, 9), default=1)
    args = parser.parse_args()
    sys.path[:0] = [str(ROOT / "tools/asset_baker"), str(ROOT / "tools/project_builder")]
    try:
        build(args)
    except (OSError, ValueError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
