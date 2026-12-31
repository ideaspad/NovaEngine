"""Verify RFFX-03 evidence offline, including the deliberate reduction and recovery."""
import argparse
import importlib.util
import json
import math
from pathlib import Path
import re

HERE = Path(__file__).resolve().parent


def _module(name, root):
    spec = importlib.util.spec_from_file_location("fx_" + name, root / (name + ".py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


protocol = _module("protocol", HERE)
pixels = _module("pixels", HERE if (HERE / "pixels.py").is_file() else HERE.parent / "compose")
require = pixels.require


def _unique(pairs):
    result = dict(pairs)
    require(len(result) == len(pairs), "duplicate JSON key")
    return result


def _unexpected(value):
    raise ValueError(f"non-finite JSON number: {value}")


def _read(path):
    return json.loads(path.read_bytes().decode("utf-8"), object_pairs_hook=_unique, parse_constant=_unexpected)


def fields(row, label, /, **expected):
    for key, value in expected.items():
        require(key in row and type(row[key]) is type(value) and row[key] == value,
                f"{label}: expected {key}={value}, got {row.get(key)}")


def check_step(frame, index, mode, side):
    fine = mode == "fine"
    tick = index + 1
    step = 1000 if fine else protocol.STEP_US
    burst = 8 if mode == "bad" else protocol.REQUESTED[0]
    requested = burst if not index else 0
    last = 500 if fine else len(protocol.LIVE) - 1
    alive = index < last or (fine and side == "A")
    live = burst if alive else 0
    label = f"{mode}-{side}/{index}"
    fields(frame, label, name=str(index), phase=index, version=tick, submission=tick,
           published=True, eventId=int(index == 0 or (not fine and index == 1)),
           deltaUs=step, leftLive=0, file=None if fine else f"{index}.rgba")
    for generation, key, states, items, births, count in (
        (16, "leftReport", "leftStates", "leftParticles", 0, 0),
        (17, "report", "states", "particles", requested, live)
    ):
        fields(frame[key], label, generation=generation, tick=tick, clockUs=step * tick,
               duplicate=generation == 17 and not fine and protocol.DUPLICATE[index], live=count)
        require(len(frame[states]) == 1 and len(frame[items]) == count, f"{label}: snapshot length")
        fields(frame[states][0], label, localId=pixels.STAR, requested=births,
               accepted=births, dropped=0, live=count)
    age = step * index / 1_000_000
    for p in frame["particles"]:
        fields(p, label, localId=pixels.STAR)
        require(all(type(p[k]) in (int, float) and math.isfinite(p[k])
                    for k in ("age", "x", "y", "width", "height")) and
                abs(p["age"] - age) <= .000005, f"{label}: age or non-finite trajectory")
        if not fine:
            fields(p, label, rgba=0xffffff00 | math.floor((1 - age / .5) * 255 + .5))
            require(p["width"] == p["height"] == 8 - 2 * index, f"{label}: size")


def check_draws(frame, label):
    # Reproject every particle, including those with zero surviving quads.
    particles = frame["particles"]
    require(len(frame["particleDraws"]) == len(particles), f"{label}: attribution count")
    first = sum(q["row"] < 8 for q in frame["quads"])
    for n, (particle, draw) in enumerate(zip(particles, frame["particleDraws"])):
        count = len(list(pixels.particles([particle], True)))
        fields(draw, label, row=8, generation=17, tick=frame["phase"] + 1, emitter=pixels.STAR,
               particle=n, firstQuad=first, quadCount=count)
        first += count
    fx = [q for q in frame["quads"] if q["row"] == 8]
    fields(frame, label, fxQuads=len(fx), fxPixels=sum(q["width"] * q["height"] for q in fx))
    slots = [(q["guid"], q["slice"]) for q in frame["quads"]]
    fields(frame["receipt"], label, records=len(slots),
           drawCalls=1 + sum(a != b for a, b in zip(slots, slots[1:])))
    require(len(frame["hits"]) == 2, f"{label}: hit count")
    for hit, x, row in zip(frame["hits"], (704, 224), (5, 0)):
        fields(hit, label, x=x, y=262, input="Receive", row=row, action=1)


def check_view(frame, reference, label, mode):
    phase = frame["phase"]
    # Match the unclipped seeded trajectory before checking what survived.
    origins = {0: ((700, 258),) * 12, 1: pixels.SAMPLE_ORIGINS, 3: pixels.CLIP_ORIGINS}
    if mode != "bad" and phase in origins:
        actual = tuple(q[3:5] for q in pixels.particles(frame["particles"], False))
        require(actual == origins[phase], f"{label}: wrong seed or order")
    if mode != "bad" and phase == 3:
        fields(frame, label, fxQuads=4, fxPixels=14)
    rows = frame["rows"]
    require([row["localId"] for row in rows] == [16, 161, 162, 163, 164, 17, 171, 172, 173, 174]
            and rows[1]["opacity"] == 1 and rows[6]["opacity"] == .5
            and rows[8]["clip"] == dict(x=664, y=242, width=76, height=52)
            and frame["glyphs"][0]["coverage"] != frame["glyphs"][1]["coverage"],
            f"{label}: unexpected card composition")
    require(frame["glyphs"] == reference["glyphs"] and frame["rows"] == reference["rows"],
            f"{label}: layout or glyphs changed")
    check_draws(frame, label)


def check_pair(a, b, label):
    # Discrete output and integer geometry compare exactly. Local coordinates
    # permit only the frozen position tolerance and age permits five microseconds.
    for key in ("states", "report", "leftStates", "leftReport", "particleDraws", "quads",
                "rows", "glyphs", "hits", "fxQuads", "fxPixels"):
        require(a[key] == b[key], f"{label}: changed {key}")
    require(len(a["particles"]) == len(b["particles"]), f"{label}: particle count")
    for n, (left, right) in enumerate(zip(a["particles"], b["particles"])):
        for key in ("x", "y", "age", "width", "height", "rgba", "localId"):
            tolerance = 0
            if key in ("x", "y"):
                tolerance = .0001 + .000001 * abs(left[key])
            elif key == "age":
                tolerance = .000005
            require(abs(left[key] - right[key]) <= tolerance, f"{label}: particle {n}, {key}")


def _check_run(folder, spec, doc, reference):
    mode, side = spec["mode"], spec["side"]
    fine = mode == "fine"
    count = 501 if fine else 5
    vendor, adapter = protocol.ADAPTER
    fields(doc, folder.name, version=1, mode=mode, variant=side, timed=spec["target"] == "timed",
           closed=True, width=960, height=540, vendor=vendor, adapter=adapter,
           warmup=0, duration=0, warmupFrames=0, warmupStamps=0, warmupReadCalls=0, warmupStepCalls=0,
           stamps=count if spec["target"] == "timed" else 0,
           stepCalls=2 * count, readCalls=2 * count)
    require(len(doc["frames"]) == count, f"{folder.name}: frame count")
    require(len(doc["queries"]) == (count if doc["timed"] else 0), f"{folder.name}: query count")
    files = set() if fine else {f"{index}.rgba" for index in range(count)}
    require({p.name for p in folder.glob("*.rgba")} == files, f"{folder.name}: GPU readback inventory")
    images, checks = [], []
    previous = 0
    receipt = doc["frames"][0]["receipt"]
    device = {key: receipt[key] for key in ("device", "mount", "epoch")}
    require(all(type(n) is int and n > 0 for n in device.values()), "missing device identity")
    for index, frame in enumerate(doc["frames"]):
        label = f"{folder.name}/{index}"
        check_step(frame, index, mode, side)
        r = frame["receipt"]
        fields(r, label, frame=index + 1, submitted=1, readback=int(not fine),
               presented=1, status=0, vendor=vendor, adapter=adapter, **device)
        require(r["completion"] > previous and r["records"] > 0 and r["drawCalls"] > 0,
                f"{label}: invalid submission")
        previous = r["completion"]
        if doc["timed"]:
            query = doc["queries"][index]
            stamp = query["stamp"]
            fields(stamp, label, frame=index + 1, completion=previous, device=r["device"], epoch=r["epoch"])
            require(query["pollQpc"] > 0 and type(stamp["state"]) is int and 0 <= stamp["state"] <= 6,
                    f"{label}: invalid GPU query")
        if not fine:
            check_view(frame, reference, label, mode)
            canvas, effects, letters = pixels.render(frame)
            image = (folder / frame["file"]).read_bytes()
            result = pixels.compare(canvas, image, label)
            if index == 1 and mode != "bad":
                require(effects & letters, f"{label}: no overlap with text")
            images.append(image)
            checks.append(dict(phase=index, hash=result["deviceSha256"], maxError=result["maxChannelError"],
                               fxQuads=frame["fxQuads"], fxPixels=frame["fxPixels"],
                               drawCalls=r["drawCalls"], records=r["records"]))
    return images, checks


def verify(root: Path) -> dict:
    root = Path(root)
    runs = protocol.quality_runs()
    require(_read(root / "schedule.json")["quality"] == runs, "quality schedule changed")
    base, baseline, checks, tails, fine = None, None, {}, {}, {}
    for spec in runs:
        name = spec["name"]
        folder = root / "quality" / name
        doc = _read(folder / "evidence.json")
        if base is None:
            base = doc
            for key in ("buildId", "contentRevision"):
                require(re.fullmatch("[0-9a-f]{64}", base[key]) and int(base[key], 16), f"invalid {key}")
        fields(doc, name, buildId=base["buildId"], contentRevision=base["contentRevision"])
        images, checks[name] = _check_run(folder, spec, doc, base["frames"][0])
        if spec["mode"] == "fine":
            fine[name] = doc["frames"]
            tails[name] = doc["frames"][-1]["report"]["live"]
        elif name == "base":
            baseline = images
            for phase in (0, 1, 2, 3):
                require(images[phase] != images[4], f"base/{phase}: no visible effect")
        elif name == "bad":
            # Apply the same quality gate. Require the first rejection to be
            # an actual reduction, with a visible change and clean expiry.
            try:
                check_pair(base["frames"][0], doc["frames"][0], "bad/0")
            except ValueError as error:
                require(str(error) == "bad/0: changed states", "unexpected reason for rejection")
                rejection = str(error)
            else:
                raise ValueError("reduced workload was accepted")
            changed = sum(1 for _ in pixels.differences(baseline[1], images[1]))
            require(changed > 0 and baseline[4] == images[4], "bad: missing visual reduction or expiry")
        else:
            for i, frame in enumerate(doc["frames"]):
                check_pair(base["frames"][i], frame, f"{name}/{i}")
                require(images[i] == baseline[i], f"{name}/{i}: GPU pixel difference")
    require(tails == {"fine-A": 12, "fine-B": 0}, "unexpected fine-step behavior")
    # Report exact differences separately from the accepted 125 ms workload.
    differences = {}
    for tick, (a, b) in enumerate(zip(fine["fine-A"], fine["fine-B"]), 1):
        if a["report"]["live"] != b["report"]["live"]:
            differences.setdefault("live", tick)
        for one, two in zip(a["particles"], b["particles"]):
            for key in ("age", "width", "height", "rgba", "x", "y"):
                if one[key] != two[key]:
                    differences.setdefault(key, tick)
    report = dict(equivalent=True, badRejected=True, restored=True, plainEquivalent=True,
                  fineDifference=tails["fine-A"] != tails["fine-B"], fineTail=tails,
                  badDifference=changed, rejection=rejection, frames=checks, firstFineDifferences=differences,
                  buildId=base["buildId"], contentRevision=base["contentRevision"])
    protocol.require_quality(report)
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    print(json.dumps(verify(parser.parse_args().root), sort_keys=True))
