"""Recheck PLVIEW-01 RGBA8 frames, hit routing and window input without launching a game."""
import argparse
from base64 import b64decode
from hashlib import sha256
import json
from pathlib import Path
import sys


WIDTH, HEIGHT = 960, 540


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def read(path):
    return json.loads(path.read_bytes())


def frame(root, name):
    data = (root / (name + ".rgba")).read_bytes()
    require(len(data) == WIDTH * HEIGHT * 4, f"{name}: wrong RGBA8 frame size")
    return data


def changed(a, b):
    pairs = zip(memoryview(a).cast("I"), memoryview(b).cast("I"), strict=True)
    return {(i % WIDTH, i // WIDTH) for i, (u, v) in enumerate(pairs) if u != v}


def color(data, x, y):
    i = 4 * (y * WIDTH + x)
    return data[i:i + 4].hex()


def inside(x, y, right):
    return right <= x < right + 80 and 238 <= y < 302


def compare(delta, hits, origins):
    overlap = {xy for xy in delta if hits[xy] == 17}
    if overlap:
        xs, ys = zip(*overlap)
        return dict(code="caption_hit_conflict", total=len(delta), hit17=len(overlap),
                    bounds=[min(xs), min(ys), max(xs), max(ys)], caption=origins[164], button=origins[17])
    return dict(code="ok", total=len(delta), hit17=0)


def receipt(row):
    require(row["status"] == 0 and row["submitted"] == row["presented"] == row["readback"] == 1
            and row["records"] > 0 and row["drawCalls"] > 0, "incomplete display receipt")
    return row["frame"]


def published(version):
    return dict(version=version, submission=version)


def check_actions(root, draw, before):
    events = read(root / "actions.json")
    clicks = (("down16", 513, 16, 0), ("up16", 514, 16, 1), ("down17", 513, 17, 1), ("up17", 514, 17, 2))
    expected = [*clicks, ("reset", 256, 0, 0), *(("again-" + name, *values) for name, *values in clicks)]
    require(len(events) == len(expected), "expected two clicks before and after reset")
    selected = {}
    previous = draw["restored"]["frame"]
    for i, (event, (stage, message, id_, grants)) in enumerate(zip(events, expected, strict=True)):
        inp = event["input"]
        require(event["stage"] == stage and inp["message"] == message and inp["injected"] == 1
                and inp["serial"] == i + 1 and event["actual"] == event["expected"] == id_,
                f"{stage}: wrong input or hit")
        require(event["source"] == published(i + 2) and event["published"] == published(i + 3),
                f"{stage}: stale UI version")
        require(event["grants"] == event["bursts"] == event["requests"] == grants
                and event["left"] is (grants >= 1) and event["right"] is (grants == 2),
                f"{stage}: unexpected business result")
        current = receipt(event["receipt"])
        require(current > previous, f"{stage}: reused presentation")
        previous = current
        after = frame(root, stage)
        if message == 513:
            x, y = inp["x"], inp["y"]
            require((id_ == 17) == inside(x, y, draw["rightX"]), f"{stage}: wrong visible target")
            require(id_ not in selected or selected[id_] == [x, y], f"{stage}: moved after reset")
            selected[id_] = [x, y]
            label = draw["labels"][id_ - 16]
            u, v = x - label["x"], y - label["y"]
            mask = b64decode(label["coverage"], validate=True)
            require(0 <= u < label["width"] and 0 <= v < label["height"]
                    and mask[v * label["width"] + u] == 255 and color(before, x, y) == "ffedc5ff",
                    f"{stage}: selected pixel is not a visible opaque caption")
        elif message == 514:
            require(selected[id_] == [inp["x"], inp["y"]], f"{stage}: moved before release")
        else:
            require(inp["key"] == 82 and after == frame(root, "skin1"), "reset did not restore the skin")
        require(before != after, f"{stage}: stale pixels")
        before = after
    return selected


def check_layout(out, x):
    root = out / "capture" / str(x)
    correct, late = [], []
    previous = -1
    for i, title in enumerate(("左卡", "原卡")):
        draw = read(root / f"draw{i}.json")
        require(draw["published"] == published(1) and draw["recovered"] == published(2),
                "missing confirmed layout")
        require(draw["rightX"] == x and [item["text"] for item in draw["labels"]] == [title, "右卡"],
                "wrong title or position")
        origins = {row["localId"]: row for row in draw["origins"]}
        require(set(origins) == {16, 17, 164, 174} and origins[164]["text"] == title
                and origins[17]["action"] == "claim", "missing caption or button source")
        for stage in ("shown", "replay", "reordered", "restored"):
            entry = draw[stage]
            current = receipt(entry)
            require(current > previous and entry["records"] == draw["shown"]["records"],
                    "stale or incomplete order comparison")
            previous = current
        correct.append(frame(root, f"skin{i}"))
        late.append(frame(root, f"late{i}"))
        require(correct[i] == frame(root, f"restored{i}"), "recovery changed pixels")
        if x == 240:
            require(correct[i] == frame(out / "legacy", f"earlier{i}") and
                    late[i] == frame(out / "legacy", f"skin{i}"), "disagrees with historical order probe")
        elif x == 660 and i == 0:
            require(correct[i] == frame(out / "legacy", "normal"), "normal frame regressed")
    rows = read(root / "hits.json")
    hits = {(p["x"], p["y"]): p["hit"] for p in rows}
    fixed_delta, late_delta, moved = changed(*correct), changed(*late), changed(late[1], correct[1])
    require(len(rows) == len(hits) and set(hits) == fixed_delta | late_delta | moved, "missing pixel hit record")
    for xy, target in hits.items():
        require(target == (17 if inside(*xy, x) else 16), "hit disagrees with the frontmost button")
    move_sets = [changed(late[0], correct[0]), moved]
    require(all(inside(*xy, x) for points in move_sets for xy in points),
            "paint order changed pixels outside button 17")
    for p in rows:
        xy = (p["x"], p["y"])
        require((p["changed"], p["late"], p["moved"]) ==
                (xy in fixed_delta, xy in late_delta, xy in moved), "changed pixel record disagrees with RGBA")
    fixed, fault = compare(fixed_delta, hits, origins), compare(late_delta, hits, origins)
    require(fixed["code"] == "ok" and fixed["total"] == (41 if x == 240 else 232), "caption still conflicts")
    require(fault["total"] == 232 and fault["hit17"] == (191 if x == 240 else 0),
            "did not reproduce old order")
    if x == 240:
        require(fault["code"] == "caption_hit_conflict" and fault["bounds"] == [240, 261, 253, 278]
                and color(late[1], 252, 262) == "ffedc5ff" and color(correct[1], 252, 262) == "203048ff",
                "unexpected conflict footprint")
    counts = [len(points) for points in move_sets]
    require(counts == {240: [303, 338], 270: [12, 12]}.get(x, [0, 0]), "unexpected draw order footprint")
    return dict(candidate=fixed, injected=fault, changedByMove=counts,
                clicks=check_actions(root, draw, correct[1]))


def check_commands(out):
    build = read(out / "build.json")
    for x in ("660", "300", "270", "240"):
        for state in ("idle", "effects"):
            source = out / "old-cpu" / x / f"{state}.quads"
            candidate = out / "new-cpu" / x / f"{state}.quads"
            late = candidate.with_name(state + "-late.quads")
            record = build["cpu"][x][state]
            for key, file in (("old", source), ("fixed", candidate), ("late", late)):
                data = file.read_bytes()
                require(sha256(data).hexdigest() == record[key] and len(data) == record["count"] * 40,
                        f"{file.name}: changed commands")
            require(record["old"] == record["late"] != record["fixed"], "caption move not isolated")


def check(out):
    manifest = read(out / "artifacts.json")
    expected = {"build.json", "legacy.log", "capture.log"}
    for group in ("legacy", "capture"):
        expected.update(p.relative_to(out).as_posix() for p in (out / group).rglob("*") if p.is_file())
    require(set(manifest) == expected, "incomplete capture inventory")
    for path in expected:
        require(sha256((out / path).read_bytes()).hexdigest() == manifest[path], f"modified capture {path}")
    check_commands(out)
    for stage in ("old-build", "new-build", "old-cpu", "new-cpu", "legacy", "capture"):
        require(read(out / (stage + ".json"))["code"] == 0, f"{stage} failed")
    records = (out / "legacy.log").read_text(encoding="utf8").splitlines()
    require(records[-2:] == ["pixel FFEDC5FF rightGlyph=0",
                             "click (252,262) alpha=255 claimed16=False claimed17=True grants=1"],
            "missing historical click")
    legacy = out / "legacy"
    require(len(changed(frame(legacy, "formal0"), frame(legacy, "formal1"))) == 397, "wrong formal control")
    result = {}
    for x in (660, 300, 270, 240):
        expected = "191 formalChanges=397 formalHit17=0 leftInk=166 opaque=56" if x == 240 else (
            "0 formalChanges=397 formalHit17=0 leftInk=0 opaque=0")
        require(f"caption x={x} changed=232 hit17={expected}" in records and
                f"earlier x={x} changed={41 if x == 240 else 232} hit17=0 orderOutside17=0" in records,
                f"missing original comparison at {x}")
        result[x] = check_layout(out, x)
    return dict(task="PLVIEW-01", build=manifest["build.json"],
                capture=sha256((out / "artifacts.json").read_bytes()).hexdigest(), layouts=result)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--run", required=True, type=Path)
    try:
        print(json.dumps(check(parser.parse_args().run), ensure_ascii=False, indent=2))
    except (ValueError, KeyError, IndexError, OSError) as error:
        sys.exit(f"PLVIEW-01 failed: {error}")
