"""RFSCENE-01. Generate source files only, using the exported RoomGame declarations."""
import argparse
from hashlib import sha256
import json
from pathlib import Path


MAIN, EXTRA, PAIR = "c400000000000001", "c400000000000002", "c400000000000003"
ROOM, GATE = "c400000000000004", "c400000000000005"
FIRST, SECOND = "9007199254740992", "9007199254740993"
INNER = "4"
DOOR_NODE, SWITCH_NODE = "9", "10"
DOOR, SWITCH = "18446744073709551615", "18446744073709551614"
VARIANTS = ("normal", "reordered", "missing_target", "unknown_node")


def _json(value):
    return (json.dumps(value, indent=2, ensure_ascii=False, allow_nan=False) + "\n").encode("utf-8")


def _roots(variant):
    # A display name, traversal order or business channel cannot identify the
    # addressed room. The immutable placement path is relative to each root.
    left = dict(localId=FIRST, name="房间", prefab={"key": "rooms/room"})
    right = dict(localId=SECOND, name="房间", prefab={"guid": ROOM})
    override = dict(placements=[INNER], node=DOOR_NODE, component=DOOR, field="speed", value=2)
    right["overrides"] = [override]
    extra = right
    if variant == "unknown_node":
        extra = dict(right, overrides=[dict(override, node="999")])
    pair = [left, right]
    room = dict(localId=INNER, name="门组", prefab={"key": "rooms/gate"})
    gate = [
        dict(localId=DOOR_NODE, name="机关", components=[
            dict(localId=DOOR, type="Door", fields={"channel": 7})]),
        dict(localId=SWITCH_NODE, name="机关", components=[
            dict(localId=SWITCH, type="Switch", fields={"targetChannel": 8 if variant == "missing_target" else 7})]),
    ]
    if variant == "reordered":
        pair.reverse()
        gate.reverse()
    # Freeze allocations independently of asset order, including the two
    # component IDs that must not pass through a floating point conversion.
    return [
        ("main", MAIN, "Scene", [left], [FIRST]),
        ("extra", EXTRA, "Scene", [extra], [SECOND]),
        ("pair", PAIR, "Scene", pair, [FIRST, SECOND]),
        ("room", ROOM, "Prefab", [room], [INNER]),
        ("gate", GATE, "Prefab", gate, [DOOR_NODE, DOOR, SWITCH_NODE, SWITCH]),
    ]


def make_project(root: Path, types: Path, *, variant: str = "normal") -> None:
    if variant not in VARIANTS:
        raise ValueError(f"unknown room fixture variant {variant!r}")
    raw = types.read_bytes()
    catalog = json.loads(raw)
    if (catalog.get("schemaVersion") != 1 or catalog.get("version") != 1 or
            catalog.get("development") is not False or
            {item["name"]: item["guid"] for item in catalog["types"]} !=
            {"Door": "d400000000000001", "Switch": "d400000000000002"}):
        raise ValueError("expected public RoomGame types.json v1")
    manifest = dict(namespace="game", assetRoots=["assets"], identityFiles=["assets.ids.json"],
                    declarations=dict(path="types.json", version=1, sha256=sha256(raw).hexdigest()),
                    groups=dict(startup=["game:rooms/main"], onDemand=["game:rooms/extra", "game:rooms/pair"]))
    files = {"nova.project.json": _json(manifest), "types.json": raw}
    events = []
    for name, guid, kind, children, locals_ in _roots(variant):
        key = "rooms/" + name
        files[f"assets/{name}.json"] = _json(dict(schemaVersion=1, type=kind, guid=guid, key=key, children=children))
        events.append(dict(allocate=guid, key="game:" + key, locals=locals_))
    files["assets.ids.json"] = _json(dict(events=events))
    root.mkdir(parents=True, exist_ok=False)
    (root / "assets").mkdir()
    for relative, data in files.items():
        with (root / relative).open("xb") as stream:
            stream.write(data)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--types", required=True, type=Path)
    parser.add_argument("--variant", choices=VARIANTS, default="normal")
    args = parser.parse_args()
    if args.out.resolve().is_relative_to(Path(__file__).resolve().parents[3]):
        parser.error("choose a fresh directory outside the checkout")
    make_project(args.out, args.types, variant=args.variant)
