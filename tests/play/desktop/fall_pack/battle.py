"""Use the original sealed routes and real-time player input, including the 25-second flight."""
from pathlib import Path, PureWindowsPath
import sys
from time import monotonic

import accounts
from accounts import require


FLOW = Path(__file__).resolve().parents[2] / "flow"
sys.path.insert(0, str(FLOW / "player_fall"))
try:
    from course import BURST_SAMPLES, PINS, SIZE, itinerary, load_cards
    import pixels
    from review import pin, read, timeline, verify_capture
finally:
    sys.path.pop(0)


def opening(gems, prior):
    if gems == 5:
        return None
    return "OWNED" if prior and prior[-1]["state"] == "claimed" else "CLAIM"


def collect(app, work, local, card, gems, prior, business, stage=None):
    """Drive only the foreground window. No test flags or direct writes to game state."""
    sys.path.insert(0, str(FLOW / "player"))
    try:
        from player_window import Window
    finally:
        sys.path.pop(0)

    times, books = {}, {}
    with Window(app, work, SIZE, local=local, expected_business=business) as window:
        require(window.divisor == 1 and window.size == SIZE, "expected a 960x540 client")
        window.wait(.65)
        for event in itinerary(card):
            if event.after:
                window.until(event.deadline(times))
                event.check_time(times, monotonic())
            name = event.name
            if event.point is not None:
                times[name] = window.tap(name, event.point)
                event.check_time(times, times[name])
                continue
            image = window.read(name)
            event.check_time(times, image.time)
            times[name] = image.time
            if name == "hangar":
                pixels.hangar(image)
                books["initial"] = accounts.take(window.save_root, work, "initial")
                if stage:
                    stage(window.save_root)
                    window.minimize(.5)
                    window.scope()
            if name in ("lost", "won"):
                pixels.result(image, name == "won", gems)
                pixels.badge(image, opening(gems, prior))
                books["before"] = accounts.take(window.save_root, work, "before")
            # "owned" is the original card's observation slot, not an assumed award.
            if name in ("lost", "owned"):
                books["after"] = accounts.take(window.save_root, work, "after")
            if name == "retry":
                books["retry"] = accounts.take(window.save_root, work, "retry")
    return books


def denied_state(image):
    """The longer DENIED string has different ink bounds from CLAIM and OWNED."""
    box = (652, 330, 862, 402)
    red = (255, 152, 171)
    if not image.ink(box, red)[0]:
        return pixels.badge_state(image)
    image.check("refusal plate", box, red, 9600, 12400)
    for color in (pixels.GOLD, pixels.OWNED, (175, 218, 255)):
        image.check("mixed badge", box, color, 0, 0)
    ink = (11, 27, 57)
    image.check("DENIED", (716, 346, 856, 381), ink, 1300, 1560, (719, 351, 851, 374))
    # At the centre line, read left, middle and right strokes. The same
    # four glyphs can be measured on the sealed A player's CLAIM and OWNED.
    strokes = {"D": (1, 0, 1), "E": (1, 1, 0), "N": (1, 1, 1), "I": (0, 1, 0)}
    for x, letter in zip(range(719, 852, 23), "DENIED", strict=True):
        limits = (166, 186) if letter == "I" else (220, 302)
        image.check(letter, (x-1, 351, x+20, 375), ink, *limits)
        centre = tuple(image.ink((x+d, 363, x+d+1, 364), ink)[0] for d in (2, 9, 16))
        require(centre == strokes[letter], f"wrong DENIED letter at x={x}")
    return "DENIED"


def refusal(before, sequence):
    samples, when = [], None
    states = ("CLAIM", "PRESSED", "DENIED")
    previous = 0
    for name, seconds, state, crop in sequence:
        require(state in states and states.index(state) >= previous, f"unconfirmed refusal at {name}")
        previous = states.index(state)
        require(before == crop, f"unearned burst at {name}")
        if state == "DENIED" and when is None:
            when = seconds
        samples.append(dict(name=name, seconds=seconds, button=state))
    require(when is not None and when <= .75, "missing or late refusal")
    return dict(feedback=samples, deniedAfterSeconds=when)


def inspect_images(work, frames, taps, plan, version, prior):
    """Read the flight HUD, result, button and feedback separately from the account."""
    def image(name):
        return pixels.Frame(work, frames[name], SIZE)

    hangar = pixels.hangar(image("hangar"))
    reset = plan["retry"]
    entry = pixels.flight(image("entry"), .12, reset, reset["x"])
    waves, previous = [], reset
    require(len(plan["crossings"]) == 8 and not plan["pause"], "unexpected flight plan")
    for index, cross in enumerate(plan["crossings"], 1):
        lane = pixels.flight(image(f"steered-{index}"), cross["step"]/100 - 1.2, previous, cross["x"])
        result = pixels.flight(image(f"crossed-{index}"), cross["step"]/100 + .32, cross)
        waves.append(dict(selected=lane, crossed=result))
        previous = cross
    final = pixels.flight(image("final-hud"), 24.72, previous, previous["x"])
    gems = plan["result"]["gems"]
    won = gems >= 6
    require(plan["result"]["won"] is won and previous["gems"] == gems, "changed win rule or route")
    name = "won" if won else "lost"
    panel = image(name)
    outcome = pixels.result(panel, won, gems)
    outcome["seconds"] = round(frames[name]["time"] - taps["launch"]["up"], 3)
    require(24.28 <= final["markerSeconds"] <= 25 and 25 <= outcome["seconds"] <= 26,
            "changed battle duration")
    button = opening(gems, prior)
    outcome["before"] = pixels.badge(panel, button)
    outcome["after"] = None
    if won:
        deny = version == "B" and gems < 8 and button == "CLAIM"

        def samples():
            for key in [key for key, _ in BURST_SAMPLES] + ["owned"]:
                frame = image(key)
                seconds = round(frames[key]["time"] - taps["claim"]["up"], 4)
                label = denied_state(frame) if deny else pixels.badge_state(frame)
                yield key, seconds, label, frame.crop(*pixels.BURST)

        base = panel.crop(*pixels.BURST)
        if deny:
            outcome.update(refusal(base, samples()))
        else:
            outcome.update(pixels.feedback(base, samples(), button == "OWNED"))
        outcome["after"] = outcome["feedback"][-1]["button"]
    retry = pixels.flight(image("retry"), .75, reset, reset["x"])
    return dict(hangar=hangar, entry=entry, route=plan["route"], waves=waves,
                finalHud=final, outcome=outcome, retry=retry)


def replay(work, card, plan, inputs, business, prior, app=None, *, staged=False):
    envelope = verify_capture(work, app, expected_business=business)
    trace = read(work / "capture.json")
    require(trace["divisor"] == 1 and tuple(trace["size"]) == SIZE
            and PureWindowsPath(trace["argv"][0]).name == "Starfall.exe", "unexpected player window")
    require(trace["exePin"] == inputs["exePin"] and trace["manifestPin"] == inputs["A"]["manifestPin"]
            and trace["modulePin"] == inputs["A"]["modulePin"], "installed A has changed")
    resumed = {}
    if staged:
        around = trace["steps"]
        away, back = around[1:3]
        require((away["op"], away["name"], back["op"], back["name"])
                == ("minimize", "minimize-1", "restore", "restore-1")
                and back["start"] - away["time"] >= .49, "invalid A suspension")
        resumed = dict(suspendTime=away["start"], restoreTime=back["time"])
        # verify_capture has already checked focus, pointer state and all original timestamps.
        # Match the remaining input edges and frames to the sealed flight card, unchanged.
        trace = dict(trace, steps=around[:1] + around[3:])
    frames, taps = timeline(trace, card, False)
    require(len(frames) == envelope["frames"] and len(taps)*2 == envelope["edges"], "incomplete capture")
    game = inspect_images(work, frames, taps, plan, business[0], prior)
    books = read(work / "reads.json")
    requests = accounts.audit(work, books, frames, taps, trace["observations"][-1]["start"],
                              prior, game["outcome"]["gems"], business[0])
    return dict(version=business[0], capturePin=envelope["pin"], healthPin=pin(work / "health.json"),
                readsPin=pin(work / "reads.json"), pid=trace["pid"], local=trace["local"],
                app=trace["app"], cwd=trace["cwd"], start=trace["start"], end=trace["end"],
                hangarTime=frames["hangar"]["buffered"],
                launchTime=taps["launch"]["down"], frames=len(frames), edges=envelope["edges"],
                before=prior, after=requests, **resumed, **game)
