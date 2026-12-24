"""Small deterministic source tree. Generated image inputs live only in the test workspace."""
from pathlib import Path
import struct
import zlib

from nova_baker.registry import canonical, register


def chunk(name, payload):
    if not isinstance(name, bytes) or len(name) != 4:
        raise ValueError(f"PNG chunk name must be 4 bytes, got {name!r}")
    if not isinstance(payload, (bytes, bytearray)):
        raise ValueError("PNG chunk payload must be bytes")
    return struct.pack(">I", len(payload)) + name + payload + struct.pack(">I", zlib.crc32(name + payload))


def image(pixel, width=2, height=2):
    if (isinstance(width, bool) or isinstance(height, bool)
            or not isinstance(width, int) or not isinstance(height, int)
            or width <= 0 or height <= 0 or width > 4096 or height > 4096):
        raise ValueError(f"invalid image dimensions: {width!r}x{height!r}")
    px = bytes(pixel)
    if len(px) != 4:
        raise ValueError(f"RGBA pixel must have 4 channels, got {len(px)}")
    header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    rows = (b"\x00" + px * width) * height
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(rows, 0)) + chunk(b"IEND", b""))


def base(version):
    if isinstance(version, bool) or not isinstance(version, int) or version < 1:
        raise ValueError(f"invalid prefab version: {version!r}")
    return {"version": version, "fields": {"101": 10 * version, "102": "run" if version == 1 else "jump",
                                          "103": 1.25, "104": True}}


def populate(root):
    root = Path(root)
    root.mkdir(parents=True, exist_ok=True)
    rows = (
        ("hero.png", "Texture", image([255, 0, 0, 255]), []),
        ("star.png", "Texture", image([0, 255, 255, 255], 1), []),
        ("sprites.atlas", "Atlas", {"maxSize": 8, "premultiply": True}, ["2", "1"]),
        ("paint.material", "Material", {"shader": "sprite"}, ["3"]),
        ("hero.prefab", "Prefab", base(1), ["3"]),
        ("runner.prefab", "Prefab", {"base": "5", "overrides": {"101": 42}}, ["5"]),
        ("idle.png", "Texture", image([90, 60, 30, 128], 1, 1), []),
        ("game.scene", "Scene", {"name": "arena"}, ["6", "4"]),
    )
    for n, (path, kind, data, deps) in enumerate(rows, 1):
        (root / path).write_bytes(data if isinstance(data, bytes) else canonical(data))
        register(root, path, kind, asset_id=str(n), dependencies=deps)


def update(root):
    root = Path(root)
    (root / "hero.png").write_bytes(image([200, 100, 50, 128]))
    (root / "hero.prefab").write_bytes(canonical(base(2)))
