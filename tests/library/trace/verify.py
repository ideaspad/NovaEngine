"""Recheck sealed V07 sessions offline, including all observed RGBA8 bytes and origins."""

import argparse
from collections import Counter, deque
from dataclasses import dataclass
from functools import lru_cache
import hashlib
import json
import math
from pathlib import Path
import re
import struct
import sys
import zlib


ROOT = Path(__file__).resolve().parents[3]
PROFILES = ("dev", "fault", "ship")
WIDTH, HEIGHT = 64, 32
BLADE = "c300000000000012"
SCENES = ("c300000000000021", "c300000000000022")
SHA = re.compile(r"[0-9a-f]{64}")
RUN = re.compile(r"[0-9a-f]{16}")
U64 = re.compile(r"(?:0|[1-9][0-9]{0,19})")
KEY = ("frame", "submission", "target", "targetGeneration", "device", "epoch", "value", "delivery", "sourceMap")
VERSION = ("buildId", "contentRevision", "mount", "delivery", "sourceMap", "platform")


def require(ok, message):
    if not ok:
        raise ValueError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def checked(file, pin):
    data = file.read_bytes()
    require(sha(data) == pin, f"changed file {file}")
    return data


def unique(items):
    out = {}
    for key, value in items:
        require(key not in out, f"duplicate JSON key {key}")
        out[key] = value
    return out


def invalid_number(value):
    raise ValueError(f"invalid number {value}")


def obj(data):
    result = json.loads(data, object_pairs_hook=unique, parse_constant=invalid_number)
    require(type(result) is dict, "expected JSON object")
    return result


def write(file, value):
    with file.open("x", encoding="utf8", newline="\n") as output:
        json.dump(value, output, indent=2, sort_keys=True, ensure_ascii=False, allow_nan=False)
        output.write("\n")


def match(row, **wanted):
    require(type(row) is dict, "expected object")
    for name, value in wanted.items():
        actual = row[name]
        require(type(actual) is type(value) and actual == value,
                f"{name}: expected {str(value)[:100]}, got {str(actual)[:100]}")


def decimal(value, *, positive=True):
    require(type(value) is str and U64.fullmatch(value) and int(positive) <= int(value) < (1 << 64),
            f"expected canonical unsigned decimal string, got {str(value)[:40]}")
    return int(value)


def uint(value, *, positive=False):
    require(type(value) is int and int(positive) <= value < (1 << 32), f"invalid unsigned integer {value}")
    return value


def image_bytes(data):
    """Read the QA CLI's tightly specified PNG independently of its writer."""
    require(data.startswith(b"\x89PNG\r\n\x1a\n"), "PNG signature")
    start = 8
    for name in (b"IHDR", b"IDAT", b"IEND"):
        require(start + 12 <= len(data), "short PNG chunk")
        length, kind = struct.unpack_from(">I4s", data, start)
        end = start + length + 8
        require(kind == name and end + 4 <= len(data), "PNG chunk order or size")
        crc, = struct.unpack_from(">I", data, end)
        require(zlib.crc32(data[start + 4:end]) == crc, "PNG CRC")
        payload = data[start + 8:end]
        if kind == b"IHDR":
            require(payload == struct.pack(">IIBBBBB", WIDTH, HEIGHT, 8, 6, 0, 0, 0), "PNG RGBA8 dimensions")
        if kind == b"IDAT":
            stride = 4 * WIDTH + 1
            decoder = zlib.decompressobj()
            raw = decoder.decompress(payload, HEIGHT * stride + 1)
            require(decoder.eof and not decoder.unused_data and len(raw) == HEIGHT * stride, "PNG data length")
            require(not any(raw[::stride]), "unexpected PNG row filters")
            pixels = b"".join(raw[offset + 1:offset + stride] for offset in range(0, len(raw), stride))
        if kind == b"IEND":
            require(length == 0 and end + 4 == len(data), "PNG trailing data")
        start = end + 4
    return pixels


@dataclass(frozen=True)
class Layout:
    mode: str
    pressed: bool = False

    @property
    def offset(self):
        return 32 if self.mode == "shift" else 0

    def layers(self):
        x = self.offset
        yield "main", (x, 0, 16, 16)
        yield "preview", (x + 16, 0, 16, 16)
        if self.mode == "overlay":
            yield "business", (2, 2, 12, 12)
            yield "hud", (4, 4, 8, 8)

    def hits(self, region):
        x, y, w, h = region
        return [name for name, (left, top, width, height) in self.layers()
                if max(x, left) < min(x + w, left + width) and max(y, top) < min(y + h, top + height)]


@lru_cache(maxsize=8)
def reference(layout):
    require(layout.mode in ("plain", "shift", "overlay"), "unknown draw mode")
    image = bytearray()
    for y in range(HEIGHT):
        for x in range(WIDTH):
            red = 255 if layout.offset <= x < layout.offset + 32 and y < 16 else 0
            if layout.mode == "overlay":
                # Tint 0x80808080 over opaque red, then black with alpha 128 or 192.
                if 2 <= x < 14 and 2 <= y < 14:
                    red = 191
                if 4 <= x < 12 and 4 <= y < 12:
                    red = 47 if layout.pressed else 95
            image.extend((red, 0, 0, 255))
    return bytes(image)


def pixels(layout, rgba):
    require(type(rgba) is str and re.fullmatch("[0-9a-f]{16384}", rgba), "missing top-left 64x32 RGBA8")
    actual = bytes.fromhex(rgba)
    expected = reference(layout)
    changed = 0
    if actual != expected:
        for i, (want, seen) in enumerate(zip(expected, actual, strict=True)):
            if want == seen:
                continue
            y, x = divmod(i // 4, WIDTH)
            require(i % 4 == 0 and want in (47, 95, 191) and abs(want - seen) == 1,
                    f"pixel ({x},{y}) {'RGBA'[i % 4]}={seen}, expected {want}")
            changed += 1
    return actual, {"reference": sha(expected), "rgba": sha(actual), "changed": changed}


def png_receipt(file, metadata, rgba):
    data = file.read_bytes()
    match(metadata, width=WIDTH, height=HEIGHT, format="RGBA8", origin="top-left",
          rgbaSha256=sha(rgba), pngSha256=sha(data))
    require(image_bytes(data) == rgba, f"PNG and raw readback differ: {file.name}")


def inventory(path):
    return {f.relative_to(path).as_posix(): sha(f.read_bytes()) for f in path.rglob("*") if f.is_file()}


def fixture(root, key, args, sources):
    tag, target, move = key.split("/")
    is_dev = tag == "d"
    profile, abi = ("development", 1) if is_dev else ("shipping", 3)
    folder = root / "out" / key
    raw = (folder / "delivery.json").read_bytes()
    info = obj(raw)
    match(info, target=target, profile=profile, abi=abi)
    require([key, target, profile, str(abi), info["compatibility"], sha(raw)] == args,
            f"{key}: fixture argv")
    match(info["catalog"], file="catalog.json", sha256=info["contentRevision"])
    catalog = obj(checked(folder / "catalog.json", info["contentRevision"]))
    match(catalog, target=target, compatibility=info["compatibility"])
    for name in ("startup", "onDemand"):
        pack = info["packs"][name]
        match(pack, file=name + ".pack")
        payload = checked(folder / pack["file"], pack["sha256"])
        match(pack, size=len(payload))
        for asset in catalog["assets"].values():
            if asset["pack"] == name:
                size, begin = asset["size"], asset["offset"]
                block = payload[begin:begin + size]
                require(len(block) == size and sha(block) == asset["sha256"], f"{key}: changed asset")
    expected = {"catalog.json", "delivery.json", "startup.pack", "onDemand.pack"}
    if is_dev:
        expected.add("sources.json")
    require(set(inventory(folder)) == expected and ("sourceMap" in info) == is_dev, "wrong map visibility")
    version = dict(buildId=info["buildId"], contentRevision=info["contentRevision"], delivery=sha(raw),
                   sourceMap=info.get("sourceMap", {}).get("sha256", "0" * 64), platform=target)
    require(all(SHA.fullmatch(version[k]) for k in ("buildId", "contentRevision", "sourceMap")),
            "invalid version digest")
    if not is_dev:
        return version, None
    match(info["sourceMap"], file="sources.json")
    mapping = obj(checked(folder / "sources.json", version["sourceMap"]))
    match(mapping, buildId=info["buildId"], contentRevision=info["contentRevision"])
    assets = mapping["assets"]
    require(set(assets) == set(catalog["assets"]) == {BLADE, *SCENES}, "fixture identity")
    path = "art/blade.png" if move == "A" else "art/weapons/b.png"
    match(assets[BLADE], type="Texture", path=path, declaredAt=path + ".meta", key="game:gear/blade",
          localIds=["7"], slices=[dict(field="import.slices[0]", localId="7", rect=[0, 0, 1, 1])])
    for guid in (BLADE, *SCENES):
        a = assets[guid]
        match(a, sha256=sources[a["path"]], declarationSha256=sources[a["declaredAt"]])
    for guid, world in zip(SCENES, ("main", "preview"), strict=True):
        entry = assets[guid]
        match(entry, key=f"game:unit/{world}", path=f"prefabs/{world}.json", type="Prefab", localIds=["1"])
        edge, = entry["references"]
        match(edge, typeGuid="b500000000000002", nodeLocalId="1", localId="7", stableFieldId="1",
              source=guid, target=BLADE, expectedType="Texture", field="nodes[0].image")
    return version, mapping


def read_fixtures(root, target):
    summary = obj((root / "summary.json").read_bytes())
    require(summary["files"] == inventory(root / "out"), "changed fixtures")
    argv = obj(checked(root / "argv.json", summary["argv"]))
    expected = {f"{tag}/{name}/{letter}" for tag in "ds" for name in ("windows", "web") for letter in "AM"}
    require(set(argv) == expected, "incomplete fixture list")
    packages = {}
    for tag in "ds":
        pair = []
        for letter in "AM":
            key = f"{tag}/{target}/{letter}"
            version, mapping = fixture(root, key, argv[key], summary["inputs"][letter])
            pair.append((version, mapping, argv[key]))
        packages[tag] = pair
        (a, old, _), (m, new, _) = pair
        match(m, buildId=a["buildId"], contentRevision=a["contentRevision"])
        if tag == "d":
            require(a["sourceMap"] != m["sourceMap"] and a["delivery"] != m["delivery"], "missing move")
            expected_map = obj(json.dumps(old))
            expected_map["assets"][BLADE].update(path="art/weapons/b.png", declaredAt="art/weapons/b.png.meta")
            require(expected_map == new, "move changed more than the source locations")
        else:
            require(a == m, "path move changed the shipping delivery")
    return packages


def validate_record(name, record):
    """Keep all overlapping draws in submission order, including unattributed direct draws."""
    match(record["texture"], guid=BLADE, localId="7", variant=0)
    if name in ("main", "preview"):
        slot = int(name == "preview")
        guid = SCENES[slot]
        match(record, kind="scene", source="image", field="1", localId="11", view=0, span=slot, item=0)
        match(record["origin"], root=guid, asset=guid, node="1", sites=[])
        match(record["component"], type="b720000000000010")
    else:
        ui = name == "hud"
        match(record, kind="ui" if ui else "direct", source="unknown", component=None, origin=None,
              view=int(ui), span=0 if ui else 2, item=0, tag="102" if ui else "101")


def validate_source(name, record, resolved, mapping):
    match(resolved, owner=record, status="resolved", reason="ok")
    assets = mapping["assets"]
    source = assets[BLADE]
    match(resolved["texture"], guid=BLADE, localId="7", slice=source["slices"][0],
          **{k: source[k] for k in ("key", "path", "declaredAt", "sha256", "declarationSha256")})
    if name in ("main", "preview"):
        asset = assets[SCENES[int(name == "preview")]]
        ref, = asset["references"]
        expected = {**ref, **{k: asset[k] for k in ("key", "path", "sha256")}}
        match(resolved, candidates=[expected])
    else:
        match(resolved, candidates=[])


def build(root, target):
    win = target == "windows"
    raw = (root / ("summary.json" if win else "results.json")).read_bytes()
    header = obj(raw)
    match(header, mode="D3D12" if win else "WebGL2", executed=False)
    sdk = obj(checked(root / "sdk.json", header["sdk"]))
    require(sdk and inventory(root / "sdk") == sdk, f"{target}: SDK changed")
    info = obj(checked(root / "inputs.json", header["inputs"]))
    checked(root / "commands.jsonl", header["commands"])
    require(inventory(root / "logs") == header["logs"], f"{target}: build logs changed")
    if win:
        source = obj(checked(root / "application.json", header["application"]))
        apps = header["apps"]
    else:
        source = info["application"]
        apps = header["applications"]
    require(source and source == inventory(root / ("app" if win else "project")), "application snapshot changed")
    require(set(apps) == set(PROFILES), f"{target}: missing profile")
    binaries = {}
    name = "nova_trace_app"
    for profile, app in apps.items():
        folder = root / ("build-" + profile)
        require((f"trace/{profile}/include/nova/trace_session.hpp" in sdk) == (profile != "ship")
                and (f"graphics/{profile}/include/nova/graphics_trace.hpp" in sdk) == (profile != "ship"),
                f"{profile}: trace headers")
        link = app["map"] if win else header["maps"][profile]
        checked(folder / (name + ".map"), link)
        files = {name + ".exe": app["executable"]} if win else app
        require(set(files) == ({name + ".exe"} if win else {name + ".js", name + ".wasm"}), "binary names")
        for filename, pin in files.items():
            blob = checked(folder / filename, pin)
            require(blob, "empty executable")
            if filename.endswith(".wasm"):
                require(blob.startswith(b"\0asm\1\0\0\0"), "WASM signature")
        binaries[profile] = files
    return {"manifest": sha(raw), "sdk": header["sdk"], "source": source, "artifacts": binaries}


def version_for(frame, packages):
    mount = decimal(frame["mount"])
    require(mount in (1, 2), "unexpected mount")
    expected, mapping, _ = packages["d"][mount - 1]
    match(frame, **expected)
    return mapping


def check_reply(reply, run, packages):
    match(reply, protocol=2, run=run)
    require(reply["result"] in ("ok", "invalid", "denied", "incompatible", "expired", "conflict",
                                "unavailable", "pending", "failed"), "invalid result")
    require(re.fullmatch("[a-z_]+", reply["reason"]) and (reply["result"] == "ok") == (reply["reason"] == "none"),
            "invalid result reason")
    require(reply["state"] in ("running", "paused", "stopping", "stopped"), "invalid game state")
    require(reply["role"] in ("read", "control"), "invalid role")
    for name in ("session", "seq", "games", "lastFrame", "focus", "pressed", "captured"):
        decimal(reply[name], positive=False)
    if reply["session"] != "0":
        uint(reply["id"], positive=True)
        uint(reply["generation"], positive=True)
        if reply["current"] is None:
            require(reply["state"] in ("stopping", "stopped"), "missing current version")
        else:
            version_for(reply["current"], packages)
    else:
        require(reply["result"] != "ok", "unbound success")
        match(reply, current=None, id=0, generation=0, role="read", input=[], frames=[], records=[], rgba=None)
    for name in ("focused", "suspended", "truncated"):
        require(type(reply[name]) is bool, f"invalid {name}")
    for key, limit in (("input", 64), ("frames", 2), ("records", 16)):
        require(type(reply[key]) is list and len(reply[key]) <= limit, f"invalid {key}")
    uint(reply["next"])
    if reply["elapsedNs"] is not None:
        decimal(reply["elapsedNs"], positive=False)
    report = reply["report"]
    decimal(report["frame"], positive=False)
    uint(report["firstError"])
    for key in ("entered", "closed", "submitted"):
        require(type(report[key]) is bool, f"frame report {key}")
    change = reply["change"]
    require(change["phase"] in ("none", "directory", "startup", "on_demand", "ready",
                                "published", "rejected", "cancelled", "uploading"), "invalid change phase")
    for name in ("serial", "base", "before", "after", "effective", "payload"):
        decimal(change[name], positive=False)
    for name in ("status", "fault", "bindings", "placeholders"):
        uint(change[name])


def validate_layer(layout, index, record, owners):
    name, _ = list(layout.layers())[index]
    validate_record(name, record)
    ui = name == "hud"
    clip = (4, 4, 8, 8) if ui else (layout.offset, 0, 64 - layout.offset, 32)
    match(record["clip"], **dict(zip(("x", "y", "width", "height"), clip)))
    matrix = ((16, 0, 0, 0, 16, 0), (16, 0, 16, 0, 16, 0),
              (12, 0, 2, 0, 12, 2), (16, 0, -4, 0, 16, -4))[index]
    require(all(type(n) in (int, float) for n in record["transform"])
            and tuple(record["transform"]) == matrix, f"{name}: changed transform")
    color = (0xffffffff, 0xffffffff, 0x80808080, 192 if layout.pressed else 128)[index]
    match(record, index=index, viewport="2" if ui else "1", order="1" if ui else str(index + 1),
          rgba=color, opacityField="0", **{"pass": 0})
    match(record["group"], canvas="1", canvasCreation="1", canvasOrder=0, sortingLayer=0,
          zIndex=0, groupOrder=0, mode="painter")
    for key in ("opacity", "depth"):
        require(type(record[key]) in (int, float) and math.isfinite(record[key]), f"{name}: {key}")
    require(record["opacity"] == 1 and record["depth"] == 0, f"{name}: depth or opacity")
    for key in ("tag", "field", "opacityField", "localId", "order"):
        decimal(record[key], positive=False)
    if index < 2:
        component = record["component"]
        decimal(component["store"])
        for key in ("world", "entity", "slot"):
            uint(component[key])
        for key in ("worldGeneration", "entityGeneration", "generation"):
            uint(component[key], positive=True)
        match(record, batch=None, tag="0")
        require(owners.setdefault(name, component) == component, f"{name}: changed owner")
        if "main" in owners and "preview" in owners:
            left, right = owners["main"], owners["preview"]
            require(left["store"] == right["store"] and left["world"] != right["world"], "world mismatch")
    else:
        match(record, field="0", localId="0")
        serial = decimal(record["batch"])
        require(owners.setdefault("batch", serial) == serial, "wrong batch")
    return name


@dataclass
class Submission:
    frame: dict
    layout: Layout
    records: dict
    capture: str
    pixels: bytes | None = None
    terminal: str | None = None

    def page(self, query, reply, owners):
        x, y, width, height, start, limit = (uint(int(s)) for s in query)
        layers = list(self.layout.layers())
        require(0 < width <= WIDTH - x and 0 < height <= HEIGHT - y and 0 < limit <= 16 and start <= len(layers),
                "invalid region accepted")
        # Pagination advances through submitted records, even across misses.
        hits = self.layout.hits((x, y, width, height))
        selected = []
        pos = start
        while pos < len(layers) and len(selected) < limit:
            if layers[pos][0] in hits:
                selected.append(pos)
            pos += 1
        match(reply, truncated=pos < len(layers), next=pos, rgba=None)
        result = []
        for i, row in zip(selected, reply["records"], strict=True):
            name = validate_layer(self.layout, i, row, owners)
            require(self.records.setdefault(i, row) == row, f"{name}: inconsistent record across pages")
            result.append(name)
        return result

    def image(self, reply):
        match(reply, records=[], next=0, truncated=False)
        raw, meta = pixels(self.layout, reply["rgba"])
        require(self.pixels is None or raw == self.pixels, "same submission returned different bytes")
        self.pixels = raw
        return meta


def ticket(frame):
    for k in KEY[:7]:
        decimal(frame[k])
    return tuple(frame[k] for k in KEY)


def observe_step(request, reply, packages, pressed):
    mode, capture = request
    require(capture in ("off", "records", "pixels", "delay"), "invalid capture")
    modes = ["plain", "overlay"] if mode == "double" else [mode]
    result = []
    for draw_mode, frame in zip(modes, reply["frames"], strict=True):
        layout = Layout(draw_mode, pressed)
        require(draw_mode in ("plain", "overlay", "shift"), "unexpected successful step mode")
        version_for(frame, packages)
        match(frame, **{k: reply["current"][k] for k in VERSION})
        match(frame, frame=reply["report"]["frame"], width=WIDTH, height=HEIGHT, presented=True,
              records=len(list(layout.layers())))
        ticket(frame)
        result.append(Submission(frame, layout, {}, capture))
    return result


def lines(file):
    with file.open("rb") as stream:
        for number, data in enumerate(stream, 1):
            require(data.endswith(b"\n") and data.strip(), f"{file.name}:{number}: incomplete line")
            yield number, obj(data)


def validate_png(folder, name, raw):
    require(type(name) is str, "missing image")
    file = (folder / name).resolve(strict=True)
    require(file.is_relative_to(folder) and file.suffix == ".png", "wrong capture location")
    data = file.read_bytes()
    require(image_bytes(data) == raw, f"PNG does not match response: {name}")
    return sha(data)


def check_sources(events, names, mapping):
    require(type(events["sources"]) is list, "missing source results")
    for name, record, resolved in zip(names, events["reply"]["records"], events["sources"], strict=True):
        if events.get("missingMap"):
            match(resolved, status="missing", reason="map_missing", owner=record, texture=None, candidates=[])
        else:
            validate_source(name, record, resolved, mapping)


def identity(row):
    return tuple(row[key] for key in VERSION + KEY[:7])


class Session:
    """Validate requests and replies in wire order. A retained frame never inherits the live mapping."""

    def __init__(self, folder, run, packages):
        require(RUN.fullmatch(run) and int(run, 16), "run identifier")
        self.folder, self.run, self.packages = folder, run, packages
        self.runtime = None
        self.owners, self.sessions, self.sequences = {}, {}, {}
        self.aliases, self.named_frames, self.current = {}, {}, None
        self.history, self.queued, self.images = {}, {}, {}
        self.retained = deque(maxlen=8)  # The external sample opens an eight-submission history.
        self.events = []
        self.counts = Counter()
        self.pressed = False
        self.last_submission = 0
        self.last_value = {}
        self.games = 0
        self.input_serial = 0
        self.focus_state = None
        self.previous = None

    def hello(self, words, r):
        match(r, seq="0")
        if r["result"] != "ok":
            match(r, session="0")
            if r["reason"] == "syntax":
                match(r, result="invalid")
            elif words[2] != self.run:
                match(r, result="expired", reason="run")
            elif words[1] != "2":
                match(r, result="incompatible", reason="protocol")
            elif words[3] == "control" and "control" in self.sessions.values():
                match(r, result="conflict", reason="controller")
            elif r["reason"] == "sessions":
                require(len(self.sessions) == 8, "false session limit")
                match(r, result="unavailable")
            else:
                require(r["reason"] in ("control_disabled", "stopped"), "unexpected HELLO failure")
            return
        require(words == ["HELLO", "2", self.run, r["role"]], "HELLO identity")
        require(len(self.sessions) < 8, "exceeded session limit")
        sid = decimal(r["session"])
        require(sid > max(self.sequences, default=0), "session number reused")
        if r["role"] == "control":
            require("control" not in self.sessions.values(), "simultaneous controllers")
        self.sessions[sid] = r["role"]
        self.sequences[sid] = 0
        self.counts["hello_" + r["role"]] += 1

    def bind(self, words, r):
        sid = decimal(r["session"])
        seq = decimal(r["seq"])
        match(r, role=self.sessions[sid])
        require(words[:3] == ["Q", str(sid), str(seq)], "wrong command receipt")
        if r["reason"] == "sequence":
            require(seq <= self.sequences[sid] and r["result"] == "expired", "unexpected sequence rejection")
            return
        require(seq > self.sequences[sid], "replayed command")
        self.sequences[sid] = seq
        require(words[3] == self.run, "bound command from a different process")
        if words[4:6] != [str(r["id"]), str(r["generation"])]:
            match(r, result="expired", reason="runtime")
            return
        op = words[9]
        if op not in ("region", "image") and self.current:
            if words[6] != self.current["buildId"]:
                match(r, result="incompatible", reason="build")
                return
            if words[7:9] != [self.current["contentRevision"], self.current["mount"]]:
                match(r, result="expired", reason="catalog")
                return
        if self.sessions[sid] == "read" and op not in ("query", "region", "image", "detach"):
            match(r, result="denied", reason="read_only")
            return
        if self.previous:
            self.action(words, r)
        if op == "detach" and r["result"] == "ok":
            if self.sessions[sid] == "control":
                self.retained.clear()
            del self.sessions[sid]

    def action(self, words, r):
        prior, op, args = self.previous, words[9], words[10:]
        if prior["suspended"] and op in ("inject", "resume", "step"):
            match(r, result="unavailable", reason="suspended")
        elif op == "step" and prior["state"] != "paused":
            match(r, result="conflict", reason="not_paused")
        elif op == "inject":
            if not prior["focused"]:
                match(r, result="unavailable", reason="input")
            elif args[0] != prior["focus"]:
                match(r, result="expired", reason="input")
            else:
                match(r, result="ok")
        elif op == "move":
            moved = self.packages["d"][1][0]
            if args != [moved["delivery"], moved["sourceMap"]]:
                match(r, result="incompatible", reason="execute")
            elif prior["change"]["phase"] not in ("none", "cancelled", "rejected"):
                match(r, result="conflict", reason="execute")
            else:
                match(r, result="ok")
        elif op in ("pause", "resume", "detach", "stop", "suspend", "query"):
            match(r, result="ok")

    def inputs(self, op, args, r):
        counts = Counter()
        buttons = self.focus_state[3] if self.focus_state else 0
        for item in r["input"]:
            state = item["result"]
            counts[state] += 1
            require(state in ("queued", "ui", "game", "ignored", "cancelled"), "bad input receipt")
            serial = decimal(item["serial"])
            binding = (item["session"], item["seq"], item["focus"], item["kind"], item["code"])
            if state == "queued":
                require(op == "inject" and r["result"] == "ok" and serial > self.input_serial,
                        "reused input or wrong input queue")
                self.input_serial = serial
                require(args == [item["focus"], item["kind"], str(item["code"])], "injection differs")
                require(uint(item["code"]) < 64 and item["kind"] in ("press", "release"), "invalid key edge")
                match(item, session=r["session"], seq=r["seq"], frame="0", focus=r["focus"])
                bit = 1 << item["code"]
                buttons = buttons | bit if item["kind"] == "press" else buttons & ~bit
                self.queued[serial] = binding, int(r["lastFrame"])
            elif item["session"] != "0":
                original, queued_at = self.queued.pop(serial, (None, None))
                require(original == binding, "unknown or duplicate input settlement")
                if state in ("ui", "game"):
                    # While running, a regular frame can consume the input before a later pause collects it.
                    if r["report"]["entered"]:
                        match(item, frame=r["report"]["frame"])
                    require(queued_at < decimal(item["frame"]) <= decimal(r["lastFrame"]),
                            "input frame is outside the delivery interval")
                    require((item["code"] == 1) == (state == "ui"), "wrong input route")
                    if state == "ui":
                        self.pressed = item["kind"] == "press"
                elif state == "cancelled":
                    match(item, frame="0")
            else:
                match(item, seq="0", focus=None, kind=None, code=None)
        if op == "inject" and r["result"] == "ok":
            require(counts["queued"] == 1, "successful inject without unique receipt")
        if r["session"] != "0":
            generation = decimal(r["focus"])
            if self.focus_state:
                before, focused, suspended, _ = self.focus_state
                require(before <= generation <= before + 1, "unexpected focus generation")
                if r["result"] == "ok" and (op == "focus" and args == ["0"] or op == "suspend" and args == ["1"]):
                    require(generation == before + int(focused), "loss did not retire focus")
                    require(not self.queued, "focus loss left queued input")
                if r["result"] == "ok" and op == "inject":
                    require(focused and not suspended and generation == before, "input delivered while unfocused")
            if (not r["focused"] or r["suspended"] or
                    (op == "detach" and r["role"] == "control" and r["result"] == "ok")):
                self.pressed = False
                buttons = 0
            match(r, pressed=str(buttons), captured="0")
            self.focus_state = generation, r["focused"], r["suspended"], buttons
        self.counts.update({"input_" + key: value for key, value in counts.items()})

    def step(self, args, r):
        mode, capture = args
        report = r["report"]
        match(report, entered=True, closed=True, submitted=True, firstError=0)
        require(decimal(report["frame"]) == decimal(r["lastFrame"]), "step frame identity")
        self.counts[f"step_{mode}_{capture}"] += 1
        if capture == "off":
            match(r, frames=[])
            return
        for draw in observe_step(args, r, self.packages, self.pressed):
            frame = draw.frame
            key = identity(frame)
            seq = decimal(frame["submission"])
            queue = frame["device"], frame["epoch"]
            value = decimal(frame["value"])
            require(seq > self.last_submission and value > self.last_value.get(queue, 0), "submission token reuse")
            match(frame, readback={"records": "not_requested", "pixels": "ready", "delay": "pending"}[capture])
            require(key not in self.history, "duplicate submission")
            self.last_submission, self.last_value[queue] = seq, value
            self.history[key] = draw
            self.retained.append(key)
            self.counts["submitted"] += 1

    def query(self, words, row, entry):
        r = row["reply"]
        frame, = r["frames"]
        version_for(frame, self.packages)
        require(words[6:9] == [frame["buildId"], frame["contentRevision"], frame["mount"]]
                and words[10:19] == list(ticket(frame)), "request does not identify the returned frame")
        require(identity(frame) in self.retained, "history returned a discarded submission")
        draw = self.history[identity(frame)]
        fields = {k: v for k, v in draw.frame.items() if k != "readback"}
        match(frame, **fields)
        states = {"pending", "ready", "lost", "failed", "timeout"} if draw.capture == "delay" else {
            draw.frame["readback"]}
        require(frame["readback"] in states, "unsupported readback transition")
        if draw.pixels is not None:
            match(frame, readback="ready")
        if draw.terminal:
            match(frame, readback=draw.terminal)
        if frame["readback"] != "pending":
            draw.terminal = frame["readback"]
        state = frame["readback"]
        if words[9] == "image":
            result, reason = {"ready": ("ok", "none"), "pending": ("pending", "readback"),
                              "failed": ("failed", "readback"), "lost": ("unavailable", "lost"),
                              "timeout": ("unavailable", "timeout"),
                              "not_requested": ("unavailable", "not_requested")}[state]
            match(r, result=result, reason=reason)
        entry.update(draw=draw.layout.mode, submission=frame["submission"], mount=frame["mount"], readback=state)
        if r["result"] != "ok":
            return
        if words[9] == "region":
            mapping = version_for(frame, self.packages)
            request = row["request"]
            if type(request) is dict and type(request["frame"]) is dict:
                frozen = request["frame"]
                match(frozen, **fields)
                for tag in ("run", "id", "generation"):
                    if tag in frozen:
                        match(frozen, **{tag: r[tag]})
            names = draw.page(words[19:], r, self.owners)
            check_sources(row, names, mapping)
            missing = row.get("missingMap", False)
            entry.update(layers=names, path=None if missing else mapping["assets"][BLADE]["path"],
                         region=list(map(int, words[19:])), truncated=r["truncated"], next=r["next"])
            if missing:
                require(names, "missing-map probe must contain an observed draw")
                self.counts["missing_map"] += 1
            self.counts["region"] += 1
            if names and not missing and frame["mount"] != r["current"]["mount"]:
                self.counts["historical_region"] += 1
            if names == ["main", "business", "hud"]:
                self.counts["overlap"] += 1
            if r["truncated"]:
                self.counts["truncated"] += 1
        else:
            require(len(words) == 19, "image command arguments")
            match(frame, readback="ready")
            entry.update(draw.image(r))
            name = row["image"]
            require(name not in self.images, "reused image path")
            entry["png"] = validate_png(self.folder, name, draw.pixels)
            self.images[name] = draw.pixels
            self.counts["image"] += 1
            if draw.capture == "delay":
                self.counts["delay_ready"] += 1

    def consume(self, row, wire):
        require(type(wire) is str and wire.isascii() and 0 < len(wire) <= 2048, "invalid wire line")
        r = row["reply"]
        check_reply(r, self.run, self.packages)
        words = wire.split(" ")
        op = "hello" if words[0] == "HELLO" else words[9] if words[0] == "Q" and len(words) > 9 else "raw"
        args = words[10:]
        result, reason = r["result"], r["reason"]
        ok = result == "ok"
        self.counts["exchanges"] += 1
        self.counts[f"{op}:{result}"] += 1
        entry = {"op": op, "result": result, "reason": reason, "role": r["role"],
                 "session": r["session"], "seq": r["seq"], "state": r["state"], "games": r["games"],
                 "focus": r["focus"], "focused": r["focused"], "suspended": r["suspended"],
                 "elapsedNs": r["elapsedNs"], "input": r["input"], "report": r["report"],
                 "currentMount": (r["current"] or {}).get("mount"), "change": r["change"]}
        if op == "step" and reason != "syntax":
            entry.update(mode=args[0], capture=args[1],
                         submissions=[f["submission"] for f in r["frames"]])
        if op == "hello":
            self.hello(words, r)
        elif r["session"] == "0":
            if reason == "syntax":
                match(r, result="invalid", seq="0")
            elif words[3] != self.run:
                match(r, result="expired", reason="run", seq=words[2])
            else:
                require(int(words[1]) not in self.sessions, "active session rejected")
                match(r, result="expired", reason="session", seq=words[2])
        if r["session"] != "0":
            runtime = r["id"], r["generation"]
            if self.runtime is None:
                self.runtime = runtime
            require(self.runtime == runtime, "runtime changed without reattachment")
            if op != "hello":
                self.bind(words, r)
            games = int(r["games"])
            require(games >= self.games, "game count regressed")
            if self.previous:
                last = self.previous
                require(int(r["lastFrame"]) >= int(last["lastFrame"]), "frame number regressed")
                if last["state"] == "paused" and not r["report"]["entered"]:
                    match(r, games=last["games"], lastFrame=last["lastFrame"])
            if ok and op == "move":
                match(r["change"], base="1", before="1")
                decimal(r["change"]["serial"])
            if r["change"]["phase"] == "published":
                match(r["change"], base="1", before="1", after="2", status=0, fault=0, placeholders=0)
                match(r["current"], mount="2")
                require(decimal(r["change"]["effective"]) <= decimal(r["lastFrame"]), "early publication")
            if self.previous and self.previous["change"]["phase"] == "published":
                match(r, change=self.previous["change"])
            if self.current and r["current"] and self.current["mount"] != r["current"]["mount"]:
                match(self.current, mount="1")
                match(r["current"], mount="2")
                match(r["change"], phase="published")
                if op == "step":
                    match(r["change"], effective=r["report"]["frame"])
            if ok and op == "step":
                require(games == self.games + 1, "single step must advance precisely one game frame")
                if args[0] == "double" and args[1] != "off":
                    first, second = r["frames"]
                    require(decimal(second["submission"]) == decimal(first["submission"]) + 1,
                            "second submission did not immediately follow first")
                    match(second, **{k: first[k] for k in ("frame", "target", "targetGeneration", "device", "epoch")})
            if op == "step" and reason == "execute" and args[0] in ("fail", "exit"):
                exiting = args[0] == "exit"
                match(r, result="failed" if exiting else "unavailable", frames=[],
                      state="stopping" if exiting else "paused")
                match(r["report"], frame=r["lastFrame"], entered=True, closed=True, submitted=False,
                      firstError=8 if exiting else 6)
                require(games == self.games + 1, "failure did not close its game frame")
            if reason == "sequence" and r["state"] == "paused":
                require(games == self.games, "replayed operation advanced a frame")
            self.games = games
            self.previous = r
        if not ok or op != "region":
            match(r, records=[], truncated=False, next=0)
            require(row.get("sources") in (None, []) and not row.get("missingMap"), "unexpected source evidence")
        if not ok or op != "image":
            match(r, rgba=None)
            require(row.get("image") is None, "unexpected image")
        if op != "step":
            match(r["report"], frame="0", entered=False, closed=False, submitted=False, firstError=0)
            match(r, elapsedNs=None)
        self.inputs(op, args, r)
        if op in ("region", "image"):
            if ok or r["frames"]:
                self.query(words, row, entry)
            elif reason == "history":
                if "control" in self.sessions.values():
                    match(r, result="expired")
                    requested = words[6:9] + words[10:19]
                    fields = ("buildId", "contentRevision", "mount") + KEY
                    valid = [[self.history[key].frame[k] for k in fields] for key in self.retained]
                    require(requested not in valid, "retained frame was reported expired")
                    if type(row["request"]) is dict and type(row["request"]["frame"]) is dict:
                        changes = [[k for k, x, y in zip(fields, frame, requested, strict=True) if x != y]
                                   for frame in valid]
                        single, = [diff for diff in changes if len(diff) == 1]
                        entry["changedKey"] = single[0]
                    else:
                        entry["changedKey"] = "removed"
                else:
                    match(r, result="unavailable")
        elif op == "step" and ok:
            self.step(args, r)
        else:
            match(r, frames=[])
        if op == "move" and ok:
            moved = self.packages["d"][1][0]
            require(args == [moved["delivery"], moved["sourceMap"]], "unknown authorized move")
        if ok and op in ("pause", "resume", "stop"):
            match(r, state={"pause": "paused", "resume": "running", "stop": "stopping"}[op])
            if op == "stop":
                match(r, focused=False)
        if ok and op in ("focus", "suspend"):
            require(args in (["0"], ["1"]), "invalid focus or suspend value")
            match(r, **{"focused" if op == "focus" else "suspended": args[0] == "1"})
        if r["session"] != "0" and (not r["focused"] or r["suspended"]):
            match(r, pressed="0", captured="0")
        self.events.append(entry)

    def request(self, row):
        cmd, r = row["request"], row["reply"]
        if type(cmd) is str:
            return cmd
        op = cmd["op"]
        run = cmd.get("run", self.run)
        if op == "hello":
            require(cmd.keys() <= {"op", "run", "role", "as", "protocol"}, "unexpected HELLO property")
            role = cmd["role"]
            if r["result"] == "ok":
                name = cmd.get("as", role)
                require(name not in self.aliases, "duplicate session alias")
                self.aliases[name] = (r["session"], 0)
            return f"HELLO {cmd.get('protocol', 2)} {run} {role}"
        sid, last = self.aliases[cmd["session"]]
        seq = str(cmd.get("seq", last + 1))
        id_, generation = self.runtime
        version = self.current
        args = []
        common = {"op", "session", "seq", "run", "id", "generation", "buildId", "contentRevision", "mount"}
        if op in ("region", "image"):
            selection = {"x", "y", "width", "height", "first", "limit"} if op == "region" else set()
            require(cmd.keys() <= common | {"frame"} | selection, "unexpected history property")
            key = cmd["frame"]
            version = self.named_frames[key] if type(key) is str else key
            args.extend(ticket(version))
            if op == "region":
                args.extend([cmd[k] for k in ("x", "y", "width", "height")])
                args.extend([cmd.get("first", 0), cmd.get("limit", 16)])
        else:
            fields = {"step": ("mode", "capture"), "inject": ("focus", "kind", "code"),
                      "move": ("delivery", "sourceMap"), "focus": ("value",), "suspend": ("value",)}
            require(op in fields or op in ("query", "resume", "pause", "pump", "stop", "detach"),
                    "unrecognized operation")
            allowed = common | set(fields.get(op, ()))
            require(cmd.keys() <= (allowed | {"as"} if op == "step" else allowed), "unexpected command field")
            args.extend(cmd[key] for key in fields.get(op, ()))
        parts = ["Q", sid, seq, run, cmd.get("id", id_), cmd.get("generation", generation)]
        parts.extend(cmd.get(k, version[k]) for k in ("buildId", "contentRevision", "mount"))
        if r["session"] != "0":
            self.aliases[cmd["session"]] = (sid, max(last, int(seq)))
        if op == "step" and "as" in cmd and r["result"] == "ok":
            names = cmd["as"] if type(cmd["as"]) is list else [cmd["as"]]
            for label, frame in zip(names, r["frames"], strict=True):
                require(label not in self.named_frames, "duplicate frame alias")
                self.named_frames[label] = frame
        return " ".join(map(str, (*parts, op, *args)))

    def process(self, row, wire=None, response=None):
        """Reconstruct the command from client aliases and independently match any transport log."""
        expected = self.request(row)
        if wire is not None:
            require(wire == expected, "transport command differs from request")
        if response is not None:
            require(json.dumps(response, sort_keys=True) == json.dumps(row["reply"], sort_keys=True),
                    "transport reply differs from archive")
        if "wire" in row:
            require(row["wire"] == expected, "wire command changed")
        self.consume(row, expected)
        if row["reply"]["current"] is not None:
            self.current = row["reply"]["current"]

    def finish(self):
        require(self.events and self.runtime, "no active session")
        serials = []
        for draw in self.history.values():
            serials.append({"layout": draw.layout.mode, "pressed": draw.layout.pressed,
                            "capture": draw.capture, "frame": draw.frame,
                            "observed": sorted(draw.records), "rgba": sha(draw.pixels) if draw.pixels else None,
                            "finalReadback": draw.terminal or draw.frame["readback"]})
        return {"run": self.run, "runtime": self.runtime, "sessions": len(self.sequences),
                "counts": self.counts, "events": self.events, "owners": self.owners, "submissions": serials}


def command_results(reader):
    for event in reader.events:
        # Progress to the next resource phase may take a different number of host ticks.
        if event["op"] == "pump" and event["result"] == "ok":
            continue
        fields = ("op", "role", "state", "result", "reason", "mode", "capture", "currentMount",
                  "mount", "changedKey", "readback", "draw", "region", "layers", "path", "truncated", "next")
        yield [event.get(k) for k in fields], [(i["kind"], i["code"], i["result"]) for i in event["input"]]


def compare(left, right):
    """The same operation may have different run, frame, and device IDs on the two hosts."""
    for n, pair in enumerate(zip(command_results(left), command_results(right), strict=True), 1):
        require(pair[0] == pair[1], f"host command outcome {n} differs")
    result = []
    for a, b in zip(left.history.values(), right.history.values(), strict=True):
        require(a.layout == b.layout and a.capture == b.capture and a.terminal == b.terminal,
                "different submitted content or readback result")
        match(b.frame, **{key: a.frame[key] for key in ("mount", "width", "height", "records", "presented")})
        require(set(a.records) == set(b.records), "different regions observed")
        require((a.pixels is None) == (b.pixels is None), "different captured submissions")
        row = dict(windows=a.frame["submission"], web=b.frame["submission"], mode=a.layout.mode,
                   pressed=a.layout.pressed, mount=a.frame["mount"], captured=a.pixels is not None)
        if a.pixels is not None:
            differences = [abs(x - y) for x, y in zip(a.pixels, b.pixels, strict=True) if x != y]
            row.update(channels=len(differences), maxDelta=max(differences, default=0))
        result.append(row)

    return result


def replay(folder, run, packages, transport):
    archive = folder / "events.jsonl"
    reader = Session(folder, run, packages)
    for (number, row), (wire, reply) in zip(lines(archive), transport, strict=True):
        try:
            required = {"request", "wire", "reply", "sources", "image"}
            require(set(row) in (required, required | {"missingMap"}), "unexpected archive fields")
            if "missingMap" in row:
                require(type(row["missingMap"]) is bool, "missingMap must be a boolean")
            require(row["wire"] == wire, "original request differs from archive")
            reader.process(row, wire, reply)
        except (ValueError, KeyError, IndexError, TypeError, OSError) as error:
            raise ValueError(f"{archive}:{number}: {error}") from error
    return reader


def native_transport(folder):
    wire = (folder / "wire.log").read_bytes()
    require(wire.endswith(b"\n") and wire.isascii(), "incomplete native input")
    for command, (_, reply) in zip(wire.splitlines(), lines(folder / "stdout.log"), strict=True):
        yield command.decode("ascii"), reply


def browser_transport(folder, receipt):
    path = folder / "exchanges.jsonl"
    checked(path, receipt["exchanges"])
    transfers = json.loads(checked(folder / "requests.json", receipt["requests"]))
    commands = iter(r for r in transfers if r["url"] == "/receive" and r["sha256"] != sha(b"null"))
    for number, pair in lines(path):
        match(pair, id=number)
        command = json.dumps({"id": number, "line": pair["request"]}).encode("ascii")
        match(next(commands, None), method="POST", status=200, bytes=len(command), sha256=sha(command))
        require(type(pair["elapsedMs"]) in (float, int) and 0 <= pair["elapsedMs"] < math.inf,
                "invalid HTTP latency")
        yield pair["request"], pair["response"]
    require(next(commands, None) is None, "unanswered request")


def physical_renderer(name):
    software = ("swiftshader", "llvmpipe", "lavapipe", "software", "warp", "basic render", "softpipe", "swrast")
    renderer = name.strip().lower()
    return renderer not in ("", "unknown", "webkit webgl", "angle", "default") and all(
        token not in renderer for token in software)


def browser_evidence(folder, profile, run, packages, application, fixtures):
    summary = obj((folder / "results.json").read_bytes())
    loss = summary["expectLoss"]
    ship = profile == "ship"
    if ship and not run:
        run = summary["run"]
    require(RUN.fullmatch(run) and int(run, 16), "invalid browser launch run")
    args = ["--play", *packages["s"][0][2]] if ship else [
        "--trace-loss" if loss else "--trace", run, *packages["d"][0][2], *packages["d"][1][2]]
    match(summary, target="web", mode="window", profile=profile, run=run, argv=args,
          artifacts=application["artifacts"][profile], ok=True, hardware=True, code=0, stderr=[],
          errors=[], browserExit=0, build=application["manifest"], expectLoss=profile == "fault",
          fixtures=sha((fixtures / "summary.json").read_bytes()))
    for key in ("command", "lifecycle"):
        checked(folder / (key + ".json"), summary[key])
    site = obj(checked(folder / "site.json", summary["site"]))
    require(site == inventory(folder / "site"), "deployed Web files changed")
    plan = obj((folder / "site/plan.json").read_bytes())
    saved = obj((fixtures / "summary.json").read_bytes())["files"]
    expected = {k: v for k, v in saved.items() if k.startswith("s/web/A/" if ship else "d/web/")}
    match(plan, argv=args, files=expected, artifacts=summary["artifacts"])
    deployment = {**expected, **summary["artifacts"]}
    require(set(site) == {*deployment, "index.html", "plan.json"} and
            all(site[k] == v for k, v in deployment.items()), "wrong Web deployment")
    raw = obj(checked(folder / "raw.json", summary["raw"]))
    for k in ("code", "agent", "argv", "artifacts", "contexts", "events", "stdout", "stderr",
              "replies", "start", "end"):
        match(raw, **{k: summary[k]})
    require(not raw.get("error") and raw["end"] >= raw["start"], "Web execution failed")
    require(re.search(r"\bChrome/\d+", summary["agent"]) and "HeadlessChrome/" not in summary["agent"],
            "expected desktop Chrome")
    require(physical_renderer(summary["renderer"]), "expected hardware WebGL2")
    require(summary["contexts"], "missing WebGL2 context")
    for context in summary["contexts"]:
        match(context, width=WIDTH, height=HEIGHT, renderer=summary["renderer"])
        require(context["version"].startswith("WebGL 2.0"), "wrong WebGL version")
    require(summary["stdout"].count("browser=start raf=1") == 1
            and re.fullmatch(r"browser=exit status=0 raf=[1-9][0-9]*", summary["stdout"][-1]),
            "missing browser application lifecycle")
    events = summary["events"]
    require([e["type"] for e in events] == (["webglcontextlost", "webglcontextrestored"] if loss else []),
            "context event sequence")
    if loss:
        require(all(e["trusted"] is True for e in events) and events[0]["time"] < events[1]["time"],
                "untrusted or inverted recovery")
        start = summary["stdout"].index("browser=lost trusted=1")
        end = summary["stdout"].index("browser=restored trusted=1")
        require(events[0]["line"] <= start < events[1]["line"] <= end, "host/context event order")
    traffic = json.loads(checked(folder / "requests.json", summary["requests"]),
                         object_pairs_hook=unique, parse_constant=invalid_number)
    gets = Counter(r["url"] for r in traffic if r["method"] == "GET" and r["status"] == 200)
    require(gets == Counter("/" + k for k in site) and all(r["status"] < 400 for r in traffic),
            "unexpected HTTP transfers")
    for r in traffic:
        if r["method"] == "GET" and r["status"] == 200:
            match(r, sha256=site[r["url"][1:]])
    posts = [r["url"] for r in traffic if r["method"] == "POST"]
    require(posts.count("/complete") == 1 and all(r["url"] == "/receive" or r["status"] == 204
            for r in traffic if r["method"] == "POST"), "incomplete HTTP replies")
    count = uint(summary["replies"])
    require((count == 0) == ship and posts.count("/receive") >= count and
            [p for p in posts if p not in ("/receive", "/complete")] == [f"/reply/{i}" for i in range(1, count+1)],
            "wrong command replies")
    if ship:
        require(posts == ["/complete"] and not checked(folder / "exchanges.jsonl", summary["exchanges"]),
                "shipping game exchanged trace data")
    return summary


def app_evidence(lines, profile, target):
    ids = []
    stats = []
    diagnostics = []
    late = []
    recovery = []
    for line in lines:
        require(not line.startswith("application failed"), "application reported failure")
        adapter = re.fullmatch(r"adapter vendor=(0x[0-9a-f]{4}) device=(0x[0-9a-f]{4})", line)
        if adapter:
            ids.append(adapter.groups())
        recovered = re.fullmatch(r"recoveredAdapter vendor=(0x[0-9a-f]{4}) device=(0x[0-9a-f]{4}) "
                                 r"old=(\d+) new=(\d+) games=(\d+)", line)
        if recovered:
            require(ids == [recovered.groups()[:2]], "adapter changed during recovery")
            recovery.append(dict(old=recovered[3], new=recovered[4], games=recovered[5]))
        delayed = re.fullmatch(r"late submission=(\d+) status=(\d+)", line)
        if delayed:
            late.append(dict(submission=delayed[1], status=int(delayed[2])))
        counters = re.fullmatch(r"statistics ticks=(\d+) games=(\d+) submitted=(\d+) presented=(\d+)", line)
        if counters:
            stats.append(tuple(map(int, counters.groups())))
        if line.startswith("D3D12 "):
            info = re.fullmatch(r'D3D12 adapter="([^"]+)" validation=1 presents=(\d+) removed=(0x[0-9a-fA-F]{8}) '
                                r'errors=0 warnings=0 suppressed=0 leaks=0 audit=1 allocations=0 heaps=0', line)
            require(info and physical_renderer(info[1]), "D3D12 diagnostics")
            diagnostics.append(dict(renderer=info[1], presents=int(info[2]), removed=info[3]))
    require(len(ids) == 1, "missing adapter identity")
    if target == "windows":
        require(all(int(identity, 16) for identity in ids[0]), "missing hardware ID")
    require(len(stats) == 1, "missing application statistics")
    ticks, games, submitted, presented = stats[0]
    require(ticks > 0 and games > 0 and submitted == presented > 0, "invalid application statistics")
    require(len(recovery) == int(profile == "fault"), "unexpected adapter recovery count")
    if profile == "fault" and target == "windows":
        require(len(diagnostics) == 2 and diagnostics[0]["renderer"] == diagnostics[1]["renderer"]
                and int(diagnostics[0]["removed"], 16) >= 1 << 31
                and int(diagnostics[1]["removed"], 16) == 0, "missing recovery evidence")
    else:
        require(not diagnostics, "unexpected debug device")
    if profile == "ship":
        require(games == submitted == 1 and not late, "expected one shipping frame without capture")
    return dict(adapter=dict(vendor=ids[0][0], device=ids[0][1]), ticks=ticks, games=games,
                submitted=submitted, presented=presented, diagnostics=diagnostics, late=late, recovery=recovery)


def step_timings(events):
    """Host Step wall time only. Null reflects an unmeasurable or missing timer."""
    groups = {}
    for event in events:
        if event["op"] != "step" or not event["report"]["entered"]:
            continue
        label = "/".join((event["mode"], event["capture"], event["result"]))
        values = groups.setdefault(label, [])
        values.append(int(event["elapsedNs"]) if event["elapsedNs"] else None)
    result = {}
    for group, values in groups.items():
        measured = sorted(n for n in values if n is not None)
        stats = {f"p{p}": measured[(p * len(measured) - 1) // 100] if measured else None for p in (50, 95, 99)}
        result[group] = dict(samples=len(values), measured=len(measured), elapsedNs=values,
                             nearestRankNs=stats, maxNs=max(measured, default=None))
    return result


def reconcile(reader, log, profile):
    """Relate frame callbacks, double submissions and old-device completions to the host log."""
    steps = [e for e in reader.events if e["op"] == "step" and e["report"]["entered"]]
    extra = sum(e["mode"] == "double" and e["result"] == "ok" for e in steps)
    missed = sum(not e["report"]["submitted"] for e in steps)
    match(log, games=reader.games, submitted=reader.games + extra - missed)
    match(reader.events[-1], op="stop", result="ok", state="stopping")
    require([item["result"] for item in reader.events[-1]["input"]] == ["cancelled"], "stop cancellation")
    require(not reader.queued, "injected input left without a settlement")
    if log["diagnostics"]:
        require(sum(row["presents"] for row in log["diagnostics"]) == log["presented"], "device presents")
    frames = {s.frame["submission"]: s for s in reader.history.values()}
    delays = {k: s for k, s in frames.items() if s.capture == "delay"}
    expected = [k for k, s in delays.items() if s.terminal in ("ready", "lost")]
    require([item["submission"] for item in log["late"]] == expected, "missing or unexpected late callback")
    old = None
    if profile == "fault":
        recovery, = log["recovery"]
        old, new = recovery["old"], recovery["new"]
        require(decimal(new) > decimal(old) and {s.frame["device"] for s in frames.values()} == {old, new},
                "old and new device must both have submissions")
        trigger = next((s for s in steps if s["capture"] == "delay" and s["mode"] == "double"), None)
        require(trigger and trigger["games"] == recovery["games"] and len(trigger["submissions"]) == 2,
                "unexpected game tick during recovery")
        for k in trigger["submissions"]:
            match(delays[k].frame, device=old, readback="pending")
            require(dict(submission=k, status=7) in log["late"], "missing old-device refusal")
        require(any(s.pixels is not None and s.frame["device"] == new for s in frames.values()),
                "missing post-recovery image")
    else:
        require(len({s.frame["device"] for s in frames.values()}) == 1, "unexpected device change")
    for item in log["late"]:
        draw = delays[item["submission"]]
        lost = draw.frame["device"] == old
        match(item, status=7 if lost else 0)
        if draw.terminal is not None:
            require(draw.terminal == ("lost" if lost else "ready"), "late completion contradicts readback")
    log["stepTime"] = step_timings(steps)
    log["checks"] = coverage(reader, profile)


def coverage(reader, profile):
    """Do not accept a self-consistent but truncated set of experiments."""
    events = reader.events
    checks = {}

    def mark(key, predicate):
        checks[key] = [idx for idx, e in enumerate(events, 1) if predicate(e)]
        require(checks[key], f"{profile}: missing {key}")

    mark("paused", lambda e: e["op"] == "pause" and e["result"] == "ok")
    mark("double", lambda e: e["op"] == "step" and e["mode"] == "double"
         and len(e["submissions"]) == 2 and e["capture"] == "delay")
    if profile == "fault":
        mark("lostImage", lambda e: e["op"] == "image" and e["reason"] == "lost" and e.get("readback") == "lost")
        mark("lateRefused", lambda e: e["op"] == "pump" and e["result"] == "conflict" and e["reason"] == "execute")
        mark("freshImage", lambda e: e["op"] == "image" and e.get("draw") == "overlay" and e["result"] == "ok")
        mark("retained", lambda e: e["op"] == "image" and e.get("draw") == "plain" and e["result"] == "ok")
        losses = checks["lostImage"]
        require(len(losses) == 3 and losses[1] < checks["lateRefused"][0] < checks["freshImage"][0] < losses[2],
                "recovery and stale callback order")
        lost_keys = [events[n - 1]["submission"] for n in losses]
        require(lost_keys[:2] == events[checks["double"][0] - 1]["submissions"] and lost_keys[-1] == lost_keys[0],
                "changed old-device image identity")
        first, second = [events[i - 1] for i in checks["retained"]]
        match(second, submission=first["submission"], rgba=first["rgba"])
        require(checks["retained"][0] < losses[0] < losses[2] < checks["retained"][1],
                "completed before-loss readback was not revisited")
        return checks

    mark("reader", lambda e: e["op"] == "hello" and e["role"] == "read" and e["result"] == "ok")
    mark("denied", lambda e: e["role"] == "read" and e["result"] == "denied" and e["reason"] == "read_only")
    mark("duplicateStep", lambda e: e["op"] == "step" and e["reason"] == "sequence")
    mark("cancelled", lambda e: e["op"] == "focus" and not e["focused"]
         and any(i["session"] != "0" and i["result"] == "cancelled" for i in e["input"]))
    mark("ui", lambda e: any(i["result"] == "ui" for i in e["input"]))
    mark("game", lambda e: any(i["result"] == "game" for i in e["input"]))
    mark("plain", lambda e: e["op"] == "image" and e.get("draw") == "plain" and e["result"] == "ok")
    mark("overlay", lambda e: e["op"] == "image" and e.get("draw") == "overlay" and e["result"] == "ok")
    mark("shift", lambda e: e.get("draw") == "shift" and e["result"] == "ok")
    mark("overlap", lambda e: e.get("layers") == ["main", "business", "hud"] and e["path"])
    mark("preview", lambda e: "preview" in e.get("layers", []) and e["path"])
    mark("missing", lambda e: e.get("layers") and e["path"] is None)
    mark("history", lambda e: e.get("changedKey") == "removed")
    mark("wrongKey", lambda e: e.get("changedKey") and e["changedKey"] != "removed")
    changed = [events[n - 1]["changedKey"] for n in checks["wrongKey"]]
    require(Counter(changed) == Counter(("buildId", "contentRevision", "mount") + KEY), "missing key probe")
    mark("conflict", lambda e: e["op"] == "hello" and e["reason"] == "controller")
    mark("withdrawn", lambda e: e["op"] == "detach" and e["change"]["phase"] == "cancelled"
         and any(i["result"] == "cancelled" for i in e["input"]))
    mark("failedDraw", lambda e: e["op"] == "step" and e.get("mode") == "fail" and e["reason"] == "execute")
    mark("recordsOnly", lambda e: e["op"] == "image" and e["reason"] == "not_requested")
    mark("withoutCapture", lambda e: e["op"] == "step" and e.get("capture") == "off" and e["result"] == "ok")
    mark("pending", lambda e: e["op"] == "image" and e.get("readback") == "pending")
    mark("removed", lambda e: e["op"] == "image" and e["result"] == "unavailable" and e["reason"] == "history")
    mark("resumed", lambda e: e["op"] == "resume" and e["result"] == "ok")
    mark("paged", lambda e: e["op"] == "region" and e.get("region", [None])[-1] == 1)
    pages = [events[n - 1] for n in checks["paged"]]
    require([p["layers"] for p in pages] == [["main"], ["business"], ["hud"]]
            and len({p["submission"] for p in pages}) == 1
            and [p["region"][4] for p in pages] == [0, 1, 3], "incomplete pagination")
    delayed = events[checks["double"][0] - 1]["submissions"]
    for key in delayed:
        states = [e["readback"] for e in events if e["op"] == "image" and e.get("submission") == key]
        require(states == ["pending", "ready"], "delayed image not observed before and after completion")
    mark("publish", lambda e: e["op"] == "step" and e["change"]["phase"] == "published"
         and e["change"]["effective"] == e["report"]["frame"])
    mark("oldMap", lambda e: e.get("layers") and e["path"] == "art/blade.png" and e["currentMount"] == "2")
    mark("newMap", lambda e: e.get("layers") and e["path"] == "art/weapons/b.png")
    resumed = checks["resumed"][-1]
    require(any(e["op"] == "pause" and int(e["games"]) > int(events[resumed - 1]["games"])
                for e in events[resumed:]), "resume did not advance a game frame")
    return checks


def check_timing(samples, report):
    require(samples and all(type(n) is int and n > 0 for n in samples), "invalid timing samples")
    ordered = sorted(samples)
    n = len(samples)
    median = ordered[n // 2] if n % 2 else (ordered[n // 2 - 1] + ordered[n // 2]) / 2
    match(report, n=n, medianNs=median, p99Ns=ordered[math.ceil(n * .99) - 1], maxNs=ordered[-1])


def check_metrics(folder, reader, profile, log):
    raw = (folder / "metrics.json").read_bytes()
    data = obj(raw)
    match(data, commands=len(reader.events), images=len(reader.images))
    require(len(data["roundTripNs"]) == len(reader.events), "one round trip per command")
    check_timing(data["roundTripNs"], data["roundTrip"])
    steps = {}
    for event in reader.events:
        if event["op"] == "step" and event["result"] == "ok":
            steps.setdefault(event["capture"], []).append(decimal(event["elapsedNs"]))
    match(data, stepNs=steps)
    require(data["step"].keys() == steps.keys(), "timing groups")
    for tag, measurements in steps.items():
        check_timing(measurements, data["step"][tag])
    views = data["views"]
    require(type(views) is dict and len(views) == int(profile == "dev"), "missing scaled view check")
    for key, transform in views.items():
        index = decimal(key) - 1
        match(transform, x=15, y=-5, numerator=3, denominator=2, selection=[27, 7, 1, 1])
        a, b = transform["numerator"], transform["denominator"]
        x, y, w, h = transform["selection"]
        left, top = (x - transform["x"]) * b, (y - transform["y"]) * b
        selection = [left // a, top // a, (left + w * b + a - 1) // a - left // a,
                     (top + h * b + a - 1) // a - top // a]
        event = reader.events[index]
        match(event, op="region", result="ok", draw="plain", layers=["main"], region=selection + [0, 16])
        prior = reader.events[:index]
        original = [j for j, e in enumerate(prior) if e.get("submission") == event["submission"]
                    and e.get("layers") == ["main"] and e["path"] and e["region"] == event["region"]]
        shifted = [j for j, e in enumerate(prior) if e["op"] == "image" and e.get("draw") == "shift"]
        require(original and shifted and original[0] < shifted[-1], "scaled query did not revisit an old viewport")
    log.update(metrics=sha(raw), views=views, roundTrip=data["roundTrip"], step=data["step"])


def windows_launch(folder, info, mode, profile, data, packages, build_root, application, code=0):
    path = folder / "launch.json"
    launch = obj(path.read_bytes())
    binary = build_root / ("build-" + profile) / "nova_trace_app.exe"
    run = info.get("run") or (launch["argv"][2] if mode != "--play" else "")
    if mode == "--play":
        args = [str(binary), mode, *packages["s"][0][2]]
    else:
        require(RUN.fullmatch(run) and int(run, 16), "Windows process identifier")
        args = [str(binary), mode, run, *packages["d"][0][2], *packages["d"][1][2]]
    match(launch, argv=args, cwd=str(data / "out"), executable=application["artifacts"][profile][binary.name])
    logs = {p.name: sha(p.read_bytes()) for p in folder.glob("*.log")}
    require(set(logs) == {"wire.log", "stdout.log", "stderr.log"}, "incomplete native logs")
    match(info, code=code, logs=logs)
    if code or mode == "--play":
        match(info, **launch)
        require(not (folder / "wire.log").read_bytes() and not (folder / "stdout.log").read_bytes(),
                "unexpected native control exchange")
    else:
        uint(info["pid"], positive=True)
    return dict(launch=sha(path.read_bytes()), run=run, code=code, logs=logs)


def check_exit(tag, session, log):
    final = session.events[-1]
    match(final, op="step", mode="exit", result="failed", reason="execute", state="stopping")
    match(final["report"], submitted=False, closed=True, entered=True, firstError=8)
    require(not session.queued and session.counts["input_ui"] == 1, "exit did not consume UI input")
    match(log, games=int(final["games"]), submitted=int(final["games"]) - 1)
    match(final, currentMount="2" if tag == "publishExit" else "1")
    if tag == "publishExit":
        match(final["change"], phase="published", effective=final["report"]["frame"], after="2")
        require(session.counts["move:ok"] == 1, "exit missing queued change")
    else:
        match(final["change"], phase="none")


def windows_extras(root, cases, dev, data, packages, build_root, application):
    expected = {"noTrace", "noLoss", "readOnly", "eof", "exit", "publishExit"}
    require(set(cases) == expected, "missing additional Windows observations")
    result = {}
    for tag, profile, mode in (("noTrace", "ship", "--trace"), ("noLoss", "dev", "--trace-loss")):
        result[tag] = windows_launch(root / tag, cases[tag], mode, profile, data, packages, build_root, application, 2)
    predecessor = dev["run"]
    for tag in ("readOnly", "eof", "exit", "publishExit"):
        info, folder = cases[tag], root / tag
        mode = "--trace-read" if tag == "readOnly" else "--trace"
        launch = windows_launch(folder, info, mode, "dev", data, packages, build_root, application)
        log = app_evidence((folder / "stderr.log").read_text(encoding="utf8").splitlines(), "dev", "windows")
        match(log, adapter=dev["adapter"])
        checked(folder / "events.jsonl", info["events"])
        session = replay(folder, info["run"], packages, native_transport(folder))
        rows = session.events
        match(info, commands=len(rows))
        require(not session.images and not session.history and not any(folder.rglob("*.png")),
                "unexpected extra captures")
        if tag == "readOnly":
            require([e["reason"] for e in rows] == ["none", "control_disabled", "read_only", "none", "none"]
                    and [e["op"] for e in rows] == ["hello", "hello", "pause", "query", "detach"]
                    and not session.sessions, "incomplete read-only test")
            match(rows[1], result="denied")
        else:
            stale, = [row for _, row in lines(folder / "events.jsonl") if row["reply"]["reason"] == "run"]
            match(stale["request"], op="pause", run=predecessor)
            if tag == "eof":
                match(rows[-1], op="inject", result="ok", state="paused")
                require(len(session.queued) == 1, "expected outstanding input at EOF")
            else:
                check_exit(tag, session, log)
        result[tag] = dict(**launch, stats=log, events=info["events"], commands=len(rows),
                           counts=session.counts, last=rows[-1])
        predecessor = info["run"]
    return result



def browser_extras(root, cases, dev, data, packages, application, scripts):
    require(set(cases) == {"exit", "publishExit"}, "expected both Web Game exits")
    result = {}
    predecessor = dev["run"]
    for tag in ("exit", "publishExit"):
        info = cases[tag]
        folder = root / tag
        checked(folder / "results.json", info["browser"])
        checked(folder / "events.jsonl", info["events"])
        web = browser_evidence(folder, "dev", info["run"], packages, application, data)
        match(web, runner=scripts["browser.py"], renderer=dev["renderer"], replies=info["commands"])
        log = app_evidence(web["stdout"], "dev", "web")
        match(log, adapter=dev["adapter"])
        session = replay(folder, info["run"], packages, browser_transport(folder, web))
        match(info, commands=len(session.events))
        require(not session.images and not session.history and not any(folder.glob("*.png")),
                "unexpected Web Game exit captures")
        stale, = [row for _, row in lines(folder / "events.jsonl") if row["reply"]["reason"] == "run"]
        match(stale["request"], op="pause", run=predecessor)
        check_exit(tag, session, log)
        result[tag] = dict(run=info["run"], browser=info["browser"], stats=log, events=info["events"],
                           commands=info["commands"], counts=session.counts, last=session.events[-1])
        predecessor = info["run"]
    return result


def read_target(root, target, data, build_root, application):
    packages = read_fixtures(data, target)
    main = (root / "results.json").read_bytes()
    summary = obj(main)
    match(summary, ok=True, target=target, build=application["manifest"], data=sha((data / "argv.json").read_bytes()),
          fixtures=sha((data / "summary.json").read_bytes()))
    require(set(summary["profiles"]) == set(PROFILES), "expected dev/fault/ship")
    scripts = summary["scripts"]
    names = {"session.py", "exercise.py", "browser.py", "nova_trace.py", "trace_images.py",
             "trace_sources.py", "trace_catalog.py"}
    require(set(scripts) == names and all(SHA.fullmatch(v) for v in scripts.values()), "test script evidence")
    sessions, artifacts = {}, {}
    evidence = {"manifest": sha(main), "profiles": artifacts, "fixtures": [p[0] for p in packages["d"]],
                "scripts": summary["scripts"]}
    for profile in PROFILES:
        folder = (root / profile).resolve(strict=True)
        require(folder.parent == root, "unexpected profile location")
        info = summary["profiles"][profile]
        match(info, ok=True)
        run = info["run"]
        if target == "web":
            checked(folder / "results.json", info["browser"])
            web = browser_evidence(folder, profile, run, packages, application, data)
            match(web, runner=scripts["browser.py"])
            artifacts[profile] = {k: web[k] for k in ("agent", "renderer", "events", "exchanges", "replies", "raw",
                                                         "run")}
            artifacts[profile].update(app_evidence(web["stdout"], profile, target))
            artifacts[profile]["browser"] = info["browser"]
            transport = browser_transport(folder, web)
        else:
            output = (folder / "stderr.log").read_text(encoding="utf8").splitlines()
            artifacts[profile] = app_evidence(output, profile, target)
            mode = {"dev": "--trace", "fault": "--trace-loss", "ship": "--play"}[profile]
            artifacts[profile].update(windows_launch(folder, info, mode, profile, data, packages,
                                                     build_root, application))
            transport = native_transport(folder)
        if profile == "ship":
            require(not (folder / "events.jsonl").exists() and not any(folder.glob("*.png")),
                    "unexpected shipping captures")
            continue
        checked(folder / "events.jsonl", info["events"])
        reader = replay(folder, run, packages, transport)
        match(info, commands=len(reader.events), images=len(reader.images))
        if target == "web":
            match(web, replies=len(reader.events))
        # Chrome keeps its own installed app icons under profile/. Capture files are next to events.jsonl.
        expected = [f"image-{idx:04d}.png" for idx, event in enumerate(reader.events, 1) if "png" in event]
        archived = {(folder / name).resolve(strict=True) for name in reader.images}
        require(expected == list(reader.images) and archived == set(folder.glob("*.png")),
                "unreferenced or duplicate PNG")
        sessions[profile] = reader
        reconcile(reader, artifacts[profile], profile)
        check_metrics(folder, reader, profile, artifacts[profile])
        match(info, metrics=artifacts[profile]["metrics"])
        artifacts[profile].update(archive=info["events"], commands=info["commands"])
    if target == "web":
        require(len({p["renderer"] for p in artifacts.values()}) == 1, "Web renderer changed")
        evidence["checks"] = browser_extras(root, summary["checks"], artifacts["dev"], data,
                                            packages, application, scripts)
    else:
        require(all(p["adapter"] == artifacts["dev"]["adapter"] for p in artifacts.values()),
                "Windows adapter changed")
        evidence["checks"] = windows_extras(root, summary["checks"], artifacts["dev"],
                                            data, packages, build_root, application)
    return sessions, evidence


def compare_sources(win, web):
    common = set()
    for ext in ("app.cpp", "app.hpp", "scene.cpp", "hud.cpp", "frame.cpp", "CMakeLists.txt"):
        common.add("tests/library/trace/" + ext)
    common.update({"tests/library/resources/project/io.cpp", "tests/library/resources/project/io.hpp"})
    require(set(win) == common | {"tests/library/trace/native.cpp"}
            and set(web) == common | {"tests/library/trace/browser.cpp"}, "invalid application input lists")
    require(all(win[path] == web[path] for path in common), "different common application sources")


def same_scripts(left, right):
    names = set(left) | set(right)
    changed = sorted(k for k in names if left.get(k) != right.get(k))
    require(not changed, f"different test driver versions: {', '.join(changed)}")


def verify(windows, windows_build, web, web_build, data, out):
    headers = [obj((root / "results.json").read_bytes()) for root in (windows, web)]
    for record in headers:
        match(record, ok=True)
    same_scripts(headers[0]["scripts"], headers[1]["scripts"])
    win_app = build(windows_build, "windows")
    web_app = build(web_build, "web")
    compare_sources(win_app["source"], web_app["source"])
    win, win_evidence = read_target(windows, "windows", data, windows_build, win_app)
    chrome, web_evidence = read_target(web, "web", data, web_build, web_app)
    for evidence in (win_evidence, web_evidence):
        same_scripts(headers[0]["scripts"], evidence["scripts"])
    sessions = {"windows": win, "web": chrome}
    runs = [s.run for values in sessions.values() for s in values.values()]
    runs += [case["run"] for case in win_evidence["checks"].values()]
    runs += [case["run"] for case in web_evidence["checks"].values()]
    runs.append(web_evidence["profiles"]["ship"]["run"])
    require(len(set(runs)) == len(runs), "process run identifier reused")
    reports = {}
    for target, items in sessions.items():
        reports[target] = {}
        for profile, reader in items.items():
            name = f"{target}-{profile}.json"
            write(out / name, reader.finish())
            reports[target][profile] = dict(file=name, sha256=sha((out / name).read_bytes()),
                                             counts=reader.counts, run=reader.run)
    cross = {profile: compare(win[profile], chrome[profile]) for profile in ("dev", "fault")}
    return dict(ok=True, schema="nova-trace-check-1", verifier=sha(Path(__file__).read_bytes()),
                applications={"windows": win_app, "web": web_app}, fixtures=sha((data / "summary.json").read_bytes()),
                evidence={"windows": win_evidence, "web": web_evidence}, reports=reports, cross=cross)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("windows", "windows-build", "web", "web-build", "data", "out"):
        parser.add_argument("--" + key, type=Path, required=True)
    options = parser.parse_args()
    sources = [getattr(options, k).resolve() for k in ("windows", "windows_build", "web", "web_build", "data")]
    out = options.out.resolve()
    if not options.out.is_absolute() or out.exists() or any(out.is_relative_to(p) for p in [ROOT, *sources]):
        parser.error("provide a fresh, absolute output directory outside all inputs and the repository")
    out.mkdir(parents=True, exist_ok=False)
    try:
        report = verify(*sources, out)
    except (OSError, ValueError, TypeError, KeyError, IndexError, OverflowError, zlib.error, struct.error) as exc:
        write(out / "failure.json", dict(ok=False, error=repr(exc), verifier=sha(Path(__file__).read_bytes())))
        print(f"V07 check failed: {exc}", file=sys.stderr)
        return 1
    write(out / "summary.json", report)
    print(f"V07 check passed: {out / 'summary.json'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
