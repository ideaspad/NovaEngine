"""Replay two recorded A/B sessions and run the RFEDIT-02 rejection suite."""

import argparse
from copy import deepcopy
from hashlib import sha256
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(HERE))
try:
    from run import fingerprint, project_files, write
    from observation import replay
    from compare_preview import compare
    from test_proposal import ADDRESS, SCENE, negative_cases
finally:
    del sys.path[0]


def check(ok, problem):
    if not ok:
        raise ValueError(problem)


def pinned(path, pin):
    raw = path.read_bytes()
    check(sha256(raw).hexdigest() == pin, f"changed input: {path}")
    return replay.decode(raw)


def changes(before, after, comparison, order):
    check(len(before) == 11 and after.keys() == before.keys(), "unexpected project inventory")
    check([name for name in before if before[name] != after[name]] == [SCENE], "write outside scene")
    original = before[SCENE]
    candidate = after[SCENE]
    start, length = comparison["offset"], comparison["size"]
    check(comparison["file"] == SCENE and type(start) is int and type(length) is int
          and 0 < start < len(original) and length == len(candidate) - len(original) > 0,
          "not an insertion")
    check(candidate[:start] + candidate[start + length:] == original, "untouched source bytes differ")
    a, b = replay.decode(original), replay.decode(candidate)
    check([item["localId"] for item in a["children"]] == order, "unexpected placement order")
    row = order.index("17")
    item = a["children"][row]
    check("overrides" not in item and a["guid"] == ADDRESS["rootGuid"], "expected plain A")
    expected = deepcopy(a)
    expected["children"][row]["overrides"] = [
        dict(placements=["4"], node="9", component="11", field="opacity", value=.5)]
    check(expected == b, "unexpected semantic change")
    return dict(index=row, offset=start, bytes=length, insertion=sha256(candidate[start:start + length]).hexdigest())


def image_diff(a, b):
    # Enforce the pre-registered region directly on the full images.
    original = (a / "readbacks/1.rgba").read_bytes()
    candidate = (b / "readbacks/1.rgba").read_bytes()
    check(len(original) == len(candidate) == 960 * 540 * 4, "wrong image dimensions")
    for y in range(540):
        line = y * 960 * 4
        end = line + 960 * 4
        if not 246 <= y < 270:
            check(original[line:end] == candidate[line:end], f"unexpected change on row {y}")
            continue
        left = line + 668 * 4
        right = line + 692 * 4
        check(original[line:left] == candidate[line:left] and original[right:end] == candidate[right:end],
              f"extra change outside the sword on row {y}")
        for index in range(left, right, 4):
            check(original[index:index + 4] == bytes((255, 0, 0, 255)) and
                  abs(candidate[index] - 176) <= 1 and candidate[index + 1:index + 4] == bytes((0, 0, 255)),
                  "wrong before/after pixel")
    return dict(a=sha256(original).hexdigest(), b=sha256(candidate).hexdigest())


def verify_pair(pair, pins, out, reordered):
    a, b = pair / "a", pair / "b"
    left = pinned(a / "summary.json", pins["a"])
    right = pinned(b / "summary.json", pins["b"])
    request, report, stale = (pinned(pair / f"{name}.json", pins[name]) for name in ("request", "report", "stale"))
    check(left["session"] != right["session"] and left["pid"] != right["pid"], "reused the host")
    check(stale["status"] == "rejected" and stale["candidateStarted"] is False and
          stale["hostClosed"] is False and stale["livePin"] == left["livePin"]
          and stale["writesAuthorized"] is False and any(s in stale["reason"] for s in ("stale", "changed")),
          "invalid stale test")

    recorded = compare(a, b, a_pin=pins["a"], b_pin=pins["b"])
    check(recorded["reordered"] is reordered and recorded["changedPixels"] == 576 and
          recorded["rect"] == [668, 246, 692, 270], "unexpected viewport result")
    check(report["status"] == "previewed" and report["writesAuthorized"] is False and
          report["request"] == request, "missing preview report or invalid permission")
    check(request["op"] == "preview" and request["target"] == ADDRESS and request["point"] == [680, 258]
          and request["expected"] == {"effective": 1, "overrideExists": False} and request["write"] == .5,
          "unexpected request")
    comparison = report["comparison"]
    check(comparison["changedPixels"] == 576 and comparison["region"] == recorded["rect"] and
          comparison["outsideChanges"] == 0 and comparison["instances"] == 4 and
          comparison["instance"] == "Scene/17" and comparison["hits"] == ["UI/17"],
          "proposal differs from independent comparison")
    check(request["base"] == report["before"], "request lost the original scope")
    for field, summary in (("before", left), ("after", right)):
        scope = report[field]
        check(scope["livePin"] == summary["livePin"] and scope["session"] == summary["session"] and
              scope["source"] == recorded[field] and scope["pid"] == summary["pid"] and
              scope["frame"] == 1, "scope differs from recording")
    source = project_files(a / "work")
    candidate = project_files(b / "work")
    check(source == project_files(a / "project") and candidate == project_files(b / "project"),
          "changed loaded sources")
    check(request["readSet"] == {name: sha256(raw).hexdigest() for name, raw in source.items()},
          "incomplete or stale read set")
    diff = changes(source, candidate, recorded, ["17", "16"] if reordered else ["16", "17"])
    edit = report["edit"]
    check(edit["start"] == edit["end"] == diff["offset"] and edit["file"] == SCENE and
          sha256(edit["replacement"].encode()).hexdigest() == diff["insertion"] and
          edit["relativePlacements"] == ["4"] and edit["outer"] == "17", "wrong write set")
    check(edit["address"] == ADDRESS and edit["before"]["effective"] == 1 and
          edit["before"]["overrideExists"] is False and edit["after"]["effective"] == .5 and
          edit["after"]["path"] == recorded["path"] and edit["after"]["overrideExists"] is True,
          "wrong recorded semantic change")
    pixels = image_diff(a, b)
    out.mkdir()
    observation = write(out / "comparison.json", recorded)
    failed = negative_cases(a, b, pins, request)
    checks = write(out / "rejections.json", failed)
    return dict(frames=observation, diff=diff, pixels=pixels, rejections=checks, refused=len(failed),
                stale=stale["reason"], writesAuthorized=False)


def inputs():
    sources = [Path(__file__).resolve(), *(HERE / f"{name}.py" for name in (
        "test_proposal", "run", "current", "observation", "compare_preview", "preview_pair")),
        ROOT / "tools/qa_cli/preview_override.py", ROOT / "tools/asset_baker/nova_baker/placement_patch.py"]
    return {p.relative_to(ROOT).as_posix(): sha256(p.read_bytes()).hexdigest() for p in sources}


def run(pair, pin, out):
    check(not out.is_relative_to(pair) and not out.is_relative_to(ROOT),
          "use a new output directory outside the repository and device recordings")
    manifest = pinned(pair / "summary.json", pin)
    check(manifest["task"] == "RFEDIT-02-LIVE" and manifest["writesAuthorized"] is False and
          set(manifest["cases"]) == {"normal", "reordered"}, "expected a pair in each order")
    prior = {pair / case / side / name: fingerprint(pair / case / side / name)
             for case in manifest["cases"] for side in ("a", "b") for name in ("project", "work")}
    tools = inputs()
    for name in ("tools/qa_cli/preview_override.py", "tools/asset_baker/nova_baker/placement_patch.py",
                 "tests/refactor/edits/preview_pair.py", "tests/refactor/edits/current.py"):
        check(manifest["scripts"][name] == tools[name], f"changed proposal tool: {name}")
    out.mkdir(parents=True)
    try:
        result = {case: verify_pair(pair / case, item, out / case, case == "reordered")
                  for case, item in manifest["cases"].items()}
    finally:
        for folder, evidence in prior.items():
            check(fingerprint(folder) == evidence, f"changed source tree: {folder}")
    check(result["normal"]["pixels"] == result["reordered"]["pixels"], "scene order affected the images")
    check(pinned(pair / "summary.json", pin) == manifest and inputs() == tools, "changed inputs")
    report = dict(task="RFEDIT-02-CASES", pair=pin, cases=result, sourceTreesChecked=len(prior),
                  tools=tools, writesAuthorized=False, argv=sys.orig_argv)
    summary = write(out / "summary.json", report)
    print(f"PASS {out} {summary}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pair", required=True, type=Path)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    run(args.pair.resolve(strict=True), args.pin, args.out.resolve())
