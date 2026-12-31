"""Read a sealed Windows development recording. This command never drives a game or writes assets.

Pass --build (root with original/ and moved/), --runs (drive.py output), --pin
(SHA256 of manifest.json), --case (recording name), --out (new directory).
The report separates the last displayed hit surface from the action result.
Device readback is measured. Per-draw weights are inferred from frozen quads,
the packaged textures and the single full-surface D3D12 sprite pipeline.
"""

import argparse
import hashlib
import math
from pathlib import Path
import re
import sys
import uuid

_TOOLS = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(_TOOLS / name) for name in ("qa_cli", "asset_baker", "project_builder")]
try:
    from nova_observe import decode, encode, require
    from nova_baker.library_catalog import _layout
    from nova_builder.library_project import inspect_delivery
finally:
    del sys.path[:3]


FRAME = ("id", "runtimeGeneration", "frame", "submission", "target", "targetGeneration",
         "viewport", "width", "height", "mount", "device", "epoch", "value")
IDENTITY = (*FRAME, "session", "build", "revision", "version")
INPUT = {"press": (0, 256), "release": (1, 257), "capture": (2, 513), "uncapture": (3, 514)}
U64 = 2**64 - 1


def number(n, low=0, high=U64):
    return type(n) is int and low <= n <= high


def real(n):
    return type(n) in (float, int) and math.isfinite(n)


def pinned(path, digest, limit=16 << 20):
    require(path.is_file() and not path.is_symlink() and path.stat().st_size <= limit,
            f"missing or oversized file: {path.name}")
    data = path.read_bytes()
    require(hashlib.sha256(data).hexdigest() == digest, f"changed file: {path.name}")
    return data


def inspect_package(build, variant, pin):
    """The delivery reader checks NBL1 metadata, graph, pack layout and digests."""
    folder = build / variant
    report = decode(pinned(folder / "report.json", pin))
    require(report["task"] == "RFOBS-02-BUILD" and report["variant"] == variant, "wrong development build")
    package = folder / "package"
    receipt = decode(pinned(package / "receipt.json", report["receipt"]))
    require(receipt["content"] == report["content"] and receipt["buildId"] == report["buildId"]
            and receipt["target"] == "windows" and receipt["language"] == "managed"
            and receipt["profile"] == "development" and receipt["backend"] == "d3d12", "wrong package")
    versions = []
    for key in ("p", "q"):
        source = package / "app" / key
        designation = receipt["content"][key]
        delivery = inspect_delivery(source, target="windows", delivery_sha256=designation["delivery"])
        require(all(designation[k] == delivery[k] for k in ("buildId", "contentRevision")), "wrong delivery")
        catalog = decode(pinned(source / "catalog.json", delivery["catalog"]["sha256"]))
        pack = catalog["packs"]["startup"]
        raw = pinned(source / "startup.pack", pack["sha256"], pack["size"])
        assets = {}
        for guid in catalog["graph"]["startup"]:
            row = catalog["assets"][guid]
            if row["type"] != "Texture":
                continue
            prefix, pixels, _ = _layout(guid, row, ())
            start = row["offset"] + len(prefix)
            assets[int(guid, 16)] = (row["width"], row["height"], memoryview(raw)[start:start + pixels])
        versions.append((delivery["buildId"], delivery["contentRevision"], assets))
    return receipt, versions


def session_log(folder, recording, receipt):
    files = recording["files"]
    lines = pinned(folder / "stdout.log", files["stdout.log"]).splitlines()
    pinned(folder / "stderr.log", files["stderr.log"])
    count = recording["frames"]
    require(number(count, 1) and len(lines) == count * 3 + 2, "incomplete log")
    require(lines[0].startswith(b"RF_WINDOW ") and lines[-1].startswith(b"RF_STOP "), "missing session")
    start = decode(lines[0].split(b" ", 1)[1])
    stop = decode(lines[-1].split(b" ", 1)[1])
    require(start["session"] == stop["session"] == recording["session"] and start["pid"] == recording["pid"]
            and start["injected"] is True and start["visible"] is False and start["focused"] is False
            and stop["ok"] is True and stop["closed"] is True and stop["frames"] == count, "wrong session")
    require(start["build"] == receipt["buildId"] and start["languageBuild"] == receipt["languageBuildId"],
            "application build does not match window")
    return b"\n".join(lines[1:-1])


def events(data):
    records = {}
    for raw in data.splitlines():
        event, _, payload = raw.partition(b" ")
        require(event in (b"RF_GAME", b"RF_DRAW", b"RF_PRESENT"), "unrecognized event")
        row = decode(payload)
        require(number(row["frame"], 1), "missing frame")
        group = records.setdefault(row["frame"], {})
        require(row["frame"] == len(records), "interleaved frame")
        require(event not in group, "ambiguous frame")
        group[event] = row
    require(records and list(records) == list(range(1, len(records) + 1)), "missing or unordered frame")
    for group in records.values():
        require(len(group) == 3, "missing application, draw or presentation evidence")
        yield group[b"RF_GAME"], group[b"RF_DRAW"], group[b"RF_PRESENT"]


def check_layout(items):
    require(isinstance(items, list) and len(items) <= 4096, "invalid layout")
    ids = set()
    for button in items:
        require(number(button["id"], 1) and button["id"] not in ids and number(button["tag"])
                and type(button["enabled"]) is bool and all(real(button[k]) for k in ("x", "y", "width", "height"))
                and button["width"] >= 0 and button["height"] >= 0, "invalid or duplicate button")
        ids.add(button["id"])


def check_frame(game, draw, present, session, versions):
    require(present["session"] == session and all(number(present[k], 1) for k in FRAME)
            and number(present["version"], 0, 1) and number(present["present"], 1),
            "invalid presentation identity")
    require(all(draw[k] == present[k] and type(draw[k]) is type(present[k]) for k in IDENTITY),
            "draw and presentation identity mismatch")
    require(all(number(game[k]) and game[k] == present[k]
                for k in ("id", "runtimeGeneration", "frame", "width", "height", "version")),
            "game and presentation identity mismatch")
    build, revision, images = versions[present["version"]]
    require((build, revision) == (present["build"], present["revision"]), "wrong active content")
    require(present["presented"] is True and present["readback"] is True, "missing presentation or readback")
    require(number(present["records"], 1, 4096) and len(draw["rows"]) == present["records"],
            "missing draw records")
    require(number(present["edges"], 0, 1) and len(game["edges"]) == present["edges"]
            and bool(game["edges"]) == (present["input"] is not None), "missing input or receipt")
    for b in ("layout", "layoutAfter"):
        check_layout(game[b])
        require(number(game[b + "Generation"], 1), "bad layout generation")
    require(real(game["scale"]) and game["scale"] > 0 and real(game["offsetX"]) and real(game["offsetY"]),
            "invalid coordinate transform")
    for index, row in enumerate(draw["rows"]):
        require(number(row["order"]) and row["order"] == index + 1 and number(row["item"])
                and row["item"] == index and number(row["tag"]) and number(row["guid"], 1)
                and row["guid"] in images and number(row["localId"], 0, 0) and number(row["lease"], 1),
                "unresolved record or unsupported slice")
        require(len(row["matrix"]) == 6 and all(real(m) for m in row["matrix"])
                and number(row["rgba"], high=0xffffffff) and real(row["opacity"]) and 0 <= row["opacity"] <= 1,
                "invalid sprite")
    return images


def hit_stack(game, x, y, layout):
    """Independently check the SDK's observed hit against the ordered input rectangles."""
    local_x = (x - game["offsetX"]) / game["scale"]
    local_y = (y - game["offsetY"]) / game["scale"]
    return [b for b in reversed(game[layout])
            if b["x"] <= local_x < b["x"] + b["width"] and b["y"] <= local_y < b["y"] + b["height"]]


def sample(frame, x, y):
    """Measure one prior or resulting pixel. Only certify a fully opaque matching top texel."""
    identity, game, rows, images, pixels = frame
    if not (0 <= x < identity["width"] and 0 <= y < identity["height"]):
        return None
    offset = 4 * (x + y * identity["width"])
    actual = list(pixels[offset:offset + 4])
    layers = []
    remaining = 1.0
    for row in reversed(rows):
        a, b, tx, c, d, ty = row["matrix"]
        det = a * d - b * c
        if det == 0:
            continue
        dx, dy = x + .5 - tx, y + .5 - ty
        u, v = (d * dx - b * dy) / det, (a * dy - c * dx) / det
        if not (0 <= u < 1 and 0 <= v < 1):
            continue
        width, height, data = images[row["guid"]]
        i, j = int(u * width), int(v * height)
        pos = 4 * (i + width * j)
        tint = row["rgba"].to_bytes(4, "big")
        color = [src * mul / 255 for src, mul in zip(data[pos:pos + 4], tint)]
        alpha = color[3] * row["opacity"] / 255
        weight = remaining * alpha
        remaining *= 1 - alpha
        # Integer interpolation near texel edges can differ with rounding.
        # A disagreeing color can still be a candidate but cannot identify a source.
        confirmed = weight == 1 and max(abs(x - y) for x, y in zip(actual, color)) <= 1
        layers.append(dict(item=row["item"], order=row["order"], tag=row["tag"],
                           guid=f"{row['guid']:016x}", lease=str(row["lease"]), texel=[i, j],
                           alpha=alpha, weight=weight, matchesOpaqueReadback=confirmed))
    buttons = hit_stack(game, x, y, "layoutAfter")
    return dict(identity=identity, x=x, y=y, pixel=actual, candidates=layers,
                local=[(x - game["offsetX"]) / game["scale"], (y - game["offsetY"]) / game["scale"]],
                buttons=[{"id": b["id"], "tag": b["tag"], "enabled": b["enabled"]} for b in buttons])


def eligibility(observed, current, expected_tag):
    """Eligibility for further inspection only. A frame never grants a source write."""
    if observed is None or current is None:
        return ["missing-or-outside-viewport"]
    old, now = observed["identity"], current["identity"]
    reasons = [k for k in old if old[k] != now[k]]
    if (observed["x"], observed["y"]) != (current["x"], current["y"]):
        reasons.append("point")
    for point in (observed, current):
        if not point["buttons"] or point["buttons"][0]["tag"] != expected_tag:
            reasons.append("covered-or-missing")
        elif not point["buttons"][0]["enabled"]:
            reasons.append("disabled")
        found = [layer for layer in point["candidates"] if layer["tag"] == expected_tag]
        if len(found) != 1 or not found[0]["matchesOpaqueReadback"]:
            reasons.append("ambiguous-or-unverified")
    return sorted(set(reasons))


def validate_edge(game, event, serial):
    edge, = game["edges"]
    kind, message = INPUT[event["kind"]]
    pointer = kind >= 2
    require(event["result"] == "game" and number(event["serial"], 1) and event["serial"] == serial
            and number(event["generation"], 1) and number(event["message"]) and event["message"] == message,
            "unmatched input delivery")
    require(edge["injected"] is True and edge["hasPosition"] is pointer
            and number(edge["index"], 0, 0) and number(edge["kind"]) and edge["kind"] == kind
            and all(type(edge[k]) is int and type(event[k]) is int and edge[k] == event[k]
                    for k in ("x", "y", "code")), "edge differs from host message")
    require(all(number(edge[k]) for k in ("hit", "clicked", "action", "request"))
            and type(edge["consumed"]) is bool, "missing application evidence")
    require((edge["request"] and edge["action"] and edge["result"] in ("applied", "rejected"))
            or (not edge["request"] and not edge["action"] and edge["result"] == "none"),
            "missing or contradictory business receipt")
    if pointer:
        x, y = edge["x"], edge["y"]
        require(0 <= x < game["width"] and 0 <= y < game["height"], "pointer outside observed surface")
        buttons = hit_stack(game, x, y, "layout")
        require(edge["hit"] == (buttons[0]["id"] if buttons else 0), "actual hit contradicts input layout")
        if edge["clicked"]:
            require(kind == 3 and edge["consumed"] and buttons and buttons[0]["enabled"]
                    and edge["clicked"] == edge["hit"], "invalid activation")
    return edge


def anchor(frame, tag):
    buttons = [b for b in frame[1]["layoutAfter"] if b["tag"] == tag]
    if len(buttons) != 1:
        return None
    b, game = buttons[0], frame[1]
    x = game["offsetX"] + game["scale"] * (b["x"] + b["width"] / 2)
    y = game["offsetY"] + game["scale"] * (b["y"] + b["height"] / 2)
    return sample(frame, round(x), round(y))


def check_transition(previous, current):
    old, before = previous[:2]
    new, after = current[:2]
    require(all(old[k] == new[k] for k in ("session", "id", "runtimeGeneration", "device"))
            and all(old[k] < new[k] for k in ("present", "submission", "frame"))
            and (old["epoch"], old["value"]) < (new["epoch"], new["value"]),
            "nonconsecutive runtime or replayed submission")
    require(new["mount"] >= old["mount"] and
            (new["version"] == old["version"] or new["mount"] > old["mount"]), "stale mount")
    require(new["targetGeneration"] >= old["targetGeneration"] and
            (all(old[k] == new[k] for k in ("target", "width", "height"))
             or new["targetGeneration"] > old["targetGeneration"]), "stale target")
    require(encode(before["after"]) == encode(after["before"]), "state discontinuity")
    changed = (any(before[k] != after[k] for k in ("width", "height", "version", "scale", "offsetX", "offsetY"))
               or before["layoutAfter"] != after["layout"])
    require(before["layoutAfterGeneration"] + int(changed) == after["layoutGeneration"],
            "stale input layout")


def analyze(folder, files, session, versions, tag, data):
    frames = []
    previous = live = first = None
    serial = request = input_generation = 0
    for game, draw, present in events(data):
        images = check_frame(game, draw, present, session, versions)
        require(game["layoutAfterGeneration"] == game["layoutGeneration"]
                + int(game["layout"] != game["layoutAfter"]), "stale displayed layout")
        require(isinstance(game["before"], dict) and isinstance(game["after"], dict),
                "unknown business state")
        key = {k: present[k] for k in (*IDENTITY, "present")}
        key.update({k: game[k] for k in ("scale", "offsetX", "offsetY")})
        key["layoutGeneration"] = game["layoutAfterGeneration"]
        name = f"{key['frame']}.rgba"
        pixels = pinned(folder / name, files[name])
        require(len(pixels) == 4 * key["width"] * key["height"], "truncated readback")
        current = (key, game, draw["rows"], images, pixels)
        if previous:
            check_transition(previous, current)
        event = present["input"]
        edge = prior = resulting = None
        if event is not None:
            serial += 1
            edge = validate_edge(game, event, serial)
            require(event["generation"] >= input_generation, "stale input generation")
            input_generation = event["generation"]
            if edge["request"]:
                request += 1
                require(request == edge["request"], "replayed business receipt")
            if edge["hasPosition"]:
                require(previous and previous[0]["layoutGeneration"] == game["layoutGeneration"]
                        and all(previous[0][k] == key[k] for k in ("target", "targetGeneration", "viewport", "mount")),
                        "no prior presentation of this input surface")
                prior = sample(previous, edge["x"], edge["y"])
                resulting = sample(current, edge["x"], edge["y"])
                if edge["kind"] == 2:
                    require(live is None, "overlapping pointer capture")
                    live = edge
                else:
                    require(live and live["code"] == edge["code"] and
                            (not edge["clicked"] or edge["clicked"] == live["hit"]), "unpaired activation")
                    live = None
        point = anchor(current, tag) if tag is not None else None
        if not frames:
            first = point
        frames.append(dict(identity=key, rgba=files[name], records=present["records"],
                           inputLayoutGeneration=game["layoutGeneration"], input=event, edge=edge,
                           before=game["before"], after=game["after"],
                           prior=prior, resulting=resulting, tracked=point,
                           currentIssues=eligibility(point, point, tag) if tag is not None else None,
                           firstIssues=eligibility(first, point, tag) if tag is not None else None))
        previous = current
    require(live is None, "unfinished pointer capture")
    require({f for f in files if f.endswith(".rgba")} == {f"{i + 1}.rgba" for i in range(len(frames))},
            "unmatched readback")
    return frames


def run(args):
    manifest = decode(pinned(args.runs / "manifest.json", args.pin))
    require(manifest["task"] == "RFOBS-02-WIN", "wrong recording type")
    require(re.fullmatch("[a-zA-Z][a-zA-Z0-9_-]*", args.case) and args.case in manifest["cases"],
            "unknown recording")
    require(args.tag is None or number(args.tag, 1), "invalid tag")
    recording = manifest["cases"][args.case]
    session = recording["session"]
    require(uuid.UUID(session).int, "empty session")
    variant = "moved" if args.case == "moved" else "original"
    pin = manifest["builds"][variant]
    receipt, versions = inspect_package(args.build, variant, pin)
    folder = args.runs / args.case
    data = session_log(folder, recording, receipt)
    frames = analyze(folder, recording["files"], session, versions, args.tag, data)
    report = dict(case=args.case, manifest=args.pin, buildReport=pin, session=session, tag=args.tag,
                  gameBuild=receipt["buildId"], sdkBuild=receipt["sdkBuildId"], injected=True,
                  writesAuthorized=False, frames=frames)
    data = encode(report)
    args.out.mkdir(parents=True, exist_ok=False)
    with (args.out / "report.json").open("xb") as handle:
        handle.write(data)
    print(hashlib.sha256(data).hexdigest())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("build", "runs", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--case", required=True)
    parser.add_argument("--tag", type=int, help="also follow the center of one button tag across frames")
    try:
        run(parser.parse_args())
    except (ValueError, TypeError, AttributeError, KeyError, IndexError, OSError,
            ArithmeticError, RecursionError, RuntimeError) as exc:
        print(f"Observation refused: {exc}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
