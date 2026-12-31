"""RFEDIT-01 independent expectations and negative controls for inspect_impact."""

import argparse
from copy import deepcopy
from hashlib import sha256
import json
import math
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[2] / "tools/qa_cli"))
try:
    from inspect_impact import inspect_impact
finally:
    del sys.path[0]


SCENE, CARD, SWORD, UI = ("c3000000000000" + n for n in ("21", "22", "23", "24"))
SPRITE = "d100000000000001"
SCENE_FILE = "assets/scene.json"


def require(value, message):
    if not value:
        raise ValueError(message)


def check_frame(obs, changed):
    """Check the frozen sample independently of the tool's source resolution."""
    sel = obs["selection"]
    require(sel["point"] == [680, 258] and sel["receipt"]["presented"] is True, "not the right sword")
    require(obs["pixel"] == [176 if changed else 255, 0, 0, 255], "wrong right-sword pixel")
    require([(p["tag"], p["rootGuid"]) for p in sel["hits"]] == [(17, UI)], "not the right button")
    sword, button = sel["contributors"]
    require((sword["tag"], sword["rootGuid"], button["tag"], button["rootGuid"]) ==
            (1017, SCENE, 17, UI), "confused UI and scene roots")
    weight = 128 / 255 if changed else 1
    require(math.isclose(sword["contribution"], weight) and
            math.isclose(button["contribution"], 1 - weight), "source-over weights")
    require(sel["address"] == sword and sword["layer"] == ("placement" if changed else "default") and
            sword["runtime"] == sword["authored"] == (.5 if changed else 1), "wrong right-sword binding")
    require(sel["instances"] == len(obs["instances"]) == 4 and obs["complete"] is True, "missing live item")
    for item in obs["instances"]:
        if item["tag"] != 1017:
            require(item["runtime"] == 1 and not item["override"]["supplied"], "unexpected sibling override")


def check_candidate(files, obs, report):
    target = report["target"]
    local = "17" if obs["selection"]["point"][0] == 680 else "16"
    supplied = obs["mode"] == "archive" and obs["selection"]["frame"] == 59
    require(target == obs["selection"]["address"] and report["activeCount"] == 1, "wrong target")
    expected = dict(rootGuid=SCENE, placements=[local, "4"], node="9", component="11",
                    typeGuid=SPRITE, stableId="2", field="opacity")
    require(all(target[key] == value for key, value in expected.items()), "unexpected authored address")
    source = report["source"]
    require(source["chain"] == [SCENE, CARD, SWORD] and source["references"] ==
            dict(direct=1, inRoot=2, project=4, placement=1), "lost a reference or counted deduplicated assets")
    require(set(source["permissions"]) == {"read", "prefab", "update", "create"}, "wrong declaration")
    require(source["authored"] == source["runtime"] == (.5 if supplied else 1), "wrong effective value")
    require(report["readSet"] == {name: sha256(raw).hexdigest() for name, raw in files.items()}
            and len(files) == 11, "incomplete read set")
    expected_layers = [("default", SWORD, "assets/sword.json", 1)]
    if supplied:
        expected_layers.append(("placement", SCENE, SCENE_FILE, .5))
    require([(v["layer"], v["guid"], v["file"], v["value"]) for v in source["layers"]]
            == expected_layers, "incorrect authored layer order")
    site = report["candidate"]
    require(site == source["override"] == target["override"] and site["file"] == SCENE_FILE
            and site["supplied"] is supplied, "wrong outer placement")
    start, end = site["span"]
    placement = json.loads(files[SCENE_FILE][start:end])
    require(placement["localId"] == local and placement["prefab"] == {"key": "ui/card"},
            "override span points at a different placement")
    require(placement.get("overrides", []) == ([dict(placements=["4"], node="9", component="11",
                                                     field="opacity", value=.5)] if supplied else []),
            "wrong pre-existing override")


def check_api(files, a):
    """Change one premise at a time in memory. Never alter the original recording."""
    source_before, packet_before = dict(files), deepcopy(a)
    check_frame(a, False)
    baseline = inspect_impact(files, a)
    check_candidate(files, a, baseline)
    require(not baseline["reasons"] and baseline["writesAuthorized"] is False, "unsafe candidate")
    checks = {}

    def reject(label, reason, packet, *, expect=None, inputs=None):
        before = deepcopy(packet)
        result = inspect_impact(files if inputs is None else inputs, packet, expected=expect)
        require(packet == before, f"{label}: observation mutated")
        require(result["status"] == "refused" and result["writesAuthorized"] is False
                and result["candidate"] is None and reason in result["reasons"],
                f"{label}: missing {reason}, got {result['reasons']}")
        checks[label] = result["reasons"]
        return result

    for field, value in (("session", "different"), ("frame", 2), ("generation", 2), ("digest", "f" * 64)):
        reject("scope-" + field, "scope_mismatch", a, expect={field: value})
    reject("same-number-boolean", "scope_mismatch", a, expect={"generation": True})
    reject("not-latest", "stale", dict(a, latest=2))
    reject("older-layout", "stale", dict(a, layout=2))
    reject("missing-images", "unpresented", dict(a, pixel=None))
    reject("incomplete", "incomplete_instances", dict(a, complete=False))

    def target_observation(**patch):
        packet = deepcopy(a)
        selected = packet["selection"]
        selected["address"].update(patch)
        selected["contributors"][0].update(patch)
        for item in packet["instances"]:
            if item["instance"] == "Scene/17":
                item.update(patch)
        return packet

    reject("dynamic-factory", "masked", target_observation(dynamic=True))
    reject("runtime-same-value", "masked", target_observation(runtimeOverride=True))
    reject("runtime-different-value", "masked", target_observation(runtime=.75))
    reject("wrong-source", "source_mismatch", target_observation(authored=.75))
    reject("wrong-source-version", "old_binding", target_observation(sourceDigest="a" * 64))
    reject("old-instance", "old_binding", target_observation(generation=2))
    reject("template", "no_local_placement", target_observation(rootGuid=SWORD, placements=[]))
    reject("shared-prefab", "shared_template", target_observation(rootGuid=CARD, placements=["4"]))
    reject("swapped-component", "field_identity_mismatch", target_observation(stableId="9"))
    reject("ui-root-as-scene", "binding_mismatch", target_observation(rootGuid=UI))
    forged = dict(a["selection"]["override"], file="assets/sword.json")
    packet = target_observation(override=forged)
    packet["selection"]["override"] = forged
    reject("template-reroute", "override_mismatch", packet)

    packet = deepcopy(a)
    packet["selection"]["contributors"][0]["tag"] = 1016
    reject("wrong-draw", "binding_mismatch", packet)
    packet = deepcopy(a)
    packet["selection"]["point"] = [720, 270]
    reject("point-outside-sword", "point_mismatch", packet)
    packet = deepcopy(a)
    packet["selection"]["contributors"][1]["contribution"] = .25
    reject("impossible-weights", "invalid_contribution", packet)
    packet = deepcopy(a)
    packet["selection"]["address"]["contribution"] = 0
    packet["selection"]["contributors"][0]["contribution"] = 0
    reject("covered", "occluded", packet)
    packet = deepcopy(a)
    packet["selection"]["contributors"].append(deepcopy(packet["selection"]["address"]))
    reject("ambiguous", "ambiguous", packet)

    rows = a["instances"]
    original = next(item for item in rows if item["instance"] == "Scene/17")
    # A second, invisible occurrence of the same writable placement must veto
    # a local edit even if only one contributor reaches the pixel.
    def occurrences(items):
        return dict(a, instances=items, selection=dict(a["selection"], instances=len(items)))

    reject("duplicate-id", "duplicate_instance", occurrences([*rows, original]))
    hidden = dict(original, instance="Scene/other", tag=2017, order=4)
    two = reject("hidden-instance", "shared_placement", occurrences([*rows, hidden]))
    require(two["activeCount"] == 2, "second live occurrence missing")
    reject("missing-instance", "missing_instance", occurrences([i for i in rows if i != original]))
    reject("same-value-masked-in-instance", "masked", occurrences(
        [dict(i, runtimeOverride=True) if i == original else i for i in rows]))

    for name in ("types.json", "assets.ids.json", SCENE_FILE, "assets/sword.json", "assets/card.json"):
        reject("changed-" + name, "source_changed", a, inputs={**files, name: files[name] + b" "})

    # A counterfactual source snapshot exercises permission checking beyond
    # stale-input rejection. It is never recorded as a new device capture.
    restricted = dict(files)
    types = json.loads(files["types.json"])
    sprite = next(item for item in types["types"] if item["guid"] == SPRITE)
    opacity = next(item for item in sprite["fields"] if item["stableId"] == "2")
    opacity["permissions"].remove("update")
    restricted["types.json"] = json.dumps(types, sort_keys=True, separators=(",", ":")).encode()
    manifest = json.loads(files["nova.project.json"])
    manifest["declarations"]["sha256"] = sha256(restricted["types.json"]).hexdigest()
    restricted["nova.project.json"] = json.dumps(manifest).encode()
    version = sha256()
    for name in sorted(restricted, key=lambda n: n.encode("utf-16be")):
        version.update(name.encode() + b"\0" + sha256(restricted[name]).digest())
    packet = deepcopy(a)
    selection = packet["selection"]
    selection["digest"] = packet["projectDigest"] = packet["sourceDigest"] = version.hexdigest()
    for item in packet["instances"] + selection["hits"] + selection["contributors"] + [selection["address"]]:
        item["sourceDigest"] = version.hexdigest()
    reject("permission-revoked", "read_only", packet, inputs=restricted)
    require(files == source_before and a == packet_before and inspect_impact(files, a) == baseline,
            "inspection mutated inputs or retained a previous rejection")
    return checks


if __name__ == "__main__":
    from observation import observe, verify_observation

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--current", type=Path, required=True)
    parser.add_argument("--current-pin", required=True)
    args = parser.parse_args()
    data = observe(args.current, pin=args.current_pin, frame=1, x=680, y=258)
    checked = verify_observation(args.current, data, pin=args.current_pin)
    root = args.current / "work"
    project = {p.relative_to(root).as_posix(): p.read_bytes() for p in root.rglob("*") if p.is_file()}
    print(json.dumps(check_api(project, checked), sort_keys=True))
