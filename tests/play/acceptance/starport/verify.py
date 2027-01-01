"""Compare a complete PLCASE-02 CPU recording to independently selected Starport inputs."""
import math

from .routes import SIZES, routes


def _near(what, value, target):
    if not math.isclose(value, target, rel_tol=0, abs_tol=.01):
        raise ValueError(f"{what}: expected {target:.5f}, got {value}")


def check_frame(expected, sample):
    """Check only submitted draw commands and the input they belong to."""
    event = expected["input"]
    if sample["input"] != event or any(type(sample["input"][k]) is not type(v) for k, v in event.items()):
        raise ValueError("wrong session, input or frame order")
    width, height = event["width"], event["height"]
    scale = min(width / 1080, height / 1800)
    sprites = sample["sprites"]
    if not isinstance(sprites, list) or not 8 <= len(sprites) <= 8 + 48:
        raise ValueError("sprite count")
    particles = sprites[3:-5]
    tags = [1, 2, 3, *range(100, 100 + len(particles)), 5, 4, 7, 9, 11]
    if [s["tag"] for s in sprites] != tags:
        raise ValueError("wrong draw order or missing sprite")
    if [s["slot"] for s in sprites[-3:]] != expected["slots"]:
        raise ValueError(f"wrong labels, expected {expected['labels']}")
    if any(s["slot"] != s["tag"] for s in (*sprites[:3], *sprites[-5:-3])):
        raise ValueError("wrong scene textures")
    for s in sprites:
        if any(type(s[k]) is not int for k in ("tag", "slot", "alpha")):
            raise ValueError("non-integer sprite tag, texture or alpha")
        if not all(math.isfinite(s[k]) for k in ("x", "y", "w", "h")) or min(s["w"], s["h"]) <= 0:
            raise ValueError("invalid sprite geometry")
        if not 0 <= s["alpha"] <= 255 or (s["tag"] < 100 and s["alpha"] != 255):
            raise ValueError("invalid sprite opacity")
    flame, rocket, title, left, right = sprites[-5:]
    if (min(title["x"], title["y"]) < 0 or title["x"] + title["w"] > width or
            title["y"] + title["h"] > height):
        raise ValueError("title outside viewport")
    _near("rocket X", rocket["x"] + rocket["w"] / 2, width / 2)
    _near("rocket width", rocket["w"], 240 * scale)
    _near("rocket height", rocket["h"], 288 * scale)
    center_y = rocket["y"] + rocket["h"] / 2
    _near(f"rocket Y ({expected['phase']})", center_y, expected["centerY"])
    _near("nozzle", flame["y"], center_y + 111 * scale)
    _near("flame X", flame["x"] + flame["w"] / 2, width / 2)
    for button, cx in ((left, width / 4), (right, 3 * width / 4)):
        _near("button X", button["x"] + button["w"] / 2, cx)
        _near("button Y", button["y"] + button["h"] / 2, .85 * height)
        _near("button width", button["w"], 378 * scale)
        _near("button height", button["h"], 152 * scale)

    plume = expected["plume"]
    if bool(particles) != (plume != "empty"):
        raise ValueError(f"expected {plume} exhaust, got {len(particles)} particles")
    if plume == "residual" and any(p["alpha"] == 255 for p in particles):
        raise ValueError("new particle after landing command")
    if plume == "live" and not any(p["alpha"] >= 64 for p in particles):
        raise ValueError("invisible exhaust during flight")
    counts = [0, 0]
    for p in particles:
        if p["slot"] != 6:
            raise ValueError("wrong particle texture")
        if p["alpha"] < 64:
            continue
        if p["y"] <= flame["y"]:
            raise ValueError("visible exhaust above nozzle")
        dx = (p["x"] + p["w"] / 2 - width / 2) / scale
        if abs(dx) > 14:
            counts[int(dx > 0)] += 1
    if plume == "steady" and min(counts) < 3:
        raise ValueError(f"one-sided exhaust {counts}")
    return counts


def verify(recording, trial=False):
    plan = routes(trial)
    if not isinstance(recording, dict) or recording.get("format") != "starport.commands.v1":
        raise ValueError("wrong recording format")
    for field in ("game", "baseline", "liftPercent"):
        if recording.get(field) != plan[field]:
            raise ValueError(f"wrong {field}")
    frames = recording["frames"]
    checks = plan["frames"]
    if not isinstance(frames, list) or len(frames) != len(checks):
        raise ValueError(f"expected {len(checks)} frames, got {len(frames)}")
    steady = []
    for index, (expected, frame) in enumerate(zip(checks, frames, strict=True)):
        event = expected["input"]
        try:
            counts = check_frame(expected, frame)
        except (KeyError, ValueError, TypeError, OverflowError) as exc:
            raise ValueError(f"frame {index + 1} {event['session']} {event['step']}: {exc}") from exc
        if expected["plume"] == "steady":
            steady.append(counts)
    return {"game": "starport", "baseline": plan["baseline"], "liftPercent": plan["liftPercent"],
            "sizes": len(SIZES), "frames": len(frames), "steadyFrames": len(steady),
            "minLeft": min(v[0] for v in steady), "minRight": min(v[1] for v in steady)}
