"""Bake the repository's canonical SPN1 and two RGBA texture pages through P09."""

import argparse
import struct
import subprocess
import sys
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[2] / "tools" / "asset_baker"))

from nova_baker.presentation_cook import cook_presentation
from nova_baker.registry import register


def page(rgba: bytes) -> bytes:
    def chunk(name: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + name + data + struct.pack(">I", zlib.crc32(name + data))

    rows = (b"\x00" + rgba * 256) * 256
    return (b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", 256, 256, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(rows))
            + chunk(b"IEND", b""))


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("writer", type=Path)
    parser.add_argument("work", type=Path)
    args = parser.parse_args()
    work = args.work.resolve()
    source, package = work / "source", work / "package"
    source.mkdir(parents=True, exist_ok=True)
    pages = []
    for idx, rgba in enumerate((bytes((255, 128, 32, 128)), bytes((16, 172, 255, 128)))):
        name = f"page{idx}.png"
        (source / name).write_bytes(page(rgba))
        pages.append(register(source, name, "Texture", asset_id=f"{0x21 + idx:016x}"))
    subprocess.run([args.writer.resolve(), source / "hero.spn1"], check=True)
    hero = register(source, "hero.spn1", "Spine", asset_id=f"{0x23:016x}", dependencies=pages)
    report = cook_presentation(source, package, work / "cache", "windows_d3d12", roots=[hero], allow_spine=True)
    (package / "hero.das").write_bytes((HERE / "hero.das").read_bytes())
    print(report.manifest_path)


if __name__ == "__main__":
    main()
