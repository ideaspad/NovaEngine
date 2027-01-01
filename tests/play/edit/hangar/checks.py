"""Independent Hangar expectations shared by the preview and pack runs."""

from hashlib import sha256
import json

from nova_baker.asset_impact import analyze_source
from nova_baker.placement_edit import LiveSelection


HANGAR = "c211000000000001"
SHIP = "c211000000000002"
THRUSTER = "f211000000000001"
SCENE = "Assets/hangar.json"
TEMPLATE = "Assets/ship.json"
LEDGER = "assets.ids.json"
FIRST = ["18", "16", "17"]
INITIAL = {"16": 40, "17": 40}
THREE = {**INITIAL, "18": 40}
TUNED = {**INITIAL, "18": 80}
REPAIRED = {**INITIAL, "18": 60}
REORDERED = {"18": 60, **INITIAL}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def address(local="18"):
    return dict(rootGuid=HANGAR, placements=[local], node="9", component="11",
                typeGuid=THRUSTER, stableId="1", field="speed")


def expected(value, supplied):
    return dict(effective=value, overrideExists=supplied)


def positive(value):
    return type(value) is int and value > 0


def check_motion(items, speeds):
    """Match in scene order. Sorting, counting only, or checking the speed alone hides regressions."""
    require([item["placement"] for item in items] == list(speeds), "placement order")
    for name in ("objectId", "componentId"):
        require(all(positive(item[name]) for item in items), f"missing {name}")
    require(len({item["objectId"] for item in items}) == len(speeds), "reused object")
    for item, (local, speed) in zip(items, speeds.items(), strict=True):
        require((item["rootGuid"], item["assetGuid"], item["node"], item["component"],
                 item["typeGuid"], item["field"]) == (HANGAR, SHIP, "9", "11", THRUSTER, "1"),
                f"wrong component on {local}")
        require(item["value"] == speed and item["dx"] == speed * 0.5, f"speed or displacement on {local}")


def check_view(response, files, speeds, revision, override, origins=None):
    require(response.get("ok") is True and response.get("active") is True, f"load failed {response}")
    require(all(positive(response[k]) for k in ("process", "world", "generation", "instance", "frame")),
            "incomplete World identity")
    require(response["revision"] == revision, "wrong active revision")
    reads = {name: sha256(data).hexdigest() for name, data in files.items()}
    require(response["catalog"] == reads["types.json"], "wrong active catalog")
    check_motion(response["items"], speeds)
    locations = {HANGAR: SCENE, SHIP: TEMPLATE}
    if origins is not None:
        require(origins["contentRevision"] == revision, "wrong source map")
        for guid, name in locations.items():
            require(origins["files"][guid]["document"] == dict(path=name, sha256=reads[name]),
                    "pack refers to another project revision")
            locations[guid] = f"assets/{guid}.json"
    default = dict(layer="default", value=15, file="catalog:" + response["catalog"],
                   path=f"/types/{THRUSTER}/fields/1/defaultText")
    template = json.loads(files[TEMPLATE])["children"][0]["components"][0]["fields"]
    facts = {}
    count = len(speeds)
    for item, local in zip(response["items"], speeds, strict=True):
        source = facts[local] = analyze_source(files, address(local))
        require(source["readSet"] == reads and source["chain"] == [HANGAR, SHIP], "incomplete read set")
        require(source["references"] == dict(direct=count, inRoot=count, project=count, placement=1),
                "wrong static reference count")
        require(set(source["permissions"]) == {"create", "read", "update", "prefab"}, "wrong permissions")
        supplied = local == override
        require(source["override"]["supplied"] is supplied, f"unexpected override on {local}")
        layer = "placement" if supplied else "field" if "speed" in template else "default"
        require(item["layer"] == layer and item["value"] == source["authored"] == source["runtime"],
                f"wrong field authority on {local}")
        require(item["layer"] == source["layer"], "wrong active layer")
        keys = ("layer", "value", "file", "path")
        layers = [{k: v[k] for k in keys} for v in item["layers"]]
        # The runtime retains the declaration even when hidden. The editor
        # identifies the component that would receive a missing explicit field.
        expected_layers = [default]
        for v in source["layers"]:
            if v["layer"] == "default":
                require((v["file"], v["path"], v["value"]) == (TEMPLATE, "/children/0/components/0", 15),
                        "wrong default edit site")
            else:
                expected_layers.append(dict(layer=v["layer"], value=v["value"],
                                            file=locations[v["guid"]], path=v["path"]))
        require(layers == expected_layers and layers[-1] == {k: item[k] for k in keys},
                "wrong source layers")
        if supplied:
            require(len(layers) == 3 and layers[1]["value"] == 40, "lost template value")
    return facts


def same_active(old, current):
    for name in ("process", "session", "world", "generation", "instance", "frame",
                 "active", "revision", "catalog", "items"):
        require(old[name] == current[name], f"active {name} changed without a successful reopen")


def matching_instances(target, instances):
    """Use the same full source identity as inspect_impact.check_binding, including older live revisions."""
    return [row for row in instances if row["rootGuid"] == target["rootGuid"]
            and row["placements"] == target["placements"]]


def live_selection(views, scope="source"):
    """Enumerate every World owned by our probe. This is a logic observation without a screen hit."""
    require(len({(v["process"], v["world"]) for v in views}) == len(views), "duplicate World")
    instances = []
    for view in views:
        require(view.get("ok") is True and view.get("active") is True, "missing live World")
        for item in view["items"]:
            key = [view[k] for k in ("process", "session", "world", "generation",
                                     "instance", "frame", "revision")]
            key += [item["objectId"], item["componentId"]]
            instances.append(dict(rootGuid=item["rootGuid"], placements=item["placement"].split("/"),
                                  session=view["session"], key=json.dumps(key, separators=(",", ":")),
                                  masked=item.get("runtimeOverride", False) or item.get("dynamic", False)
                                  or item["layers"][-1]["layer"] == "argument"
                                  or item["value"] != item["layers"][-1]["value"]))
    matches = matching_instances(address(), instances)
    selected, = [row["key"] for row in matches if row["session"] == "a"]
    return LiveSelection(selected, tuple(row["key"] for row in matches), scope,
                         masked=any(row["masked"] for row in matches),
                         complete=len(matches) == len(views) and {v["session"] for v in views} == {"a", "b"})
