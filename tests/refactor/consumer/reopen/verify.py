"""Check the public --exercise-assets record against the fixed 28-step playthrough."""

from hashlib import sha256
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import re
from uuid import UUID


_spec = spec_from_file_location("reopen_project", Path(__file__).with_name("project.py"))
project = module_from_spec(_spec)
_spec.loader.exec_module(project)

FAULTS = {
    "sceneBad": ("missing_node", "/children/1/overrides/0/node"),
    "prefabBad": ("invalid_field_value", "/children/0/components/0/fields/opacity"),
    "uiBad": ("empty_caption", "/children/1/children/2/text"),
    "vfxBad": ("invalid_emitter_parameter", "/emitters/0/count"),
}
PINS = ["nova.project.json", "assets.ids.json", "types.json"]
SPRITE = "d100000000000001"
EMITTER = 9007199254740992
# RFFX-02 / acceptance/stars.py, seed 42. Changing the burst size keeps the prefix.
CENTRES = ((32.009804, 29.612833), (41.8485, 7.6382217), (39.36317, 32.48232), (49.062458, 28.609404),
           (29.403536, 13.369392), (39.77816, 32.496265), (30.324486, 27.914188), (37.340515, 32.2133),
           (43.08674, 32.112488), (52.452133, 21.092894), (44.839695, 31.524937), (52.47611, 19.22751))


def _need(ok, where):
    if not ok:
        raise ValueError("invalid asset exercise: " + where)


def _same(value, expected, path):
    """Exact JSON shape and types, including booleans vs integers."""
    if type(expected) is dict:
        _need(type(value) is dict and value.keys() == expected.keys(), path + " fields")
        for key, item in expected.items():
            _same(value[key], item, path + "." + key)
    elif type(expected) is list:
        _need(type(value) is list and len(value) == len(expected), path + " length")
        for i, item in enumerate(expected):
            _same(value[i], item, f"{path}[{i}]")
    elif ".particles[" in path and path.endswith((".x", ".y")):
        _need(type(value) in (int, float) and abs(value - expected) < .0001, path)
    else:
        _need(type(value) is type(expected) and value == expected, path)


def _card(side, catalog, prefab, override):
    placements = [str(side), "4"]
    base = dict(typeGuid=SPRITE, stableId="2", placements=placements, target=None,
                chain=["c300000000000021", "c300000000000022", "c300000000000023"])
    layers = [dict(base, layer="default", file="catalog:" + catalog,
                   path=f"/types/{SPRITE}/fields/2/defaultText", value=1, runtime=1)]
    if prefab:
        layers.append(dict(base, layer="field", file="assets/sword.json",
                           path="/children/0/components/0/fields/opacity", value=.75, runtime=.75))
    if side == 17 and override is not None:
        layers.append(dict(base, layer="placement", file="assets/scene.json",
                           path="/children/1/overrides/0/value", value=override, runtime=override))
    return dict(instance=3 if side == 16 else 6, componentInstance=1, placements=placements, node="9",
                component="11", field="opacity", typeGuid=SPRITE, fieldId="2",
                opacity=layers[-1]["runtime"], layers=layers)


def _effect(side, tick, clock, born, sampled):
    live = born or sampled
    points = CENTRES[:sampled] if sampled else [(40, 20)] * born
    size, age, rgba = (6, .125, 0xffffffbf) if sampled else (8, 0, 0xffffffff)
    return dict(report=dict(generation=side, tick=tick, clockUs=clock, live=live, duplicate=False),
                states=[dict(localId=EMITTER, requested=born, accepted=born, dropped=0, live=live)],
                particles=[dict(localId=EMITTER, x=x, y=y, width=size, height=size, age=age, rgba=rgba)
                           for x, y in points])


def _schedule(original):
    """Advance disk bytes on every save, committed hashes only on successful opens."""
    writes = project.variants(original)
    disk = {k: sha256(v).hexdigest() for k, v in original.items()}
    full = PINS + sorted(disk.keys() - set(PINS))
    scoped = [k for k in full if k not in ("assets/health.json", "assets/panel.json", "assets/stars.json")]
    active = disk.copy()
    world = 1
    serial = tick = clock = 0
    feedback = ""
    prefab = left = right = False
    override = None
    label, width, count = "右卡", 80, 12
    for name in project.STEPS:
        action = ack = error = None
        reads = full * 3 if name == "initial" else []
        pressed = hover = born_left = born_right = sampled = elapsed = 0
        if name in project.SAVES:
            serial += 1
            f5 = name == "scoped"
            action = dict(serial=serial, message=256, x=0, y=0, key=116 if f5 else 117, injected=1)
            disk.update({k: sha256(v).hexdigest() for k, v in writes[name].items()})
            file = project.SAVES[name]
            ack = disk[file]
            if name in FAULTS:
                code, path = FAULTS[name]
                error = dict(code=code, file=file, path=path)
                # Only the empty caption survives graph validation and reaches
                # a candidate Shop and its second read before being rejected.
                reads = full * (2 if name == "uiBad" else 1)
                feedback = "重开失败，保留原有进度"
            else:
                active = disk.copy()
                reads = (scoped if f5 else full) * 3
                if f5:
                    override = .3
                    feedback = "已重载工程，领取进度已保留"
                else:
                    world += 2 if name == "uiFixed" else 1
                    tick = clock = 0
                    left = right = False
                    feedback = "已重开工程，领取进度已重置"
                    if name == "scene":
                        override = .5
                    elif name == "prefab":
                        prefab = True
                    elif name == "label":
                        label = "星尘"
                    elif name == "width":
                        width = 120
                    elif name == "vfx":
                        count = 6
                    elif name == "restored":
                        prefab, override, label, width, count = False, None, "右卡", 80, 12
        elif name in ("held", "released") or name.endswith(("Down", "Birth")):
            serial += 1
            old = name.startswith("old")
            down = name == "held" or name.endswith("Down")
            action = dict(serial=serial, message=513 if down else 514, x=224 if old else 704, y=262,
                          key=0, injected=1)
            if down:
                pressed = hover = 16 if old else 17
            elif name == "released":  # F6 cancelled the press, not this fresh hit.
                hover = 17
            else:
                elapsed = 1000
                if old:
                    left, born_left = True, count
                    feedback = "两份奖励都已领取，按 R 再玩一次"
                else:
                    right, born_right = True, count
                    feedback = "领取成功，再选另一张卡吧"
        elif name.endswith("Sample"):
            elapsed, sampled = 125000, count
        elif name.endswith("End"):
            elapsed = 500000 if name == "oldEnd" else 375000

        tick += 1
        clock += elapsed
        grants = int(left) + int(right)
        cards = [_card(side, active["types.json"], prefab, override) for side in (16, 17)]
        revision = sha256(b"".join(k.encode() + b"\0" + bytes.fromhex(active[k]) for k in sorted(active)))
        yield dict(name=name, file=name + ".rgba", ack=ack, input=action, hashes=active, revision=revision.hexdigest(),
                   reads=reads, error=error, mode=3, pressed=pressed, hover=hover, feedback=feedback,
                   label=label, width=width, count=count, leftClaimed=left, rightClaimed=right,
                   hits=[0 if right else 17, 0 if left else 16, 17 if width == 120 and not right else 0, 0],
                   game=dict(world=world, scene=1, left=cards[0], right=cards[1],
                             requests=grants, grants=grants, bursts=grants),
                   elapsedUs=elapsed, live=born_left + born_right + sampled,
                   left=_effect(16, tick, clock, born_left, 0), right=_effect(17, tick, clock, born_right, sampled))


def _positive(n, bits=64):
    return type(n) is int and 0 < n < 2**bits


def _receipt(row, index, previous):
    ids = {"frame", "device", "epoch", "completion", "texture"}
    counters = {"vendor", "adapter", "records", "drawCalls"}
    flags = dict(submitted=1, readback=1, presented=1, status=0, mount=0)
    why = f"receipt {index}"
    _need(type(row) is dict and row.keys() == ids | counters | flags.keys() | {"beginQpc", "endQpc"}, why)
    _same({key: row[key] for key in flags}, flags, why)
    _need(all(_positive(row[k]) for k in ids) and all(_positive(row[k], 32) for k in counters)
          and all(_positive(row[k], 63) for k in ("beginQpc", "endQpc")) and row["frame"] == index
          and row["endQpc"] >= row["beginQpc"] and row["records"] >= row["drawCalls"], why)
    if previous:
        _need(all(row[k] == previous[k] for k in ("device", "epoch", "vendor", "adapter", "texture"))
              and row["completion"] > previous["completion"] and row["beginQpc"] >= previous["endQpc"], why)


def verify(root, original, trace):
    """run.py pins and decodes assets.json. pixels.py checks root's actual readbacks."""
    try:
        _need(type(trace) is dict and set(trace) == set("schema session pid frequency width height frames".split()),
              "header")
        _same([trace[k] for k in ("schema", "width", "height")], [1, 960, 540], "header")
        session = trace["session"]
        _need(type(session) is str and str(UUID(session)) == session and UUID(session).version == 4
              and _positive(trace["pid"], 31) and _positive(trace["frequency"], 63), "session")
        frames = trace["frames"]
        _need(type(frames) is list and len(frames) == 28, "frame count")
        previous = None
        for index, (row, expected) in enumerate(zip(frames, _schedule(original), strict=True), 1):
            name = expected["name"]
            _need(type(row) is dict, name)
            _need(re.fullmatch(r"[0-9a-f]{64}", row["sha256"]), name + " readback digest")
            _receipt(row["receipt"], index, previous)
            previous = row["receipt"]
            _same({k: v for k, v in row.items() if k not in ("sha256", "receipt")}, expected, name)
        worlds = [row["game"]["world"] for row in frames]
        return dict(frames=len(frames), reopens=len(set(worlds)) - 1,
                    rejected=[row["name"] for row in frames if row["error"]],
                    rewards=sum(bool(row[side]["states"][0]["accepted"]) for row in frames for side in ("left", "right")),
                    finalWorld=worlds[-1])
    except (KeyError, TypeError, IndexError, OverflowError) as error:
        raise ValueError(f"malformed asset exercise: {error}") from error
