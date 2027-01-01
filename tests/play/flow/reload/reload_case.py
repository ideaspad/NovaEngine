"""PLRACE source and frame checks shared by the manual edits and the approved session."""
from hashlib import sha256
import json
from pathlib import Path
import shutil
import stat
import struct

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
HANGAR = "project/Assets/hangar.json"
SHIP = "project/Assets/ship.json"
PORT = "project/Assets/port.json"
VIEW = {"starfall": ((960, 540), 1), "starport": ((1080, 1800), 5)}


def require(ok, detail):
    if not ok:
        raise ValueError(str(detail))


def digest(path):
    with path.open("rb") as stream:
        from hashlib import file_digest
        return file_digest(stream, "sha256").hexdigest()


def read(path):
    return json.loads(path.read_bytes())


def save(path, record):
    raw = json.dumps(record, ensure_ascii=False, sort_keys=True, allow_nan=False, indent=2).encode() + b"\n"
    with path.open("xb") as stream:
        stream.write(raw)
    return sha256(raw).hexdigest()


def inventory(root):
    files = {}
    for path in root.rglob("*"):
        info = path.lstat()
        require(not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
                and not path.is_symlink(), f"linked input {path}")
        if not stat.S_ISDIR(info.st_mode):
            require(stat.S_ISREG(info.st_mode), f"unexpected input {path}")
            files[path.relative_to(root).as_posix()] = digest(path)
    return files


def copy_app(app, target, out):
    app, target, out = app.resolve(strict=True), target.resolve(), out.resolve()
    for path in (target, out):
        require(not path.exists() and not path.is_relative_to(app) and not path.is_relative_to(ROOT),
                f"need a new external directory {path}")
    require(not out.is_relative_to(target), "output cannot be part of the installation")
    cfg = read(app / "application.json")
    game = cfg["project"]
    require(game in VIEW and cfg["profile"] == "preview" and cfg["content"] == "project"
            and cfg["art"] == "art", "expected one installed S4 preview")
    before = inventory(app)
    for key in ("Nova.Desktop.dll", "business/manifest.json", "business/Game.Business.dll",
                "project/assets.ids.json", HANGAR if game == "starfall" else PORT):
        require(key in before, f"missing {key}")
    out.mkdir(parents=True)
    shutil.copytree(app, target, copy_function=shutil.copyfile)
    require(before == inventory(target), "copied installation changed")
    save(out / "inputs.json", before)
    return game, before


def pins(game):
    textures = read(ROOT / "tests/play/acceptance/origins" / (game + ".json"))["textures"]
    require([entry["slot"] for entry in textures] == list(range(16)), "incorrect original slot order")
    return {theme: {entry["name"] + ".png": entry[theme]["pngSha256"] for entry in textures}
            for theme in ("p", "q")}


def original_png(game, theme, name):
    path = ROOT / "games" / game.capitalize() / "Assets" / theme / name
    raw = path.read_bytes()
    require(sha256(raw).hexdigest() == pins(game)[theme][name], f"wrong {game} {theme}/{name}")
    return raw


def scene(raw, game, value=None, *, first=False):
    """Construct a test input by identity, changing only placement 18 and its optional order."""
    doc = json.loads(raw)
    children = doc["children"]
    order = [item["localId"] for item in children]
    require(order == ["16", "17", "18"] or (first and order == ["18", "16", "17"]),
            "unexpected initial order")
    target, = [entry for entry in children if entry["localId"] == "18"]
    if game == "starfall":
        require(target["prefab"]["key"] == "ship" and "overrides" not in target, "already customized")
        if value is not None:
            target["overrides"] = [dict(placements=[], node="9", component="11", field="speed", value=value)]
        if first:
            children.insert(0, children.pop(children.index(target)))
    else:
        require(game == "starport" and not first and value is not None, "unexpected button edit")
        fields = {f["field"]: f for f in target["overrides"]}
        require(target["prefab"]["key"] == "launch" and fields["state"]["value"] == 1
                and fields["width"]["value"] == 378, "wrong button")
        fields["width"]["value"] = value
    return encoded(raw, doc)


def template(raw, value):
    doc = json.loads(raw)
    node, = doc["children"]
    motor, = node["components"]
    require(node["localId"] == "9" and motor["localId"] == "11" and motor["fields"] == {"speed": 40},
            "wrong template")
    if value is None:
        del motor["fields"]["speed"]
    else:
        motor["fields"]["speed"] = value
    return encoded(raw, doc)


def encoded(raw, doc):
    newline = "\r\n" if b"\r\n" in raw else "\n"
    text = json.dumps(doc, ensure_ascii=False, indent=2).replace("\n", newline)
    return (text + (newline if raw.endswith(b"\n") else "")).encode()


def check_host(start, before):
    host = start["host"]
    for field, path in (("sha256", "Nova.Desktop.dll"), ("manifestSha256", "business/manifest.json"),
                        ("moduleSha256", "business/Game.Business.dll")):
        require(host[field] == before[path], f"wrong running {field}")
    require(start["pid"] > 0 and start["hwnd"] and host["presentation"] == "device", "not a real window")


def verify_window(directory, capture):
    """Match the driver's annotations to the original ordered command and reply streams."""
    frames = capture["frames"]
    require(capture["closed"] is True and capture["returncode"] == 0 and "error" not in capture and
            "closeError" not in capture and capture["health"]["submission"] ==
            frames[0]["receipt"]["completion"], "failed session")
    for filename, expected in capture["logs"].items():
        require(Path(filename).name == filename and digest(directory / filename) == expected,
                f"changed capture input {filename}")
    commands = (directory / "commands.txt").read_bytes().splitlines()
    replies = [json.loads(line) for line in (directory / "replies.jsonl").read_bytes().splitlines()]
    require(commands.pop() == b"stop" and len(replies) == len(commands) + 2 and
            replies[0].get("ok") is True and replies[0].get("session") == capture["start"]["session"] and
            all(capture["start"][k] == v for k, v in replies[0].items()) and
            replies[-1] == capture["exit"] == dict(ok=True, closed=True, frames=len(frames)),
            "unmatched window handshake")
    n, q, refresh = 0, 0, 0
    steps = []
    for line, reply in zip(commands, replies[1:-1], strict=True):
        command = json.loads(line)
        if command["op"] == "step":
            row = frames[n]
            n += 1
            extras = {"utc", "observed", "name", "mouse", "clientMouse", "file", "screen"}
            require(command == dict(op="step", number=n, elapsed=row["elapsed"], sample=row["sample"],
                                    dropReadback=False, disconnect=False), "unmatched frame command")
            if row["refresh"] != refresh:
                refresh += 1
                require(refresh == row["refresh"], "unexpected F5 count")
                steps.append(("F5", None, None, None, None))
            if row["mouse"]:
                evt, x, y = row["mouse"]
                edge, = row["edges"]
                require((edge["kind"], edge["x"], edge["y"]) == ({"down": 2, "up": 3}[evt], x, y)
                        and edge["hasPosition"] and not edge["injected"], "pointer event mismatch")
                steps.append((evt, x, y, None, None))
            else:
                require(not row["edges"], "unexpected pointer input")
            if row["sample"]:
                require(Path(row["filename"]).name == row["filename"] and
                        digest(directory / "output" / row["filename"]) == row["sha256"] and
                        capture["logs"][row["file"]] == row["screen"], "wrong frame sample")
                steps.append(("capture", None, None, row["file"], row["screen"]))
        else:
            row = capture["queries"][q]
            q += 1
            extras = {"utc", "observed", "op", "seq", "requestedSession", "after"}
            require(row["after"] == n and command["op"] in ("query", "capture") and
                    command == dict(op=row["op"], seq=row["seq"], session=row["requestedSession"]),
                    "unmatched history command")
        require(reply == {k: v for k, v in row.items() if k not in extras}, "host reply differs from capture")
    actual = [(s["action"], s.get("x"), s.get("y"), s.get("file"), s.get("sha256")) for s in capture["steps"]]
    require(n == len(frames) and q == len(capture["queries"]) and steps == actual, "unmatched window events")


def rows(frame):
    words = frame["rows"]
    require(len(words) == 10 * frame["receipt"]["records"] > 0, f"invalid draw records at {frame['name']}")
    for offset in range(0, len(words), 10):
        yield struct.unpack("<6f4I", struct.pack("<10I", *words[offset:offset + 10]))


def state(frame):
    return frame["observation"]["state"]


def hangar(frame, speeds=(40, 40, 40), *, first=False, seconds=.5):
    name = frame["name"]
    view = state(frame)
    require(view["screen"] == "Hangar", f"{name}: not in hangar")
    order = ["18", "16", "17"] if first else ["16", "17", "18"]
    require([i["placement"] for i in view["items"]] == order, f"{name}: placement order")
    actual = {}
    table = list(rows(frame))
    for index, item in enumerate(view["items"]):
        placement = int(item["placement"])
        value = speeds[placement - 16]
        dx = seconds * value
        require((item["speed"], item["dx"], item["x"], item["y"]) ==
                (value, dx, 320 + dx, 126 + index * 144), f"{name}: wrong motion of {placement}")
        hull, = [row for row in table if row[9] == placement]
        require(hull[:6] == (0, -96, 368 + dx, 96, 0, item["y"] - 48) and
                hull[7:9] == (item["tag"], 1), f"{name}: wrong hull {placement}")
        actual[placement] = dx
    return [actual[i] for i in (16, 17, 18)]


def button(frame, chinese, width, *, launched=False, grounded=True):
    name = frame["name"]
    view = state(frame)
    require((view["chinese"], view["launched"], view["grounded"]) == (chinese, launched, grounded),
            f"{name}: language or flight state")
    placement = "18" if chinese and grounded else "16"
    require((view["active"]["placement"], view["active"]["width"]) == (placement, width),
            f"{name}: wrong width source")
    for key, tag, cx, size, image in (("flight", 11, 810, width, 11 + 2 * chinese + launched),
                                      ("language", 9, 270, 378, 9 + chinese)):
        draw, = [row for row in rows(frame) if row[7] == tag]
        rect = (cx - size / 2, 1454, size, 152)
        target, = [t for t in frame["observation"]["targets"] if t["id"] == key]
        require(tuple(target[k] for k in ("x", "y", "width", "height")) == rect and
                draw[:6] == (size, 0, rect[0], 0, rect[3], rect[1]) and draw[8] == image,
                f"{name}: drawn {key} and target differ")


def click(frame, action):
    """None means a real release in empty space, not a rejected game action."""
    decision = frame["observation"].get("decision")
    require(len(frame["edges"]) == 1 and frame["edges"][0]["kind"] == 3, "missing release")
    if action is None:
        require(decision is None and state(frame)["clicked"] == 0, f"{frame['name']}: unexpected click")
    else:
        require(decision and decision["action"] == action and decision["accepted"] is True
                and decision["request"] and decision["before"] != decision["after"],
                f"{frame['name']}: missing {action}")
