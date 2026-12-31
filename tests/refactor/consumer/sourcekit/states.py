"""Offline business and display receipts for the five public C# exercises."""

from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
from typing import NamedTuple
from uuid import UUID


_spec = spec_from_file_location("sourcekit_play", Path(__file__).resolve().parents[1] / "run.py")
play = module_from_spec(_spec)
_spec.loader.exec_module(play)
require = play.require

ROLES = ("play", "play-b", "gated", "sequence", "restored")
# Digests of PreviewSnapshot over all eleven files. B uses reopen/project.py's first save.
A = "8fb0e9b9e2a270ba12980a6ac52901dc0a80aa7548dbe64f48068a59802cf98b"
B = "0302a8e8573fa2fa2ed976d4f52cbb2952bb47a15392ba2ec7cc6c39c16a7c90"
RGBA_BYTES = 960 * 540 * 4
FIRST = "领取成功，再选另一张卡吧"
BOTH = "两份奖励都已领取，按 R 再玩一次"
LOCKED = "请先领取左卡"


class Step(NamedTuple):
    name: str
    frame: int
    inputs: int
    feedback: str = ""
    requests: int = 0
    grants: int = 0
    live: int = 0
    hover: int = 0
    pressed: int = 0
    mode: int = 3


def _steps(role):
    # Mode changes, presses and births can draw without saving a readback.
    yield Step("initial", 1, 0)
    yield Step("hover", 2, 1, hover=17)
    yield Step("pressed", 3, 2, hover=17, pressed=17)
    yield Step("cancelled", 4, 3, "已取消领取")
    yield Step("disabled", 7, 6, mode=1)
    yield Step("denied", 10, 9, "领取失败，点击卡片可重试", 1, hover=17, mode=2)
    if role in ("gated", "sequence"):
        yield Step("success", 14, 12, LOCKED, 1, hover=17)
        yield Step("expired", 15, 12, LOCKED, 1, hover=17)
    else:
        yield Step("success", 14, 12, FIRST, 1, 1, 12)
        yield Step("expired", 15, 12, FIRST, 1, 1)
    if role == "sequence":
        yield Step("leftDown", 16, 13, LOCKED, 1, hover=16, pressed=16)
        yield Step("left", 18, 14, FIRST, 2, 1, 12)
        yield Step("leftEnd", 19, 14, FIRST, 2, 1)
        yield Step("rightDown", 20, 15, FIRST, 2, 1, hover=17, pressed=17)
        yield Step("right", 22, 16, BOTH, 3, 2, 12)
        yield Step("rightEnd", 23, 16, BOTH, 3, 2)
        yield Step("repeatDown", 24, 17, BOTH, 3, 2)
        yield Step("repeat", 25, 18, BOTH, 3, 2)
        yield Step("reset", 26, 19)
        yield Step("reloaded", 27, 20, "已重载工程，领取进度已保留")
    else:
        yield Step("reset", 16, 13)
        yield Step("reloaded", 17, 14, "已重载工程，领取进度已保留")


def _inputs(role):
    rows = [(512, 704, 262, 0), (513, 704, 262, 0), (514, 420, 200, 0)]
    for key in (49, 50, 51):
        rows.extend([(256, 0, 0, key), (513, 704, 262, 0), (514, 704, 262, 0)])
    if role == "sequence":
        for x in (224, 704, 704):
            rows.extend([(513, x, 262, 0), (514, x, 262, 0)])
    rows.extend([(256, 0, 0, 82), (256, 0, 0, 116)])
    return [dict(serial=i, injected=1, message=message, x=x, y=y, key=key)
            for i, (message, x, y, key) in enumerate(rows, 1)]


def _card(side, edited):
    sprite = "d100000000000001"
    places = [str(side), "4"]
    base = dict(typeGuid=sprite, stableId="2", layer="default", file="catalog:" + play.TYPES,
                path=f"/types/{sprite}/fields/2/defaultText", value=1, runtime=1, target=None,
                chain=["c300000000000021", "c300000000000022", "c300000000000023"], placements=places)
    layers = [base]
    if edited:
        layers.append(dict(base, layer="placement", file=play.SCENE, path="/children/1/overrides/0/value",
                           value=.5, runtime=.5))
    return dict(instance=3 if side == 16 else 6, componentInstance=1, placements=places, node="9", component="11",
                typeGuid=sprite, fieldId="2", field="opacity", opacity=layers[-1]["runtime"], layers=layers)


def _positive(n, bits=63):
    return type(n) is int and 0 < n < 2**bits


def _receipt(row, step, proc, previous):
    rc = play.receipt(row, "source", previous)
    ids = {"frame", "device", "epoch", "completion", "texture"}
    counts = {"vendor", "adapter", "records", "drawCalls"}
    flags = {"submitted", "readback", "presented", "status", "mount"}
    require(rc.keys() == ids | counts | flags | {"beginQpc", "endQpc"}
            and all(_positive(rc[k], 64) for k in ids) and all(_positive(rc[k], 32) for k in counts)
            and type(rc["mount"]) is int and rc["frame"] == step.frame and rc["drawCalls"] <= rc["records"],
            step.name + " invalid display receipt")
    begin, end = rc["beginQpc"], rc["endQpc"]
    frequency = proc["frequency"]
    require(_positive(begin) and _positive(end) and proc["startedNs"] <= begin * 10**9 // frequency
            and end * 10**9 // frequency <= proc["finishedNs"], step.name + " presentation outside process")
    if previous:
        require(rc["texture"] == previous["texture"]
                and rc["completion"] - previous["completion"] >= step.frame - previous["frame"],
                step.name + " inconsistent texture or completion")
    return rc


def _check(folder, proc, doc):
    role = folder.name
    require(set(proc) == set("pid exit session argv cwd startedNs finishedNs frequency".split())
            and _positive(proc["pid"], 31) and play.matching(proc, exit=0)
            and all(_positive(proc[k]) for k in ("frequency", "startedNs", "finishedNs"))
            and proc["startedNs"] < proc["finishedNs"] and type(proc["cwd"]) is str and proc["cwd"]
            and type(proc["argv"]) is list and len(proc["argv"]) == 7
            and all(type(s) is str and s for s in proc["argv"]), "process metadata")
    session = proc["session"]
    require(type(session) is str and str(UUID(session)) == session and UUID(session).version == 4
            and set(doc) == set("schema session pid width height inputs frames".split())
            and play.matching(doc, schema=1, session=session, pid=proc["pid"], width=960, height=540),
            "play session mismatch")
    require(play.encode(doc["inputs"]) == play.encode(_inputs(role)), "wrong directed input")
    steps = list(_steps(role))
    frames = doc["frames"]
    require(type(frames) is list and len(frames) == len(steps), "missing or extra frames")
    evidence = folder / "evidence"
    require({f.name for f in evidence.iterdir()} == {"play.json", *(s.name + ".rgba" for s in steps)},
            "unexpected readback inventory")
    revision = B if role == "play-b" else A
    game = dict(world=1, scene=1, left=_card(16, False), right=_card(17, role == "play-b"))
    previous = None
    for row, step in zip(frames, steps, strict=True):
        file = step.name + ".rgba"
        require(type(row) is dict, "invalid frame " + step.name)
        counts = dict(requests=step.requests, grants=step.grants, bursts=step.grants)
        expected = dict(name=step.name, file=file, mode=step.mode, hover=step.hover, pressed=step.pressed,
                        live=step.live, feedback=step.feedback, revision=revision, inputCount=step.inputs,
                        game=dict(game, **counts), **counts)
        actual = {k: v for k, v in row.items() if k not in ("receipt", "sha256")}
        require(play.encode(actual) == play.encode(expected), step.name + " wrong game state")
        previous = _receipt(row, step, proc, previous)
        image = evidence / file
        require(image.stat().st_size == RGBA_BYTES and play.digest(image) == row["sha256"],
                step.name + " wrong readback")
    return dict(pid=proc["pid"], session=session, frames=len(frames), inputs=len(doc["inputs"]), revision=revision,
                grantsBeforeReset=frames[-3]["grants"], bursts=[r["name"] for r in frames if r["live"]])


def verify(root: Path) -> dict:
    """The caller checks launch paths and build inputs. pixels.py checks the image content."""
    result = {}
    devices = set()
    for role in ROLES:
        folder = root / role
        try:
            proc = play.decode((folder / "process.json").read_bytes())
            doc = play.decode((folder / "evidence/play.json").read_bytes())
            result[role] = _check(folder, proc, doc)
            rc = doc["frames"][0]["receipt"]
            devices.add((rc["vendor"], rc["adapter"], proc["frequency"]))
        except (ValueError, KeyError, OSError, AttributeError, TypeError, OverflowError) as error:
            raise ValueError(f"{role}: {error}") from error
    require(len(devices) == 1, "changed adapter or clock frequency")
    for key in ("pid", "session"):
        require(len({item[key] for item in result.values()}) == len(ROLES), "reused " + key)
    return result
