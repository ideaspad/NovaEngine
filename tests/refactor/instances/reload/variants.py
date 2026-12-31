"""RFSCENE-03. Keep the only three permitted Gate byte sequences outside the live project."""
import argparse
import importlib.util
import json
from pathlib import Path


HERE = Path(__file__).resolve().parent
VARIANTS = ("normal", "reordered", "shadow")


def _json(document):
    return (json.dumps(document, ensure_ascii=False, indent=2, allow_nan=False) + "\n").encode("utf-8")


def make_project(root: Path, types: Path, *, variant: str = "normal") -> None:
    if variant not in VARIANTS:
        raise ValueError(f"unknown RoomGame reload variant {variant!r}")
    spec = importlib.util.spec_from_file_location("room_fixture", HERE.parent / "fixture.py")
    rooms = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(rooms)
    root.mkdir(parents=True)
    project, changes = root / "project", root / "changes"
    rooms.make_project(project, types, variant="reordered" if variant == "reordered" else "normal")
    if variant == "shadow":
        # Room's placement of Gate overrides the template. The right room has its own outer override.
        path = project / "assets/room.json"
        room = json.loads(path.read_bytes())
        placement = next(child for child in room["children"] if child["localId"] == rooms.INNER)
        placement["overrides"] = [dict(placements=[], node=rooms.DOOR_NODE, component=rooms.DOOR,
                                         field="speed", value=2.5)]
        path.write_bytes(_json(room))

    original = (project / "assets/gate.json").read_bytes()
    gate = json.loads(original)
    door = next(node for node in gate["children"] if node["localId"] == rooms.DOOR_NODE)
    component = next(item for item in door["components"] if item["localId"] == rooms.DOOR)
    if component["type"] != "Door" or "speed" in component["fields"]:
        raise ValueError("the initial gate must inherit Door.speed from the declaration")
    changes.mkdir()
    (changes / "old.json").write_bytes(original)
    for name, speed in (("new", 3), ("invalid", 0)):
        component["fields"]["speed"] = speed
        (changes / f"{name}.json").write_bytes(_json(gate))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--types", type=Path, required=True)
    parser.add_argument("--variant", choices=VARIANTS, default="normal")
    args = parser.parse_args()
    if args.out.resolve().is_relative_to(HERE.parents[3]):
        parser.error("use a fresh directory outside the checkout")
    make_project(args.out, args.types, variant=args.variant)
