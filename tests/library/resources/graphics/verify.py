"""Offline LBRES-03 verification of two captured runs and their application builds."""
import argparse
import hashlib
import json
import math
import re
import sys
from collections import Counter
from dataclasses import dataclass
from functools import lru_cache
from pathlib import Path


ROOT = Path(__file__).resolve().parents[4]
PROFILES = ("dev", "ship", "fault")
CASES = ("switch", "hidden", "retire", "direct", "invalid", "control", "load", "atlas")
MATRIX = [(p, c) for p in PROFILES for c in CASES + (("loss",) if p == "fault" else ())]
WIDTH, HEIGHT = 64, 32
BLACK = bytes.fromhex("000000ff")
RED = bytes.fromhex("ff0000ff")
GREEN = bytes.fromhex("00ff00ff")
HEX = re.compile(r"[0-9a-f]{64}")
UINT = re.compile(r"0|[1-9][0-9]{0,19}")


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def checked(path, expected):
    data = path.read_bytes()
    require(digest(data) == expected, f"{path}: SHA-256 mismatch")
    return data


def unique(pairs):
    result = {}
    for name, value in pairs:
        require(name not in result, f"duplicate key {name}")
        result[name] = value
    return result


def obj(data):
    result = json.loads(data, object_pairs_hook=unique, parse_constant=invalid_number)
    require(isinstance(result, dict), "expected JSON object")
    return result


def invalid_number(value):
    raise ValueError(f"invalid number {value}")


def save(path, value):
    with path.open("x", encoding="utf-8", newline="\n") as out:
        json.dump(value, out, ensure_ascii=False, allow_nan=False, sort_keys=True, indent=2)
        out.write("\n")


def names(case):
    if case == "load":
        return ("65", "65B")
    if case == "atlas":
        return ("atlasA", "atlasB")
    return ("v05", "v05B", "v05zero")


def content(root, target, profile, name):
    ship = profile == "ship"
    key = f"{'s' if ship else 'd'}/{target}/{name}"
    where = root / "out" / key
    data = (where / "delivery.json").read_bytes()
    delivery = obj(data)
    mode, abi = ("shipping", 3) if ship else ("development", 1)
    args = [key, target, mode, str(abi), delivery["compatibility"], digest(data)]
    require(obj((root / "argv.json").read_bytes())[key] == args, f"{key}: argument mismatch")
    require(delivery["target"] == target and delivery["profile"] == mode
            and type(delivery["abi"]) is int and delivery["abi"] == abi
            and HEX.fullmatch(delivery["compatibility"]), f"{key}: delivery identity")
    require(("sourceMap" in delivery) == (not ship), f"{key}: source map profile")
    catalog = delivery["catalog"]
    require(catalog["file"] == "catalog.json" and catalog["sha256"] == delivery["contentRevision"],
            f"{key}: catalog identity")
    info = obj(checked(where / "catalog.json", catalog["sha256"]))
    require(info["target"] == target and info["compatibility"] == delivery["compatibility"],
            f"{key}: wrong catalog")
    source = "0" * 64
    if not ship:
        mapping = delivery["sourceMap"]
        require(mapping["file"] == "sources.json", f"{key}: sources")
        source = mapping["sha256"]
        # Delivery-only fixtures carry the source map identity, not the optional sidecar.
        if (where / "sources.json").exists():
            checked(where / "sources.json", source)
    packs = {}
    for kind in ("startup", "onDemand"):
        pack = delivery["packs"][kind]
        require(pack["file"] == kind + ".pack", f"{key}: pack name")
        packs[kind] = checked(where / pack["file"], pack["sha256"])
        require(len(packs[kind]) == pack["size"], f"{key}: {kind} length")
    for guid, asset in info["assets"].items():
        begin, size = asset["offset"], asset["size"]
        block = packs[asset["pack"]][begin:begin + size]
        require(begin >= 0 and len(block) == size and digest(block) == asset["sha256"],
                f"{key}: asset {guid}")
    identity = dict(build=delivery["buildId"], revision=catalog["sha256"], source=source, delivery=args[-1])
    require(all(HEX.fullmatch(h) for h in identity.values()), f"{key}: bad identity")
    return args, identity


def inventory(folder):
    return {file.relative_to(folder).as_posix(): digest(file.read_bytes())
            for file in sorted(folder.rglob("*")) if file.is_file()}


def build_info(directory, target):
    win = target == "windows"
    data = (directory / ("summary.json" if win else "results.json")).read_bytes()
    summary = obj(data)
    require(summary["mode"] == ("D3D12" if win else "WebGL2") and summary["executed"] is False,
            f"{target}: build provenance")
    sdk = obj(checked(directory / "sdk.json", summary["sdk"]))
    require(sdk and sdk == inventory(directory / "sdk"), f"{target}: SDK contents")
    inputs = obj(checked(directory / "inputs.json", summary["inputs"]))
    checked(directory / "commands.jsonl", summary["commands"])
    require(summary["logs"] == inventory(directory / "logs"), f"{target}: build logs")
    if win:
        source = obj(checked(directory / "application.json", summary["application"]))
        apps = summary["apps"]
    else:
        source = inputs["application"]
        apps = summary["applications"]
    require(source and source == inventory(directory / ("app" if win else "project")),
            f"{target}: application snapshot")
    require(set(apps) == set(PROFILES), f"{target}: built profiles")
    artifacts = {}
    base = "nova_graphics_suite"
    for profile, app in apps.items():
        folder = directory / f"build-{profile}"
        if win:
            checked(folder / (base + ".map"), app["map"])
            binaries = {base + ".exe": app["executable"]}
        else:
            require(set(app) == {base + ".js", base + ".wasm"}, f"{target}/{profile}: application files")
            binaries = app
        for filename, sha in binaries.items():
            binary = checked(folder / filename, sha)
            require(binary, f"{filename}: empty application")
            if filename.endswith(".wasm"):
                require(binary.startswith(b"\0asm\1\0\0\0"), f"{filename}: WASM header")
            if filename.endswith(".exe"):
                require(binary.startswith(b"MZ"), f"{filename}: executable header")
        artifacts[profile] = binaries
    return dict(manifest=digest(data), sdk=summary["sdk"], inputs=summary["inputs"],
                sources=source, artifacts=artifacts,
                maps={profile: app["map"] for profile, app in apps.items()} if win else {})


# Source texels of the registered asymmetric fixture, before alpha blending.
TILES = ((3, 2, "f3290dff 1b539580 91dd2140 2311df01 7f034f00 29bfadfe", 0, "0de965ff"),
         (2, 3, "478561ff fb2fcb20 a137d5c0 2fd56dff a951097f 13cfc500", 3, "d75d2fff"))


def atlas_texel(x, y, second):
    if y >= 16 and x < 32:
        return BLACK
    w, h, colors, index, replacement = TILES[x // 16 % 2]
    u, v = (2 * (x % 16) + 1) * w // 32, (2 * (y % 16) + 1) * h // 32
    if x >= 32:
        # The reflected and rotated draws put one edge exactly on pixel centers.
        distance = 16 - x % 16
        if y < 16:
            u = min(w - 1, distance * w // 16)
        else:
            u, v = (2 * (y % 16) + 1) * w // 32, min(h - 1, distance * h // 16)
    i = v * w + u
    return bytes.fromhex(replacement if second and i == index else colors.split()[i])


def texel(image, x, y):
    if image.startswith("atlas"):
        return atlas_texel(x, y, image == "atlasB")
    if y >= 16 or x >= 32:
        return BLACK
    if image == "whole":
        return GREEN if x < 16 or (x < 24 and y < 8) else RED
    return {"r": RED, "g": GREEN, "k": BLACK}[image[x // 16]]


@lru_cache(maxsize=None)
def reference(image):
    pixels, tolerance = bytearray(), bytearray()
    for y in range(HEIGHT):
        for x in range(WIDTH):
            r, g, b, a = texel(image, x, y)
            pixels.extend((channel * a + 127) // 255 for channel in (r, g, b))
            pixels.append(255)
            tolerance.extend([int(0 < a < 255)] * 3 + [0])
    return bytes(pixels), bytes(tolerance)


@dataclass(frozen=True)
class Draw:
    frame: int
    submission: int
    mount: int
    image: str | None
    redraw: int = 0
    device: int = 1


def load_plan():
    for slot in (0, 1):
        yield ("publish" if slot else "startup"), slot, slot
        for index in range(slot + 1, 65):
            yield "cold", slot, index
        for index in range(64, 0, -1):
            yield "reuse", slot, index


def plan(case, profile):
    if case == "retire":
        return [Draw(1, 1, 1, None), Draw(1, 1, 1, None, 1), Draw(3, 2, 2, None),
                Draw(3, 2, 2, None, 1), Draw(5, 3, 3, "rr")]
    if case == "loss":
        return [Draw(1, 1, 1, "rr"), Draw(1, 1, 1, "rr", 1, 2), Draw(2, 2, 2, "gg", 0, 2),
                Draw(3, 3, 2, "gg", 0, 2)]
    if case == "invalid":
        return [Draw(1, 1, 1, "rr"), Draw(2, 2, 1, "rr"), Draw(3, 3, 2, "gg")]
    if case == "load":
        return [Draw(i, i, slot + 1, "rg" if slot else "rr")
                for i, (_, slot, _) in enumerate(load_plan(), 1)]
    if case == "hidden":
        return [Draw(f, i, 1 if f <= 60 else 2, "rr" if f <= 60 else "gk" if f < 64 else "gg")
                for i, f in enumerate((1, 60, 61, 62, 63, 64, 65), 1)]
    layouts = {
        "switch": [(1, "rr")] * (3 if profile == "fault" else 2) + [(2, "gg"), (3, "rr")],
        "control": [(1, "rr"), (1, "rr"), (2, "gg"), (2, "gk")],
        "direct": [(1, "rr")] * 2 + [(2, "whole"), (2, "gg")] + [(3, "rr")] * 2 + [(4, "rr")] * 2,
        "atlas": [(1, "atlasA"), (2, "atlasB")],
    }
    return [Draw(i, i, mount, image) for i, (mount, image) in enumerate(layouts[case], 1)]


def compare(expected, actual):
    if expected == actual:
        return {"channels": 0, "maxDelta": 0}
    deltas = [abs(a - b) for a, b in zip(expected, actual, strict=True) if a != b]
    return {"channels": len(deltas), "maxDelta": max(deltas)}


def pixels(line, image, where):
    require(re.fullmatch(r"pixels=[0-9a-f]{16384}", line), "expected 64x32 RGBA8 readback")
    actual = bytes.fromhex(line[7:])
    expected, tolerance = reference(image)
    if expected != actual:
        for index, (base, value, limit) in enumerate(zip(expected, actual, tolerance, strict=True)):
            if abs(value - base) > limit:
                y, x = divmod(index // 4, WIDTH)
                if where is not None:
                    (where / "expected.rgba").write_bytes(expected)
                    (where / "actual.rgba").write_bytes(actual)
                    diff = bytes(abs(a - b) for a, b in zip(expected, actual, strict=True))
                    (where / "diff.rgba").write_bytes(diff)
                raise ValueError(f"pixel ({x},{y}) {'RGBA'[index % 4]}={value}, expected {base} +/- {limit}")
    return actual, dict(image=image, expected=digest(expected), actual=digest(actual), **compare(expected, actual))


def fields(line, keys, words=()):
    pairs = [part.split("=", 1) for part in line.split(" ")]
    require(all(len(pair) == 2 for pair in pairs), f"invalid fields: {line[:180]}")
    values = unique(pairs)
    require(set(values) == set(keys.split()), f"wrong fields: {line[:180]}")
    for key, value in values.items():
        if key not in words:
            require(UINT.fullmatch(value) and int(value) < 2**64, f"invalid {key}: {value[:80]}")
            values[key] = int(value)
    return values


def match(actual, **expected):
    for key, value in expected.items():
        require(type(actual[key]) is type(value) and actual[key] == value,
                f"{key}: got {str(actual[key])[:180]}, expected {str(value)[:180]}")


def receipt(line, draw, previous, identity):
    h = fields(line, "frame submission device mount completion build source revision delivery "
                     "epoch target generation records redraw capture", identity)
    records = 6 if draw.image in ("atlasA", "atlasB") else 1 if draw.image == "gk" else 2
    match(h, frame=draw.frame, submission=draw.submission, device=draw.device, mount=draw.mount,
          redraw=draw.redraw, capture=int(draw.image is not None), records=records, target=1,
          generation=1, **identity)
    require(h["completion"] > 0 and h["epoch"] > 0, "empty completion or epoch")
    if previous and previous["device"] == h["device"]:
        require(h["completion"] > previous["completion"], "reused completion")
        require(h["epoch"] == previous["epoch"], "unexpected epoch")
    return h


def check_retirement(lines, draws, ticks):
    expected = [
        ("gpu-first", "submitted", 0, 1, 1, 1, 0),
        ("gpu-first", "redrawn", 1, 1, 1, 1, 0),
        ("gpu-first", "published", 1, 2, 2, 1, 16),
        ("gpu-first", "completed", 1, 2, 2, 1, 16),
        ("reader-first", "submitted", 2, 3, 2, 1, 16),
        ("reader-first", "released", 3, 3, 2, 0, 16),
        ("reader-first", "published", 3, 4, 3, 0, 32),
        ("reader-first", "drained", 3, 4, 3, 0, 32),
        ("gpu-first", "released", 1, 5, 3, 0, 32),
        ("gpu-first", "drained", 1, 5, 3, 0, 32),
    ]
    rows = []
    completed = set()
    for line, spec in zip(lines, expected, strict=True):
        order, point, token, frame, mount, reader, total = spec
        require(line.startswith("retire "), "expected retirement")
        row = fields(line[7:], "order point tick frame mount token complete reader pending deferred retired reclaimed",
                     ("order", "point"))
        match(row, order=order, point=point, frame=frame, mount=mount, token=draws[token]["completion"],
              reader=reader, retired=row["deferred"] * 16)
        require(1 <= row["tick"] <= ticks and row["complete"] in (0, 1), "retirement observation")
        if rows:
            require(rows[-1]["tick"] <= row["tick"] and rows[-1]["reclaimed"] <= row["reclaimed"],
                    "non-monotonic retirement")
        require(row["retired"] + row["reclaimed"] == total, "retirement accounting")
        if total == 16:
            match(row, retired=16, reclaimed=0)
        if point == "published" and not row["complete"]:
            require(row["pending"] > 0 and not row["reclaimed"], "unfinished published token must remain pending")
        if len(rows) in (7, 8):
            match(row, retired=16, reclaimed=16)
        if token in completed or point in ("completed", "drained"):
            match(row, complete=1)
        if row["complete"]:
            completed.add(token)
        if point == "drained":
            match(row, pending=0, retired=16 if order == "reader-first" else 0)
        rows.append(row)
    return {"observations": rows, "releasedBeforeCompletion": rows[5]["complete"] == 0}


def load_evidence(lines, base):
    samples, groups, sources, total = [], [], [], []
    kinds = {
        "loadSample": (samples, "phase input index frame startupBytes demandBytes readBytes uploads uploaded "
                                "peakTextures peakStaging peakPayload elapsedUs"),
        "loadPercentiles": (groups, "input phase count p50Us p95Us p99Us"),
        "loadSource": (sources, "input startupReads demandReads demandBytes readBytes"),
        "loadTotal": (total, "frames samples textures uploads uploaded reads delivered cancelled "
                             "peakTextures peakStaging peakPayload"),
    }
    for line in lines:
        kind, values = line.split(" ", 1)
        destination, keys = kinds[kind]
        destination.append(fields(values, keys, ("phase",)))
    require(len(sources) == 2 and len(groups) == 4 and len(total) == 1 and lines[-1].startswith("loadTotal "),
            "load evidence counts")
    demand_limit = 5304 + 63 * 80
    for slot, source in enumerate(sources):
        match(source, input=slot, startupReads=3, demandReads=67,
              demandBytes=demand_limit, readBytes=base[slot] + demand_limit)
    peaks = dict(peakTextures=0, peakStaging=0, peakPayload=0)
    times = {}
    for frame, (sample, spec) in enumerate(zip(samples, load_plan(), strict=True), 1):
        phase, slot, index = spec
        loaded = 64 if phase == "reuse" else index
        uploads = slot * 65 + loaded + 1
        demand = 5304 + (loaded - 1) * 80 if loaded else 0
        read = base[slot] + demand + (sources[0]["readBytes"] if slot else 0)
        match(sample, phase=phase, input=slot, index=index, frame=frame, startupBytes=264,
              demandBytes=demand, readBytes=read, uploads=uploads, uploaded=uploads * 16)
        for key in peaks:
            require(peaks[key] <= sample[key] and sample[key] > 0, f"frame {frame}: {key} high water")
            peaks[key] = sample[key]
        if phase in ("cold", "reuse"):
            times.setdefault((slot, phase), []).append(sample["elapsedUs"])
    for row, ((slot, phase), elapsed) in zip(groups, times.items(), strict=True):
        elapsed.sort()
        count = len(elapsed)
        percentiles = {f"p{p}Us": elapsed[(count * p - 1) // 100] for p in (50, 95, 99)}
        match(row, input=slot, phase=phase, count=count, **percentiles)
    match(total[0], frames=257, samples=257, textures=65, uploads=130, uploaded=2080, reads=127,
          delivered=127, cancelled=1, **peaks)
    return dict(groups=groups, sources=sources, totals=total[0], startupUs=samples[0]["elapsedUs"],
                publishUs=samples[129]["elapsedUs"])


LATE = ("delayedReadback source=sync delivery=application oldDevice=1 currentDevice=2 "
        "rejected=1 preservedBytes=8192 tokenUnchanged=1")

CONCLUSIONS = {
    "invalid": "invalid refused=27 repaired=1",
    "hidden": "hidden rejected=LocalId effective=61 slice=61 main=61 preview=64 advances=0,0 stable=65",
    "control": "control cancelled=2 delivered=2 settled=4 timeoutPumps=2 retry=2 games=4",
    "direct": "direct replayRejected=8 frames=8 records=16",
    "atlas": "atlas submissions=2 records=6/6 A=f3290dff,2fd56dff,2fd56dff B=0de965ff,d75d2fff,d75d2fff",
    "loss": ("loss device=1->2 rejected=1 retry=2 redraw=red/red redrawGames=0 "
             "published=green/green stale=isolated late=1 lateReads=0 retired=0"),
}


def case_evidence(case, profile, extra, draws, ticks, base):
    lines = [text for _, text in extra]
    if case == "retire":
        return check_retirement(lines, draws, ticks)
    if case == "load":
        by_frame = [n for n, text in extra if text.startswith("loadSample ")]
        require(by_frame == [draw["line"] + 2 for draw in draws], "load sample order")
        return load_evidence(lines, base)
    if case == "switch":
        expected = ["switch reject=slice status=4 fault=15 guid=c300000000000012"]
        if profile == "fault":
            expected.append("switch reject=upload status=9 fault=12 guid=c300000000000012")
        require(lines == expected, "switch rejection count or identity")
        for i, (n, _) in enumerate(extra):
            require(draws[i]["line"] < n < draws[i + 1]["line"], "switch rejection order")
    elif case == "loss":
        require(lines == [LATE, CONCLUSIONS["loss"]] and extra[0][0] > draws[2]["line"]
                and extra[1][0] > draws[-1]["line"], "late readback or loss evidence")
    else:
        expected = [CONCLUSIONS[case]]
        if case == "invalid" and profile == "fault":
            expected.insert(0, "isolatedDrain armed=1 stale=1")
        require(lines == expected and extra[-1][0] > draws[-1]["line"],
                f"{case}: missing or inconsistent case evidence {str(lines)[:240]}")
    return {"diagnostics": lines}


def verify_browser(row, events, summary, draws):
    require(row["agent"] == summary["agent"] and re.search(r"\b(?:Headless)?Chrome/[0-9]+", row["agent"]),
            "Chrome identity")
    require(row["renderer"] == summary["renderer"], "renderer mismatch")
    for extension in ("js", "wasm"):
        require(row[extension] == row["artifacts"]["nova_graphics_suite." + extension],
                f"browser binary: {extension}")
    require(row["contexts"], "missing WebGL contexts")
    for context in row["contexts"]:
        match(context, renderer=row["renderer"], width=64, height=32)
        require(context["version"].startswith("WebGL 2.0"), "missing WebGL2")
    images = [{"line": d["line"] + 1, "sha256": d["pixels"]["actual"]} for d in draws if d["capture"]]
    require(row["readbacks"] == images, "browser readback index mismatch")
    if row["case"] != "loss":
        require(events == [] and row["events"] == [], "unexpected context loss")
        return
    require([text for _, text in events] == ["browser=lost trusted=1", "browser=restored trusted=1"],
            "missing context events")
    lost, restored = row["events"]
    match(lost, type="webglcontextlost", trusted=True)
    match(restored, type="webglcontextrestored", trusted=True)
    for event in row["events"]:
        require(type(event["line"]) is int and type(event["time"]) in (float, int)
                and math.isfinite(event["time"]), "invalid context event")
    require(0 <= lost["time"] < restored["time"] and
            draws[0]["line"] + 1 < lost["line"] <= events[0][0] <
            restored["line"] <= events[1][0] < draws[1]["line"], "context event order")


D3D = re.compile(r'D3D12 adapter="([^"]+)" validation=1 presents=([1-9][0-9]*) removed=(0x[0-9a-f]{8}) '
                 r'errors=0 warnings=0 suppressed=0 leaks=0 audit=1 allocations=0 heaps=0')


def verify_device(row, diagnostic, adapter, draws):
    vendor, device = adapter.groups()
    if row["target"] == "web":
        require(not diagnostic, "D3D12 records on WebGL")
        return
    match(row["adapter"], name=row["renderer"], vendor=vendor, device=device)
    require(vendor != "0x0000" and device != "0x0000", "missing adapter identity")
    count = 0 if row["profile"] != "fault" else 2 if row["case"] == "loss" else 1
    require(len(diagnostic) == count, "D3D12 audit count")
    for slot, (index, line) in enumerate(diagnostic, 1):
        result = D3D.fullmatch(line)
        require(result and result[1] == row["renderer"], "D3D12 diagnostics")
        own = [d for d in draws if d["device"] == slot]
        require(len(own) == int(result[2]) and own[-1]["line"] < index, "D3D12 presents")
        removed = count == 2 and slot == 1
        status = int(result[3], 16)
        require(status >= 0x80000000 and index < draws[1]["line"] if removed else status == 0,
                "D3D12 removal order or status")


def check_case(row, summary, target, profile, case, artifacts, arguments, identities, base, where):
    match(row, target=target, profile=profile, case=case, code=0, stderr=[], hardware=True,
          renderer=summary["renderer"], artifacts=artifacts, argv=arguments)
    require(not row.get("error") and row["end"] >= row["start"], "case error or timestamps")
    lines = row["stdout"]
    require(isinstance(lines, list) and all(type(line) is str and line for line in lines), "empty or invalid stdout")
    if target == "web":
        require(re.fullmatch(r"browser=exit status=0 raf=[1-9][0-9]*", lines[-1]), "browser exit")
        lines = lines[:-1]
    require(lines[-1] == f"graphics=ok case={case}" and lines[-2].startswith("statistics "), "case ending")
    stats = fields(lines[-2][11:], "ticks games submitted presented")
    expected = plan(case, profile)
    match(stats, games=expected[-1].frame, submitted=len(expected), presented=len(expected))
    require(stats["ticks"] > 0, "missing host ticks")
    adapter = re.fullmatch(r"adapter vendor=(0x[0-9a-f]{4}) device=(0x[0-9a-f]{4})", lines[0])
    require(adapter, "adapter identity")
    diagnostics, events, extra, draws, images, recovered = [], [], [], [], [], []
    index = 1
    while index < len(lines) - 2:
        line = lines[index]
        if line.startswith("frame="):
            require(len(draws) < len(expected), "extra submission")
            item = expected[len(draws)]
            version = (0, 1, 2, 0)[item.mount - 1] if case == "direct" else int(item.mount == 2)
            try:
                draw = receipt(line, item, draws[-1] if draws else None, identities[version])
                draw["line"] = index
                draws.append(draw)
                if draw["capture"]:
                    index += 1
                    rgba, draw["pixels"] = pixels(lines[index], item.image, where)
                    images.append(rgba)
                else:
                    images.append(None)
            except ValueError as error:
                raise ValueError(f"stdout[{index}] frame={item.frame}: {error}") from error
        elif line.startswith("recoveredAdapter "):
            require(line == "recoveredAdapter" + lines[0][7:], "replacement adapter mismatch")
            recovered.append(index)
        elif line.startswith("D3D12 "):
            diagnostics.append((index, line))
        elif line.startswith("browser=") and target == "web":
            events.append((index, line))
        else:
            extra.append((index, line))
        index += 1
    require(len(draws) == len(expected), "missing submissions")
    require(len(recovered) == int(case == "loss"), "recovery adapter count")
    if recovered:
        require(draws[0]["line"] < recovered[0] < draws[2]["line"], "recovery adapter order")
    verify_device(row, diagnostics, adapter, draws)
    if target == "web":
        verify_browser(row, events, summary, draws)
    evidence = case_evidence(case, profile, extra, draws, stats["ticks"], base)
    return dict(stats=stats, evidence=evidence, frames=draws, captures=sum(d["capture"] for d in draws),
                adapter=adapter[0], events=row.get("events", []), diagnostics=diagnostics), images


def check_sources(builds):
    common = []
    for target, app in builds.items():
        host = "windows.cpp" if target == "windows" else "browser.cpp"
        source = dict(app["sources"])
        prefix = "tests/library/resources/graphics/"
        source.pop(prefix + host)
        required = {"CMakeLists.txt", "suite.hpp", "suite.cpp", "scene.hpp", "scene.cpp"}
        required.update(case + ".cpp" for case in CASES + ("loss",))
        require(all(prefix + name in source for name in required), f"{target}: missing application units")
        common.append(source)
    require(common[0] == common[1], "Windows and Web application snapshots differ")


def read_run(root, target, build, fixtures):
    data = (root / "results.json").read_bytes()
    summary = obj(data)
    match(summary, target=target, build=build["manifest"], hardware=True, ok=True, errors=[])
    expected = {f"{profile}/{case}" for profile, case in MATRIX}
    folders = {file.parent.relative_to(root).as_posix() for file in root.rglob("result.json")}
    require(set(summary["cases"]) == folders == expected, f"{target}: expected exactly 25 case files and entries")
    renderer = summary["renderer"].lower()
    software = ("swiftshader", "llvmpipe", "software", "warp", "basic render", "softpipe")
    require(renderer and not any(name in renderer for name in software), f"{target}: software renderer")
    if target == "web":
        match(summary, browserExit=0)
        require(all(word in renderer for word in ("angle", "nvidia", "rtx")), "expected hardware WebGL2")
        browser_session(root, summary)
    else:
        match(summary, **fixtures)
    return summary, digest(data)


def browser_session(root, summary):
    def entry(name):
        return obj(checked(root / (name + ".json"), summary[name]))

    controller = entry("controller")
    match(controller, pages=len(MATRIX), agent=summary["agent"])
    require(not controller.get("error"), "browser controller error")
    lifecycle = entry("lifecycle")
    match(lifecycle, forced=False, exit=0)
    command = entry("command")
    argv = command["argv"]
    require(HEX.fullmatch(command["chrome"]) and "--enable-gpu" in argv
            and "--disable-software-rasterizer" in argv, "Chrome executable or flags")
    window = summary["mode"] == "window"
    require(summary["mode"] in ("window", "headless") and
            (("--headless=new" in argv) != window) and
            (not window or "HeadlessChrome/" not in summary["agent"]), "browser launch mode")


def browser_traffic(root, summary, artifacts, args):
    entries = json.loads(checked(root / "requests.json", summary["requests"]), object_pairs_hook=unique)
    pages = []
    pins = {}
    for i, (profile, case) in enumerate(MATRIX):
        files = {f"/{profile}/{name}": sha for name, sha in artifacts[profile].items()}
        files.update({"/inputs/" + name: sha for name, sha in payloads(args, "web", profile, case).items()})
        pages.append(Counter((f"/case.html?{i}", "/plan.json", *files.keys())))
        pins.update(files)
    # The controller fetches the plan once before loading the first case page.
    pages[0].update(("/index.html", "/plan.json"))
    received, page = Counter(), 0
    for row in entries:
        url = row["url"]
        if row["method"] == "POST":
            match(row, status=204)
            if page == len(pages):
                require(not received and url == "/complete", "browser completion")
            else:
                require(page < len(pages) and url == f"/report/{page}" and received == pages[page],
                        f"browser transfers or report order on page {page}")
            page += 1
            received.clear()
            continue
        match(row, method="GET", status=204 if url == "/favicon.ico" else 200)
        if url in ("/favicon.ico", "/pending.svg"):
            continue
        received[url] += 1
        if url in pins:
            match(row, sha256=pins[url])
    require(page == len(pages) + 1 and not received, "incomplete browser transfers")


def payloads(args, target, profile, case):
    root = args.atlas if case == "atlas" else args.data
    result = {}
    for name in names(case):
        key = f"{'s' if profile == 'ship' else 'd'}/{target}/{name}"
        files = inventory(root / "out" / key)
        require(set(files) == {"delivery.json", "catalog.json", "startup.pack", "onDemand.pack"},
                f"{key}: deployment file list")
        result.update({key + "/" + file: sha for file, sha in files.items()})
    return result


def cross(left, right, a, b):
    keys = "frame submission device mount target generation records capture redraw".split()
    result = []
    for win, web, d3d, gl in zip(left["frames"], right["frames"], a, b, strict=True):
        common = {key: win[key] for key in keys}
        match(web, **common)
        if win["capture"]:
            common.update(compare(d3d, gl))
        result.append(common)
    return result


def case_inputs(args, target, profile, case):
    root = args.atlas if case == "atlas" else args.data
    argv, identities, base = [case], [], []
    for name in names(case):
        group, identity = content(root, target, profile, name)
        argv.extend(group)
        identities.append(identity)
        if case == "load":
            base.append(sum((root / "out" / group[0] / n).stat().st_size
                            for n in ("delivery.json", "catalog.json", "startup.pack")))
    return argv, identities, base


def verify(args):
    runs = {"windows": args.windows, "web": args.web}
    builds = {target: build_info(getattr(args, target + "_build"), target) for target in runs}
    check_sources(builds)
    fixtures = {name: digest((getattr(args, name) / "argv.json").read_bytes()) for name in ("data", "atlas")}
    manifests, summaries, records, counts = {}, {}, {}, {}
    for target, root in runs.items():
        summaries[target], manifests[target] = read_run(root, target, builds[target], fixtures)
        counts[target] = Counter()
    controls = windows_inputs(args.windows, summaries["windows"], builds["windows"]["maps"], args)
    browser_traffic(args.web, summaries["web"], builds["web"]["artifacts"], args)
    pair_stats = Counter()
    for profile, case in MATRIX:
        key = f"{profile}/{case}"
        pair, images = {}, {}
        for target, root in runs.items():
            summary = summaries[target]
            try:
                sha = summary["cases"][key]
                folder = root / key
                row = obj(checked(folder / "result.json", sha))
                if target == "windows":
                    check_windows_input(row, folder, controls)
                else:
                    check_web_input(row, folder)
                inputs = case_inputs(args, target, profile, case)
                detail, images[target] = check_case(row, summary, target, profile, case,
                                                     builds[target]["artifacts"][profile], *inputs, args.out)
                pair[target] = dict(result=sha, argv=row["argv"], **detail)
                counts[target].update(cases=1, captures=detail["captures"], **detail["stats"])
            except (ValueError, KeyError, TypeError, IndexError, OSError) as error:
                raise ValueError(f"{target}/{key}: {error}") from error
        aligned = cross(pair["windows"], pair["web"], images["windows"], images["web"])
        pair_stats.update(pairs=1, frames=len(aligned), captures=pair["web"]["captures"],
                          channels=sum(item.get("channels", 0) for item in aligned),
                          differingFrames=sum(bool(item.get("channels")) for item in aligned))
        records[key] = dict(**pair, aligned=aligned)
    match(summaries["web"], readbacks=counts["web"]["captures"])
    save(args.out / "frames.json", records)
    save(args.out / "builds.json", builds)
    return dict(ok=True, verifier=digest(Path(__file__).read_bytes()), fixtures=fixtures,
                runs=manifests, counts=counts, comparison=pair_stats, agent=summaries["web"]["agent"],
                renderers={target: summary["renderer"] for target, summary in summaries.items()},
                files={name: digest((args.out / name).read_bytes()) for name in ("frames.json", "builds.json")},
                inputs={name: str(path) for name, path in vars(args).items() if name != "out"})


def check_web_input(row, folder):
    raw = obj((folder / "raw.json").read_bytes())
    normalized = {key: value for key, value in row.items()
                  if key not in ("target", "readbacks", "hardware", "renderer", "artifacts")}
    require(raw == normalized, "browser receipt differs from raw capture")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("windows", "windows-build", "web", "web-build", "data", "atlas", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    args = parser.parse_args()
    for name, path in vars(args).items():
        setattr(args, name, path.resolve())
    protected = [ROOT, *(path for name, path in vars(args).items() if name != "out")]
    if args.out.exists() or any(args.out.is_relative_to(path) for path in protected):
        parser.error("choose a fresh output directory outside the repository and all inputs")
    args.out.mkdir(parents=True)
    try:
        summary = verify(args)
    except (ValueError, KeyError, TypeError, IndexError, OSError, OverflowError, AttributeError) as error:
        save(args.out / "failure.json", {"ok": False, "error": str(error), "type": type(error).__name__})
        print("Rejected:", error, file=sys.stderr)
        return 1
    save(args.out / "summary.json", summary)
    print("Verified", summary["comparison"], args.out / "summary.json")
    return 0


def windows_inputs(root, summary, maps, args):
    deployed = obj(checked(root / "deploy.json", summary["deploy"]))
    expected = {profile + "/" + name: sha for profile in PROFILES for case in ("switch", "atlas", "load")
                for name, sha in payloads(args, "windows", profile, case).items()}
    require(expected == deployed == inventory(root / "deploy"), "changed Windows deployment")
    controllers = obj(checked(root / "controllers.json", summary["controllers"]))
    match(controllers, code=0)
    plan_data = checked(root / "plan.json", summary["plan"])
    applications = json.loads(plan_data, object_pairs_hook=unique)
    commands = unique(((entry["profile"], entry["case"]), entry) for entry in applications)
    require(set(commands) == set(MATRIX), "incomplete Windows plan")
    for (profile, _), command in commands.items():
        match(command, map=maps[profile])
        require(Path(command["cwd"]).parts[-2:] == ("deploy", profile), "Windows launch profile")
        require(Path(command["command"][0]).parent.name == "build-" + profile, "Windows executable path")
    return controllers["controllers"], commands


def check_windows_input(row, folder, controls):
    cards, commands = controls
    adapter = row["adapter"]
    matching = [c for c in cards if (c["vendor"], c["device"]) == (adapter["vendor"], adapter["device"])]
    require(len(matching) == 1 and matching[0]["name"] == row["renderer"], "Windows adapter mismatch")
    plan_row = commands[(row["profile"], row["case"])]
    before = obj((folder / "command.json").read_bytes())
    match(row, **plan_row)
    match(before, **plan_row)
    match(row, start=before["start"], env=before["env"])
    require(row["command"][1:] == row["argv"] and Path(row["command"][0]).name == "nova_graphics_suite.exe",
            "Windows command mismatch")
    for stream in ("stdout", "stderr"):
        data = checked(folder / (stream + ".bin"), row[stream + "Sha256"])
        require(row[stream] == data.decode("utf-8").splitlines(), f"changed Windows {stream}")


if __name__ == "__main__":
    sys.exit(main())













