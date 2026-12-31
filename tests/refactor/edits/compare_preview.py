"""Compare two sealed RFEDIT-02 recordings. No process launch or project writes."""
import argparse
import json
from pathlib import Path, PureWindowsPath
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "load/windows"))
try:
    import inspect_frame as replay
    from inspect_frame import f, require, match, sha
    from nova_baker.source_json import parse
finally:
    del sys.path[0]

# Frozen in TASK-011-11 before the trial. Never derive the allowed region
# from the diff or from the proposed layout.
WIDTH, HEIGHT = 960, 540
RECT = (668, 246, 692, 270)


def _image_delta(a, b):
    require(len(a) == len(b) == WIDTH * HEIGHT * 4, "expected complete RGBA8 images")
    x0, y0, x1, y1 = RECT
    changed = 0
    cursor = 0
    for y in range(y0, y1):
        begin, end = (y * WIDTH + x0) * 4, (y * WIDTH + x1) * 4
        require(a[cursor:begin] == b[cursor:begin], "change outside right sword")
        for pos in range(begin, end, 4):
            require(a[pos:pos + 4] == b"\xff\0\0\xff" and b[pos + 1:pos + 4] == b"\0\0\xff"
                    and abs(b[pos] - 176) <= 1, f"unexpected pixel {(pos // 4 % WIDTH, y)}")
            changed += 1
        cursor = end
    require(a[cursor:] == b[cursor:], "change outside right sword")
    sample = (258 * WIDTH + 680) * 4
    return dict(rect=list(RECT), changedPixels=changed, pixelA=list(a[sample:sample + 4]),
                pixelB=list(b[sample:sample + 4]))


def _summary(root, pin):
    raw = (root / "summary.json").read_bytes()
    require(sha(raw) == pin, "changed recording summary")
    return replay.decode(raw)


def _files(root):
    project = replay.snapshot(root / "project")
    require(project == replay.snapshot(root / "work"), "project and work differ")
    return project


def _recording(root, pin, role):
    summary = _summary(root, pin)
    match(summary, dict(task="RFEDIT-02-LIVE", role=role, frames=1, commands=2, clicks=0, saves=0,
                        hostClosed=True, processes=1, types=f.TYPES_SHA256), "recording")
    require(type(summary["reordered"]) is bool and "processes.jsonl" in summary["records"],
            "missing ordering or job record")
    require(type(summary["pid"]) is int and summary["pid"] > 0
            and re.fullmatch("[0-9a-f]{32}", summary["session"]), "invalid process or session identity")
    require(all(re.fullmatch("[0-9a-f]{64}", summary[key]) for key in ("build", "buildId", "sdk", "fixture", "driver")),
            "invalid build identity")
    match(summary["scripts"], {"tests/refactor/edits/preview_pair.py": summary["driver"],
                               "tests/refactor/data/card_fixture.py": summary["fixture"],
                               "tests/refactor/load/windows/inspect_frame.py": sha(Path(replay.__file__).read_bytes())},
          "recording tools")
    trace = replay.inspect_trace(root, pin=pin)
    canonical = json.dumps(trace, allow_nan=False, sort_keys=True, separators=(",", ":")).encode()
    require(sha(canonical) == summary["livePin"], "different live proof")
    files = _files(root)
    require(summary["before"] == summary["after"] == trace["sourceDigest"] == replay.digest(files),
            "wrong project revision")
    opened, closed = replay.rows(root, "commands")
    match(opened, dict(command="1 OPEN", processes=1), "open")
    match(closed, dict(command="2 CLOSE", processes=1), "close")
    job, = replay.rows(root, "processes")
    require(PureWindowsPath(job["image"]).parts[-3:] == (role, "app", "NovaPreview.exe"),
            "unexpected host application")
    row = trace["frames"][1]
    game, shown, _ = [item for _, item in replay.events(root, summary["session"])[1]]
    match(shown, dict(vendor=0x10DE, adapter=0x24C9, frame=1, submission=1, present=1,
                      input=None, width=WIDTH, height=HEIGHT), "submitted frame")
    match(game, dict(clicks=0, hit=0, consumed=False, clicked=0, error=None, published=True), "first frame")
    times = [opened["sendQpc"], shown["presentQpc"], opened["receivedQpc"], summary["observedQpc"],
             summary["recheckedQpc"], closed["sendQpc"], closed["receivedQpc"]]
    require(all(type(q) is int and q > 0 for q in times) and sorted(times) == times,
            "host observation outside lifetime")
    image = (root / "readbacks/1.rgba").read_bytes()
    require(sha(image) == row["readback"], "readback changed")
    return summary, trace, files, image, times


def _pair(a, b, b_pin, at, bt):
    match(b, {key: a[key] for key in ("build", "buildId", "sdk", "types", "fixture", "scripts", "reordered",
                                       "qpcFrequency")}, "different execution conditions")
    require(a["session"] != b["session"] and a["pid"] != b["pid"], "expected two concurrent hosts")
    require(a["candidatePin"] == b_pin and b["parentPin"] == a["livePin"], "unrelated recordings")
    require(type(a["duringQpc"]) is int
            and at[3] <= bt[0] < bt[3] <= a["duringQpc"] <= bt[4] <= bt[5] < bt[6] <= at[4],
            "A must be observed before, during and after B")


def _semantics(a, b, pointer):
    before, after = a["frames"][1], b["frames"][1]
    for key in ("layout", "drawLayout", "inputFrame", "inputLayout", "input", "hit", "consumed",
                "clicked", "clicks", "bursts", "published", "error"):
        require(before[key] == after[key], f"changed gameplay: {key}")
    require(before["receipt"]["languageBuild"] == after["receipt"]["languageBuild"], "different managed host")
    for trace, value, layer in ((a, 1, "default"), (b, .5, "placement")):
        hit = replay.locate(trace, 1, 680, 258)
        require(trace["frames"][1]["draws"] == trace["frames"][1]["instances"],
                "draws differ from active instances")
        require(hit["writable"] and hit["instances"] == 4, "incomplete or ambiguous target")
        require([v["tag"] for v in hit["hits"]] == [17]
                and [v["tag"] for v in hit["contributors"]] == [1017, 17], "wrong hit or draw order")
        sword = hit["address"]
        match(sword, dict(rootGuid=f.SCENE_GUID, placements=["17", "4"], node="9", component="11",
                          typeGuid="d100000000000001", field="opacity", stableId="2", dynamic=False,
                          layer=layer, runtime=float(value), authored=float(value)), "right sword")
        require(sword["override"]["supplied"] == (value == .5)
                and sword["contribution"] == (128 / 255 if value == .5 else 1),
                "unexpected effective layer or visibility")
        require([i["tag"] for i in trace["frames"][1]["instances"]] == [16, 1016, 17, 1017],
                "unexpected instance order")
    for old, new in zip(before["instances"], after["instances"], strict=True):
        # In the reordered scene adding a member under 17 also moves 16's byte range.
        transient = {"sourceDigest", "override"}
        if old["tag"] == 1017:
            transient.update(("layer", "file", "path", "layers", "runtime", "authored", "color"))
            require(new["path"] == pointer and new["file"] == f.SCENE_PATH
                    and new["layers"][:-1] == old["layers"], "wrong placement site")
        else:
            require(old["runtime"] == new["runtime"] == 1 and new["layer"] == "default",
                    "another card or UI changed")
        require({k: v for k, v in old.items() if k not in transient}
                == {k: v for k, v in new.items() if k not in transient}, "other binding changed")


def _source_delta(a, b, reordered):
    """Derive the insertion from the original site, independently of the patch writer."""
    require(len(a) == 11 and a.keys() == b.keys() and [path for path in a if a[path] != b[path]] == [f.SCENE_PATH],
            "only the Scene may change")
    original = a[f.SCENE_PATH]
    doc = parse(original)
    children = doc.value["children"]
    order = [child["localId"] for child in children]
    require(order == (["17", "16"] if reordered else ["16", "17"]), "unexpected ordering")
    index = order.index("17")
    require(all("overrides" not in child for child in children), "expected two original cards")
    key = next(reversed(children[index]))
    offset = doc.spans[("children", index, key)][1]
    insertion = (b', "overrides": [{"placements": ["4"], "node": "9", "component": "11", '
                 b'"field": "opacity", "value": 0.5}]')
    require(b[f.SCENE_PATH] == original[:offset] + insertion + original[offset:],
            "unapproved bytes in candidate Scene")
    return dict(file=f.SCENE_PATH, offset=offset, size=len(insertion), replacement=insertion.decode(),
                path=f"/children/{index}/overrides/0/value")


def compare(a: Path, b: Path, *, a_pin: str, b_pin: str) -> dict:
    """Require independently pinned before/after receipts from a single trial."""
    try:
        a, b = Path(a), Path(b)
        original, first, source, image_a, at = _recording(a, a_pin, "a")
        preview, second, candidate, image_b, bt = _recording(b, b_pin, "b")
        _pair(original, preview, b_pin, at, bt)
        delta = _source_delta(source, candidate, original["reordered"])
        _semantics(first, second, delta["path"])
        images = _image_delta(image_a, image_b)
        for root, pin, files, image in ((a, a_pin, source, image_a), (b, b_pin, candidate, image_b)):
            summary = _summary(root, pin)
            require(_files(root) == files, "changed project during replay")
            require((root / "readbacks/1.rgba").read_bytes() == image, "image changed during replay")
            for name in ("commands.jsonl", "events.jsonl", "processes.jsonl", "stderr.log", "saves.jsonl"):
                require(sha((root / name).read_bytes()) == summary["records"][name], "changed record")
        return dict(task="RFEDIT-02-TRACE", aPin=a_pin, bPin=b_pin, reordered=original["reordered"],
                    instances=4, buildId=original["buildId"], qpcFrequency=original["qpcFrequency"],
                    sessions=[original["session"], preview["session"]], pids=[original["pid"], preview["pid"]],
                    before=first["sourceDigest"], after=second["sourceDigest"],
                    duringQpc=original["duringQpc"], timesA=at, timesB=bt, **delta, **images)
    except (OSError, TypeError, LookupError, ArithmeticError, RecursionError, StopIteration) as exc:
        raise ValueError(f"invalid preview pair: {exc}") from exc


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("a", type=Path)
    parser.add_argument("b", type=Path)
    parser.add_argument("--a-pin", required=True)
    parser.add_argument("--b-pin", required=True)
    args = parser.parse_args()
    try:
        result = compare(args.a, args.b, a_pin=args.a_pin, b_pin=args.b_pin)
    except ValueError as exc:
        parser.error(str(exc))
    print(json.dumps(result, sort_keys=True, allow_nan=False))


if __name__ == "__main__":
    main()
