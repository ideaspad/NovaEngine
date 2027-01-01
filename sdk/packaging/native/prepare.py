"""Cook the native template's single texture with the staged Windows SDK tools."""
import argparse
import json
from pathlib import Path
import shutil
import struct
import sys
from tempfile import TemporaryDirectory
import zlib


def tile():
    """Four by three opaque texels, top left first."""
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    rows = (
        "20385cff 50d8c8ff ffb050ff 20385cff",
        "50d8c8ff fff0c8ff fff0c8ff 50d8c8ff",
        "20385cff ff7850ff 50d8c8ff 20385cff",
    )
    data = b"".join(b"\0" + bytes.fromhex(row) for row in rows)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 4, 3, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(data)) + chunk(b"IEND", b""))


def project(source, root):
    art = root / "art"
    art.mkdir(parents=True)
    for name in ("main.cpp", "content_source.hpp"):
        shutil.copyfile(source / name, root / name)
    key = "native:art/tile"
    guid = "24ce000000000001"
    (art / "tile.png").write_bytes(tile())
    (art / "tile.png.meta").write_text(json.dumps({"guid": guid, "key": key, "type": "Texture"}), "utf-8")
    (root / "assets.ids.json").write_text(json.dumps({"events": [{"allocate": guid, "key": key}]}), "utf-8")
    (root / "nova.project.json").write_text(json.dumps({
        "application": {"language": "C++", "entry": "main.cpp", "sources": ["content_source.hpp"]},
        "host": "custom", "namespace": "native",
        "modules": ["RuntimeCore", "Resources", "Renderer2D"],
        "assetRoots": ["art"], "identityFiles": ["assets.ids.json"],
        "groups": {"startup": [key]},
    }), "utf-8")


def declaration(name, data):
    lines = [f"inline constexpr {name} = {{"]
    for start in range(0, len(data), 16):
        lines.append("    " + ", ".join(f"0x{byte:02x}" for byte in data[start:start + 16]) + ",")
    return [*lines, "};"]


def prepare(sdk):
    sys.path[:0] = [str(sdk / "tools" / tool) for tool in ("asset_baker", "project_builder")]
    from nova_builder.game_content import _generators
    from nova_builder.library_project import build_project, inspect_delivery

    with TemporaryDirectory(prefix="nova-native-") as tmp:
        work = Path(tmp)
        project(sdk / "native", work / "project")
        _generators(work / "tools")
        build = work / "build"
        receipt = build_project(work / "project", build, tools=work / "tools", target="windows",
                                profile="shipping", abi=3)
        folder = build / receipt["directory"]
        digest = receipt["delivery"]["sha256"]
        delivery = inspect_delivery(folder, target="windows", compatibility=receipt["compatibility"],
                                    delivery_sha256=digest)
        files = {"delivery.json": "Delivery", "catalog.json": "Catalog", "startup.pack": "Startup"}
        if (delivery["profile"] != "shipping" or delivery["abi"] != 3
                or {path.name for path in folder.iterdir()} != files.keys()):
            raise ValueError("Expected a single startup pack in the Windows shipping profile")
        lines = ["#pragma once", "", "#include <nova/resources.hpp>", "",
                 "namespace first_frame::content {", "inline constexpr uint32_t kAbi = 3;"]
        lines += declaration("nova::resources::Digest kCompatibility", bytes.fromhex(delivery["compatibility"]))
        lines += declaration("nova::resources::Digest kDeliveryDigest", bytes.fromhex(digest))
        for file, name in files.items():
            lines += declaration(f"uint8_t k{name}[]", (folder / file).read_bytes())
        return "\n".join([*lines, "} // namespace first_frame::content", ""]).encode("ascii")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--sdk", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    data = prepare(args.sdk.resolve(strict=True))
    with args.out.open("xb") as header:
        header.write(data)
