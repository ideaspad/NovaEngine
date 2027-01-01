"""Check both game consumers. Rebuild the input cards rather than trusting recorded expectations."""
from collections import Counter
from copy import deepcopy
from hashlib import sha256
import json
from pathlib import Path
import sys


sys.path.insert(0, str(Path(__file__).resolve().parent))
from pixels import compare, glyph, inside, texels
from routes import SIZES, scenarios


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def near(actual, expected):
    return abs(actual - expected) <= .001


def geometry(rect):
    return rect["x"], rect["y"], rect["width"], rect["height"]


def revisions(root, profile):
    result = {}
    for key in ("shared", "split", "widen", "restore"):
        if profile == "pack":
            result[key] = sha256((root / "players/pack" / key / "catalog.json").read_bytes()).hexdigest()
            continue
        source = root / "sources" / key
        digest = sha256()
        for path in sorted(p.relative_to(source).as_posix() for p in source.rglob("*.json")):
            digest.update(path.encode() + b"\0" + sha256((source / path).read_bytes()).digest())
        result[key] = digest.hexdigest()
    require(result["restore"] == result["split"] and len(set(result.values())) == 3, "state restoration")
    return result


def check_art(row, expected, profile):
    e, actor = row["input"], row["drawn"]
    w, h = e["width"], e["height"]
    scale = min(w / 1080, h / 1800)
    left, y = w / 4, h * .85
    right = left + 210 * scale if e["overlap"] else w * .75
    require((actor["state"], actor["width"]) == (expected["state"], expected["width"]), "width or state")
    require(actor["placement"] == {0: "16", 1: "18", 2: "17"}[actor["state"]], "placement")
    special = actor["width"] == 420
    require(actor["layer"] == ("placement" if special else "field"), "inheritance")
    filename = ("Assets/port.json" if special else "Assets/launch.json") if profile == "preview" else (
        "assets/c222000000000001.json" if special else "assets/c222000000000002.json")
    source = "/children/2/overrides/1/value" if special else "/children/0/components/0/fields/width"
    require(actor["file"] == filename and actor["path"] == source, "wrong source file or property")
    painted = row["sprites"]
    actual = {item["tag"]: item for item in painted}
    require(len(actual) == len(painted), "duplicate draw tag")
    require(actual[7]["slot"] == (8 if row["chinese"] else 7), "title texture")
    require(actual[9]["slot"] == (10 if row["chinese"] ^ e["alternateTitle"] else 9), "left texture")
    require(actual[11]["slot"] == (13 if row["chinese"] else 11) + row["launched"], "right texture")
    require(near(actual[4]["x"] + actual[4]["w"] / 2, w / 2), "ship x")
    height = row["height"]
    center_y = h * (.51 - .2 * height * height * (3 - 2 * height))
    require(abs(actual[4]["y"] + actual[4]["h"] / 2 - center_y) <= scale * 6 + .001, "ship altitude")

    custom = e["skin"] == "Custom"
    slots = ["Background", "Content", "Effect", "Foreground"] if custom else (
        ["Background", "Content"] if e["overlap"] else ["Content"])
    tags = []
    require(len(row["commands"]) == len(slots) * 2, "skin part count")
    for i, cmd in enumerate(row["commands"]):
        control = 1 + i // len(slots)
        is_left = control == 1
        owner, part = cmd["owner"], cmd["part"]
        slot = part["slot"]
        require(slot == slots[i % len(slots)], "part order")
        require((owner["world"], owner["instance"], owner["localId"], owner["key"], owner["generation"]) ==
                (row["worldId"], row["instanceId"], control, control, row["candidateBinding"]), "owner")
        require((cmd["target"], cmd["targetGeneration"]) == (row["target"], row["targetGeneration"]), "target")
        require(cmd["known"] == (not is_left), "undeclared left source")
        require(owner["source"] == (None if is_left else dict(rootGuid="c222000000000001",
                placements=[actor["placement"]], node="9", component="11", field="width",
                typeGuid="f222000000000001", stableId="1")), "source address")
        policy = "Pass" if slot == "Effect" else "Receive" if is_left or e["enabled"] else "Block"
        require(cmd["input"] == policy and cmd["action"] == (control if policy == "Receive" else 0), "policy")
        require(cmd["blend"] == "Alpha" and cmd["opacity"] == 1, "unexpected opacity or blend")
        cx = left if is_left else right
        width = (378 if is_left else actor["width"]) * scale
        box = cx - width / 2, y - 76 * scale, width, 152 * scale
        require(all(map(near, geometry(cmd["clip"]), box)), "parent and child clip")
        pixels = geometry(cmd["pixels"])
        top, thickness = {"Effect": (-76, 6), "Foreground": (68, 8)}.get(slot, (-76, 152))
        require(all(map(near, pixels, (box[0], y + top * scale, width, thickness * scale))), "paint bounds")
        if slot == "Content":
            tag = 9 if is_left else 11
            require(part["rgba"] == (0xffffffff if is_left or e["enabled"] else 0x909090ff), "button colour")
            require(all(map(near, geometry(cmd["uv"]), (0, 0, 1, 1))), "cropped label")
        else:
            tag = 20 + 4 * (control - 1) + slots.index(slot)
            colors = {"Background": (0x352d77ff, 0x168d96ff), "Effect": (0xffcd72ff, 0xffefb4ff),
                      "Foreground": (0x101531ff, 0x101531ff)}
            require(part["rgba"] == colors[slot][control - 1], "skin colour")
            require(part["texture"] == 0 and cmd["uv"]["width"] < 1 and cmd["uv"]["height"] < 1,
                    "expected clipped solid decoration")
        tags.append(tag)
        sprite = actual[tag]
        require((sprite["slot"], sprite["rgba"]) == (part["texture"], part["rgba"]) and
                all(map(near, (sprite[k] for k in ("x", "y", "w", "h")), pixels)), "sprite mismatch")
    if e["wrongOrder"]:
        tags.remove(9)
        tags.append(9)
    require([s["tag"] for s in painted[-len(tags):]] == tags, "unexpected command order")


def check_input(frame, previous, press):
    e, shown, version = frame["input"], frame["active"], frame["inputVersion"]
    fresh = previous is None or e["operation"] == "reopen"
    if fresh:
        require(version == 0 and frame["candidateVersion"] == 1, "first display")
        if previous:
            require(frame["instanceId"] != previous["instanceId"], "reopened a stale instance")
    else:
        require(frame["instanceId"] == previous["instanceId"] and frame["target"] == previous["target"],
                "changed live view")
        require(frame["candidateVersion"] == previous["candidateVersion"] + 1, "frame sequence")
        valid = e["operation"] != "resume" and all(e[k] == previous["input"][k] for k in ("width", "height"))
        require(version == (previous["presentedVersion"] if valid else 0), "input version")
        if version:
            require(frame["before"] == previous["active"] and frame["beforeBinding"] == previous["shownBinding"] and
                    frame["beforeSubmission"] == previous["presentedSubmission"], "wrong shown view")
    if e["receipt"] == "accept":
        require(frame["status"] == "Ok" and shown == frame["drawn"] and frame["submission"] > 0 and
                frame["presentedSubmission"] == frame["submission"] and
                frame["presentedVersion"] == frame["candidateVersion"] and
                frame["candidateBinding"] == frame["shownBinding"], "successful receipt")
    else:
        require(frame["status"] == "NotPresented" and
                (frame["submission"] == 0) == (e["receipt"] == "fail-submit"), "failed receipt")
        if fresh:
            require(shown is None and frame["activeRevision"] is None and frame["shownBinding"] is None
                    and frame["presentedVersion"] == frame["presentedSubmission"] == 0,
                    "first failure published a binding")
        elif e["step"] == "lost-display":
            require(shown is None and frame["presentedVersion"] == 0, "stale gameplay still clickable")
        else:
            for key in ("active", "activeRevision", "presentedVersion", "shownBinding", "presentedSubmission"):
                require(frame[key] == previous[key], f"failed frame replaced {key}")
    routes = frame["routes"]
    require(len(routes) == {"tap": 2, "missing": 2, "down": 1, "up": 1}.get(e["edge"], 0), "edge count")
    require(sum(1 << r["index"] for r in routes if r["result"]["consumed"]) == frame["consumed"], "consumption")
    if e["step"] in {"blur-up", "drag-across", "disable-up", "resize-up", "rebind-up", "reload-up",
                     "resume-up", "reopen-up", "duplicate-release", "lost-up", "unseen-up"}:
        require(frame["consumed"] == 1 and not frame["clicked"], "late release escaped")
    if e["step"] in {"before-confirmation", "first-confirmation"}:
        require(not version and frame["before"] is None and frame["beforeBinding"] is None and
                frame["hit"]["status"] == "Unavailable" and all(
                r["result"]["status"] == ("Stale" if r["index"] else "Unavailable") and
                r["result"]["consumed"] and r["result"]["input"] == "Block" and
                    r["result"]["owner"] is None and not r["result"]["gesture"] for r in routes),
                "input reached an unconfirmed first frame")
    if e["step"] == "late-release":
        # Completed click, no capture, now outside the narrower airborne button.
        require(frame["launched"] and not frame["clicked"] and frame["hit"]["input"] == "Pass" and
                routes[0]["result"]["owner"] is None, "edge still hit the grounded button")
    if e["step"] == "disabled":
        require(frame["consumed"] == 3 and frame["hit"]["input"] == "Block", "disabled button")
    if e["step"] == "unavailable":
        require(not version and frame["hit"]["status"] == "Stale" and frame["consumed"] == 3 and
                all(r["result"]["status"] == "Stale" for r in routes), "stale view received input")
    for i, route in enumerate(routes):
        down = i == 0 and e["edge"] != "up"
        require(route["index"] == i and route["edge"] == dict(
            kind="Capture" if down else "Uncapture", code=1, hasPosition=e["edge"] != "missing",
            x=e["x"], y=e["y"], injected=False), "wrong pointer sample")
        result = route["result"]
        if down:
            require(not result["activated"] and not result["action"], "activation without release")
            press = result
            if result["input"] == "Receive":
                require(result["gesture"] and result["owner"] == frame["hit"]["owner"] and
                        result["consumed"] and version, "unconfirmed capture")
        if result["activated"]:
            require(press and result["gesture"] and result["gesture"] == press["gesture"], "different gesture")
            require(result["action"] == frame["clicked"] and result["consumed"] and
                    result["owner"] == press["owner"] == frame["hit"]["owner"], "activation mismatch")
        else:
            require(result["action"] == 0, "action without activation")
    if frame["clicked"]:
        require(version and frame["hit"]["action"] == frame["clicked"] and routes[-1]["result"]["activated"],
                "click not backed by displayed release")
    if frame["holding"]:
        require(press and press["owner"]["localId"] == frame["holding"], "stale hold")
        return press


def recording(frames, events, expected, profile, hashes):
    sessions, shown, samples, presses = {}, {}, {}, {}
    count = Counter()
    for row, event, want in zip(frames, events, expected, strict=True):
        name, step = event["session"], event["step"]
        prior = sessions.get(name)
        try:
            require(row["input"] == event, "wrong input card")
            for key in ("chinese", "launched", "holding", "clicked", "height", "time"):
                require(near(row[key], want[key]), f"wrong {key} {row[key]} vs {want[key]}")
            check_art(row, want, profile)
            presses[name] = check_input(row, prior, presses.get(name))
            if row["status"] == "Ok":
                require(row["activeRevision"] == hashes[want["source"]], "incorrect source revision")
            if row["inputVersion"]:
                visible = shown[name]
                areas = [s for s in visible["sprites"] if s["tag"] in (9, 11)]
                hits = [2 if s["tag"] == 11 else 1 for s in sorted(areas, key=lambda s: -s["tag"])
                        if inside(s, event["x"], event["y"])]
                require([hit["owner"]["localId"] for hit in row["stack"]] == hits, "incorrect hit stack")
                owners = {cmd["owner"]["localId"]: cmd["owner"] for cmd in visible["commands"]}
                for hit, control in zip(row["stack"], hits, strict=True):
                    enabled = control == 1 or visible["input"]["enabled"]
                    require(hit["owner"] == owners[control] and hit["known"] == (control == 2)
                            and hit["action"] == (control if enabled else 0)
                            and hit["input"] == ("Receive" if enabled else "Block"), "incorrect hit owner")
                require(row["hit"] == row["stack"][0] if hits else
                        row["hit"]["input"] == "Pass" and row["hit"]["owner"] is None, "incorrect hit")
                if "-glyph/down" in step:
                    require(glyph(visible, event["x"], event["y"], row["holding"]), "outside visible glyph")
                    count["glyphs"] += 1
            if row["status"] == "Ok":
                shown[name] = row
            if step in ("original-title", "alternate-title", "original-again"):
                samples.setdefault(name, []).append(row)
            sessions[name] = row
            count["frames"] += 1
            count["clicks"] += bool(row["clicked"])
            count[event["receipt"]] += 1
        except (ValueError, KeyError, IndexError) as error:
            raise ValueError(f"{name}/{step}: {error}") from error
    return dict(count, sessions=len(sessions)), samples


def challenge(rows, events, expected, hashes):
    """Mutate only a private copy. Require the intended diagnostic for each change."""
    edits = (
        ("resize-source", "fail-present", ("presentedVersion",), 999, "failed frame replaced presentedVersion"),
        ("resize-source", "publish", ("activeRevision",), hashes["shared"], "incorrect source revision"),
        ("resize-source", "publish", ("drawn", "file"), "Assets/launch.json", "wrong source file"),
        ("resize-source", "widened/down", ("routes", 0, "edge", "x"), 1020, "wrong pointer sample"),
        ("held", "valid-up", ("routes", 0, "result", "gesture"), 0, "different gesture"),
        ("held", "blur-up", ("clicked",), 2, "wrong clicked"),
        ("held", "disabled", ("hit", "input"), "Receive", "disabled button"),
        ("held", "lost-display", ("presentedVersion",), 8, "stale gameplay still clickable"),
        ("overlap-good", "alternate-title", ("stack", 0, "owner", "key"), 1, "incorrect hit owner"),
        ("overlap-good", "original-title", ("commands", 0, "known"), True, "undeclared left source"),
        ("normal-good", "initial", ("commands", 0, "pixels", "width"), 420, "paint bounds"),
        ("overlap-bad", "original-again", ("sprites",), "swap last pair", "unexpected command order"),
    )
    rejected = []
    for case, step, path, value, reason in edits:
        position = next(i for i, e in enumerate(events) if e["session"] == "1080x1800/Default/" + case
                        and e["step"] == step)
        changed = rows[:position + 1]
        changed[-1] = current = deepcopy(changed[-1])
        for key in path[:-1]:
            current = current[key]
        if value == "swap last pair":
            sprites = current[path[-1]]
            sprites[-2], sprites[-1] = sprites[-1], sprites[-2]
        else:
            current[path[-1]] = value
        try:
            recording(changed, events[:len(changed)], expected[:len(changed)], "preview", hashes)
        except ValueError as error:
            diagnostic = str(error)
            require(f"{case}/{step}: " in diagnostic and reason in diagnostic, f"wrong rejection {error}")
            rejected.append(dict(field=path, value=value, diagnostic=diagnostic))
        else:
            raise ValueError(f"Unexpectedly accepted a changed {case}/{step} at {path}")
    return rejected


def playback(root, *, recovery=False):
    events, expected = scenarios(recovery=recovery)
    prefix = "recovery-" if recovery else ""
    require(json.loads((root / f"{prefix}events.json").read_bytes()) == events, "changed input cards")
    direct, packed = [json.loads((root / f"{prefix}{mode}.json").read_bytes()) for mode in ("preview", "pack")]
    hashes = revisions(root, "preview")
    report, samples = recording(direct, events, expected, "preview", hashes)
    other, _ = recording(packed, events, expected, "pack", revisions(root, "pack"))
    require(report == other, "different playback totals")
    for a, b in zip(direct, packed, strict=True):
        # A packaged source uses GUID filenames and a distinct content revision.
        # Width, source layer, pointer, UI owners, routes and actual sprites must agree.
        for key in ("active", "before", "drawn"):
            if a[key]:
                require({**a[key], "file": b[key]["file"]} == b[key], f"source mismatch {key}")
        ignore = {"active", "before", "drawn", "activeRevision"}
        require(a.keys() == b.keys() and all(a[k] == b[k] for k in a.keys() - ignore),
                f"pack mismatch at {a['input']}")
    if recovery:
        return dict(preview=report, pack=other)
    differences = [compare(*rows) for rows in samples.values()]
    conflicts = sum(bool(row["conflicts"]) for row in differences)
    require(len(differences) == 8 * len(SIZES) and conflicts == 2 * len(SIZES), "missing order controls")
    return dict(ok=True, scope="CPU game frames and synthetic display receipts", sizes=SIZES,
                preview=report, pack=other, textures={str(i): texels(i)[1] for i in range(9, 15)},
                conflictCases=conflicts, titleComparisons=differences,
                rejected=challenge(direct, events, expected, hashes))


def verify(root):
    names = ("events", "expected", "preview", "pack", "recovery-events", "recovery-preview", "recovery-pack",
             "preview-build", "pack-build", "runtime", "inputs", "shared", "split", "widen", "restore")
    receipts = {name: sha256((root / f"{name}.json").read_bytes()).hexdigest() for name in names}
    return dict(playback(root), recovery=playback(root, recovery=True), records=receipts)


if __name__ == "__main__":
    root = Path(sys.argv[1])
    report = verify(root)
    original = (root / "summary.json").read_bytes()
    require(json.loads(json.dumps(report, allow_nan=False)) == json.loads(original), "summary mismatch")
    print(json.dumps(dict(ok=True, sha256=sha256(original).hexdigest(), preview=report["preview"],
                          pack=report["pack"], recovery=report["recovery"], rejected=len(report["rejected"]))))
