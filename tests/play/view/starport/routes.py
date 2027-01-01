"""Player operations and independently specified outcomes for TEST-012-07."""
from fractions import Fraction
import math


SIZES = ((1080, 1800), (1080, 2400), (720, 1600), (768, 1024), (393, 853))
STEP = 100_000_000


def scenarios(*, recovery=False):
    events, expected = [], []
    for w, h in SIZES:
        scale = min(Fraction(w, 1080), Fraction(h, 1800))
        left, right = Fraction(w, 4), Fraction(3 * w, 4)
        y = (17 * h + 10) // 20
        edge = math.floor(right + 200 * scale + Fraction(1, 2))
        end = math.ceil(right + 210 * scale)
        language, flight = round(left), round(right)
        for skin in ("Default", "Custom"):
            session, shown = "", ""
            chinese = launched = other = overlap = wrong = False
            height = time = 0

            def add(step, x=0, *, pointer="idle", click=0, hold=0, load=None,
                    receipt="accept", op="frame", dt=0, enabled=True, alternate=False, resized=False):
                nonlocal shown, chinese, launched, height, time
                event = dict(session=session, step=step, width=w, height=h - int(resized), skin=skin,
                             overlap=overlap, wrongOrder=wrong, alternateTitle=alternate,
                             independent=other, enabled=enabled, edge=pointer, x=x, y=y, dtNs=dt,
                             load=load, operation=op, receipt=receipt)
                if op == "reopen":
                    chinese = launched = False
                    height = time = 0
                if click == 1:
                    chinese = not chinese
                if click == 2:
                    launched = not launched
                advance = 0 if op == "resume" else min(dt, 125_000_000)
                time += advance
                height = min(1, max(0, height + (1 if launched else -1) * advance * 2.4e-9))
                data = load or shown
                if receipt == "accept":
                    shown = data
                role = 2 if other else int(data != "shared" and chinese and not launched and height == 0)
                width = 420 if data == "widen" and role == 1 else 378
                events.append(event)
                expected.append(dict(chinese=chinese, launched=launched, height=height, time=time * 1e-9,
                                     clicked=click, holding=hold, state=role, width=width, source=data))

            def start(case, project="widen", *, independent=False, stacked=False, bad=False, receipt="accept"):
                nonlocal session, shown, other, overlap, wrong, chinese, launched, height, time
                session = f"{w}x{h}/{skin}/{case}"
                other, overlap, wrong = independent, stacked, bad
                chinese = launched = False
                height = time = 0
                shown = project
                add("initial", load=project, receipt=receipt)

            def tap(step, x, action=0, dt=0):
                add(step + "/down", x, pointer="down", hold=action)
                add(step + "/up", x, pointer="up", click=action, dt=dt)

            if recovery:
                # Start each intervention in a separate, widened Chinese ground view.
                start("language-after-miss")
                tap("language", language, 1)
                tap("outside", end)
                tap("back-to-english", language, 1)
                tap("english-edge", edge)
                for case in ("blur", "rebind", "reopen"):
                    start("recover-" + case)
                    tap("language", language, 1)
                    add("press", edge, pointer="down", hold=2)
                    if case == "blur":
                        add("blur-up", edge, pointer="up", op="blur")
                    else:
                        add(case, edge, pointer="held", load="widen",
                            op="reopen" if case == "reopen" else "frame")
                        # Centre is inside both the old and new button. A miss at
                        # the narrower post-reopen edge cannot prove cancellation.
                        add(case + "-up", flight, pointer="up")
                        if case == "reopen":
                            tap("language-again", language, 1)
                    tap("fresh-press", edge, 2, STEP)
                    add("late-release", edge, pointer="up")
                    add("duplicate-release", flight, pointer="up")
                # A first failure has no old binding. Retry without loading again.
                for failure in ("fail-submit", "fail-present"):
                    start("cold-" + failure, receipt=failure)
                    add("before-confirmation", flight, pointer="tap", receipt=failure)
                    add("first-confirmation", flight, pointer="down")
                    add("unseen-up", flight, pointer="up")
                    tap("recovered", flight, 2, STEP)
                continue

            start("resize-source", "shared")
            tap("language", language, 1)
            tap("before", edge)
            for failure in ("fail-submit", "fail-present"):
                add(failure, edge, load="widen", receipt=failure)
                tap(failure + "-old", edge)
            add("publish", edge, load="widen")
            tap("outside", end)
            tap("widened", edge, 2, STEP)
            tap("air-edge", edge)
            tap("air-language", language, 1, STEP)
            for n in range(3):
                add(f"climb-{n}", dt=STEP)
            tap("land", flight, 2, STEP)
            tap("descending-language", language, 1, STEP)
            tap("descending-edge", edge)
            for n in range(3):
                add(f"descend-{n}", dt=STEP)
            add("restore", edge, load="restore")
            tap("restored-edge", edge)
            tap("restored-center", flight, 2)

            start("independent", independent=True)
            tap("language", language, 1)
            tap("untouched", edge)

            start("held")
            add("down", flight, pointer="down", hold=2)
            add("blur-up", flight, pointer="up", op="blur")
            add("press-before-disable", flight, pointer="down", hold=2)
            add("disable-up", flight, pointer="up", enabled=False)
            add("disabled", flight, pointer="tap", enabled=False)
            add("enable", flight)
            add("unpositioned", flight, pointer="missing")
            add("drag", flight, pointer="down", hold=2)
            add("drag-across", language, pointer="up")
            add("lost-down", flight, pointer="down", hold=2)
            add("lost", flight)
            add("lost-up", flight, pointer="up")
            add("resize-down", flight, pointer="down", hold=2)
            add("resize-up", flight, pointer="up", resized=True)
            add("resize-back", flight)
            add("rebind-down", flight, pointer="down", hold=2)
            add("rebind", flight, pointer="held", load="split")
            add("rebind-up", flight, pointer="up")
            add("reload-down", flight, pointer="down", hold=2)
            add("reload", flight, pointer="held", load="split")
            add("reload-up", flight, pointer="up")
            add("suspend-down", flight, pointer="down", hold=2)
            add("resume", flight, pointer="held", op="resume", dt=5_000_000_000)
            add("resume-up", flight, pointer="up")
            add("reopen-down", flight, pointer="down", hold=2)
            add("reopen", flight, pointer="held", op="reopen", load="split")
            add("reopen-up", flight, pointer="up")
            add("valid-down", flight, pointer="down", hold=2)
            add("failed-rebind", flight, pointer="held", load="widen", receipt="fail-present", hold=2)
            add("still-held", flight, pointer="held", hold=2)
            add("valid-up", flight, pointer="up", click=2, dt=STEP)
            add("duplicate-release", flight, pointer="up")
            add("lost-display", flight, pointer="tap", click=2, receipt="fail-present")
            add("unavailable", flight, pointer="tap")
            tap("recovered", flight, 2)

            for stacked in (False, True):
                for bad in (False, True):
                    case = ("overlap" if stacked else "normal") + ("-bad" if bad else "-good")
                    start(case, "shared", stacked=stacked, bad=bad)
                    # Fixed clock, fixed right texture, same dimensions for both left titles.
                    probe = round(left + 49 * scale)
                    add("original-title", probe)
                    add("alternate-title", probe, alternate=True)
                    add("original-again", probe)
                    if not bad:
                        rc = left + 210 * scale if stacked else right
                        tap("launch-glyph", round(rc - 41 * scale), 2)
                        tap("language-glyph", round(left - 41 * scale), 1)
                        tap("land-glyph", round(rc + 53 * scale), 2)
            if (w, h) == (1080, 1800):
                for x, action in [(599, 0), (600, 2), (1019, 2), (1020, 0)]:
                    start(f"boundary-{x}")
                    tap("language", language, 1)
                    tap("sample", x, action)
    return events, expected
