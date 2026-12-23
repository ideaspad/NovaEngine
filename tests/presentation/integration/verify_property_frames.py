"""Check two property probes offline. Each fresh directory contains run.log (raw
stdout) and the files from --dump-rgba. Use --with-project-emitter only for
the second run. Redirect stdout to a new JSON file outside both directories.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re

WIDTH, HEIGHT = 640, 384
ROW = re.compile(
    r"PROPERTY ([a-z]+) (\d+) (\d+) tick=(\d+) update=(\d+) visual=(\d+) "
    r"paused=([01]) emitter=([01]) steps=(\d+) alive=(\d+) image=(-?\d+)"
)


def need(ok, reason):
    if not ok:
        raise ValueError(reason)


def timeline():
    # (phase, binding, local frame, simulation tick, UI updates, visual advances, image index)
    yield "start", 0, 0, 1, 0, 0, 0
    for i in range(3):
        yield "advance", 0, i, 3 + i, 1 + i, 1 + i, -1
    yield "steady", 0, 0, 5, 3, 3, -1
    for i in range(18):
        yield "pause", 0, i, 5, 4 + i, 3, -1
    # The first unpaused frame only rebases the visual clock.
    for i in range(18):
        yield "resume", 0, i, 5 + i, 22 + i, 3 + i, -1
    yield "end", 0, 0, 22, 39, 20, 1
    yield "redraw", 0, 0, 22, 39, 20, 2
    for i in range(65):
        yield "bind", i + 1, 0, 27 + 5 * i, 39 + 4 * i, 20 + 4 * i, -1
        for j in range(4):
            yield "sample", i + 1, j, 28 + 5 * i + j, 40 + 4 * i + j, 21 + 4 * i + j, 3 + 4 * i + j


def check_clock(log, emitter):
    live = []
    rows = [s for s in log.splitlines() if s.startswith("PROPERTY")]
    for i, (row, expected) in enumerate(zip(rows, timeline(), strict=True)):
        m = ROW.fullmatch(row)
        need(m, f"malformed sample {i}")
        binding, frame, tick, update, visual, paused, mode, steps, alive, image = map(int, m.groups()[1:])
        phase = m[1]
        need((phase, binding, frame, tick, update, visual, image) == expected, f"sample {i}: {row}")
        need(paused == (phase == "pause") and steps == tick, f"clock {i}: {row}")
        need(mode == emitter and (alive > 0) == emitter, f"emitter {i}: {row}")
        if phase in ("pause", "steady", "redraw") or (phase == "resume" and frame == 0):
            need(alive == live[-1], f"unexpected particle advance at {i}")
        live.append(alive)
    return live


def check_pixels(data, index):
    need(len(data) == WIDTH * HEIGHT * 4, f"bad RGBA size at {index}")
    if index < 3:
        hits = [p for p in range(WIDTH * HEIGHT) if data[4*p] < 16 and data[4*p+1] > 240
                and data[4*p+2] > 240 and data[4*p+3] > 240]
        need(len(hits) == 64, f"cyan count {len(hits)} at {index}")
        tx, ty = (126, 88) if index == 0 else (186, 118)
        need(abs(sum(p % WIDTH for p in hits) / 64 + 0.5 - tx) <= 0.5
             and abs(sum(p // WIDTH for p in hits) / 64 + 0.5 - ty) <= 0.5, f"cyan center at {index}")
        return
    binding, frame = divmod(index - 3, 4)
    left, top = 50 + 40 * (binding % 13), 200 + 24 * (binding // 13)
    dx = 2 * frame * frame
    for y in range(24):
        for x in range(40):
            p = 4 * ((top + y) * WIDTH + left + x)
            r, g, b, a = data[p:p+4]
            expected = 6 + dx <= x < 14 + dx and 8 <= y < 16
            need((r > 240 and g < 16 and b > 240 and a > 240) == expected,
                 f"binding {binding+1} phase {frame} pixel ({left+x},{top+y})")


def verify(root, emitter):
    raw = (root / "run.log").read_bytes()
    text = raw.decode("utf8")
    live = check_clock(text, emitter)
    for marker in ("bindings=65 receipts=195 component_samples=260", "D3D12 samples=260 compared_pixels=249600",
                   "validation=1 errors=0 warnings=0 leaks=0",
                   "PASS script to presentation properties, pause, redraw, receipts, batch identity, zero leaks"):
        need(text.count(marker) == 1, f"{root}: missing or duplicate {marker}")
    files = [f"property-{i:03}.rgba" for i in range(263)]
    need(sorted(p.name for p in root.glob("property-*.rgba")) == files, f"{root}: wrong frame inventory")
    hashes = []
    for index, name in enumerate(files):
        data = (root / name).read_bytes()
        check_pixels(data, index)
        hashes.append(hashlib.sha256(data).hexdigest())
    need(hashes[1] == hashes[2], f"{root}: pure redraw changed pixels")
    return dict(directory=str(root), logSha256=hashlib.sha256(raw).hexdigest(),
                samples=len(live), alive=live, rgbaSha256=hashes)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("isolated", type=Path)
    parser.add_argument("emitter", type=Path)
    args = parser.parse_args()
    plain = verify(args.isolated, False)
    compat = verify(args.emitter, True)
    # The emitter is positioned offscreen in this test. It must not alter the rendered image.
    for i, (a, b) in enumerate(zip(plain["rgbaSha256"], compat["rgbaSha256"], strict=True)):
        need(a == b, f"mode-dependent output at {i}")
    print(json.dumps(dict(isolated=plain, emitter=compat), indent=2))


if __name__ == "__main__":
    main()
