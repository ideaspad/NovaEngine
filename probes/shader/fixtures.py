"""Frozen RHI §5.2 frames. Coordinates and RGBA arrays are top row first."""
import struct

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


def quadrant(x, y):
    return (RED, GREEN, BLUE, YELLOW)[(x >= 32) + 2 * (y >= 18)]


def raster(fn, h=H):
    return bytes(c for y in range(h) for x in range(W) for c in fn(x, y))


# Texture indices 0..4 are uploads. 5 reads the previous pass.
TEXTURES = [(1, 1, 4, bytes(WHITE)), (2, 1, 4, bytes(BLACK + WHITE)),
            (W, H, 4, raster(quadrant)), (1, 1, 1, bytes([128])),
            # Straight transparent green next to red, premultiplied before filtering.
            (2, 1, 4, bytes(RED + (0, 0, 0, 0)))]


def triangle(color, z=.5, *, small=False, reverse=False, uv=None, flip=False, mode=0):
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
    cases, vertices, expected = fixtures()
    (path/"vertices.bin").write_bytes(struct.pack(f"<{len(vertices)}f", *vertices))
    (path/"ubo.bin").write_bytes(b"".join(struct.pack("<24f", *block) for block in UBOS))
    with (path/"cases.txt").open("w", encoding="ascii") as f:
        for case in cases:
            print(*(case[k] for k in ("domain", "start", "count", "tex", "block", "swap",
                                      "depth", "clip", "h")), *case["clear"], file=f)
    for i, (_, _, _, pixels) in enumerate(TEXTURES):
        (path/f"texture{i}.bin").write_bytes(pixels)
    for name, pixels in expected.items():
        (path/f"{name}.expected.rgba").write_bytes(pixels)
    return cases, vertices, expected
