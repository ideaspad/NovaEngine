"""Change the active source with approved edits and check independently captured button pixels."""
from __future__ import annotations

import math
from fractions import Fraction
import struct

from build import require


def tap(win, label, point, action, *, sample=True, **options):
    down, up = win.tap(label, point, sample=sample, **options)
    d, v = down["view"], up["view"]
    require(d["clicked"] == 0 and d["holding"] == action and v["clicked"] == action and v["holding"] == 0 and
            v["routes"][0]["activated"] == bool(action) and
            v["inputVersion"] == down["confirmation"]["presentedVersion"] and
            v["inputVersion"] == d["candidateVersion"], (label, point, d, v))
    if action:
        require(d["routes"][0]["gesture"] == v["routes"][0]["gesture"] > 0, "gesture replaced")
    return up


def port_edits():
    binding = dict(scene="c222000000000001", prefab="launch", prefab_guid="c222000000000002",
                   node="9", component="11", type_guid="f222000000000001",
                   selector="state", selector_id="2", field="width", field_id="1")
    target = dict(binding=binding, state=1, expected=dict(effective=378, overrideExists=False))
    request = dict(op="set", value=420, **target)
    return dict(op="split", **target), request


def resize(win, change, edge, end, y):
    split, request = port_edits()
    n = win.canvas[0]
    extension = (edge, y)
    left, center = win.snap(n / 4, y), win.snap(3 * n / 4, y)
    boundary = win.snap(end, y)
    if boundary[0] < end:
        boundary = (boundary[0] + win.divisor, y)
    require(extension == win.snap(*extension) and boundary[0] >= end, "narrow screen projection")
    if win.canvas == (1080, 1800):
        require(extension == (1010, 1530) and boundary == (1020, 1530), "1:1 edge lost")
    if change.number == 0:
        change.edit(request, reject="shared_state")
        change.edit(split)
        win.frame("split", op="reload")

    def width(f, expected):
        c = f["confirmation"]
        v = f["view"]
        require(c["status"] == "Ok" and c["presentedSubmission"] == f["lastTicket"] and
                c["presentedVersion"] == v["candidateVersion"] and c["active"] == v["drawn"] and
                c["active"]["width"] == expected, (f["name"], c))
        return v

    result = []
    for skin in ("default", "custom"):
        def name(key):
            return skin + "-" + key

        width(win.frame(name("start"), op=skin), 378)
        tap(win, name("english-edge"), extension, 0, sample=False)
        zh = tap(win, name("language"), left, 1)
        require(width(zh, 378)["chinese"], "expected Chinese")
        before = tap(win, name("miss"), extension, 0)
        require(width(before, 378)["drawn"]["state"] == 1, "wrong ground role")
        edit = change.edit(request)
        refused = win.frame(name("refused"), op="reload", reject=True)
        old = before["confirmation"]
        c = refused["confirmation"]
        require(refused["view"]["drawn"]["width"] == 420 and c["status"] == "NotPresented" and
                c["active"] == old["active"] and c["presentedVersion"] == old["presentedVersion"] and
                c["presentedSubmission"] == old["presentedSubmission"], "refused frame became active")
        miss = tap(win, name("old-edge"), extension, 0)
        require(width(miss, 378)["height"] == 0 and before["screen"] == miss["screen"], "old hit changed")
        pending = win.frame(name("withheld"), op="withhold")
        stuck = pending["confirmation"]
        require(stuck["status"] == "NotPresented" and pending["view"]["drawn"]["width"] == 420 and
                pending["receipt"]["presented"] == 1 and stuck["withhold"] and
                stuck["presentedSubmission"] == miss["lastTicket"] < pending["lastTicket"] and
                stuck["presentedVersion"] == miss["confirmation"]["presentedVersion"] and
                stuck["active"] == old["active"], "GPU success leaked into the input snapshot")
        width(tap(win, name("withheld-miss"), extension, 0), 378)
        pressed = win.frame(name("held"), mouse=("down", *center))
        require(pressed["view"]["holding"] == 2, "capture lost")
        widened = win.frame(name("wider"), op="reload")
        require(width(widened, 420)["drawn"]["placement"] == "18" and widened["screen"] != before["screen"],
                "no new presentation")
        require(widened["sha256"] == pending["sha256"], "the retry produced a different layout")
        stale = win.frame(name("old-up"), mouse=("up", *center))
        require(width(stale, 420)["clicked"] == 0 and not stale["view"]["launched"], "old up launched")
        width(tap(win, name("outside"), boundary, 0), 420)
        en = tap(win, name("english"), left, 1)
        require(not width(en, 378)["chinese"], "left did not switch language")
        width(tap(win, name("english-still-narrow"), extension, 0, sample=False), 378)
        width(tap(win, name("chinese"), left, 1), 420)
        up = tap(win, name("launch"), extension, 2, elapsed=100_000_000)
        require(width(up, 378)["launched"] and up["view"]["height"] > 0, "not rising")
        width(tap(win, name("air-edge"), extension, 0, sample=False), 378)
        en = tap(win, name("air-language"), left, 1, elapsed=100_000_000)
        require(not width(en, 378)["chinese"] and en["view"]["launched"], "language interrupted ascent")
        for i in range(3):
            frame = win.frame(name(f"climb-{i}"), 100_000_000, sample=i == 2)
        require(frame["view"]["height"] == 1, "did not reach top")
        land = tap(win, name("land"), center, 2, elapsed=100_000_000)
        require(not width(land, 378)["launched"] and 0 < land["view"]["height"] < 1, "not descending")
        zh = tap(win, name("descent-language"), left, 1, elapsed=100_000_000)
        require(width(zh, 378)["chinese"] and not zh["view"]["launched"], "mid-descent controls")
        width(tap(win, name("descent-edge"), extension, 0, sample=False), 378)
        for i in range(3):
            frame = win.frame(name(f"fall-{i}"), 100_000_000, sample=i == 2)
        require(width(frame, 420)["height"] == 0, "did not touch down")
        change.edit(edit["undo"])
        width(win.frame(name("restored"), op="reload"), 378)
        width(tap(win, name("restored-miss"), extension, 0), 378)
        width(tap(win, name("reset"), left, 1, sample=False), 378)
        result.append(dict(skin=skin, edge=extension, outside=boundary, old=old["presentedVersion"],
                           published=widened["confirmation"]["presentedVersion"], launch=up["number"]))
    return dict(changes=result)


def rect(f, tag):
    rows = f["rows"]
    row, = [rows[i:i + 10] for i in range(0, len(rows), 10) if rows[i + 7] == tag]
    w, b, x, c, h, y = struct.unpack("<6f", struct.pack("<6I", *row[:6]))
    require(b == c == 0 and w > 0 and h > 0, "unexpected transform")
    return x, y, w, h


def difference(folder, size, a, b):
    """Count changed texels in the actually submitted right button."""
    w, h = size
    box = rect(a, 11)
    require(box == rect(b, 11), "right box moved")
    ax, ay, width, height = box
    x0, x1 = math.ceil(ax - .5), math.ceil(ax + width - .5)
    y0, y1 = math.ceil(ay - .5), math.ceil(ay + height - .5)
    require(0 <= x0 < x1 <= w and 0 <= y0 < y1 <= h, "outside viewport")
    old, new = ((folder / f["filename"]).read_bytes() for f in (a, b))
    require(old != new, "title did not change")
    conflicts = []
    for y in range(y0, y1):
        start, stop = (y * w + x0) * 4, (y * w + x1) * 4
        if old[start:stop] != new[start:stop]:
            conflicts += [(x0 + (i - start) // 4, y) for i in range(start, stop, 4) if old[i:i+4] != new[i:i+4]]
    if not conflicts:
        return dict(changed=0)
    xs, ys = zip(*conflicts)
    return dict(changed=len(xs), bounds=[min(xs), min(ys), max(xs), max(ys)], first=conflicts[0],
                code="caption_hit_conflict", paintTag=9, inputTag=11, placement=a["view"]["drawn"]["placement"])


def glyph(win, f, center, y, action):
    """Use a covered original label pixel, accounting for the display sampling phase."""
    w = win.canvas[0]
    image = (win.work / f["filename"]).read_bytes()
    color = bytes.fromhex("ffffff" if action == 1 else "102b4a")
    sx, sy = win.snap(center, y)
    positions = []
    for dx in range(-5, 6):
        for dy in range(-4, 5):
            x, yy = sx + dx * win.divisor, sy + dy * win.divisor
            start = (yy * w + x) * 4
            if image[start:start + 3] == color:
                positions.append(((x - center) ** 2 + (yy - y) ** 2, x, yy))
    require(positions, ("no visible glyph", center, y, action))
    _, x, yy = min(positions)
    return x, yy


def order(win, s, y):
    w = win.canvas[0]
    left = Fraction(w, 4)
    groups = []
    for skin in ("default", "custom"):
        win.frame(skin, op=skin, sample=False)
        for stacked in (False, True):
            group = skin + ("-overlap" if stacked else "-normal")
            right = left + 210 * s if stacked else 3 * left
            a = win.frame(group + "-original", op="overlap", value=int(stacked))
            b = win.frame(group + "-alternate", op="alternate", value=1)
            fixed = win.frame(group + "-again", op="alternate")
            require(a["sha256"] == fixed["sha256"] and a["rows"] == fixed["rows"], "restore left title")
            good = difference(win.work, win.canvas, a, b)
            require(not good["changed"], (group, good))
            wrong = win.frame(group + "-wrong", op="wrong", value=1)
            alternate = win.frame(group + "-wrong-alt", op="alternate", value=1)
            bad = difference(win.work, win.canvas, wrong, alternate)
            require(bool(bad["changed"]) == stacked, (group, bad))
            win.frame(group + "-undo-title", op="alternate", sample=False)
            shown = win.frame(group + "-recovered", op="wrong")
            require(shown["screen"] == a["screen"], "did not recover order")
            points = []
            for action, x, name in ((2, right - 41 * s, "launch"), (1, left - 41 * s, "language"),
                                    (2, right + 53 * s, "land")):
                point = glyph(win, shown, round(x), y, action)
                shown = tap(win, group + "-" + name, point, action)
                points.append(point)
            require(shown["view"]["chinese"] and not shown["view"]["launched"], "bad actions")
            tap(win, group + "-reset", win.snap(left, y), 1, sample=False)
            groups.append(dict(group=group, correct=good, wrong=bad, points=points))
    return dict(groups=groups)
