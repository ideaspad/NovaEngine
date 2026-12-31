"""RFEDIT-03. Read-only, independent checks of two commits and a stale proposal.

Replays the sealed A and B captures and a third host reading the committed
project. Never launches a game, applies an operation, or recovers a journal.
"""
import argparse
import json
import os
from pathlib import Path, PureWindowsPath
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    from compare_preview import compare, replay, require, f, sha, match
finally:
    del sys.path[0]

TASK = "RFEDIT-03-LIVE"
SCENE = "assets/scene.json"
POLICY = dict(target=dict(rootGuid="c300000000000021", placements=["17", "4"], node="9", component="11",
                          typeGuid="d100000000000001", stableId="2", field="opacity"),
              point=[680, 258], expected=dict(effective=1, overrideExists=False), write=0.5,
              region=[668, 246, 692, 270], size=[960, 540], red=[255, 176], tolerance=1)


def _canonical(value):
    return json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"), allow_nan=False).encode()


def _pin(value):
    return sha(_canonical(value))


def _same(actual, expected, what):
    require(_canonical(actual) == _canonical(expected), what)


def _read(path, pin):
    data = path.read_bytes()
    require(sha(data) == pin, f"changed evidence {path}")
    return replay.decode(data)


def _scope(trace, live_pin):
    frame = trace["frames"][1]
    return dict(frame=1, generation=1, livePin=live_pin, pid=frame["pid"], policyPin=_pin(POLICY),
                readback=frame["readback"], receipt=frame["receipt"], session=trace["session"],
                source=trace["sourceDigest"])


def _proposal(left, right, files, comparison):
    """Rebuild the proposed change from replay results and the predeclared policy."""
    request = dict(schema=1, op="preview", base=left, point=POLICY["point"],
                   readSet={path: sha(raw) for path, raw in files.items()},
                   target=POLICY["target"], expected=POLICY["expected"], write=0.5)
    request["requestId"] = _pin(request)
    edit = dict(address=POLICY["target"], outer="17", relativePlacements=["4"],
                file=SCENE, start=comparison["offset"], end=comparison["offset"],
                replacement=comparison["replacement"],
                before=dict(authoredText="1", effective=1.0, runtime=1.0, file=f.SWORD_PATH,
                            layer="default", overrideExists=False, path="/children/0/components/0"),
                after=dict(authoredText="0.5", effective=0.5, runtime=0.5, file=SCENE,
                           layer="placement", overrideExists=True, path=comparison["path"]))
    image = dict(changedPixels=576, outsideChanges=0, size=[960, 540], region=POLICY["region"],
                 tolerance=1, red=[255, 176], instance="Scene/17", hits=["UI/17"], instances=4)
    return dict(request=request, edit=edit, comparison=image, before=left, after=right,
                status="previewed", writesAuthorized=False)


def _authorize(record, proposal, digest):
    _same(record["request"], proposal["request"], "wrong request or source inventory")
    _same(record["report"], proposal, "preview differs from replay")
    review = record["review"]
    base = dict(schema=1, action="apply", proposal=proposal, versions=review["versions"],
                writeSet={SCENE: digest}, scope="test-copy")
    op = _pin(base)
    _same(review, dict(base, operation=op), "wrong proposal scope or operation")
    _same(record["grant"], dict(action="approve", operation=op, actor=TASK, reviewPin=_pin(review)),
          "approval does not bind this operation")
    return op


def _timeline(times, comparison, conflict):
    events = ["applyQpc", "approvedQpc", "recheckedQpc"]
    events += ["reorderedQpc", "rejectedQpc"] if conflict else ["mergedQpc", "repeatedQpc"]
    ordered = [comparison["timesB"][-1], *(times[k] for k in events), times["queriedQpc"],
               comparison["timesA"][4]]
    require(all(type(q) is int and q > 0 for q in ordered) and ordered == sorted(ordered),
            "approval and application must follow B and precede final A check")


def _versions(versions, files):
    table = versions["files"]
    require(set(files) == set(table) and len(table) == 11, "incomplete version inventory")
    identities = set()
    for path, item in [(None, versions["project"]), *table.items()]:
        expected = {"volume", "id", "created", "modified", "changed", "usn"}
        if path is not None:
            expected.update(("size", "sha256"))
        require(set(item) == expected, "unexpected version fields")
        require(re.fullmatch("[0-9a-f]{16}", item["volume"]) and re.fullmatch("[0-9a-f]{32}", item["id"]),
                "invalid file identity")
        for k in ("created", "modified", "changed", "usn"):
            require(type(item[k]) is int and item[k] > 0, "invalid file clock")
        identity = (item["volume"], item["id"])
        require(identity not in identities and item["volume"] == versions["project"]["volume"],
                "shared identity or different volume")
        identities.add(identity)
        if path is not None:
            match(item, dict(size=len(files[path]), sha256=sha(files[path])), "file version")


def _transition(before, after):
    _same(after["project"], before["project"], "workspace replaced")
    for path, old in before["files"].items():
        new = after["files"][path]
        if path == SCENE:
            require(old["id"] != new["id"] and old["sha256"] != new["sha256"],
                    "missing replacement")
        else:
            _same(new, old, f"other file changed: {path}")


def _committed_image(root, pins, comparison, preview, candidate, operation, project):
    directory = root / "p"
    job = _read(directory / "summary.json", pins["p"])
    match(job, dict(task=TASK, role="p", hostClosed=True, originPin=pins["a"], candidatePin=pins["b"],
                    buildId=comparison["buildId"], reordered=comparison["reordered"], operation=operation,
                    project=project, types=f.TYPES_SHA256,
                    qpcFrequency=comparison["qpcFrequency"], frames=1, commands=2, saves=0, clicks=0),
          "restart evidence")
    trace = replay.inspect_trace(directory, pin=pins["p"])
    proof = json.dumps(trace, allow_nan=False, sort_keys=True, separators=(",", ":")).encode()
    require(sha(proof) == job["livePin"], "wrong restart live observation")
    proc, = replay.rows(directory, "processes")
    require(PureWindowsPath(proc["image"]).parts[-3:] == ("p", "app", "NovaPreview.exe")
            and job["pid"] not in comparison["pids"] and job["session"] not in comparison["sessions"],
            "not an independent third process")
    row = trace["frames"][1]
    start, close = replay.rows(directory, "commands")
    match(start, dict(command="1 OPEN", processes=1), "restart open")
    match(close, dict(command="2 CLOSE", processes=1), "restart close")
    times = [comparison["timesA"][-1], start["sendQpc"], row["receipt"]["presentQpc"], start["receivedQpc"],
             job["observedQpc"], job["recheckedQpc"], close["sendQpc"], close["receivedQpc"]]
    require(all(type(q) is int and q > 0 for q in times) and times == sorted(times), "restart lifetime")
    require(replay.snapshot(directory / "work") == replay.snapshot(directory / "project") == candidate,
            "disk content differs from approved B")
    original = (root / "b/readbacks/1.rgba").read_bytes()
    require(sha(original) == row["readback"] and original == (directory / "readbacks/1.rgba").read_bytes(),
            "third display differs from preview")
    other = preview["frames"][1]
    for key in ("instances", "draws", "layout", "clicks", "hit", "consumed", "clicked", "bursts",
                "projectDigest", "activeDigest", "input", "readback"):
        _same(row[key], other[key], f"different {key} on restart")
    for key in ("applicationBuild", "languageBuild"):
        _same(row["receipt"][key], other["receipt"][key], "different runtime on restart")
    return dict(pid=job["pid"], session=job["session"], image=row["readback"], openedQpc=times[1],
                presentedQpc=times[2], closedQpc=times[-1])


def _journal(root, record, operation, project):
    receipt = record["result"]
    match(receipt, dict(operation=operation, state="committed", path=SCENE, recovered=False), "commit receipt")
    _same(receipt["record"], dict(review=record["review"], approval=record["grant"]), "wrong review in receipt")
    _same(receipt["before"], record["review"]["versions"], "wrong baseline")
    for key in ("repeat", "query"):
        _same(record[key], receipt, f"{key} did not return original result")
    folder = root / "journal" / operation
    require({item.name for item in folder.parent.iterdir()} == {"test-copy.json", operation},
            "unexpected additional operation")
    require({item.name for item in folder.iterdir()} == {"intent.json", "result.json"},
            "incomplete operation journal or leftover staged payload")
    require((folder / "result.json").read_bytes() == _canonical(receipt), "journal result changed")
    intent = (folder / "intent.json").read_bytes()
    staged = replay.decode(intent)["staged"]
    expected = dict(operation=operation, project=project, path=SCENE, before=receipt["before"],
                    record=receipt["record"], staged=staged)
    expected["pin"] = _pin(expected)
    require(intent == _canonical(expected), "intent does not bind the committed operation")
    after = receipt["after"]["files"][SCENE]
    match(staged, {key: after[key] for key in ("volume", "id", "created", "size", "sha256")},
          "different staged file")
    return receipt


def _trial(root, pins, *, reordered, conflict=False):
    names = ("request", "report", "review", "grant")
    names += ("rejection",) if conflict else ("result", "repeat", "query")
    record = {name: _read(root / (name + ".json"), pins[name]) for name in names}
    comparison = compare(root / "a", root / "b", a_pin=pins["a"], b_pin=pins["b"])
    require(comparison["reordered"] is reordered, "unexpected scene order")
    _timeline(pins["timeline"], comparison, conflict)
    traces = {k: replay.inspect_trace(root / k, pin=pins[k]) for k in ("a", "b")}
    scopes = [_scope(traces[k], _read(root / k / "summary.json", pins[k])["livePin"]) for k in ("a", "b")]
    files = replay.snapshot(root / "a/project")
    candidate = replay.snapshot(root / "b/project")
    require(replay.digest(files) == comparison["before"] and replay.digest(candidate) == comparison["after"],
            "project changed during review")
    proposal = _proposal(*scopes, files, comparison)
    operation = _authorize(record, proposal, sha(candidate[SCENE]))
    baseline = record["review"]["versions"]
    _versions(baseline, files)
    result = dict(operation=operation, comparison=comparison, timeline=pins["timeline"])
    if conflict:
        return result, record["rejection"], files, baseline
    result["originalPath"] = _registered(root, baseline)
    receipt = _journal(root, record, operation, result["originalPath"])
    _versions(receipt["after"], candidate)
    _transition(baseline, receipt["after"])
    result["restart"] = _committed_image(root, pins, comparison, traces["b"], candidate,
                                         operation, result["originalPath"])
    result["state"] = receipt["state"]
    result["diskIdentityChecked"] = _disk(root / "p/work", result["originalPath"], receipt["after"])
    return result, files, baseline


def _registered(root, versions):
    marker = replay.decode((root / "journal/test-copy.json").read_bytes())
    identity = {key: versions["project"][key] for key in ("volume", "id", "created")}
    process, = replay.rows(root / "p", "processes")
    expected = PureWindowsPath(process["image"]).parent.parent / "work"
    require(expected.is_absolute() and PureWindowsPath(marker["project"]) == expected,
            "third host is not deployed beside the registered project")
    _same(marker, dict(scope="test-copy", project=marker["project"], identity=identity),
          "registration differs from reviewed project")
    return marker["project"]


def _disk(project, original, versions):
    # A relocated archive can still prove the recorded bytes but not the
    # original live disk identities. Never follow a path read from the proof.
    if os.name != "nt" or PureWindowsPath(project.absolute()) != PureWindowsPath(original):
        return False
    # Cross-check the NTFS change numbers via the read-only capture API.
    # Independently verify identity, times and bytes below using Python stat.
    from nova_baker.windows_commit import capture
    _same(capture(project)[1], versions, "disk version changed since commit")
    for name, info in [("", versions["project"]), *versions["files"].items()]:
        path = project / name
        stat = path.stat()
        require(path.resolve() == path.absolute() and f"{stat.st_ino:032x}" == info["id"],
                f"changed disk identity: {name}")
        created = getattr(stat, "st_birthtime_ns", stat.st_ctime_ns)
        for key, ns in (("created", created), ("modified", stat.st_mtime_ns)):
            require(ns == 100 * (info[key] - 116444736000000000), f"changed {key}: {name}")
        if name:
            require(stat.st_nlink == 1 and sha(path.read_bytes()) == info["sha256"],
                    f"changed disk file: {name}")
    return True


def _recovery(root, conflict, retry):
    failed, rejection, earlier, versions = conflict
    later, current, baseline = retry
    scene = replay.decode(earlier[SCENE])
    scene["children"].reverse()
    reordered = (json.dumps(scene, ensure_ascii=False, indent=2) + "\n").encode()
    require(current == {**earlier, SCENE: reordered}, "retry did not retain only the concurrent reorder")
    match(rejection, dict(status="rejected"), "stale application")
    require(rejection["reason"] == "changed source version", "expected a stale review")
    outcome = rejection["query"]
    require(outcome["operation"] == failed["operation"] and outcome["state"] in ("missing", "not_committed"),
            "unexpected stale outcome")
    if outcome["state"] == "missing":
        require({item.name for item in (root / "journal").iterdir()} == {"test-copy.json"},
                "unexpected stale operation")
    else:
        require(outcome["after"] is None and outcome["recovered"] is True
                and not (root / "journal" / failed["operation"] / "result.json").exists(),
                "unexpected committed version after denial")
    _same(rejection["edited"], rejection["preserved"], "concurrent writer overwritten")
    _same(rejection["preserved"], baseline, "new review not based on concurrent writer")
    for name, value in versions["files"].items():
        if name != SCENE:
            _same(value, baseline["files"][name], f"unexpected concurrent write: {name}")
    identity = {key: versions["project"][key] for key in ("volume", "id", "created")}
    match(baseline["project"], identity, "lost original project")
    marker = replay.decode((root / "journal/test-copy.json").read_bytes())
    _same(marker, dict(project=later["originalPath"], identity=identity, scope="test-copy"),
          "different project after conflict")
    require(failed["operation"] != later["operation"] and
            failed["comparison"]["timesA"][-1] <= later["comparison"]["timesA"][0]
            and set(failed["comparison"]["sessions"]).isdisjoint(later["comparison"]["sessions"]),
            "retry must use fresh approval and display")
    return dict(operation=failed["operation"], state=outcome["state"],
                reason=rejection["reason"], preserved=True)


def _check_build(root, summary):
    sessions, builds = set(), set()
    scripts = summary["scripts"]
    for case in ("normal", "reordered", "reordered/conflict"):
        pins = summary["cases"]
        for name in case.split("/"):
            pins = pins[name]
        for role in ("ab" if case.endswith("conflict") else "abp"):
            info = _read(root / case / role / "summary.json", pins[role])
            match(info, dict(build=summary["build"], types=f.TYPES_SHA256), "different host")
            match(scripts, info["scripts"], "changed tool")
            if role == "p":
                _same(info["scripts"], scripts, "restart scripts")
                require(info["driver"] == scripts["tests/refactor/edits/merge_live.py"], "unknown driver")
            sessions.add(info["session"])
            builds.add((info["buildId"], info["sdk"], info["fixture"], info["qpcFrequency"]))
    require(len(sessions) == 8 and len(builds) == 1, "reused session or mixed builds")


def verify(root: Path, *, pin: str) -> dict:
    try:
        root = Path(root)
        summary = _read(root / "summary.json", pin)
        require(summary["task"] == TASK, "wrong task")
        cases = summary["cases"]
        require(set(cases) == {"normal", "reordered"}, "unexpected run inventory")
        _check_build(root, summary)
        normal = _trial(root / "normal", cases["normal"], reordered=False)
        path = root / "reordered"
        conflict = _trial(path / "conflict", cases["reordered"]["conflict"], reordered=False, conflict=True)
        retry = _trial(path, cases["reordered"], reordered=True)
        previous = _recovery(path / "conflict", conflict, retry)
        require(normal[1] == conflict[2] and normal[2]["project"]["id"] != retry[2]["project"]["id"],
                "expected two independent copies of A")
        require(normal[0]["restart"]["image"] == retry[0]["restart"]["image"], "reordering changed image")
        require(normal[0]["restart"]["closedQpc"] <= conflict[0]["comparison"]["timesA"][0],
                "unexpected trial sequence")
        _read(root / "summary.json", pin)
        return dict(task="RFEDIT-03-TRACE", pin=pin, normal=normal[0], conflict=previous, reordered=retry[0])
    except (LookupError, TypeError, AttributeError, ArithmeticError, RecursionError, OSError) as exc:
        raise ValueError(f"invalid merge evidence: {exc}") from exc


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("--pin", required=True)
    args = parser.parse_args()
    try:
        result = verify(args.root, pin=args.pin)
    except ValueError as exc:
        parser.error(str(exc))
    print(json.dumps(result, sort_keys=True, allow_nan=False))


if __name__ == "__main__":
    main()
