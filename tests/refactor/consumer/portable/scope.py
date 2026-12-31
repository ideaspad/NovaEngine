"""Check the first StarlightShop image in two independently pinned Play recordings."""
import argparse
from hashlib import sha256
import importlib.util
import json
from pathlib import Path
import re
import stat
import struct
import sys
import uuid


def module(path):
    spec = importlib.util.spec_from_file_location(path.stem, path)
    result = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(result)
    return result


HERE = Path(__file__).resolve().parent
run = module(HERE.parent / "run.py")
compare_rgba = module(run.ROOT / "tools/qa_cli/preview_regions.py").compare_rgba
require = run.require
REGIONS = {"sword": (640, 136, 760, 236), "gem": (664, 254, 696, 286)}
SCOPES = {"sword": ("sword",), "sword-and-gem": ("sword", "gem")}
TYPE = "d100000000000001"
ZERO = dict(requests=0, grants=0, bursts=0)


def read(path, limit):
    meta = path.lstat()
    require(stat.S_ISREG(meta.st_mode) and not getattr(meta, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
            and 0 < meta.st_size <= limit, f"invalid {path.name}")
    with path.open("rb") as stream:
        return stream.read(limit + 1)


def card(item, side):
    require(type(item) is dict and type(item["layers"]) is list, "invalid card declaration")
    placements = [side, "4"]
    base = dict(typeGuid=TYPE, stableId="2", layer="default", file="catalog:" + run.TYPES,
                path=f"/types/{TYPE}/fields/2/defaultText", value=1, runtime=1, target=None,
                chain=["c300000000000021", "c300000000000022", "c300000000000023"], placements=placements)
    layers = [base]
    amount = 1
    if side == "17" and len(item["layers"]) == 2:
        value, amount = item["layers"][1]["value"], item["opacity"]
        require(all(type(v) in (float, int) and 0 <= v <= 1 for v in (value, amount))
                and struct.pack("<f", value) == struct.pack("<f", amount), "inconsistent opacity")
        layers.append(dict(base, layer="placement", file="assets/scene.json",
                           path="/children/1/overrides/0/value", value=value, runtime=amount))
    identity = {key: item[key] for key in ("instance", "componentInstance")}
    require(all(type(n) is int and n > 0 for n in identity.values()), "invalid card identity")
    expected = dict(identity, placements=placements, node="9", component="11", typeGuid=TYPE,
                    fieldId="2", field="opacity", opacity=amount, layers=layers)
    require(run.encode(item) == run.encode(expected), f"unexpected {side}/4 binding")
    return identity


def replay_shape(doc):
    require(set(doc) == {"schema", "pid", "session", "width", "height", "inputs", "frames"}
            and run.matching(doc, schema=1, width=960, height=540)
            and type(doc["pid"]) is int and doc["pid"] > 0, "unexpected Play recording")
    session = doc["session"]
    require(isinstance(session, str) and str(uuid.UUID(session)) == session and uuid.UUID(session).int,
            "invalid session")
    actions = [(512, 704, 262), (513, 704, 262), (514, 420, 200)]
    for key in (49, 50, 51):
        actions.extend(((256, key, 0), (513, 704, 262), (514, 704, 262)))
    actions.extend(((256, 82, 0), (256, 116, 0)))
    expected = [dict(message=m, serial=i, injected=1, x=0 if m == 256 else x, y=y, key=x if m == 256 else 0)
                for i, (m, x, y) in enumerate(actions, 1)]
    require(run.encode(doc["inputs"]) == run.encode(expected), "unexpected Play inputs")
    frames = doc["frames"]
    require(type(frames) is list and len(frames) == len(run.PLAY_FRAMES), "incomplete Play frame list")
    keys = {"name", "file", "receipt", "mode", "hover", "pressed", "live", "feedback", *ZERO,
            "game", "revision", "inputCount", "sha256"}
    for row, name, count in zip(frames, run.PLAY_FRAMES, (0, 1, 2, 3, 6, 9, 12, 12, 13, 14), strict=True):
        require(type(row) is dict and set(row) == keys and
                run.matching(row, name=name, file=name + ".rgba", inputCount=count),
                "unexpected Play frame order")
    return frames[0]


def initial(folder, pin):
    manifest = read(Path(folder) / "play.json", 1 << 20)
    require(sha256(manifest).hexdigest() == pin.lower(), "wrong play.json SHA-256")
    doc = run.decode(manifest)
    row = replay_shape(doc)
    image = read(Path(folder) / "initial.rgba", 960 * 540 * 4)
    require(len(image) == 960 * 540 * 4 and sha256(image).hexdigest() == row["sha256"],
            "invalid initial.rgba bytes or SHA-256")
    require(re.fullmatch("[0-9a-f]{64}", row["revision"]) and
            run.matching(row, mode=3, hover=0, pressed=0, live=0, feedback="", **ZERO), "invalid initial state")
    game = row["game"]
    require(type(game) is dict and set(game) == {"world", "scene", "left", "right", *ZERO} and run.matching(game, **ZERO)
            and all(type(game[k]) is int and game[k] > 0 for k in ("world", "scene")), "invalid initial game")
    left, right = card(game["left"], "16"), card(game["right"], "17")
    require(left["instance"] != right["instance"], "duplicate card instance")
    receipt = row["receipt"]
    require(type(receipt) is dict and
            set(receipt) == {"frame", "device", "epoch", "completion", "mount", "texture", "vendor", "adapter",
                             "records", "drawCalls", "submitted", "readback", "presented", "status", "beginQpc", "endQpc"}
            and all(type(v) is int and 0 <= v < 2**64 for v in receipt.values())
            and receipt["texture"] > 0 and receipt["frame"] == 1
            and receipt["drawCalls"] <= receipt["records"], "invalid initial receipt")
    run.receipt(row, "source", None)
    device = {k: v for k, v in receipt.items() if k not in ("beginQpc", "endQpc")}
    state = dict(device=device, world=game["world"], scene=game["scene"], left=left, right=right)
    info = dict(session=doc["session"], playSha256=pin.lower(), rgbaSha256=row["sha256"],
                revision=row["revision"], opacity=game["right"]["opacity"])
    return info, state, image


def compare(before, after, scope):
    a, old, src = initial(*before)
    b, new, dst = initial(*after)
    require(a["session"] != b["session"], "expected two distinct Play sessions")
    require(old == new, "different device, submission or card identity")
    if a["opacity"] == b["opacity"]:
        require(src == dst, "image changed with unchanged opacity")
    else:
        require(a["revision"] != b["revision"], "opacity changed without a new revision")
    result = compare_rgba(src, dst, width=960, height=540, regions=REGIONS, allowed=SCOPES[scope])
    return dict(result, scope=scope, before=a, after=b)


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise ValueError(message)


def main(argv=None):
    parser = Parser(description=__doc__, allow_abbrev=False)
    for name in ("--before", "--after"):
        parser.add_argument(name, required=True, action="append", nargs=2, metavar=("DIR", "SHA256"))
    parser.add_argument("--scope", required=True, action="append", choices=SCOPES)
    try:
        args = parser.parse_args(argv)
        require(all(len(items) == 1 for items in vars(args).values()), "duplicate argument")
        result = compare(args.before[0], args.after[0], args.scope[0])
    except (OSError, ValueError, TypeError, KeyError, RecursionError) as error:
        print(json.dumps(dict(matches=False, error=str(error))))
        return 2
    print(json.dumps(result, sort_keys=True))
    return 0 if result["matches"] else 1


if __name__ == "__main__":
    sys.exit(main())
