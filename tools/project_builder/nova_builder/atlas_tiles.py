"""Shared validation & deterministic normalization of atlas pixel rectangles, 9-slice, and flipbook metadata."""
from __future__ import annotations

import math

_MAX_TILES = 4096
_MAX_FLIPBOOK_GRID = 4096
_UV_KEYS = ("u0", "v0", "u1", "v1")
_TILE_ALLOWED_KEYS = frozenset({"index", "x", "y", "w", "h", "u0", "v0", "u1", "v1", "nineSlice", "flipbook"})
_FLIPBOOK_ALLOWED_KEYS = frozenset({"cols", "rows", "frameCount", "fps", "loop"})


def validate_nine_slice(raw, tile_width: int, tile_height: int, *, label: str = "nineSlice") -> list[int]:
    """Validate optional [left, top, right, bottom] 9-slice pixel margins against tile dimensions."""
    if not isinstance(raw, list) or len(raw) != 4:
        raise ValueError(f"{label} must be a 4-element integer array [left, top, right, bottom]")
    sides = ("left", "top", "right", "bottom")
    values: list[int] = []
    for idx, (side, v) in enumerate(zip(sides, raw)):
        if type(v) is not int or v < 0:
            raise ValueError(f"{label}[{idx}] ({side}) must be a non-negative integer")
        values.append(v)
    left, top, right, bottom = values
    if left + right > tile_width:
        raise ValueError(
            f"{label} horizontal margins left+right ({left}+{right}={left + right}) exceed tile width ({tile_width})"
        )
    if top + bottom > tile_height:
        raise ValueError(
            f"{label} vertical margins top+bottom ({top}+{bottom}={top + bottom}) exceed tile height ({tile_height})"
        )
    return values


def validate_flipbook(raw, *, label: str = "flipbook") -> dict:
    """Validate and deterministically normalize optional flipbook sprite-sheet metadata."""
    if not isinstance(raw, dict):
        raise ValueError(f"{label} must be an object")
    unknown = sorted(set(raw) - _FLIPBOOK_ALLOWED_KEYS)
    if unknown:
        raise ValueError(f"{label} contains unknown field(s): {', '.join(unknown)}")
    cols = raw.get("cols")
    if type(cols) is not int or not 1 <= cols <= _MAX_FLIPBOOK_GRID:
        raise ValueError(f"{label}.cols must be an integer in [1, {_MAX_FLIPBOOK_GRID}]")
    rows = raw.get("rows")
    if type(rows) is not int or not 1 <= rows <= _MAX_FLIPBOOK_GRID:
        raise ValueError(f"{label}.rows must be an integer in [1, {_MAX_FLIPBOOK_GRID}]")
    max_frames = cols * rows
    if "frameCount" in raw:
        frame_count = raw["frameCount"]
        if type(frame_count) is not int or not 1 <= frame_count <= max_frames:
            raise ValueError(
                f"{label}.frameCount must be an integer in [1, {max_frames}] (cols*rows={cols}*{rows})"
            )
    else:
        frame_count = max_frames
    if "fps" in raw:
        fps = raw["fps"]
        if type(fps) not in (int, float) or not math.isfinite(fps) or fps < 0:
            raise ValueError(f"{label}.fps must be a finite number >= 0")
        fps_norm = float(fps)
    else:
        fps_norm = 0.0
    if "loop" in raw:
        loop = raw["loop"]
        if type(loop) is not bool:
            raise ValueError(f"{label}.loop must be a boolean")
    else:
        loop = True
    return {
        "cols": cols,
        "rows": rows,
        "frameCount": frame_count,
        "fps": fps_norm,
        "loop": loop,
    }


def normalize_atlas_entry(texture: dict) -> dict:
    """Validate and return deterministic export-normalized metadata for a texture/atlas entry."""
    if not isinstance(texture, dict):
        raise ValueError("texture entry must be an object")
    width, height = texture.get("width"), texture.get("height")
    if type(width) is not int or width <= 0 or type(height) is not int or height <= 0:
        raise ValueError("texture dimensions width and height must be positive integers")

    normalized: dict = {}
    for meta_key in ("textureAssetId", "path", "width", "height", "premultiplied"):
        if meta_key in texture:
            normalized[meta_key] = texture[meta_key]

    if "nineSlice" in texture:
        normalized["nineSlice"] = validate_nine_slice(texture["nineSlice"], width, height, label="nineSlice")
    if "flipbook" in texture:
        normalized["flipbook"] = validate_flipbook(texture["flipbook"], label="flipbook")

    tiles = texture.get("tiles", [])
    if not isinstance(tiles, list) or len(tiles) > _MAX_TILES:
        raise ValueError(f"tiles must be an array of at most {_MAX_TILES} entries")
    seen: set[int] = set()
    normalized_tiles: list[dict] = []
    for pos, tile in enumerate(tiles):
        if not isinstance(tile, dict):
            raise ValueError(f"tiles[{pos}] must be an object")
        unknown = sorted(set(tile) - _TILE_ALLOWED_KEYS)
        if unknown:
            raise ValueError(f"tiles[{pos}] contains unknown field(s): {', '.join(unknown)}")
        index = tile.get("index")
        if type(index) is not int or not 0 <= index <= 0xFFFFFFFF or index in seen:
            raise ValueError(f"tiles[{pos}].index must be a unique uint32")
        seen.add(index)
        x, y, w, h = (tile.get(key) for key in ("x", "y", "w", "h"))
        if (any(type(v) is not int for v in (x, y, w, h))
                or x < 0 or y < 0 or w <= 0 or h <= 0 or x + w > width or y + h > height):
            raise ValueError(f"tiles[{pos}] expects an integer rectangle inside the PNG")
        expected_uv = (x / width, y / height, (x + w) / width, (y + h) / height)
        if any(key in tile for key in _UV_KEYS):
            for key, target in zip(_UV_KEYS, expected_uv):
                v = tile.get(key)
                if (type(v) not in (float, int) or not 0 <= v <= 1
                        or not math.isfinite(v) or not target - 1e-6 <= v <= target + 1e-6):
                    raise ValueError(f"tiles[{pos}].{key} must match the pixel rectangle")
        tile_out: dict = {
            "index": index,
            "x": x,
            "y": y,
            "w": w,
            "h": h,
            "u0": expected_uv[0],
            "v0": expected_uv[1],
            "u1": expected_uv[2],
            "v1": expected_uv[3],
        }
        if "nineSlice" in tile:
            tile_out["nineSlice"] = validate_nine_slice(tile["nineSlice"], w, h, label=f"tiles[{pos}].nineSlice")
        if "flipbook" in tile:
            tile_out["flipbook"] = validate_flipbook(tile["flipbook"], label=f"tiles[{pos}].flipbook")
        normalized_tiles.append(tile_out)

    normalized_tiles.sort(key=lambda item: item["index"])
    normalized["tiles"] = normalized_tiles
    return normalized


def parse_atlas_tiles(texture: dict) -> list[tuple[int, int, int, int, int]]:
    """Return (index, x, y, width, height) in index order. Empty denotes the whole PNG."""
    normalized = normalize_atlas_entry(texture)
    return [(t["index"], t["x"], t["y"], t["w"], t["h"]) for t in normalized["tiles"]]
