"""Read Nova's own Android content and export the cooked RGBA8 pixels losslessly.

This reads only public game content, never code. PNGs store the exact
runtime pixels, not the compressed artist files or their ancillary chunks.
"""
import argparse
from hashlib import file_digest, sha256
import json
from pathlib import Path
import struct
import sys
from tempfile import TemporaryDirectory
import zlib
from zipfile import ZipFile


ROOT = Path(__file__).resolve().parents[3]


def png(width, height, pixels):
    if len(pixels) != width * height * 4 or not width or not height:
        raise ValueError("Invalid RGBA8 image size")

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    stride = width * 4
    rows = b"".join(b"\x00" + pixels[i:i + stride] for i in range(0, len(pixels), stride))
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr)
            + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def digest(data):
    return sha256(data).hexdigest()


NAMES = ("dusk", "planet", "runway", "rocket", "jet", "spark", "purple", "green", "alphabet")


def bake(folder, destination, compatibility):
    from nova_baker.library_catalog import write_catalog
    from nova_baker.library_graph import build_import_graph
    from nova_baker.library_groups import resolve_groups
    from nova_baker.source_index import scan_project

    index = scan_project(folder)
    graph = build_import_graph(index, resolve_groups(index), [])
    return write_catalog(destination, index, graph, target="android", compatibility=compatibility)


def recover(package, out):
    from nova_baker import atlas
    from nova_baker.library_catalog import read_catalog
    from nova_baker.registry import Asset, MAX_FILE_BYTES, MAX_MANIFEST_BYTES

    content = out / "p"
    content.mkdir()
    for name in ("delivery.json", "catalog.json", "startup.pack"):
        path = "assets/p/" + name
        if package.namelist().count(path) != 1:
            raise ValueError("Missing or duplicate " + path)
        limit = MAX_FILE_BYTES if name.endswith(".pack") else MAX_MANIFEST_BYTES
        if package.getinfo(path).file_size > limit:
            raise ValueError("Oversized " + path)
        (content / name).write_bytes(package.read(path))
    delivery = json.loads((content / "delivery.json").read_bytes())
    revision = digest((content / "catalog.json").read_bytes())
    catalog = read_catalog(content, target="android", compatibility=delivery["compatibility"])
    if (delivery["schema"] != "nova.library.delivery.v1" or delivery["target"] != "android"
            or (delivery["profile"], delivery["abi"]) not in (("development", 1), ("shipping", 3))
            or delivery["contentRevision"] != revision
            or delivery["catalog"] != {"file": "catalog.json", "sha256": revision}
            or delivery["packs"] != catalog["packs"] or set(catalog["packs"]) != {"startup"}):
        raise ValueError("Inconsistent STARPORT delivery")
    rows = catalog["assets"]
    if len(rows) != len(NAMES):
        raise ValueError("Unexpected STARPORT texture count")
    art = out / "art"
    art.mkdir()
    images = {}
    events = []
    for number, name in enumerate(NAMES, 1):
        guid = f"{0xa731000000000000 + number:016x}"
        row = rows.get(guid)
        if not row or row["type"] != "Texture" or row["key"] != "starport:" + name:
            raise ValueError("Unexpected STARPORT key " + name)
        width, height, slices = row["width"], row["height"], row["slices"]
        # The catalog reader checked NBL1, its Texture table, slices, padding
        # and all hashes. Read the RGBA8 bytes after those fixed-width fields.
        with (content / "startup.pack").open("rb") as stream:
            stream.seek(row["offset"] + 24 + 16 + 24 * len(slices))
            pixels = stream.read(width * height * 4)
        data = png(width, height, pixels)
        image = art / (name + ".png")
        decoded = atlas.texture(Asset(guid, image.name, "Texture", data, (), {}))
        if decoded != struct.pack("<4sHH", b"NRG1", width, height) + pixels:
            raise ValueError("RGBA8 round trip failed: " + name)
        image.write_bytes(data)
        meta = {"guid": guid, "key": row["key"], "type": "Texture", "import": {"slices": slices}}
        (art / (name + ".png.meta")).write_text(json.dumps(meta, indent=2) + "\n", "utf-8")
        events.append({"allocate": guid, "key": row["key"], "locals": [s["localId"] for s in slices]})
        images[name] = {"width": width, "height": height, "guid": guid,
                        "pixels": digest(pixels), "png": digest(data), "slices": len(slices)}
    (out / "assets.ids.json").write_text(json.dumps({"events": events}, indent=2) + "\n", "utf-8")
    project = {"namespace": "starport", "assetRoots": ["art"], "identityFiles": ["assets.ids.json"],
               "groups": {"startup": [event["key"] for event in events]}}
    (out / "nova.project.json").write_text(json.dumps(project, indent=2) + "\n", "utf-8")
    # Rebuild both files from the recovered PNGs and metadata. Only the
    # compatibility identifier is supplied from the original delivery.
    with TemporaryDirectory(dir=out) as temp:
        rebuilt = Path(temp)
        bake(out, rebuilt, delivery["compatibility"])
        for name in ("catalog.json", "startup.pack"):
            if (rebuilt / name).read_bytes() != (content / name).read_bytes():
                raise ValueError("Rebuilt file differs: " + name)
    return {"revision": revision, "images": images, "profile": delivery["profile"]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--apk", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    sys.path.insert(0, str(ROOT / "tools/asset_baker"))
    with args.apk.open("rb") as source:
        apk_hash = file_digest(source, "sha256").hexdigest()
        source.seek(0)
        with ZipFile(source) as package:
            args.out.mkdir(parents=True)
            result = recover(package, args.out)
    result["apk"] = args.apk.name
    result["sha256"] = apk_hash
    (args.out / "manifest.json").write_text(json.dumps(result, indent=2, ensure_ascii=False) + "\n", "utf-8")
    print(result["profile"], result["revision"], apk_hash)


if __name__ == "__main__":
    main()
