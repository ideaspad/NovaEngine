"""PLCASE-02. Independent Starfall inputs and results from SPEC-012 contracts/game.md."""

import argparse
import itertools
import json


IDENTITY = {"format": "starfall.routes.v1", "game": "starfall", "baseline": "1dcaa0d"}
POINTS = {"LAUNCH": (480, 366), "PAUSE": (902, 45), "RESUME": (480, 366),
          "PLAY_AGAIN": (480, 366), "L": (336, 446), "R": (624, 446)}
BOUNDARIES = ("LRLRLLRL", "LRLRLRRL", "LRLRLRLL", "LRLRLRLR")


def routes():
    return ("".join(row) for row in itertools.product("LR", repeat=8))


def click(action, step):
    x, y = POINTS[action]
    return {"action": action, "step": step, "x": x, "y": y}


def plan(route, pause=False):
    """Step counts completed 10 ms battle ticks. No further inputs after a fatal hit."""
    lanes = "LRLRLRLR" if route == "midpoint" else route
    if len(lanes) != 8 or set(lanes) - {"L", "R"}:
        raise ValueError("expected eight L/R choices or midpoint")
    actions = [click("LAUNCH", 0)]
    crossings = []
    hits = gems = 0
    for wave, lane in enumerate(lanes):
        start = 300 * wave
        actions.append(click(lane, start))
        x = POINTS[lane][0]
        if wave == 0 and route == "midpoint":
            actions.append(click("R", 190))
            x = 480  # 10 of 20 steps through the switch, missing both objects
        elif lane == "LR"[wave % 2]:
            gems += 1
        else:
            hits += 1
        lives = min(3, 4 - hits)
        crossings.append({"step": start + 200, "x": x, "gems": gems,
                          "lives": lives, "shield": hits == 0})
        if not lives:
            break
        if wave == 0 and pause:
            actions.extend([click("PAUSE", 250), {**click("RESUME", 250), "waitMs": 1000}])
    end = 2500 if lives else crossings[-1]["step"]
    actions.append(click("PLAY_AGAIN", end))
    return {
        **IDENTITY, "route": route, "pause": pause, "width": 960, "height": 540, "hz": 100,
        "actions": actions, "crossings": crossings,
        "result": {"step": end, "gems": gems, "lives": lives, "shield": hits == 0,
                   "won": lives > 0 and gems >= 6, "lit": min(gems, 6), "stars": max(gems - 6, 0)},
        "retry": {"step": 0, "x": 336, "gems": 0, "lives": 3, "shield": True, "score": 0},
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--route", default="LRLRLRLR", help="eight L/R choices, or midpoint")
    group.add_argument("--all", action="store_true", help="all 256 stable routes")
    parser.add_argument("--pause", action="store_true", help="pause for 1 second after wave 1")
    args = parser.parse_args()
    try:
        result = [plan(row, args.pause) for row in routes()] if args.all else plan(args.route, args.pause)
    except ValueError as exc:
        parser.error(str(exc))
    print(json.dumps(result, separators=(",", ":")))


if __name__ == "__main__":
    main()
