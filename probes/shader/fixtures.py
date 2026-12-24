"""Frozen RHI §5.2 frames. Coordinates and RGBA arrays are top row first."""

from __future__ import annotations

import os
import sys

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

import math
from pathlib import Path
import re
import stat
import struct

REPO_ROOT = Path(__file__).resolve().parents[2]
REPARSE_LINK_TAGS = frozenset(
    (
        getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
        getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
    )
)
SAFE_CASE_NAME_RE = re.compile(r"[A-Za-z0-9_]+", re.ASCII)

DOMAINS = ("sprite", "sdf", "rmlui")
BLACK, RED, GREEN, BLUE, WHITE, YELLOW = (
    (0, 0, 0, 255), (255, 0, 0, 255), (0, 255, 0, 255),
    (0, 0, 255, 255), (255,) * 4, (255, 255, 0, 255))
W, H = 65, 37
LAYOUT = [(0, 4), (16, 3), (28, 4)]
STRIDE = 44
M = [2, 0, 0, 0, 1, 3, 0, 0, 0, 0, .5, 0, 3, -2, .25, 1]
UBOS = [[0] * 16 + [-1] * 4 + [7, 4, .5, 1],
        M + [-1] * 4 + [7, 4, .5, 1],
        [M[i % 4 * 4 + i // 4] for i in range(16)] + [-1] * 4 + [7, 4, .5, 1]]


def _require_finite_number(value: object, label: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
        raise ValueError(f"{label} must be a finite number, got {value!r}")
    return float(value)


def _is_link_or_reparse(path: Path) -> bool:
    if path.is_symlink():
        return True
    is_junction = getattr(os.path, "isjunction", None)
    if is_junction is not None:
        try:
            if is_junction(path):
                return True
        except OSError:
            pass
    try:
        st = os.lstat(path)
    except OSError:
        return False
    return stat.S_ISLNK(st.st_mode) or getattr(st, "st_reparse_tag", 0) in REPARSE_LINK_TAGS


def _validate_output_dir(path: str | os.PathLike[str]) -> tuple[Path, Path]:
    try:
        raw = os.fspath(path)
    except TypeError as exc:
        raise ValueError(f"Invalid fixtures output path: {path!r}") from exc
    if not isinstance(raw, str) or not raw.strip() or "\x00" in raw:
        raise ValueError(f"Invalid fixtures output path: {path!r}")
    if raw.startswith(("\\\\", "//")):
        raise ValueError(f"UNC or device path not allowed in fixtures output path: {raw!r}")
    candidate = Path(raw).expanduser()
    if str(candidate).startswith(("\\\\", "//")):
        raise ValueError(f"UNC or device path not allowed in fixtures output path: {raw!r}")
    if candidate.drive and not candidate.root:
        raise ValueError(f"Drive-relative path not allowed in fixtures output path: {raw!r}")
    if ".." in candidate.parts:
        raise ValueError(f"Path traversal not allowed in fixtures output path: {raw!r}")
    non_anchor_parts = candidate.parts[1:] if candidate.anchor else candidate.parts
    if any(":" in part for part in non_anchor_parts):
        raise ValueError(
            f"Alternate data stream or colon not allowed in fixtures output path: {raw!r}"
        )
    lexical = Path(os.path.normpath(os.path.abspath(str(candidate))))

    for ancestor in reversed((lexical, *lexical.parents)):
        if ancestor == ancestor.parent:
            continue
        if _is_link_or_reparse(ancestor):
            raise ValueError(
                f"Symlink or NTFS junction not allowed in fixtures output path: {ancestor}"
            )

    try:
        st = os.lstat(lexical)
    except OSError as exc:
        raise ValueError(f"Fixtures output directory missing or unreadable: {lexical}") from exc
    if not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"Fixtures output path is not a directory: {lexical}")

    resolved = lexical.resolve(strict=True)
    repo_lexical = Path(os.path.normpath(os.path.abspath(str(REPO_ROOT))))
    repo_resolved = REPO_ROOT.resolve()
    if (
        lexical.is_relative_to(repo_lexical)
        or resolved.is_relative_to(repo_resolved)
        or lexical.is_relative_to(repo_resolved)
        or resolved.is_relative_to(repo_lexical)
    ):
        raise ValueError(f"Refusing to write fixtures inside repository root: {lexical}")
    if repo_lexical.is_relative_to(lexical) or repo_resolved.is_relative_to(resolved):
        raise ValueError(f"Refusing to write fixtures into repository ancestor: {lexical}")
    return lexical, resolved


def _write_contained_bytes(out_dir: Path, resolved_out: Path, filename: str, data: bytes) -> Path:
    if (
        not isinstance(filename, str)
        or not filename
        or filename in (".", "..")
        or "/" in filename
        or "\\" in filename
        or ":" in filename
        or "\x00" in filename
        or Path(filename).name != filename
    ):
        raise ValueError(f"Invalid fixture filename: {filename!r}")
    target = out_dir / filename
    if _is_link_or_reparse(target):
        raise ValueError(f"Symlink or NTFS junction not allowed for fixture file: {target}")
    try:
        st = os.lstat(target)
    except FileNotFoundError:
        st = None
    if st is not None and not stat.S_ISREG(st.st_mode):
        raise ValueError(f"Fixture target exists and is not a regular file: {target}")
    if not target.resolve(strict=False).is_relative_to(resolved_out):
        raise ValueError(f"Fixture target escapes output directory: {target}")
    target.write_bytes(data)
    return target


def quadrant(x, y):
    return (RED, GREEN, BLUE, YELLOW)[(x >= 32) + 2 * (y >= 18)]


def raster(fn, h=H):
    if isinstance(h, bool) or not isinstance(h, int) or h <= 0:
        raise ValueError(f"raster height must be a positive integer, got {h!r}")
    return bytes(c for y in range(h) for x in range(W) for c in fn(x, y))


# Texture indices 0..4 are uploads. 5 reads the previous pass.
TEXTURES = [(1, 1, 4, bytes(WHITE)), (2, 1, 4, bytes(BLACK + WHITE)),
            (W, H, 4, raster(quadrant)), (1, 1, 1, bytes([128])),
            # Straight transparent green next to red, premultiplied before filtering.
            (2, 1, 4, bytes(RED + (0, 0, 0, 0)))]


def triangle(color, z=.5, *, small=False, reverse=False, uv=None, flip=False, mode=0):
    _require_finite_number(z, "z")
    _require_finite_number(mode, "mode")
    if len(color) != 4:
        raise ValueError(f"color must have 4 channels, got {len(color)}")
    for idx, ch in enumerate(color):
        _require_finite_number(ch, f"color[{idx}]")
    if uv is not None:
        if len(uv) != 2:
            raise ValueError(f"uv must have 2 components, got {len(uv)}")
        _require_finite_number(uv[0], "uv[0]")
        _require_finite_number(uv[1], "uv[1]")

    points = [(-1, -1), (3, -1), (-1, 3)] if not small else [(-.5, -.5), (.5, -.5), (0, .5)]
    if reverse:
        points[1], points[2] = points[2], points[1]
    data = []
    for x, y in points:
        u, v = uv or ((x + 1) / 2, (1 - y) / 2)
        data += [2*x, 2*y, z, 2, u, 1-v if flip else v, mode, *(c/255 for c in color)]
    return data


def fixtures():
    cases, vertices, expected = [], [], {}

    def add(name, domain, data, target, tex=0, block=1, swap=False, depth=1,
            clip=False, h=H, clear=BLACK, tolerance=0, rejects=None):
        if not SAFE_CASE_NAME_RE.fullmatch(name):
            raise ValueError(f"Invalid fixture case name: {name!r}")
        cases.append(dict(name=name, domain=DOMAINS.index(domain), start=len(vertices)//11,
                          count=len(data)//11, tex=tex, block=block, swap=int(swap), depth=depth,
                          clip=int(clip), h=h, clear=list(clear), tolerance=tolerance, rejects=rejects))
        vertices.extend(data)
        expected[name] = raster(target, h) if callable(target) else bytes(target) * (W*h)

    add("sprite", "sprite", triangle(WHITE), quadrant, 2)
    add("resample", "sprite", triangle(WHITE), quadrant, 5)
    add("double_flip", "sprite", triangle(WHITE, flip=True), lambda x, y: quadrant(x, H-1-y),
        2, rejects="sprite")
    for block, name in enumerate(("offset_zero", "matrix", "transpose")):
        add(name, "sprite", triangle(GREEN), GREEN if block == 1 else RED,
            block=block, rejects=None if block == 1 else "matrix")
    for h in (H, 43):
        add("clip" + str(h), "sprite", triangle(WHITE),
            lambda x, y: WHITE if 7 <= x < 18 and 3 <= y < 8 else BLACK, clip=True, h=h)
    for swap in (False, True):
        add("wrong_slot" if swap else "sampling", "sprite", triangle(WHITE, uv=(.375, .5), mode=1),
            (64, 0, 0, 255) if swap else (0, 64, 0, 255), 1, swap=swap, tolerance=1,
            rejects="sampling" if swap else None)
    add("sdf", "sdf", triangle(WHITE, uv=(.375, .5)), (128,)*4, 1, tolerance=1)
    red = (128, 0, 0, 128)
    add("rmlui", "rmlui", triangle(red), (128, 0, 127, 255), clear=BLUE, tolerance=1)
    add("premultiply_twice", "rmlui", triangle((64, 0, 0, 128)), (64, 0, 127, 255),
        clear=BLUE, tolerance=1, rejects="rmlui")
    add("glyph", "rmlui", triangle(red), (64, 0, 191, 255), 3, clear=BLUE, tolerance=1)
    add("transparent", "rmlui", triangle(red), red, clear=(0,)*4, tolerance=1)
    add("composite", "sprite", triangle(WHITE), (128, 0, 127, 255), 5, clear=BLUE, tolerance=1)

    def edge(x, y):
        value = round(255*min(1, max(0, 1.5-2*(x+.5)/W)))
        return value, 0, 0, value

    # Bind the linear sampler to the sprite's first slot. Clear transparent
    # so premultiplied blending preserves filtered alpha.
    add("edge_zoom", "sprite", triangle(WHITE), edge, 4, swap=True, clear=(0,)*4, tolerance=1)
    # Mode 2 reduces the viewport to the single central column.
    add("edge_shrink", "sprite", triangle(WHITE),
        lambda x, y: (128, 0, 0, 128) if x == 32 else (0,)*4, 4,
        swap=True, clear=(0,)*4, clip=2, tolerance=1)
    near, far = triangle(GREEN), triangle(RED, 1.5)
    add("near_first", "sprite", near + far, GREEN)
    add("far_first", "sprite", far + near, GREEN)
    add("far_only", "sprite", far, RED)
    add("depth_gate", "sprite", near, GREEN, depth=.375)
    add("missing_z", "sprite", triangle(GREEN, 1.25), BLACK, depth=.375, rejects="depth_gate")
    add("double_z", "sprite", triangle(GREEN, -1), BLACK, depth=.375, rejects="depth_gate")
    add("front", "sprite", triangle(GREEN, small=True),
        lambda x, y: GREEN if 1-2*(y+.5)/H < .5-2*abs(2*(x+.5)/W-1)
        and 1-2*(y+.5)/H > -.5 else BLACK)
    add("back", "sprite", triangle(GREEN, small=True, reverse=True), BLACK, rejects="front")
    return cases, vertices, expected


def write_inputs(path):
    lexical_dir, resolved_dir = _validate_output_dir(path)
    cases, vertices, expected = fixtures()
    for idx, val in enumerate(vertices):
        _require_finite_number(val, f"vertices[{idx}]")
    for b_idx, block in enumerate(UBOS):
        for v_idx, val in enumerate(block):
            _require_finite_number(val, f"UBOS[{b_idx}][{v_idx}]")

    _write_contained_bytes(
        lexical_dir, resolved_dir, "vertices.bin", struct.pack(f"<{len(vertices)}f", *vertices)
    )
    _write_contained_bytes(
        lexical_dir,
        resolved_dir,
        "ubo.bin",
        b"".join(struct.pack("<24f", *block) for block in UBOS),
    )
    case_lines = []
    for case in cases:
        fields = [
            *(case[k] for k in ("domain", "start", "count", "tex", "block", "swap",
                                "depth", "clip", "h")),
            *case["clear"],
        ]
        case_lines.append(" ".join(str(v) for v in fields))
    _write_contained_bytes(
        lexical_dir,
        resolved_dir,
        "cases.txt",
        ("\n".join(case_lines) + "\n").encode("ascii"),
    )
    for i, (_, _, _, pixels) in enumerate(TEXTURES):
        _write_contained_bytes(lexical_dir, resolved_dir, f"texture{i}.bin", pixels)
    for name in sorted(expected):
        if not SAFE_CASE_NAME_RE.fullmatch(name):
            raise ValueError(f"Invalid fixture case name: {name!r}")
        _write_contained_bytes(lexical_dir, resolved_dir, f"{name}.expected.rgba", expected[name])
    return cases, vertices, expected
