"""CPU texel checks. The window capture is separate from this point-sampling oracle."""
from functools import lru_cache
from hashlib import sha256
import json
from math import ceil
from pathlib import Path
import struct
import sys


ROOT = Path(__file__).resolve().parents[4]
ART = ROOT / "games/Starport/Assets"
sys.path.insert(0, str(ROOT / "tools/asset_baker"))
from nova_baker.atlas import texture
from nova_baker.registry import Asset


@lru_cache(None)
def texels(slot):
    manifest = json.loads((ART.parent / "nova.project.json").read_bytes())["textures"]
    name = manifest["slots"][slot] + ".png"
    if name != f"{slot:02d}.png" or manifest["themes"] != ["p", "q"]:
        raise ValueError("Review changed Starport slots and themes")
    p, q = [(ART / theme / name).read_bytes() for theme in ("p", "q")]
    if p != q:
        raise ValueError(f"Re-evaluate independent button artwork for {name}")
    guid = f"{int(manifest['firstGuid'], 16) + slot:016x}"
    raw = texture(Asset(guid, name, "Texture", p, (), {}))
    magic, width, height = struct.unpack_from("<4sHH", raw)
    if magic != b"NRG1" or (width, height) != (378, 152):
        raise ValueError(f"Unexpected button dimensions at {name}")
    return raw[8:], sha256(p).hexdigest()


def inside(sprite, x, y):
    return sprite["x"] <= x < sprite["x"] + sprite["w"] and sprite["y"] <= y < sprite["y"] + sprite["h"]


def sample(sprite, x, y):
    # The two title variants have identical dimensions and binary alpha.
    if not inside(sprite, x, y):
        return b""
    if sprite["slot"] == 0:
        return sprite["rgba"].to_bytes(4, "big")
    sx = int((x - sprite["x"]) * 378 / sprite["w"])
    sy = int((y - sprite["y"]) * 152 / sprite["h"])
    offset = (sy * 378 + sx) * 4
    rgba = texels(sprite["slot"])[0][offset:offset + 4]
    if len(rgba) != 4 or rgba[-1] not in (0, 255) or sprite["rgba"] != 0xffffffff:
        raise ValueError("Expected untinted button art with binary coverage")
    return rgba if rgba[-1] else b""


def glyph(frame, x, y, action):
    for sprite in reversed(frame["sprites"]):
        if sprite["tag"] < 9 or sprite["tag"] >= 100:
            continue
        rgba = sample(sprite, x + .5, y + .5)
        if not rgba:
            continue
        return (sprite["tag"], rgba.hex()) == ((9, "ffffffff") if action == 1 else (11, "102b4aff"))
    return False


def compare(a, b, recovery):
    """Count visible left-title changes in the right control's actual screen area."""
    if a["sprites"] != recovery["sprites"] or a["commands"] != recovery["commands"]:
        raise ValueError("Left-title recovery changed the scene")
    sprites = a["sprites"]
    original = next(i for i, item in enumerate(sprites) if item["tag"] == 9)
    left, alternate = sprites[original], b["sprites"][original]
    if left["slot"] != 9 or alternate != {**left, "slot": 10} or b["sprites"] != [
            alternate if i == original else item for i, item in enumerate(sprites)]:
        raise ValueError("The two samples must differ only in the left title")
    right = next(row for row in sprites if row["tag"] == 11)
    above = sprites[original + 1:]
    changes = hidden = 0
    conflicts = []
    for y in range(ceil(left["y"] - .5), ceil(left["y"] + left["h"] - .5)):
        for x in range(ceil(left["x"] - .5), ceil(left["x"] + left["w"] - .5)):
            px, py = x + .5, y + .5
            if sample(left, px, py) == sample(alternate, px, py):
                continue
            if any(sample(row, px, py) for row in above):
                hidden += 1
            elif inside(right, px, py):
                conflicts.append((x, y))
            else:
                changes += 1
    e = a["input"]
    if not changes or bool(conflicts) != (e["overlap"] and e["wrongOrder"]):
        raise ValueError("Unexpected right-button title conflict")
    if e["width"] == 1080:
        total = 1530 if e["overlap"] else 0
        if (changes, hidden + len(conflicts)) != (4397 - total, total):
            raise ValueError("Unexpected design-scale title coverage")
    result = dict(session=e["session"], visibleLeft=changes, hidden=hidden, conflicts=len(conflicts))
    if conflicts:
        xs, ys = zip(*conflicts)
        owner = next(row["owner"] for row in a["commands"] if row["part"]["texture"] == 11)
        result.update(code="paint_hit_conflict", bounds=[min(xs), min(ys), max(xs) + 1, max(ys) + 1],
                      pixel=conflicts[0], left=dict(script="games/Starport/Scripts/Game.cs",
                      slots=[9, 10], localId=1, known=False), right=owner)
    return result
