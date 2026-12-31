"""Create two RoomGame source revisions. Only the second pixel of the texture changes."""
import argparse
import importlib.util
import json
from pathlib import Path
import struct
import zlib


HERE = Path(__file__).resolve().parent
GUID = "c400000000000006"
KEY = "rooms/lamp"
COLORS = {"red": bytes([255, 0, 0, 255]), "blue": bytes([0, 0, 255, 255])}


def _png(pixel):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    # RGBA8, filter 0. A green control pixel detects accidentally reading the whole image at (0, 0).
    header = struct.pack(">IIBBBBB", 2, 1, 8, 6, 0, 0, 0)
    row = bytes([0, 0, 255, 0, 255]) + pixel
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) +
            chunk(b"IDAT", zlib.compress(row)) + chunk(b"IEND", b""))


def _json(value):
    return (json.dumps(value, ensure_ascii=False, indent=2) + "\n").encode("utf-8")


def make_project(root: Path, types: Path, variant: str = "red") -> None:
    if variant not in COLORS:
        raise ValueError(f"unknown texture revision {variant!r}")
    spec = importlib.util.spec_from_file_location("rooms", HERE.parent / "fixture.py")
    rooms = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(rooms)
    rooms.make_project(root, types)

    gate = root / "assets/gate.json"
    document = json.loads(gate.read_bytes())
    door = next(node for node in document["children"] if node["localId"] == rooms.DOOR_NODE)
    door["image"] = dict(key=KEY, localId="7")
    gate.write_bytes(_json(document))

    history = root / "assets.ids.json"
    ledger = json.loads(history.read_bytes())
    ledger["events"].append(dict(allocate=GUID, key="game:" + KEY, locals=["7"]))
    history.write_bytes(_json(ledger))
    image = root / "assets/lamp.png"
    image.write_bytes(_png(COLORS[variant]))
    meta = dict(type="Texture", guid=GUID, key=KEY)
    meta["import"] = dict(slices=[dict(localId="7", name="lamp", rect=[1, 0, 1, 1])])
    image.with_suffix(".png.meta").write_bytes(_json(meta))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--types", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    if args.out.resolve().is_relative_to(HERE.parents[3]):
        parser.error("use a fresh directory outside the checkout")
    args.out.mkdir(parents=True)
    for name in COLORS:
        make_project(args.out / name, args.types, name)
