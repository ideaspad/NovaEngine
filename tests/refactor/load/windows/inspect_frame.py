"""RFLOAD-02. Verify the dual-card source, input, draws and device readbacks.

This reader does not issue input or write the project. It checks archived
observations against the independently parsed source, not a replayed game.
"""
import argparse
import base64
from collections import Counter, defaultdict
from hashlib import sha256
import json
from pathlib import Path, PureWindowsPath
import struct
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path[:0] = [str(p) for p in (HERE.parents[1] / "data", ROOT / "tools/asset_baker",
                                ROOT / "tools/binding_generator")]
try:
    import card_fixture as f
    from nova_baker.structured_graph import GraphError, build_graph
    from type_catalog import Catalog
finally:
    del sys.path[:3]


WIDTH, HEIGHT = 960, 540
# Project code binds these two independent namespaces. Neither ID is
# derived by joining equal LocalIds across different roots.
SLOTS = {"16": "16", "17": "17"}
PNG = "de11064a1fe6798bb786999d9c0ed73dc92aa15971772899eaebf7df62bb1fe0"


class ObservationError(ValueError):
    pass


def require(ok, reason):
    if not ok:
        raise ObservationError(reason)


def decode(raw):
    def unique(pairs):
        result = {}
        for key, value in pairs:
            require(key not in result, f"duplicate key {key}")
            result[key] = value
        return result

    item = json.loads(raw, object_pairs_hook=unique)
    require(isinstance(item, dict), "expected JSON object")
    json.dumps(item, allow_nan=False, ensure_ascii=False).encode()
    return item


def rows(root, name):
    return [decode(line) for line in (root / (name + ".jsonl")).read_bytes().splitlines()]


def match(got, expected, where):
    require(isinstance(got, dict), where)
    for key, value in expected.items():
        require(key in got and type(got[key]) is type(value) and got[key] == value,
                f"{where}.{key}: expected {value!r}, got {got.get(key)!r}")


def sha(raw):
    return sha256(raw).hexdigest()


def snapshot(root):
    require(root.is_dir(), "missing project snapshot")
    return {p.relative_to(root).as_posix(): p.read_bytes() for p in root.rglob("*") if p.is_file()}


def digest(files):
    h = sha256()
    for name in sorted(files, key=lambda n: n.encode("utf-16be")):
        h.update(name.encode() + b"\0" + sha256(files[name]).digest())
    return h.hexdigest()


def pointer(path):
    return "".join("/" + str(p).replace("~", "~0").replace("/", "~1") for p in path)


def single(value):
    return struct.unpack("<f", struct.pack("<f", value))[0]


def projection(files):
    """Compute this sample's four distinct scene/UI bindings, independently of the host."""
    require(sha(files[f.IMAGE_PATH]) == PNG, "unsupported texture pixels")
    types = Catalog.from_bytes(files[f.TYPES_PATH], digest=f.TYPES_SHA256, version=1)
    assets = {k: v for k, v in files.items() if k.startswith("assets/") and k.endswith(".json")}
    graph = build_graph(assets, {f.META_PATH: files[f.META_PATH]}, files[f.HISTORY_PATH], types)
    image = decode(files[f.META_PATH])
    require(any(s["localId"] == "7" and s["rect"] == [0, 0, 1, 1] for s in image["import"]["slices"]),
            "unsupported slice")
    buttons = graph.assets[f.UI_GUID].document.value["children"]
    require(len(buttons) == 2 and {b["localId"] for b in buttons} == SLOTS.keys(), "expected two UI bindings")
    expected = []
    for control in buttons:
        local = control["localId"]
        require(control["type"] == "Button" and control["action"] == "claim", "unbound control")
        dims = [control["layout"][name] for name in ("x", "y", "width", "height")]
        require(all(int(v) == v for v in dims), "inspection requires integral card coordinates")
        x, y, w, h = map(int, dims)
        slot = SLOTS[local]
        texture = graph.resolve(f.SCENE_GUID, [slot, "4"], "9", "12", "texture")
        require(texture.target == f.IMAGE_GUID and texture.value["localId"] == "7", "unbound texture")
        for view, root, placement, tag, rect in (
            ("UI", f.UI_GUID, local, int(local), [x, y, w, h]),
            ("Scene", f.SCENE_GUID, slot, 1000 + int(local), [x + 8, y + 8, 24, 24])
        ):
            ids = [placement, "4"]
            hit = graph.resolve(root, ids, "9", "11", "opacity")
            color = (0x60FFFF00 if view == "UI" else 0xFFFFFF00) | round(single(hit.runtime * 255))
            layers = [dict(layer=v.layer, guid=v.location.guid, file=v.location.file, path=pointer(v.location.path),
                           span=list(v.location.span), value=float(v.value)) for v in hit.layers]
            owner = graph.assets[root]
            site = owner.entries[placement].path
            # A default can originate in a shared template. Its writable
            # instance layer belongs to the outer placement in the Scene.
            override = dict(file=graph.identities.paths[root], path=pointer(site),
                            span=list(owner.document.spans[site]), rootGuid=root, placements=ids,
                            node="9", component="11", field=hit.name, stableId=hit.stable_id,
                            supplied=hit.layer == "placement" and hit.location.guid == root)
            expected.append(dict(tag=tag, order=len(expected), view=view, instance=view + "/" + placement,
                                 rootGuid=root, placements=ids, node="9", component="11", typeGuid=hit.type_guid,
                                 stableId=hit.stable_id, authored=float(hit.value), runtime=hit.runtime,
                                 layer=hit.layer, file=hit.location.file, path=pointer(hit.location.path),
                                 chain=list(hit.chain), textureGuid=f.IMAGE_GUID, slice="7", digest=PNG, color=color, rect=rect,
                                 layers=layers, field="opacity", localId=local, override=override))
    return expected


def contains(rect, x, y):
    left, top, width, height = rect
    return left <= x < left + width and top <= y < top + height


def hit_stack(draws, x, y):
    return [d for d in reversed(draws) if d["view"] == "UI" and contains(d["rect"], x, y)]


def contributions(draws, x, y):
    """Top-to-bottom source-over weights for this sample's opaque red slice."""
    remaining = 1.0
    result = []
    for draw in reversed(draws):
        if contains(draw["rect"], x, y):
            alpha = (draw["color"] & 255) / 255
            result.append(dict(draw, alpha=alpha, contribution=remaining * alpha))
            remaining *= 1 - alpha
    return result


def check_pixels(draws, raw):
    require(len(raw) == WIDTH * HEIGHT * 4, "missing or truncated readback")
    # This fixture uses integer axis-aligned bounds and a known red texel.
    # At a given scanline the result is constant between rectangle edges.
    xs, ys = {0, WIDTH}, {0, HEIGHT}
    for draw in draws:
        x, y, w, h = draw["rect"]
        xs.update(v for v in (x, x + w) if 0 < v < WIDTH)
        ys.update(v for v in (y, y + h) if 0 < v < HEIGHT)
    xs, ys = sorted(xs), sorted(ys)
    for top, bottom in zip(ys, ys[1:]):
        for x, end in zip(xs, xs[1:]):
            red, fractional = 0, False
            for draw in draws:
                if contains(draw["rect"], x, top):
                    alpha = draw["color"] & 255
                    red = round(((draw["color"] >> 24) * alpha + red * (255 - alpha)) / 255)
                    fractional = alpha not in (0, 255)
            line = bytes((red, 0, 0, 255)) * (end - x)
            for y in range(top, bottom):
                start = (y * WIDTH + x) * 4
                actual = raw[start:start + len(line)]
                if actual != line:
                    require(fractional and actual[1::4] == line[1::4] and actual[2::4] == line[2::4]
                            and actual[3::4] == line[3::4] and all(abs(r - red) <= 1 for r in actual[::4]),
                            f"pixel mismatch at y={y} x=[{x},{end})")


def bindings(observed, model, revision, generation, initial):
    require(len(observed) == len(model) == 4, "incomplete instance set")
    result = []
    for item, expected in zip(observed, model):
        record = dict(expected, generation=1 if expected["localId"] == "16" else generation,
                      sourceDigest=initial if expected["localId"] == "16" else revision)
        match(item, {k: v for k, v in record.items()
                     if k not in ("authored", "runtime", "localId", "layers", "field", "override")}, "binding")
        for key in ("authored", "runtime"):
            require(type(item[key]) in (float, int) and single(item[key]) == single(record[key]),
                    f"bound {key} differs from source")
        require(item["dynamic"] is False, "runtime override masks source")
        result.append(dict(record, dynamic=False))
    return result


def check_draws(draws, expected):
    require(len(draws) == len(expected), "draw count")
    for draw, binding in zip(draws, expected):
        match(draw, dict(tag=binding["tag"], slot=0, rgba=binding["color"]), "draw")
        for key, v in zip(("x", "y", "width", "height"), binding["rect"]):
            require(type(draw[key]) in (float, int) and draw[key] == v, "draw geometry")


def events(root, session):
    grouped = defaultdict(list)
    last = 1
    for event in rows(root, "events"):
        kind, raw = event["raw"].split(" ", 1)
        data = decode(raw)
        match(data, dict(seq=event["seq"], session=session), kind)
        require(event["seq"] >= last, "reordered events")
        last = event["seq"]
        grouped[last].append((kind, data))
    return grouped


def apply_save(files, save):
    path = save["path"]
    require(path in files and path.startswith("assets/") and path.endswith(".json"), "unexpected save path")
    raw = base64.b64decode(save["bytes"], validate=True)
    match(save, dict(before=sha(files[path]), after=sha(raw)), "save")
    files[path] = raw


class Pointer:
    def __init__(self):
        self.held = self.clicks = self.serial = 0

    def route(self, edge, game, command, current):
        verb, *xy = command
        hit, clicked, consumed = 0, 0, False
        if verb in ("DOWN", "UP"):
            x, y = map(int, xy)
            down = verb == "DOWN"
            match(edge, dict(message=513 if down else 514, kind=2 if down else 3, x=x, y=y, code=1,
                             hasPosition=True, injected=True, result="game"), "edge")
            require(edge["serial"] == self.serial + 1, "skipped or replayed input")
            self.serial = edge["serial"]
            stack = hit_stack(current, x, y)
            hit = stack[0]["tag"] if stack else 0
            if down:
                self.held = hit
                consumed = bool(hit)
            else:
                consumed = bool(self.held)
                if self.held and self.held == hit:
                    clicked = hit
                    self.clicks += 1
                self.held = 0
        else:
            require(edge is None and not xy, "spurious input")
        match(game, dict(hit=hit, consumed=consumed, clicks=self.clicks, clicked=clicked), "hit")


def check_receipt(root, frame, draws, previous, command):
    at = frame["frame"]
    presented = frame["command"] != "FAIL_PRESENT"
    match(frame, dict(submitted=presented, presented=presented, readback=presented,
                      file=str(at) + ".rgba" if presented else None), "receipt")
    if previous:
        match(frame, {key: previous[key] for key in ("id", "runtimeGeneration", "applicationBuild", "languageBuild",
                                                    "device", "target", "targetGeneration", "textureGeneration",
                                                    "vendor", "adapter")}, "frame identity")
        for key in ("submission", "present"):
            require(frame[key] == previous[key] + int(presented), "unexpected " + key)
    if not presented:
        match(frame, dict(epoch=0, value=0, presentQpc=0), "unsubmitted")
        require(not (root / "readbacks" / f"{at}.rgba").exists(), "unexpected readback")
        return None
    require(command["sendQpc"] <= frame["presentQpc"] <= command["receivedQpc"], "QPC outside command")
    require(frame["device"] and frame["target"] and frame["value"] and frame["submission"] and frame["present"],
            "missing receipt identity")
    raw = (root / "readbacks" / frame["file"]).read_bytes()
    check_pixels(draws, raw)
    return sha(raw)


def candidate(files, verb, error):
    """A failure can either leave the previous view drawn or fail to present the proposed draw."""
    if verb not in ("OPEN", "RELOAD", "FAIL_UPLOAD", "FAIL_PRESENT", "STALE"):
        require(error is None, "unexpected game failure")
        return None
    try:
        proposed = projection(files)
    except GraphError as fault:
        require(verb == "RELOAD", "unexpected invalid input")
        match(error, dict(code=fault.code, file=fault.file), "source error")
        if fault.code != "invalid_json":
            require(error["path"].startswith(pointer(fault.path)), "wrong source site")
            require(0 < error["offset"] < len(files[fault.file]), "missing source offset")
        return None
    for button in proposed:
        if button["view"] != "UI":
            continue
        for index, name in enumerate(("width", "height"), 2):
            if button["rect"][index] == 0:
                require(verb == "RELOAD", "empty control on startup")
                match(error, dict(code="empty_preview_control", file=f.UI_PATH,
                                  path=f"/children/{button['order'] // 2}/layout/{name}"), "empty control")
                return None
    failures = {"FAIL_UPLOAD": "upload_failed", "FAIL_PRESENT": "present_failed", "STALE": "stale_request"}
    if verb in failures:
        match(error, dict(code=failures[verb]), "injection")
        return proposed if verb == "FAIL_PRESENT" else None
    require(error is None, "valid source rejected")
    return proposed


def bursts(game, seq, layout, emitters):
    require(len(game["bursts"]) == 2, "missing card effect")
    for index, event in enumerate(game["bursts"]):
        emitter = emitters[index]
        success = game["clicked"] == 16 + index
        count = emitter["count"] if success else 0
        match(event, dict(generation=layout if index else 1, eventId=seq, success=success, stale=False,
                          duplicate=False, emitter=emitter["localId"], seed=emitter["seed"],
                          lifetimeMs=emitter["lifetimeMs"], capacity=emitter["capacity"],
                          requested=count, accepted=count, dropped=0), "effect")


def verify_reads(files, verb, game):
    expected = Counter(files.keys())
    if verb != "OPEN":
        # Health remains on the old snapshot. Neither root reaches this Data asset.
        del expected[f.DATA_PATH]
    if verb in ("DOWN", "UP", "TICK"):
        expected.clear()
    elif not game["error"] or game["error"]["code"] in ("stale_request", "present_failed"):
        expected += expected.copy()  # capture and verification, or a superseding second capture
    require(Counter(game["reads"]) == expected, "unexpected file read set")


def inspect_trace(root: Path, *, pin=None):
    root = Path(root)
    raw = (root / "summary.json").read_bytes()
    require(pin is None or sha(raw) == pin, "changed summary")
    summary = decode(raw)
    records = {name: sha((root / name).read_bytes()) for name in
               ("commands.jsonl", "events.jsonl", "saves.jsonl", "stderr.log")}
    if "processes.jsonl" in summary["records"]:
        records["processes.jsonl"] = sha((root / "processes.jsonl").read_bytes())
        jobs = rows(root, "processes")
        require(len(jobs) == 1 and jobs[0]["pid"] == summary["pid"]
                and PureWindowsPath(jobs[0]["image"]).name == "NovaPreview.exe", "unexpected job member")
    require(records == summary["records"], "changed archived records")
    match(summary, dict(processes=1), "job")
    session, frequency = summary["session"], summary["qpcFrequency"]
    require(session and type(frequency) is int and frequency > 0, "missing session or clock")
    files = snapshot(root / "project")
    initial = digest(files)
    emitters = [decode(files[f.FX_PATH])["emitters"][0]] * 2
    grouped = events(root, session)
    commands = rows(root, "commands")
    require(len(commands) >= 2 and list(grouped) == list(range(1, len(commands) + 1)), "bad command range")
    saves = defaultdict(list)
    last = 0
    for index, save in enumerate(rows(root, "saves"), 1):
        require(save["seq"] == index and last <= save["nextCommand"] < len(commands), "save order")
        last = save["nextCommand"]
        require(last > 1, "save before open")
        saves[last].append(save)

    frames, timings, live = {}, [], []
    fence = (0, 0)
    active_digest, previous = None, None
    presented = layout = received = 0
    pointer_state = Pointer()
    for seq, command in enumerate(commands, 1):
        require(seq == command["seq"], "command sequence")
        if "processes" in command:
            match(command, dict(processes=1), "process count")
        serial, verb, *xy = command["command"].split()
        require(serial == str(seq) and (seq == 1) == (verb == "OPEN") and (seq == len(commands)) == (verb == "CLOSE"),
                "command framing")
        require(verb in ("OPEN", "TICK", "RELOAD", "DOWN", "UP", "STALE", "FAIL_UPLOAD", "FAIL_PRESENT", "CLOSE"),
                "unexpected command")
        for save in saves[seq]:
            require(received <= save["qpc"] <= command["sendQpc"], "save timing")
            match(save, dict(precedingFrame=seq - 1), "save")
            apply_save(files, save)
            received = save["qpc"]
        require(received <= command["sendQpc"] <= command["receivedQpc"], "command timing")
        received = command["receivedQpc"]
        batch = grouped[seq]
        match(batch[-1][1], dict(command=verb, ok=True, reason=None), "reply")
        if verb == "CLOSE":
            require(len(batch) == 1 and batch[0][0] == "RF_REPLY", "unexpected close")
            break
        require([key for key, _ in batch] == ["RF_GAME", "RF_FRAME", "RF_REPLY"], "missing or reordered event")
        game, frame = batch[0][1], batch[1][1]
        match(frame, dict(command=verb, frame=seq, gameFrames=seq, inputFrame=presented, inputLayout=layout, pid=summary["pid"],
                          applicationBuild=summary["buildId"], width=WIDTH, height=HEIGHT, qpcFrequency=frequency), "frame")
        if frame["input"] is not None:
            match(frame["input"], dict(generation=frame["runtimeGeneration"]), "input generation")
        pointer_state.route(frame["input"], game, [verb, *xy], live)
        proposed = candidate(files, verb, game["error"])
        verify_reads(files, verb, game)
        publish = proposed is not None and verb in ("OPEN", "RELOAD")
        stage = proposed is not None or verb == "STALE"
        match(frame, dict(useCandidate=proposed is not None, staged=stage,
                          stageAttempted=stage or verb == "FAIL_UPLOAD"), "stage")
        revision = digest(files)
        draw_layout = layout + int(proposed is not None)
        draw_digest = revision if proposed is not None else active_digest
        model = proposed if proposed is not None else live
        draws = bindings(game["draws"], model, draw_digest, draw_layout, initial)
        check_draws(frame["draws"], draws)
        match(frame, dict(drawLayout=draw_layout, layout=layout + int(publish)), "presentation")
        match(game, dict(frame=seq, inputFrame=presented, inputLayout=layout, drawLayout=draw_layout,
                         published=publish, layout=layout + int(publish)), "simulation")
        image = check_receipt(root, frame, draws, previous, command)
        if publish:
            if pointer_state.held == 17:
                pointer_state.held = -1  # cancelled capture, release still consumed
            emitters[1] = decode(files[f.FX_PATH])["emitters"][0]
            live = proposed
            active_digest, layout = revision, draw_layout
        bursts(game, seq, layout, emitters)
        match(game, dict(sourceDigest=active_digest), "active source")
        instances = bindings(game["instances"], live, active_digest, layout, initial)
        if image is not None:
            require((frame["epoch"], frame["value"]) > fence, "stale device receipt")
            fence = frame["epoch"], frame["value"]
            require(draws == instances, "displayed bindings differ from active instances")
            presented = seq
        for save in saves[seq]:
            if save["label"] in ("resize", "scene", "stars"):
                require(publish and image, "timed save did not reach its first presentation")
                elapsed = (frame["presentQpc"] - save["qpc"]) * 1_000_000_000 // frequency
                timings.append(dict(label=save["label"], save=save["seq"], command=seq, frame=seq,
                                    savedQpc=save["qpc"], presentQpc=frame["presentQpc"], elapsedNs=elapsed))
        frames[seq] = dict(frame=seq, session=session, pid=frame["pid"], layout=layout, drawLayout=draw_layout,
                           inputFrame=frame["inputFrame"], inputLayout=frame["inputLayout"], input=frame["input"],
                           hit=game["hit"], consumed=game["consumed"], clicked=game["clicked"], clicks=game["clicks"],
                           activeDigest=active_digest, projectDigest=revision, published=publish, error=game["error"],
                           draws=draws, instances=instances, readback=image, bursts=game["bursts"],
                           receipt={key: frame[key] for key in ("device", "target", "targetGeneration", "epoch",
                                    "value", "textureGeneration", "submission", "present", "presented", "submitted",
                                    "presentQpc", "runtimeGeneration", "id", "applicationBuild", "languageBuild")})
        previous = frame
    require(timings == summary["timings"], "timing mismatch")
    match(summary, dict(before=initial, after=digest(files), commands=len(commands), frames=len(frames),
                        clicks=pointer_state.clicks, saves=sum(map(len, saves.values()))), "summary")
    images = {f"{n}.rgba": row["readback"] for n, row in frames.items() if row["readback"] is not None}
    folder = root / "readbacks"
    recorded = {p.relative_to(folder).as_posix() for p in folder.rglob("*") if p.is_file()}
    require(summary["readbacks"] == images and set(images) == recorded, "readback set changed")
    require(files == snapshot(root / "work"), "project changed since recording")
    return dict(session=session, frames=frames, latest=presented, timings=timings, projectDigest=digest(files),
                sourceDigest=active_digest, layout=layout)


def locate(trace, frame, x, y, *, session=None, generation=None, digest=None):
    """Trace one screen point, with hit stack separate from visible contributions."""
    require(type(x) is int and type(y) is int and 0 <= x < WIDTH and 0 <= y < HEIGHT, "point outside viewport")
    require(type(frame) is int and frame in trace["frames"], "unknown frame")
    row = trace["frames"][frame]
    present = row["readback"] is not None
    hits = hit_stack(row["instances"], x, y) if present else []
    parts = contributions(row["draws"], x, y) if present else []
    candidates = [p for p in parts if p["view"] == "Scene"]
    address = candidates[0] if len(candidates) == 1 else None
    reasons = []
    if not present:
        reasons.append("unpresented")
    if (frame != trace["latest"] or row["layout"] != trace["layout"]
            or row["activeDigest"] != trace["projectDigest"]
            or (session is not None and row["session"] != session)
            or (generation is not None and row["layout"] != generation)
            or (digest is not None and row["activeDigest"] != digest)):
        reasons.append("stale")
    if not candidates:
        reasons.append("no_sword")
    elif address is None:
        reasons.append("ambiguous")
    else:
        same = [item for item in row["instances"] if item["rootGuid"] == address["rootGuid"]
                and item["placements"] == address["placements"]]
        if len(same) != 1:
            reasons.append("shared_placement")
        if address["dynamic"] or address["runtime"] != single(address["authored"]):
            reasons.append("masked")
        if address["contribution"] == 0:
            reasons.append("occluded")
        if address["sourceDigest"] != row["activeDigest"]:
            reasons.append("old_binding")
    return dict(session=row["session"], frame=frame, generation=row["layout"], digest=row["activeDigest"],
                point=[x, y], receipt=row["receipt"], hits=hits, contributors=parts, address=address,
                override=address.get("override") if address and not reasons else None,
                writable=not reasons, reasons=reasons, instances=len(row["instances"]), readback=row["readback"])


def inspect_frame(root, frame, x, y, *, session=None, generation=None, digest=None, pin=None):
    """Inspect an archive. 'writable' indicates one unmasked source layer in the latest
    verified view. A caller must still revalidate the live session and project before use.
    """
    root = Path(root)
    trace = inspect_trace(root, pin=pin)
    result = locate(trace, frame, x, y, session=session, generation=generation, digest=digest)
    if result["readback"]:
        raw = (root / "readbacks" / f"{frame}.rgba").read_bytes()
        require(sha(raw) == result["readback"], "readback changed")
        index = (y * WIDTH + x) * 4
        result["rgba"] = list(raw[index:index + 4])
    else:
        result["rgba"] = None
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("archive", type=Path)
    parser.add_argument("--pin", help="trusted summary.json SHA-256")
    parser.add_argument("--point", type=int, nargs=3, metavar=("FRAME", "X", "Y"))
    args = parser.parse_args()
    if args.point:
        print(json.dumps(inspect_frame(args.archive, *args.point, pin=args.pin), ensure_ascii=False, indent=2))
    else:
        trace = inspect_trace(args.archive, pin=args.pin)
        print(json.dumps(dict(session=trace["session"], frames=len(trace["frames"]), latest=trace["latest"],
                              timings=trace["timings"], digest=trace["sourceDigest"])))
