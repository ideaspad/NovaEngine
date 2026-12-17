"""Small deterministic source tree. Generated image inputs live only in the test workspace."""
import struct
import zlib

from nova_baker.registry import canonical, register


def chunk(name, payload):
    return struct.pack(">I", len(payload)) + name + payload + struct.pack(">I", zlib.crc32(name+payload))


def image(pixel, width=2, height=2):
    header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    rows = (b"\x00" + bytes(pixel)*width)*height
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(rows, 0)) + chunk(b"IEND", b""))


def base(version):
    return {"version": version, "fields": {"101": 10*version, "102": "run" if version == 1 else "jump",
                                          "103": 1.25, "104": True}}


def populate(root):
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
    (root / "hero.png").write_bytes(image([200, 100, 50, 128]))
    (root / "hero.prefab").write_bytes(canonical(base(2)))
