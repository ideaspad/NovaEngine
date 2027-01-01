"""Export action-only operator cards from the independent, sealed PLAY A oracle."""
import argparse
import hashlib
import json
from pathlib import Path


PIN = "b83f9ed7468ce2911cfcda9c8b31514e6efcff846ed0cb1d7194ffee1b75027e"


def load_oracle(path):
    data = path.read_bytes()
    if hashlib.sha256(data).hexdigest() != PIN:
        raise ValueError("wrong oracle digest")
    return json.loads(data)


def flight(plan):
    # The new entry originates in the hangar, not the PLCASE title. Resolve
    # named controls on the displayed panel. Never infer hits from the label.
    yield {"tap": "Launch"}
    for row in plan["actions"][1:-1]:
        if "waitMs" in row:
            yield {"waitMs": row["waitMs"]}
        yield {"atBattleStep": row["step"], "tap": [row["x"], row["y"]]}
    yield {"waitFor": "result-panel"}
    if plan["result"]["won"]:
        yield {"tap": "Claim"}
        yield {"waitMs": 501}
    yield {"tap": "PlayAgain"}


def port(card, reverse):
    # The descent switch and relaunch belong to one continuous session.
    left, right = card["left"], card["right"]
    yield {"tap": left}
    yield {"tap": right}
    for _ in range(5):
        yield {"waitMs": 100}
    yield {"tap": left}
    yield {"tap": right}
    for _ in range(4):
        yield {"waitMs": 100}
    yield {"tap": right if reverse else left}
    yield {"waitMs": 100}
    if not reverse:
        yield {"tap": right}
        yield {"waitMs": 100}


def cards(oracle):
    fall = oracle["starfall"]
    plans = [fall["plans"][key] for key in fall["required"]] + [fall["pauseReference"]]
    for plan in plans:
        yield {"game": "Starfall", "viewport": [plan["width"], plan["height"]],
               "steps": list(flight(plan))}
    for card in oracle["starport"]["reference"]["cards"]:
        for reverse in (False, True):
            yield {"game": "Starport", "viewport": card["viewport"], "steps": list(port(card, reverse))}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("oracle", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    data = (json.dumps(list(cards(load_oracle(args.oracle))), separators=(",", ":"),
                       allow_nan=False, sort_keys=True) + "\n").encode("utf-8")
    with args.output.open("xb") as stream:
        stream.write(data)
    print(hashlib.sha256(data).hexdigest(), str(args.output))
