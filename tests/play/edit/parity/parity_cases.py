"""PLEDIT-04 source variants and expectations for the two declared test projects."""
from dataclasses import dataclass
import json


@dataclass(frozen=True)
class Game:
    scene: str
    template: str
    root: str
    prefab: str
    component: str
    default: int


FALL = Game("Assets/hangar.json", "Assets/ship.json", "c211000000000001",
            "c211000000000002", "f211000000000001", 15)
PORT = Game("Assets/port.json", "Assets/launch.json", "c222000000000001",
            "c222000000000002", "f222000000000001", 378)
GAMES = {"starfall": FALL, "starport": PORT}


@dataclass(frozen=True)
class Case:
    name: str
    # None preserves the original two placements and all source bytes.
    # The other cases allocate 18 in an isolated copy of that same project.
    fields: dict | None
    values: tuple = ()  # In authored order, independent of the runtime lookup.
    overrides: tuple = ()
    first: bool = False
    fault: tuple = ()   # Code, file and exact path in this source revision.
    redirect: bool | None = None


FIELDS = ("children", 0, "components", 0, "fields")
ROW = ("children", 2, "overrides")
RANGE = "field_out_of_range"
CASES = {
    FALL: (
        Case("base", None, (40, 40)),
        Case("default", {}, (15, 15, 15)),
        Case("explicit-default", {"speed": 15}, (15, 15, 15)),
        Case("old-name", {"velocity": 50}, (50, 50, 50)),
        Case("old-base", {"velocity": 50}, (50, 50, 80), (("speed", 80),)),
        Case("duplicate-name", {"speed": 40, "velocity": 50},
             fault=("duplicate_field", FALL.template, FIELDS + ("velocity",))),
        Case("duplicate-override", {"speed": 40}, overrides=(("speed", 60), ("velocity", 80)),
             fault=("duplicate_override", FALL.scene, ROW + (1,))),
        Case("negative", {"speed": 40}, overrides=(("velocity", -1),),
             fault=(RANGE, FALL.scene, ROW + (0, "value"))),
        Case("old-override", {"speed": 40}, (40, 40, 60), (("velocity", 60),)),
        Case("reordered", {"speed": 40}, (60, 40, 40), (("velocity", 60),), first=True),
        Case("retired-key", {"speed": 40}, overrides=(("velocity", 60),), first=True, redirect=False,
             fault=("missing_target", FALL.scene, ("children", 0, "prefab"))),
        Case("redirect", {"speed": 40}, (60, 40, 40), (("velocity", 60),), first=True, redirect=True),
        Case("equal-override", {"speed": 40}, (40, 40, 40), (("velocity", 40),), first=True),
        Case("inherit", {"speed": 40}, (40, 40, 40), first=True),
        Case("zero", {}, (0, 15, 15), (("speed", 0),), first=True),
    ),
    PORT: (
        Case("base", None, (378, 378)),
        Case("split", {"width": 378}, (378, 378, 378)),
        Case("default", {}, (378, 378, 378)),
        Case("default-local", {}, (378, 378, 420), (("width", 420),)),
        Case("bad-width", {"width": 0}, fault=(RANGE, PORT.template, FIELDS + ("width",))),
        Case("over-limit", {"width": 378}, overrides=(("width", 541),),
             fault=(RANGE, PORT.scene, ROW + (1, "value"))),
        Case("bad-state", {"width": 378}, overrides=(("state", 3),),
             fault=(RANGE, PORT.scene, ROW + (0, "value"))),
        Case("fractional-state", {"width": 378}, overrides=(("state", 1.0),),
             fault=("invalid_field_value", PORT.scene, ROW + (0, "value"))),
        Case("local", {"width": 378}, (378, 378, 420), (("width", 420),)),
        Case("reordered", {"width": 378}, (420, 378, 378), (("width", 420),), first=True),
        Case("retired-key", {"width": 378}, overrides=(("width", 420),), first=True, redirect=False,
             fault=("missing_target", PORT.scene, ("children", 0, "prefab"))),
        Case("redirect", {"width": 378}, (420, 378, 378), (("width", 420),), first=True, redirect=True),
        Case("equal-override", {"width": 378}, (378, 378, 378), (("width", 378),), first=True),
        Case("inherit", {"width": 378}, (378, 378, 378), first=True),
        Case("limits", {"width": 1}, (540, 1, 1), (("width", 540),), first=True),
    ),
}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def variant(source, game, case):
    """Build test inputs only. No project edits, transactions or component simulation."""
    if case.fields is None:
        return source
    template = json.loads(source[game.template])
    scene = json.loads(source[game.scene])
    ledger = json.loads(source["assets.ids.json"])
    template["children"][0]["components"][0]["fields"] = case.fields
    require([row["localId"] for row in scene["children"]] == ["16", "17"], "unexpected scene")
    placement = dict(localId="18", prefab={"key": template["key"]})
    if case.redirect is not None:
        # Seed two histories of the same asset. Both scenes refer to "classic" only from 18.
        # The ledger's redirect bit is the only difference between this pair of inputs.
        entry, = [e for e in ledger["events"] if e.get("allocate") == game.prefab]
        current = entry["key"]
        entry["key"] = current.split(":")[0] + ":classic"
        ledger["events"].append(dict(rename=game.prefab, old=entry["key"], new=current, redirect=case.redirect))
        placement["prefab"]["key"] = "classic"
    fields = case.overrides
    if game == PORT and "state" not in dict(fields):
        fields = (("state", 1),) + fields
    if fields:
        placement["overrides"] = [
            dict(placements=[], node="9", component="11", field=name, value=value) for name, value in fields
        ]
    scene["children"].insert(0 if case.first else 2, placement)
    ledger["events"].append(dict(addLocal=game.root, localId="18"))
    changes = {game.template: template, game.scene: scene, "assets.ids.json": ledger}
    return source | {name: (json.dumps(data, ensure_ascii=False, indent=2) + "\n").encode()
                     for name, data in changes.items()}


def expected(game, case, digest):
    """All layers must survive, including a shadowed default and equal-value writes."""
    order = ["16", "17"] if case.fields is None else (
        ["18", "16", "17"] if case.first else ["16", "17", "18"])
    base = [dict(layer="default", value=game.default, file="catalog:" + digest,
                 path=f"/types/{game.component}/fields/1/defaultText", sourceName=None)]
    fields = case.fields if case.fields is not None else ({"speed": 40} if game == FALL else {"width": 378})
    if fields:
        (key, value), = fields.items()
        base.append(dict(layer="field", value=value, file=game.template,
                         path="/children/0/components/0/fields/" + key, sourceName=key))
    items = []
    for index, (local, value) in enumerate(zip(order, case.values, strict=True)):
        layers = base.copy()
        if local == "18" and case.overrides:
            (key, amount), = case.overrides
            layers.append(dict(layer="placement", value=amount, file=game.scene, sourceName=key,
                               path=f"/children/{index}/overrides/{int(game == PORT)}/value"))
        require(layers[-1]["value"] == value, f"inconsistent oracle {case.name} {local}")
        state = {"16": 0, "17": 2, "18": 1}[local] if game == PORT else None
        items.append(dict(placement=local, rootGuid=game.root, assetGuid=game.prefab, node="9",
                          component="11", typeGuid=game.component, field="1", state=state,
                          dx=value / 2 if game == FALL else 0, layers=layers, **layers[-1]))
    return items
