"""Shared validation of pixel rectangles against a texture's verified PNG dimensions."""
from __future__ import annotations

import math


def parse_atlas_tiles(texture: dict) -> list[tuple[int, int, int, int, int]]:
    """Return (index, x, y, width, height) in index order. Empty denotes the whole PNG."""
    tiles = texture.get("tiles", [])
    if not isinstance(tiles, list) or len(tiles) > 4096:
        raise ValueError("tiles must be an array of at most 4096 entries")
    width, height = texture["width"], texture["height"]
    seen = set()
    result = []
    uv_keys = ("u0", "v0", "u1", "v1")
    for pos, tile in enumerate(tiles):
        if not isinstance(tile, dict):
            raise ValueError(f"tiles[{pos}] must be an object")
        index = tile.get("index")
        if type(index) is not int or not 0 <= index <= 0xffffffff or index in seen:
            raise ValueError(f"tiles[{pos}].index must be a unique uint32")
        seen.add(index)
        x, y, w, h = (tile.get(key) for key in ("x", "y", "w", "h"))
        if (any(type(v) is not int for v in (x, y, w, h))
                or x < 0 or y < 0 or w <= 0 or h <= 0 or x + w > width or y + h > height):
            raise ValueError(f"tiles[{pos}] expects an integer rectangle inside the PNG")
        if any(key in tile for key in uv_keys):
            expected = (x / width, y / height, (x + w) / width, (y + h) / height)
            for key, target in zip(uv_keys, expected):
                v = tile.get(key)
                if (type(v) not in (float, int) or not 0 <= v <= 1
                        or not math.isfinite(v) or not target - 1e-6 <= v <= target + 1e-6):
                    raise ValueError(f"tiles[{pos}].{key} must match the pixel rectangle")
        result.append((index, x, y, w, h))
    return sorted(result)
