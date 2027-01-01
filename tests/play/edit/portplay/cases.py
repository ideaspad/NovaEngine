"""PLEDIT-02/04 input cards and independent CPU draw/route checks."""
from fractions import Fraction
import hashlib
import math
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "acceptance"))
from starport.routes import LABELS, SIZES, STEP, card


def scenarios():
    events, checks = [], []
    for width, height in SIZES:
        buttons = card(width, height)
        left, right = buttons["left"], buttons["right"]
        scale = min(Fraction(width, 1080), Fraction(height, 1800))
        extra = [math.floor(Fraction(3 * width, 4) + 200 * scale + Fraction(1, 2)), left[1]]

        def start(name, project="widen", other=False):
            nonlocal session, lang, progress, active, elapsed, independent
            session = f"{width}x{height}/{name}"
            lang, progress, elapsed, independent = "en", 0, 0, other
            active = project
            add("initial", load=project)

        def add(step, edge="idle", point=(0, 0), *, load=None, receipt="accept",
                click=0, held=0, consumed=False, language=None, travel=None):
            # Independent 100 ms checkpoints from PLCASE-02. Positive means
            # climbing or aloft, negative means descending after a LAND release.
            nonlocal active, lang, progress, elapsed
            if receipt == "reopen":
                lang, progress, elapsed = "en", 0, 0
            dt = STEP if travel is not None else 0
            elapsed += dt
            lang = language or lang
            if travel is not None:
                progress = travel
            candidate = load or active
            if receipt in ("accept", "reopen"):
                active = candidate
            events.append(dict(session=session, step=step, width=width, height=height, edge=edge,
                               x=point[0], y=point[1], dtNs=dt, load=load, receipt=receipt, independent=independent))
            checks.append(dict(lang=lang, progress=progress, elapsed=elapsed, active=active, candidate=candidate,
                               clicked=click, holding=held, consumed=consumed or bool(held or click)))

        def tap(name, point, button=0, **after):
            add(name + "-down", "down", point, held=button)
            add(name + "-up", "up", point, click=button, **after)

        session = lang = active = ""
        elapsed = progress = 0
        independent = False
        for state in ("shared", "split", "widen", "restore"):
            start(state, state)
            tap("english-edge", extra)
            tap("switch-zh", left, 1, language="zh")
            if state == "widen":
                tap("edge", extra, 2, travel=6)
                for k in (12, 18, 24, 25):
                    add(f"rise-{k}", travel=k)
                tap("air-zh-edge", extra)
                tap("air-en", left, 1, language="en")
                tap("air-en-edge", extra)
                tap("land", right, 2, travel=-19)
                tap("descent-zh", left, 1, language="zh")
                tap("descent-edge", extra)
                for k in (-13, -7, -1, 0):
                    add(f"descent-{k}", travel=k)
                tap("landed-edge", extra, 2, travel=6)
            else:
                tap("edge", extra)
                tap("center", right, 2, travel=6)

        start("independent", other=True)
        tap("switch-zh", left, 1, language="zh")
        tap("other-edge", extra)
        tap("other-center", right, 2, travel=6)

        if (width, height) != (1080, 1800):
            continue

        for x, hit in ((599, False), (600, True), (1019, True), (1020, False)):
            start(f"boundary-{x}")
            tap("switch-zh", left, 1, language="zh")
            if hit:
                tap("boundary", (x, 1530), 2, travel=6)
            else:
                tap("boundary", (x, 1530))
                tap("switch-en", left, 1, language="en")

        for mode in ("focus-loss", "rebind", "reopen"):
            start(mode)
            tap("switch-zh", left, 1, language="zh")
            add("press", "down", right, held=2)
            if mode == "focus-loss":
                add("lost-capture")
            elif mode == "rebind":
                # Same bounds, same pointer still captured. Only the binding changes.
                add("new-instance", "held", load="widen")
            else:
                add("fresh-port", load="widen", receipt="reopen")
            add("stale-release", "up", right, consumed=mode == "rebind")
            if mode == "reopen":
                tap("new-switch-zh", left, 1, language="zh")
            tap("fresh-edge", extra, 2, travel=6)

        start("restore-held")
        tap("switch-zh", left, 1, language="zh")
        add("press", "down", extra, held=2)
        add("undo", "held", load="restore")
        add("stale-release", "up", extra, consumed=True)
        tap("restored", extra)

        start("moved", "moved")
        tap("switch-zh", left, 1, language="zh")
        tap("edge", extra)
        tap("last-included", [1009, 1530], 2, travel=6)

        for failure in ("fail-submit", "fail-present"):
            start(failure, "split")
            tap("switch-zh", left, 1, language="zh")
            add("reject", load="widen", receipt=failure)
            tap("old-edge", extra)
            add("publish", load="widen")
            tap("fresh-edge", extra, 2, travel=6)
    return events, checks


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def close(actual, expected):
    return math.isclose(actual, expected, rel_tol=0, abs_tol=.01)


def check_frame(sample, event, check, reports, pins):
    require(sample["input"] == event, "input mismatch")
    require(sample["submitted"] is (event["receipt"] != "fail-submit"), "submission")
    require(sample["presented"] is (event["receipt"] in ("accept", "reopen")), "presentation")
    for name in ("clicked", "holding", "consumed"):
        require(sample[name] == check[name] and type(sample[name]) is type(check[name]), name)
    for key, name in (("revision", "active"), ("candidate", "candidate")):
        require(sample[key] == pins[check[name]], key)
    report = reports[check["candidate"]]
    entries = sample["entries"]
    require({key: v["placement"] for key, v in entries.items()} == report["routes"], "placement identity")
    for key, value in entries.items():
        origin = report if key == "1" else reports["shared"]
        require(value["state"] == int(key) and value["width"] == origin["width"], "field value")
        require(all(value[k] == origin["source"][k] for k in ("layer", "file", "path")), "field source")
    lang, travel = check["lang"], check["progress"]
    role = "2" if event["independent"] else "1" if lang == "zh" and not travel and not report["shared"] else "0"
    require(sample["drawn"] == entries[role], "wrong button binding")
    sprites = sample["sprites"]
    require(8 <= len(sprites) <= 56 and [s["tag"] for s in sprites[-5:]] == [5, 4, 7, 9, 11], "draw order")
    require([s["slot"] for s in sprites[-3:]] == LABELS[lang, travel > 0][3], "title, language or action")
    width, height = event["width"], event["height"]
    scale = min(width / 1080, height / 1800)
    flame, ship, _, left, right = sprites[-5:]
    for sprite, cx, design in ((left, .25, 378), (right, .75, entries[role]["width"])):
        require(close(sprite["w"], design * scale) and close(sprite["h"], 152 * scale)
                and close(sprite["x"] + sprite["w"] / 2, cx * width)
                and close(sprite["y"] + sprite["h"] / 2, .85 * height)
                and sprite["alpha"] == 255, "button geometry")
    k = abs(travel)
    y = height * (.51 - .2 * (75 - 2 * k) * k * k / 25**3) + 6 * scale * math.sin(3 * check["elapsed"] / 1e9)
    require(close(ship["y"] + ship["h"] / 2, y) and close(flame["y"], y + 111 * scale), "flight position")
    particles = sprites[3:-5]
    require(bool(particles) == bool(travel) and all(p["slot"] == 6 for p in particles), "exhaust")
    if travel < 0:
        require(all(p["alpha"] < 255 for p in particles), "new exhaust while landing")


def preview_revision(report):
    """Independent PreviewSnapshot digest from the editor's verified read set."""
    value = hashlib.sha256()
    files = report["source"]["readSet"]
    for name in sorted(files, key=lambda s: s.encode("utf-16be")):
        value.update(name.encode("utf-8") + b"\0" + bytes.fromhex(files[name]))
    return value.hexdigest()


def verify(recording, events, checks, reports, pins=None):
    require(len(recording) == len(events) == len(checks), "incomplete trace")
    if pins is None:
        pins = {name: preview_revision(report) for name, report in reports.items()}
    require(len({pins[k] for k in ("shared", "split", "widen", "moved")}) == 4, "stale snapshot")
    require(pins["split"] == pins["restore"], "did not restore inherited snapshot")
    visible = {}
    highlights = []
    for index, (sample, event, check) in enumerate(zip(recording, events, checks, strict=True), 1):
        session = event["session"]
        before = visible.get(session)
        try:
            check_frame(sample, event, check, reports, pins)
            if event["receipt"] in ("accept", "reopen"):
                visible[session] = sample["sprites"][-1]
            require(sample["visible"] == visible[session], "unacknowledged geometry")
        except (KeyError, ValueError, TypeError, IndexError) as error:
            raise ValueError(f"Frame {index} {session} {event['step']}: {error}") from error
        if event["step"] in ("edge-up", "boundary-up", "stale-release", "old-edge-up", "fresh-edge-up"):
            highlights.append(dict(session=session, step=event["step"], point=[event["x"], event["y"]],
                                   bounds=[before["x"], before["x"] + before["w"]], clicked=sample["clicked"],
                                   slot=sample["visible"]["slot"]))
    return dict(framesPerProfile=len(events), sessions=len(visible), sizes=len(SIZES), highlights=highlights)
