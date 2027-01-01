"""Independent checks on the Starfall player's visible 960×540 RGB client."""
from math import hypot
from pathlib import Path
import runpy
from struct import iter_unpack

from course import require


# Reuse PLFIRST's P6 envelope, SHA, raster spacing, lit and dim socket tests.
PLFIRST = runpy.run_path(str(Path(__file__).resolve().parents[2] / "acceptance/frames.py"))
Frame = PLFIRST["Frame"]
crystals = PLFIRST["crystals"]
MINT, GOLD = PLFIRST["MINT"], PLFIRST["GOLD"]
OWNED = (131, 247, 187)
BURST = (648, 107, 776, 235)


def hangar(image):
    image.check("launch", (419, 468, 559, 503), (6, 36, 58), 670, 720, (439, 476, 544, 493))
    image.check("button", (365, 443, 595, 530), (95, 244, 212), 12100, 12700)
    # Three liveries. The sprite artwork is asymmetric about the logical centre.
    for y, colour in zip((126, 270, 414), ((230, 253, 255), (249, 227, 164), (209, 186, 255))):
        image.check("parked ship", (220, y-40, 460, y+40), colour, 990, 1110, (314, y-19, 380, y+19))
    return {"launch": True, "ships": 3}


def marker(image):
    # The icon overhangs the track at both ends. Read its full width.
    area, box = image.ink((260, 511, 700, 519), (255, 255, 255))
    require(50 <= area <= 95 and box[2]-box[0] <= 21, "missing or split progress marker")
    return round(((box[0]+box[2]+1)/2 - 274) * 25 / 412, 3)


def flight(image, seconds, status, lane_x=None):
    """Verify lives even in damage frames. Check ship position outside the damage flash."""
    image.check("pause", (876, 19, 928, 71), (169, 255, 242), 290, 350)
    image.check("HUD", (364, 23, 596, 29), MINT, 1392, 1392)
    elapsed = marker(image)
    require(abs(elapsed - seconds) <= .42, f"progress marker {elapsed}, expected near {seconds}")
    for i, left in enumerate((30, 69, 108)):
        heart = (left, 28, left+34, 62)
        on = i < status["lives"]
        image.check("heart", heart, (255, 88, 132), *((490, 575) if on else (0, 0)))
        if not on:
            image.check("spent heart", heart, (72, 25, 56), 490, 575)
    shield = (155, 25, 195, 65)
    image.check("shield", shield, MINT, *((600, 800) if status["shield"] else (0, 0)))
    if not status["shield"]:
        image.check("spent shield", shield, (52, 71, 101), 600, 800)
    crystals(image, status["gems"])
    if lane_x is not None:
        x = lane_x
        ship = (x-34, 410, x+34, 482)
        image.check("ship", ship, (249, 253, 255), 510, 620, (x-13, 415, x+13, 465))
        image.check("wings", ship, (255, 214, 101), 120, 165)
        image.check("other lane", (960-x-34, 410, 960-x+34, 482), (249, 253, 255), 0, 50)
    return dict(markerSeconds=elapsed, shipX=lane_x, **{k: status[k] for k in ("lives", "gems", "shield")})


def result(image, won, gems):
    accent, count, x, right = ((140, 252, 159), 5675, 335, 634) if won else ((255, 102, 136), 6972, 300, 665)
    image.check("result accent", (424, 308, 536, 314), accent, 672, 672)
    image.check("title", (232, 116, 728, 257), (241, 252, 255), count-60, count+60, (x, 137, right, 186))
    image.check("PLAY AGAIN", (405, 342, 575, 389), (6, 36, 58), 973, 1013, (413, 352, 570, 369))
    image.check("hangar return", (360, 454, 600, 456), (98, 255, 240), 480, 480)
    crystals(image, gems)
    return dict(won=won, gems=gems, lit=min(6, gems), bonus=max(0, gems-6))


def badge(image, label, *, pressed=False):
    """Check both the plate colour and the independent glyph ink region."""
    # A defeated route must not show a claim, a receipt or an account action.
    for state, colour in (("CLAIM", GOLD), ("OWNED", OWNED),
                          ("CHECK", (175, 218, 255)), ("DENIED", (255, 152, 171))):
        limits = (9600, 12400) if state == label else (0, 0)
        image.check(state, (652, 330, 862, 402), colour, *limits)
    if label:
        ink = (850, 1150) if label == "CLAIM" else (1180, 1520)
        dy = 3 if pressed else 0
        image.check(label + " letters", (719, 346, 856, 381), (11, 27, 57), *ink,
                    (731, 351 + dy, 840, 374 + dy))
    return label


def badge_state(image):
    area, bounds = image.ink((652, 330, 862, 402), GOLD)
    if not area:
        return badge(image, "OWNED")
    pressed = bounds[1] >= 332
    badge(image, "CLAIM", pressed=pressed)
    return "PRESSED" if pressed else "CLAIM"


def change(before, after):
    """Estimate motion around the known visual origin, away from ship and button animation."""
    active = [hypot(i % 128 + .5 - 64, i // 128 + .5 - 64)
              for i, (a, b) in enumerate(zip(iter_unpack("BBB", before), iter_unpack("BBB", after), strict=True))
              if max(abs(x-y) for x, y in zip(a, b)) > 16]
    return dict(pixels=len(active), maxRadius=round(max(active, default=0), 2))


def feedback(before, samples, reopened):
    """Check the entire sequence. Overlapping sprites cannot be counted here."""
    order = ("CLAIM", "PRESSED", "OWNED")
    prior = "OWNED" if reopened else "CLAIM"
    observed, active = [], []
    owned = expired = None
    for key, seconds, label, crop in samples:
        require(order.index(label) >= order.index(prior), f"badge reverted at {key}")
        prior = label
        span = change(before, crop)
        observed.append(dict(name=key, seconds=seconds, button=label, **span))
        if label == "OWNED" and owned is None:
            owned = seconds
        if reopened or owned is None:
            require(crop == before, f"effect without a new grant at {key}")
            continue
        require(span["pixels"] <= 600 and span["maxRadius"] <= 56, f"unexpected effect at {key}")
        if expired is not None:
            require(crop == before, f"second burst at {key}")
        elif span["pixels"] >= 24:
            if active:
                require(span["maxRadius"] > 8 or active[-1]["maxRadius"] < 14, f"burst reset at {key}")
            active.append(observed[-1])
        elif active and crop == before:
            expired = seconds
    require(owned is not None and owned <= .75, "missing or late visible receipt")
    if not reopened:
        require(len(active) >= 2 and active[0]["seconds"] <= owned + .12, "missing burst after receipt")
        require(max(row["maxRadius"] for row in active) > active[0]["maxRadius"] + 3, "stationary burst")
        require(expired is not None and expired <= owned + .70, "feedback did not expire")
    return dict(feedback=observed, ownedAfterSeconds=owned, expiredAfterSeconds=expired)
