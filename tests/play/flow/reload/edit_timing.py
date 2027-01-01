"""Optional, externally pinned save-to-observation evidence for TASK-012-08."""
from functools import lru_cache
from pathlib import Path
from runpy import run_path
from time import perf_counter_ns
import json

from reload_case import HERE, VIEW, button, digest, hangar, read, require

FILE = "save-times.json"
KINDS = ("edit", "undo")


def measure(calls, binding, fn, *args, **kwargs):
    """Bracket only the actual write or approved CLI invocation, never the test setup."""
    begin = perf_counter_ns()
    result = fn(*args, **kwargs)
    end = perf_counter_ns()
    calls.append(dict(binding=binding, beginNs=begin, endNs=end))
    return result


def output(out, pin, show):
    if not show:
        return pin
    timing = read(out / "report.json").get("timing")
    if timing is None:
        timing = dict(status="unmeasured", reason="missing_save_boundaries")
    return json.dumps(dict(reportPin=pin, timing=timing), ensure_ascii=False)


def equal(actual, expected):
    def encode(data):
        return json.dumps(data, sort_keys=True, allow_nan=False)
    require(encode(actual) == encode(expected), "timing replay differs from the pinned record")


def _ns(value):
    require(type(value) is int and value > 0, "expected an integer clock observation")
    return value


def chronology(take):
    """verify_window has independently matched the action list to the host replies."""
    previous = _ns(take["launchNs"])
    steps = iter(take["steps"])
    refresh, ticket = 0, 0
    events = {}

    def action(kind):
        nonlocal previous
        step = next(steps, None)
        require(step and step["action"] == kind and "error" not in step and
                previous < _ns(step["beginNs"]) < _ns(step["endNs"]), f"{kind} out of order")
        previous = step["endNs"]
        return step

    for number, frame in enumerate(take["frames"], 1):
        name, receipt = frame["name"], frame["receipt"]
        require(name not in events and frame["number"] == frame["frame"] == receipt["frame"] == number
                and frame["gpu"] == receipt and receipt["completion"] > ticket
                and receipt["submitted"] == receipt["presented"] == receipt["readback"] == 1,
                "unrelated or stale presentation")
        ticket = receipt["completion"]
        event = events[name] = dict(frame=frame)
        if frame["refresh"] != refresh:
            refresh += 1
            require(frame["refresh"] == refresh, "unexpected reload")
            event["f5"] = action("F5")
        if frame["mouse"]:
            action(frame["mouse"][0])
        require(previous < _ns(frame["observed"]), "reply out of order")
        previous = frame["observed"]
        if frame["sample"]:
            step = action("capture")
            require(step["file"] == frame["file"] and step["sha256"] == frame["screen"]
                    and step["beginNs"] < _ns(step["observedNs"]) < step["endNs"], "wrong screen sample")
            event["screenNs"] = step["observedNs"]
        event["endNs"] = previous
    require(next(steps, None) is None and previous < _ns(take["endNs"]), "incomplete timing sequence")
    return events


@lru_cache(maxsize=1)
def _projection():
    # Import only the pure CPU conversion. It never creates a Window.
    return run_path(str(HERE.parent / "driver/window.py"))["projected"]


def image(folder, game, frame):
    canvas, divisor = VIEW[game]
    require(frame["sample"] and all(Path(frame[k]).name == frame[k] for k in ("file", "filename")),
            "missing device or desktop sample")
    rgba, ppm = folder / "output" / frame["filename"], folder / frame["file"]
    require(digest(rgba) == frame["sha256"] and digest(ppm) == frame["screen"], "sample changed")
    projected = _projection()(rgba.read_bytes(), canvas, divisor, (0, 0))
    require(projected == ppm.read_bytes(), "visible pixels differ from device readback")
    return projected.split(b"\n", 3)[3]


def hulls(zero, moved, speed):
    # See tests/play/edit/desktop/review.py. Work in screen pixels after checking the projection.
    def cockpit(rgb, x, y):
        return b"".join(rgb[(r * 960 + x - 18)*3:(r * 960 + x + 22)*3] for r in range(y-9, y+9))

    for y, dx in ((126, speed // 2), (270, 20), (414, 20)):
        before = cockpit(zero, 320, y)
        require(cockpit(moved, 320 + dx, y) == before
                and all(cockpit(moved, 320 + dx + offset, y) != before for offset in (-1, 1)),
                "wrong visible ship displacement")


def edges(rgb, width):
    # At logical y=1530 compare both margins with the local background and button interior.
    def pixel(x):
        at = (306 * 216 + x // 5) * 3
        return rgb[at:at+3]

    background, inside = pixel(595), pixel(635)
    require(len(rgb) == 216 * 360 * 3 and background == pixel(1020) != inside == pixel(980)
            and all(pixel(x) == (inside if width == 420 else background) for x in (610, 1010)),
            "wrong visible button edges")


def witness(folder, game, take, refresh, value):
    """Return the qualifying sample only after rechecking its business state, drawing and screen."""
    canvas, divisor = VIEW[game]
    start = take["start"]
    require(take["canvas"] == list(canvas) and start["divisor"] == divisor
            and start["phaseX"] == start["phaseY"] == 0, "unexpected screen projection")
    frames = take["frames"]
    index = refresh["number"] - 1
    require(0 < index < len(frames) and frames[index] is refresh, "unrelated F5")
    old = frames[index - 1]
    require(not refresh["reloadError"] and refresh["session"] != old["session"]
            and refresh["contentRevision"] != old["contentRevision"] and not refresh["elapsed"]
            and refresh["refresh"] == old["refresh"] + 1 and not refresh["edges"], "stale F5")
    zero = image(folder, game, refresh)
    if game == "starport":
        prior = 378 if value == 420 else 420
        button(old, True, prior)
        edges(image(folder, game, old), prior)
        button(refresh, True, value)
        edges(zero, value)
        return refresh
    speeds = (40, 40, value)
    hangar(refresh, speeds, first=True, seconds=0)
    following = frames[index+1:index+6]
    require(len(following) == 5 and all(f["session"] == refresh["session"] and
            f["contentRevision"] == refresh["contentRevision"] and f["refresh"] == refresh["refresh"]
            and f["elapsed"] == 100_000_000 and f["clock"] == refresh["clock"] + i * 100_000_000
            and not f["edges"] and not f["reloadError"] for i, f in enumerate(following, 1)),
            "wrong half-second observation")
    final = following[-1]
    hangar(final, speeds, first=True)
    hulls(zero, image(folder, game, final), value)
    return final


def interval(call, binding, previous, before_f5, reload_event, target):
    require(set(call) == {"binding", "beginNs", "endNs"}, "invalid save marker")
    equal(call["binding"], binding)
    begin, end = _ns(call["beginNs"]), _ns(call["endNs"])
    step, frame = reload_event["f5"], reload_event["frame"]
    start, seen = step["beginNs"], target["screenNs"]
    require(previous < begin < end < before_f5 <= start < step["endNs"] < frame["observed"] < seen,
            "save, F5, receipt or screen out of order")
    qualified = target["frame"]
    return dict(call=call, f5BeginNs=start, f5EndNs=step["endNs"], replyObservedNs=frame["observed"],
                replyFrame=frame["number"], submission=frame["receipt"]["completion"],
                session=frame["session"], content=frame["contentRevision"],
                verifiedFrame=qualified["number"], verifiedSubmission=qualified["receipt"]["completion"],
                verifiedReplyObservedNs=qualified["observed"], devicePin=qualified["sha256"],
                screenPin=qualified["screen"], screenObservedNs=seen,
                logicalElapsedNs=qualified["clock"] - frame["clock"],
                callDurationNs=end-begin, returnToF5Ns=start-end, f5ToReplyNs=frame["observed"]-start,
                f5ToScreenNs=seen-start, returnToScreenNs=seen-end, startToScreenNs=seen-begin)


def summarize(out, report, *, agent):
    """Derive all intervals from raw markers and the already verified capture(s)."""
    source = out / FILE
    calls = read(source)
    require(type(calls) is list and len(calls) == 2, "expected one edit and its inverse")
    game = report["game"]
    require(game in VIEW, "unexpected project")
    values = (80, 40) if game == "starfall" else (420, 378)
    result = {}
    for i, action in enumerate(KINDS):
        if agent:
            stage = ("initial", "edited")[i]
            folder = out / stage
            expected = report["artifacts"][f"{stage}/capture.json"]
            binding = dict(command=stage + "-commit", operation=report["operations"][i])
            name = "reload"
        else:
            folder = out / "window"
            expected = report["capture"]
            name = "timed-" + action
        capture = folder / "capture.json"
        require(digest(capture) == expected, "timing uses another capture")
        take = read(capture)
        events = chronology(take)
        event = events[name]
        frame = event["frame"]
        prior = take["frames"][frame["number"]-2]
        first = events[prior["name"]]["endNs"]
        last = event["f5"]["beginNs"]
        if agent:
            require(prior["name"] == "unchanged", "missing pre-reload observation")
            selected = report["versions"][i]["selected"]["frame"]
            require(selected == prior["number"]-1, "unrelated selection")
            first = events[take["frames"][selected-1]["name"]]["endNs"]
            last = prior["observed"]
        else:
            binding, = [e for e in report["edits"] if e["beforeFrame"] == frame["number"]]
        target = witness(folder, game, take, frame, values[i])
        result[action] = interval(calls[i], binding, first, last, event, events[target["name"]])
    require(result["edit"]["screenObservedNs"] < result["undo"]["call"]["beginNs"],
            "overlapping edit and undo")
    return dict(status="sampled", clock="perf_counter_ns", markersPin=digest(source),
                method="agent-commit" if agent else "write_bytes", humanWaitNs=None,
                physicalPresentationNs=None, samples=result)
