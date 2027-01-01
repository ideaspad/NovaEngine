"""Verify three sealed edit runs using only recorded bytes. Does not open windows."""
import argparse
from hashlib import sha256
import json
from math import isclose
from pathlib import Path
import re
import struct


def check(ok, why):
    if not ok:
        raise ValueError(why)


def read(path):
    return json.loads(path.read_bytes())


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def visible(root, frame, width, height):
    """Compare all color samples from independent GPU and visible-desktop reads."""
    raw = (root / frame["filename"]).read_bytes()
    ppm = (root / frame["file"]).read_bytes()
    check(sha256(raw).hexdigest() == frame["sha256"] and len(raw) == width * height * 4, "GPU length/hash")
    header = f"P6\n{width} {height}\n255\n".encode("ascii")
    check(sha256(ppm).hexdigest() == frame["screen"] and ppm.startswith(header), "invalid P6")
    rgb = ppm[len(header):]
    for k in range(3):
        check(raw[k::4] == rgb[k::3], "desktop differs from readback at " + frame["name"])
    return rgb


def delta(before, after, width, box):
    """Require some visible change, all contained in the specified rectangle."""
    x0, y0, x1, y1 = box
    check(len(before) == len(after) and len(after) % (3 * width) == 0, "unequal viewport")
    xs, ys = [], []
    for i in range(0, len(after), 3):
        if before[i:i+3] != after[i:i+3]:
            y, x = divmod(i // 3, width)
            check(x0 <= x < x1 and y0 <= y < y1, f"unrelated change at {x},{y}")
            xs.append(x)
            ys.append(y)
    check(xs, "no visible change")
    return dict(changed=len(xs), x=[min(xs), max(xs)], y=[min(ys), max(ys)])


def edits(root, game, before, after):
    directory = root / "edits"
    flight = game == "Starfall"
    scene = "Assets/hangar.json" if flight else "Assets/port.json"
    guid = "c211000000000001" if flight else "c222000000000001"
    steps = (["add", 80, -1, 60, "undo", 60, "reorder", "restore", 80] if flight
             else ["shared", "split", 420, "undo", 420])
    expected = dict(before)
    undo = None
    names = set()
    for i, action in enumerate(steps, start=1):
        prefix = f"{i:02}"
        req, plan = (read(directory / (prefix + ext)) for ext in [".json", ".plan.json"])
        names.update({prefix + ".json", prefix + ".plan.json"})
        if action == "shared" or action == -1:
            code = "shared_state" if action == "shared" else "field_out_of_range"
            check(not plan["ok"] and plan["error"]["code"] == code and req["op"] == "set" and
                  req["value"] == (420 if action == "shared" else -1), "missing " + code)
            continue
        op = "set" if isinstance(action, int) else action
        check(plan["ok"] and not plan["committed"] and plan["op"] == op == req["op"], "unexpected edit")
        check(op != "undo" or undo == req, "wrong undo ticket")
        if op == "set":
            check(req["value"] == action, "unexpected new value")
        if op == "reorder":
            check(req["order"] == ["18", "16", "17"], "reorder lost identity")
        names.add(prefix + ".commit.json")
        result = read(directory / (prefix + ".commit.json"))
        record = result["plan"]
        operation = record["digest"]
        check(result["committed"] and result["ok"] and record == plan["plan"] and
              result["undo"] == plan["undo"] and plan["undo"]["operation"] == operation and
              re.fullmatch("[a-f0-9]{64}", operation), "commit/approval mismatch")
        undo = result["undo"]
        files = {scene}
        if op in ("add", "split"):
            files.add("assets.ids.json")
            check(record["identity"] == dict(addLocal=guid, localId="18"), "identity")
        check(files == set(record["writeSet"]) == set(record["changes"]), "unexpected write set")
        expected.update({"project/" + name: pin for name, pin in record["writeSet"].items()})
        for suffix in ("intent", "result"):
            journal = f".nova-edit-{operation}/{suffix}.json"
            expected[journal] = after[journal]
    check(set(p.name for p in directory.iterdir()) == names, "unaccounted edit record")
    check(expected == after, "unexpected change outside approval or incorrect final write")
    return len(steps) - 1


def draw(frame, tag, texture, geometry):
    words = frame["rows"]
    row, = [words[i:i+10] for i in range(0, len(words), 10) if words[i+7] == tag]
    actual = struct.unpack("<6f", struct.pack("<6I", *row[:6]))
    check(row[8] == texture and all(isclose(x, y, abs_tol=.0001) for x, y in zip(actual, geometry)),
          f"{frame['name']} drawing {tag} {actual}")
    return row


def cockpit(rgb, x, y):
    return b"".join(rgb[(r*960 + x-18)*3:(r*960 + x+22)*3] for r in range(y-9, y+9))


def flight(frames, rgb, editing, root):
    sequence = {"start": (40, 40), "add": (40, 40, 40), "fast": (40, 40, 80),
                "fixed": (40, 40, 60), "undo": (40, 40, 80), "again": (40, 40, 60),
                "ordered": (60, 40, 40), "restore": (40, 40, 40), "final": (80, 40, 40)}
    expected, shifts = [], {}
    for tag, speeds in sequence.items():
        if not editing and tag != "final":
            continue
        order = ("18", "16", "17") if tag in ("ordered", "restore", "final") else ("16", "17", "18")
        origin = {}
        for phase in ("zero", "half"):
            name = tag + "-" + phase
            frame = frames[name]
            reload = bool(expected and phase == "zero")
            half = phase == "half"
            expected.append(name)
            check(frame["step"]["elapsed"] == 500_000_000 * half and frame["step"]["reload"] == reload and
                  not frame["edges"] and not frame["held"], "unexpected movement input")
            ships = frame["view"]["items"]
            check(len(ships) == len(speeds), "ship count")
            for i, (item, speed) in enumerate(zip(ships, speeds)):
                dx = speed // 2 if half else 0
                x, y, number = 320 + dx, 126 + 144*i, int(order[i])
                key = ("placement", "speed", "dx", "x", "y", "component", "field", "typeGuid", "node", "tag")
                check([item[k] for k in key] == [str(number), speed, dx, x, y, "11", "1", "f211000000000001",
                                                "9", 2000+number], name + " motor position")
                source = ("field", "/children/0/components/0/fields/speed") if speed == 40 else (
                    "placement", f"/children/{i}/overrides/0/value")
                check((item["layer"], item["path"]) == source, name + " wrong speed source")
                row = draw(frame, item["tag"], 1, [0, -96, x+48, 96, 0, y-48])
                check(row[9] == number, "lost hull identity")
                patch = cockpit(rgb[name], x, y)
                if half:
                    check(patch == origin[number] and all(cockpit(rgb[name], x+k, y) != patch for k in (-1, 1)),
                          name + " cockpit pixel offset")
                else:
                    origin[number] = patch
            if half:
                shifts[tag] = [t["dx"] for t in ships]
        if tag == "fast":
            expected.append("bad")
    check(list(frames) == expected, "wrong hangar sequence")
    summary = dict(dx=shifts)
    if editing:
        bad = frames["bad"]
        source = (root / "negative.json").read_bytes()
        err = bad["rejected"]
        check(err["code"] == "field_out_of_range" and err["file"] == "Assets/hangar.json" and
              err["path"] == "/children/2/overrides/0/value" and source[err["offset"]:][:2] == b"-1" and
              json.loads(source)["children"][2]["overrides"][0]["value"] == -1, "negative diagnostic")
        check(bad["step"]["reload"] and bad["step"]["elapsed"] == 0 and
              all(bad[k] == frames["fast-half"][k] for k in ("view", "rows", "screen", "sha256", "clock")),
              "bad input changed previous display")
        for a, b in (("fixed-half", "again-half"), ("fast-half", "undo-half")):
            check(frames[a]["view"] == frames[b]["view"] and rgb[a] == rgb[b], "undo/reapply")
        summary.update(negative=err, change=delta(rgb["add-half"], rgb["fast-half"], 960, (0, 342, 960, 486)))
    return summary


def port(frames, rgb, editing):
    names = []
    chinese = launched = split = wide = False
    height = 0.0

    def observe(name, mouse=None, button=0, dt=0, reload=False):
        nonlocal chinese, launched, height
        names.append(name)
        frame = frames[name]
        view = frame["view"]
        held = button if mouse and mouse[0] == "down" else 0
        clicked = button if mouse and mouse[0] == "up" else 0
        if clicked == 1:
            chinese = not chinese
        if clicked == 2:
            launched = not launched
        height = min(1.0, max(0.0, height + (1 if launched else -1)*2.4*dt*1e-9))
        local = chinese and not launched and height == 0 and split
        width = 420 if local and wide else 378
        cols = ("chinese", "launched", "width", "state", "placement", "held", "clicked", "clicks", "consumed")
        check([view[k] for k in cols] == [chinese, launched, width, int(local), "18" if local else "16",
                                         held, clicked, int(clicked != 0), button != 0], name + " input routing")
        check(frame["mouse"] == mouse and frame["step"]["elapsed"] == dt and frame["step"]["reload"] == reload,
              name + " unexpected input")
        check(isclose(height, view["height"], abs_tol=1e-6) and isclose(width * .4, view["pixelWidth"]),
              name + " flight or rectangle")
        check((view["layer"], view["path"]) == (("placement", "/children/2/overrides/1/value") if width == 420
              else ("field", "/children/0/components/0/fields/width")), name + " wrong width source")
        draw(frame, 11, (13 if chinese else 11) + launched, [width*.4, 0, 324-width*.2, 0, 60.8, 581.6])

    def tap(label, x, target):
        for side in ("down", "up"):
            observe(label + "-" + side, [side, x, 612], target)

    split = wide = not editing
    observe("initial")
    tap("english-miss", 404, 0)
    tap("language", 108, 1)
    summary = {}
    if editing:
        tap("before", 404, 0)
        split = True
        observe("split", reload=True)
        tap("split-test", 404, 0)
        wide = True
        observe("wide", reload=True)
        wide = False
        observe("undo", reload=True)
        tap("undone", 404, 0)
        wide = True
        check(rgb["before-up"] == rgb["split"] == rgb["undo"] and rgb["wide"] == rgb["final"],
              "split/undo/reapply changed pixels")
        change = delta(rgb["split"], rgb["wide"], 432, (240, 581, 408, 643))
        check(change["x"][0] < 248 and change["x"][1] >= 400, "both edges must expand visibly")
        summary.update(change=change)
    observe("final", reload=editing)
    tap("edge", 408, 0)
    tap("launch", 404, 2)
    for i in range(1, 5):
        observe(f"rising-{i}", dt=125_000_000)
    tap("air-language", 108, 1)
    tap("land", 324, 2)
    for i in range(1, 5):
        observe(f"falling-{i}", dt=125_000_000)
    tap("english-again", 404, 0)
    tap("chinese-again", 108, 1)
    check(list(frames) == names, "unexpected port sequence")
    check(rgb["launch-up"] != rgb["rising-4"] and rgb["land-up"] != rgb["falling-4"], "missing animation")
    summary["clicks"] = {name: frames[name]["view"]["clicked"] for name in names if name.endswith("-up")}
    return summary


def verify(root, role):
    main = root / "capture.json"
    record = read(main)
    inputs = {p.relative_to(root).as_posix(): digest(p) for p in root.rglob("*") if p.is_file() and p != main}
    check(inputs == record["files"], "capture inventory")
    run, config, before, after = [read(root / (file + ".json")) for file in ("observed", "input", "before", "after")]
    check(run["closed"] and run["exit"] == 0 and run["start"]["foregroundSeen"] and
          len(run["frames"]) == record["frames"] and all(record[k] == run[k] for k in
          ("game", "profile", "buildPin", "sessionPin")), "incomplete capture")
    check((role == "pack") == (run["profile"] == "pack") and ("coldFrom" in record) == (role == "cold") and
          before["session.json"] == run["sessionPin"], "wrong session")
    game = run["game"]
    size = {"Starfall": [960, 540], "Starport": [432, 720]}[game]
    start = run["start"]
    check(run["size"] == size == [start["width"], start["height"]] and start["pid"] > 0 and start["hwnd"],
          "unexpected surface")
    editing = role == "preview"
    count = 0
    if editing:
        count = edits(root, game, before, after)
    else:
        check(before == after and not (root / "edits").exists(), "read-only run wrote files")
    if role == "pack":
        check(config["contentPin"] == before["delivery/catalog.json"] and
              config["buildId"] == before["client/Game.Factory.dll"] and
              not any(name.startswith("project/") for name in before), "incorrect delivery")
    else:
        check("buildId" not in config and "contentPin" not in config and "project/types.json" in before,
              "preview read from a pack")
    log = [json.loads(line) for line in (root / "replies.jsonl").read_bytes().splitlines()]
    check(len(log) == record["frames"] + 2 and log[-1] == dict(ok=True, closed=True) and
          all(start[key] == log[0][key] for key in ("pid", "hwnd", "width", "height")), "window protocol")
    rgb, frames = {}, {}
    steps = iter(run["steps"])
    last = total = clock = previous = 0
    device = None
    for n, frame in enumerate(run["frames"], 1):
        name = frame["name"]
        check(name not in frames and re.fullmatch("[a-z0-9-]+", name) and frame["filename"] == f"{n:03}.rgba"
              and frame["file"] == name + ".ppm", "unexpected file")
        check(log[n] == {k: v for k, v in frame.items() if k not in ("name", "observed", "file", "screen", "mouse")},
              "receipt differs from child")
        receipt = frame["receipt"]
        clock += frame["step"]["elapsed"]
        current = tuple(receipt[k] for k in ("device", "epoch", "vendor", "adapter"))
        device = device or current
        check(current == device and all(current) and receipt["completion"] > last and
              receipt["readback"] == receipt["presented"] == receipt["submitted"] == 1 and
              0 < receipt["drawCalls"] <= receipt["records"] <= 128 and
              len(frame["rows"]) == receipt["records"]*10 and n == receipt["frame"] == frame["step"]["number"]
              and frame["clock"] == clock and frame["ok"], name + " incomplete frame")
        last = receipt["completion"]
        check((frame["rejected"] is not None) == (name == "bad"), name + " unexpected rejection")
        if role == "pack":
            check(frame["view"]["revision"] == config["contentPin"], "wrong pack revision")
        mouse = frame["mouse"]
        if mouse:
            action, x, y = mouse
            item = next(steps)
            check([item[k] for k in ("action", "x", "y")] == mouse and
                  previous < item["beginNs"] <= item["endNs"] and "error" not in item, "mouse log")
            previous = item["endNs"]
            total += 1
            check(frame["edges"] == [dict(kind=2 if action == "down" else 3, code=1, x=x, y=y,
                                          hasPosition=True, injected=False)] and frame["held"] == (action == "down"),
                  name + " mouse edges")
        else:
            check(not frame["edges"] and not frame["held"], "unexpected input")
        item = next(steps)
        check(item["action"] == "capture" and item["file"] == frame["file"] and item["sha256"] == frame["screen"]
              and "error" not in item and previous < item["beginNs"] <= item["observedNs"] <= item["endNs"]
              <= frame["observed"], "screen log")
        previous = frame["observed"]
        frames[name] = frame
        rgb[name] = visible(root, frame, *size)
    check(next(steps, None) is None, "unmatched input")
    details = flight(frames, rgb, editing, root) if game == "Starfall" else port(frames, rgb, editing)
    summary = dict(pin=digest(main), frames=len(frames), mouseEdges=total, committed=count,
                   pid=start["pid"], gpu=list(device[2:]), **details)
    return record, frames, summary


def compare(preview, cold, pack):
    """Compare only equivalent states. The original language switch precedes editing."""
    edit, a, first = verify(preview, "preview")
    reopened, b, second = verify(cold, "cold")
    published, c, third = verify(pack, "pack")
    check(all(edit[k] == reopened[k] == published[k] for k in ("kitPin", "game", "buildPin")) and
          reopened["sessionPin"] == edit["sessionPin"] and reopened["coldFrom"] == first["pin"] and
          edit["files"]["after.json"] == reopened["files"]["before.json"] and
          first["gpu"] == second["gpu"] == third["gpu"], "unrelated runs")
    check(list(b) == list(c), "incomplete replay")
    for name, source in b.items():
        check(all(source[key] == c[name][key] for key in ("step", "clock", "mouse", "edges", "held", "rows",
                                                          "sha256", "screen")), "cold vs pack " + name)
        if name == "language-up":
            check(source["screen"] == a["final"]["screen"] != a[name]["screen"], "edit timing")
        else:
            check(source["screen"] == a[name]["screen"], "unexpected visible difference " + name)
        if name.startswith("final"):
            check(source["view"] == a[name]["view"], "wrong final revision")
    return dict(ok=True, game=edit["game"], kitPin=edit["kitPin"], buildPin=edit["buildPin"],
                preview=first, cold=second, pack=third, identical=len(b),
                frames=sum(r["frames"] for r in (first, second, third)),
                edges=sum(r["mouseEdges"] for r in (first, second, third)))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for option in ("preview", "cold", "pack"):
        parser.add_argument("--" + option, type=Path, required=True)
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    result = compare(args.preview, args.cold, args.pack)
    if args.out:
        with args.out.open("x", encoding="utf-8", newline="\n") as stream:
            json.dump(result, stream, indent=2, sort_keys=True)
            stream.write("\n")
    print(json.dumps(result))
