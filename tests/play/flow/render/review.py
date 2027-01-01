"""Recheck pinned adapter evidence offline without loading native code or opening a window."""
from __future__ import annotations

import argparse
import json
from hashlib import sha256
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from verify import digest, require
from gpu import GAMES, PROFILES, SIDE, TILE, canvas


def review(path, pin):
    require(digest(path) == pin, "unexpected summary")
    report = json.loads(path.read_bytes())
    require(report["source"] == digest(HERE / "gpu.py") and report["ok"] is True, "unknown harness")
    windows = frames = pairs = 0
    for game in GAMES:
        comparison = {}
        for profile in PROFILES:
            preview = profile == "preview"
            folder = path.parent / f"{game}-{profile}"
            observed = folder / "observed.json"
            require(report["checks"][folder.name] == digest(observed), "unknown observations")
            record = json.loads(observed.read_bytes())
            require(record["project"] == game and record["profile"] == profile, "wrong game/profile")
            windows += 1
            names = ["all", "max", *(["retained", "variant"] if preview else []), "restored"]
            require([item["name"] for item in record["frames"]] == names, "incomplete frame sequence")
            previous = 0
            device = None
            decoded = {}
            for i, item in enumerate(record["frames"], 1):
                name = item["name"]
                count = 128 if name == "max" else 16
                rc = item["receipt"]
                current = rc["device"], rc["epoch"]
                device = device or current
                require(current == device and all(device) and rc["vendor"] not in (0, 0x1414) and rc["adapter"] and
                        [rc["vendor"], rc["adapter"]] == report["hardware"] and rc["completion"] > previous and
                        rc["frame"] == i and rc["records"] == count and rc["drawCalls"] > 0 and
                        rc["submitted"] == rc["readback"] == rc["presented"] == 1 and
                        item["rows"] == sha256(canvas(count)).hexdigest(), "wrong device or submission")
                previous = rc["completion"]
                image = (folder / (name + ".rgba")).read_bytes()
                visible = (folder / (name + ".ppm")).read_bytes()
                require(sha256(image).hexdigest() == item["rgba"] and sha256(visible).hexdigest() == item["visible"] and
                        len(image) == SIDE * SIDE * 4, "invalid image")
                rgb = bytearray(SIDE * SIDE * 3)
                for channel in range(3):
                    rgb[channel::3] = image[channel::4]
                require(visible == f"P6\n{SIDE} {SIDE}\n255\n".encode("ascii") + rgb, "different client")
                decoded[name] = image
                frames += 1
                if name in ("all", "max", "restored"):
                    if preview:
                        comparison[name] = image
                    else:
                        require(image == comparison[name], "profile mismatch")
                        pairs += 1
            require(decoded["all"] == decoded["restored"] != decoded["max"], "not restored")
            if preview:
                require(decoded["retained"] == decoded["all"] and
                        [u["status"] for u in record["uploads"]] == [2704, 0, 2704, 0, 0], "reload mismatch")
                changed = 0
                for j in range(SIDE * SIDE):
                    if decoded["variant"][4 * j:4 * j + 4] != decoded["all"][4 * j:4 * j + 4]:
                        require(j // SIDE // TILE * 4 + j % SIDE // TILE == record["slot"], "other slot changed")
                        changed += 1
                require(changed == record["differentPixels"] and changed > 0, "wrong changed area")
            else:
                require(600 <= record["badMount"] < 700 and not record["uploads"], "wrong mount result")
    require((windows, frames, pairs) == (report["windows"], report["frames"], report["matchingPairs"]),
            "totals mismatch")
    return dict(ok=True, windows=windows, frames=frames, pairs=pairs, observedPixels=frames * SIDE * SIDE)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("summary", type=Path)
    parser.add_argument("--pin", required=True)
    args = parser.parse_args()
    print(json.dumps(review(args.summary, args.pin)))
