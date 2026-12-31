"""Read-only source impact of a point in a verified preview observation.

Supply the SHA-256 from the observation producer independently of the file.
The pin identifies a snapshot. A candidate only identifies the local authored
layer at that instant and never authorizes a write or proves a session is live.
Exit 0 for a candidate, 3 for a reasoned refusal, 2 for invalid input.
"""

import argparse
from hashlib import sha256
import json
from pathlib import Path
import re
import stat
import sys

_TOOLS = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(_TOOLS / name) for name in ("qa_cli", "asset_baker", "binding_generator")]
try:
    from nova_observe import decode, encode, integer, require
    from nova_baker.asset_impact import ImpactError, analyze_source
    from nova_baker.ref_delivery import _capture
    from nova_baker.registry import MAX_MANIFEST_BYTES
finally:
    del sys.path[:3]


ADDRESS = ("rootGuid", "placements", "node", "component", "typeGuid", "stableId", "field")


def digest(value):
    return type(value) is str and re.fullmatch("[0-9a-f]{64}", value) is not None


def same(a, b):
    """In particular, JSON true must never act as an ID or a count of one."""
    return json.dumps(a, sort_keys=True, allow_nan=False) == json.dumps(b, sort_keys=True, allow_nan=False)


def revision(files):
    # Match the preview loader's ordinal UTF-16 sort of relative paths.
    h = sha256()
    for name in sorted(files, key=lambda s: s.encode("utf-16be")):
        h.update(name.encode("utf-8") + b"\0" + sha256(files[name]).digest())
    return h.hexdigest()


def plain(path, folder=False):
    info = path.lstat()
    require(not (getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT)
            and (stat.S_ISDIR if folder else stat.S_ISREG)(info.st_mode), f"expected plain source: {path}")


def read_file(path, limit):
    plain(path)
    with path.open("rb") as handle:
        data = handle.read(limit + 1)
    require(len(data) <= limit, f"oversized input: {path.name}")
    return data


def snapshot(root):
    """Use the same declared inventory as delivery, without building anything."""
    plain(root, True)
    return _capture(root.resolve(strict=True))[1]


def check_selection(obs, expected, reasons):
    selected = obs["selection"]
    require(integer(obs["schema"], 1, 1) and obs["mode"] in ("archive", "current")
            and obs.get("hostClosed") is True
            and digest(obs["summaryPin"]) and all(digest(obs[k]) for k in ("projectDigest", "sourceDigest")),
            "invalid observation header")
    require(isinstance(selected["session"], str) and selected["session"] and digest(selected["digest"])
            and integer(selected["frame"], 1) and integer(selected["generation"], 1)
            and integer(obs["latest"], 1) and integer(obs["layout"], 1), "invalid observation scope")
    require(len(selected["point"]) == 2 and all(integer(v) for v in selected["point"]),
            "invalid screen point")
    if not all(k in selected and same(selected[k], v) for k, v in expected.items()):
        reasons.add("scope_mismatch")
    if (selected["frame"] != obs["latest"] or selected["generation"] != obs["layout"]
            or selected["digest"] != obs["sourceDigest"] or selected["digest"] != obs["projectDigest"]):
        reasons.add("stale")
    receipt = selected.get("receipt")
    if not (isinstance(receipt, dict) and receipt.get("presented") is True
            and receipt.get("submitted") is True and digest(selected.get("readback"))
            and isinstance(obs.get("pixel"), list) and len(obs["pixel"]) == 4
            and all(integer(n, 0, 255) for n in obs["pixel"])):
        reasons.add("unpresented")
    else:
        require(all(integer(receipt[k], 1, 2**64 - 1) for k in
                    ("device", "target", "targetGeneration", "epoch", "value", "textureGeneration",
                     "submission", "present", "runtimeGeneration", "id"))
                and digest(receipt["applicationBuild"]) and digest(receipt["languageBuild"]),
                "missing frame identity")
    require(isinstance(selected["hits"], list) and isinstance(selected["contributors"], list)
            and isinstance(selected["reasons"], list) and all(type(r) is str for r in selected["reasons"]),
            "missing inspection evidence")
    reasons.update(selected["reasons"])
    if selected["writable"] is not True and not selected["reasons"]:
        reasons.add("unverified_selection")
    return selected


def check_instance_set(obs, selected, reasons):
    instances = obs["instances"]
    require(isinstance(instances, list) and all(isinstance(i, dict) for i in instances),
            "missing active instances")
    if (obs.get("complete") is not True or not integer(selected.get("instances"), 1)
            or selected["instances"] != len(instances)):
        reasons.add("incomplete_instances")
    keys = set()
    for item in instances:
        require(isinstance(item["instance"], str) and item["instance"], "missing instance identity")
        if item["instance"] in keys:
            reasons.add("duplicate_instance")
        keys.add(item["instance"])
    return instances


def check_binding(target, selected, instances, reasons):
    # UI hits identify the control, not the source of the sprite beneath the pointer.
    parts = selected["contributors"]
    scenes = [p for p in parts if p["view"] == "Scene"]
    if len(scenes) != 1:
        reasons.add("ambiguous" if scenes else "no_scene_contributor")
    elif not same(scenes[0], target):
        reasons.add("binding_mismatch")
    # A positive contribution belongs to the reported point, not just the
    # same frame. Keep an overlapping UI hit distinct from a scene drawing.
    x, y = selected["point"]
    for item in (*parts, *selected["hits"]):
        left, top, width, height = item["rect"]
        if not (left <= x < left + width and top <= y < top + height):
            reasons.add("point_mismatch")
    if any(hit["view"] != "UI" for hit in selected["hits"]):
        reasons.add("binding_mismatch")
    if any(type(p["contribution"]) not in (int, float) or not 0 <= p["contribution"] <= 1 for p in parts):
        reasons.add("invalid_contribution")
    elif sum(p["contribution"] for p in parts) > 1 + 1e-9:
        reasons.add("invalid_contribution")
    if type(target.get("contribution")) not in (int, float) or not 0 < target["contribution"] <= 1:
        reasons.add("occluded")
    if target.get("dynamic") is not False or target.get("runtimeOverride", False) is not False:
        reasons.add("masked")
    if target["view"] != "Scene" or not target.get("placements") or not target.get("rootGuid"):
        reasons.add("no_local_placement")
        return 0
    if target["generation"] != selected["generation"] or target["sourceDigest"] != selected["digest"]:
        reasons.add("old_binding")
    # Count all active occurrences, including those from earlier definition
    # versions. A count of visible quads would miss a second hidden instance.
    matches = [row for row in instances if row["rootGuid"] == target["rootGuid"]
               and row["placements"] == target["placements"]]
    if len(matches) != 1:
        reasons.add("shared_placement" if matches else "missing_instance")
    for row in matches:
        if row.get("dynamic") is not False or row.get("runtimeOverride", False) is not False:
            reasons.add("masked")
        if not all(key in target and same(target[key], value) for key, value in row.items()):
            reasons.add("binding_mismatch")
    return len(matches)


def check_source(files, target, selected, reads, reasons):
    address = {key: target[key] for key in ADDRESS}
    try:
        facts = analyze_source(files, address)
    except ImpactError as error:
        reasons.add(error.code)
        return None
    require(facts["readSet"] == reads, "inconsistent source read set")
    if facts["rootType"] != target["view"]:
        reasons.add("binding_mismatch")
    if not {"read", "prefab", "update"}.issubset(facts["permissions"]):
        reasons.add("read_only")
    if not integer(facts["references"]["placement"], 1, 1):
        reasons.add("shared_placement")
    if any(not same(target[k], facts[k]) for k in ("chain", "layers", "layer", "file", "path", "authored")):
        reasons.add("source_mismatch")
    if not same(target["runtime"], facts["runtime"]):
        reasons.add("masked")
    if not same(facts["override"], target["override"]) or (
            selected["writable"] and not same(facts["override"], selected.get("override"))):
        reasons.add("override_mismatch")
    return facts


def inspect_impact(files, observation, *, expected=None):
    """Reconcile a verified point report and its source snapshot, without I/O.

    The observation producer verifies the device readback and enumerates
    instances; this function consumes that evidence, not an inferred hit from
    sprite geometry. A stale point can still be inspected with its own files.
    """
    reasons = set()
    selected = check_selection(observation, expected or {}, reasons)
    instances = check_instance_set(observation, selected, reasons)
    target = selected["address"]
    current = revision(files)
    reads = {name: sha256(files[name]).hexdigest() for name in sorted(files)}
    if current != selected["digest"]:
        reasons.add("source_changed")
    source, count = None, 0
    if target is None:
        reasons.add("no_scene_contributor" if not selected["contributors"] else "no_local_placement")
    else:
        count = check_binding(target, selected, instances, reasons)
        if reasons.isdisjoint({"source_changed", "no_local_placement"}):
            source = check_source(files, target, selected, reads, reasons)
    return dict(status="refused" if reasons else "candidate", reasons=sorted(reasons),
                writesAuthorized=False, mode=observation["mode"], summaryPin=observation["summaryPin"],
                candidateScope="observed_frame_only", hostClosed=observation.get("hostClosed"),
                liveRevalidationRequired=True, observation=selected, pixel=observation.get("pixel"),
                target=target, source=source, activeCount=count, readSet=reads, sourceDigest=current,
                candidate=None if reasons else source["override"])


def run(args):
    project = args.project.resolve(strict=True)
    out = args.out.resolve()
    require(not out.is_relative_to(project), "output must be outside the inspected project")
    raw = read_file(args.observation, MAX_MANIFEST_BYTES)
    require(sha256(raw).hexdigest() == args.pin, "observation pin mismatch")
    observation = decode(raw)
    expected = {k: getattr(args, k) for k in ("session", "generation", "frame", "digest")
                if getattr(args, k) is not None}
    if args.point is not None:
        expected["point"] = args.point
    files = snapshot(args.project)
    report = inspect_impact(files, observation, expected=expected)
    require(files == snapshot(args.project), "source changed during inspection")
    report["observationPin"] = args.pin
    data = encode(report)
    out.mkdir(parents=True, exist_ok=False)
    with (out / "report.json").open("xb") as handle:
        handle.write(data)
    sys.stdout.buffer.write(encode(dict(status=report["status"], reasons=report["reasons"],
                                        report=sha256(data).hexdigest())))
    return 0 if report["status"] == "candidate" else 3


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True, type=Path)
    parser.add_argument("--observation", required=True, type=Path)
    parser.add_argument("--pin", required=True, help="expected observation file SHA-256")
    parser.add_argument("--out", required=True, type=Path, help="new external directory")
    parser.add_argument("--session")
    parser.add_argument("--frame", type=int)
    parser.add_argument("--generation", type=int)
    parser.add_argument("--point", type=int, nargs=2, metavar=("X", "Y"), help="expected observed pixel")
    parser.add_argument("--digest", help="expected active source digest")
    try:
        return run(parser.parse_args())
    except (OSError, ValueError, KeyError, TypeError, IndexError, ArithmeticError, RuntimeError) as error:
        print(f"Inspection failed: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
