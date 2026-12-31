"""RFEDIT-03. Apply a single approved override only to a newly created test project.

Reserve Windows-CoreCLR, Windows-D3D12, device:gpu-10de-24c9 and device:gpu-01.
A and B use separate snapshots. The last process opens the actual commit target.
"""
import argparse
from copy import deepcopy
import json
from pathlib import Path
import shutil
import sys

import preview_pair as pair
import compare_preview as trace

ROOT = pair.ROOT
sys.path[:0] = [str(ROOT / "tools/qa_cli"), str(ROOT / "tools/asset_baker")]
try:
    import merge_override as merge
    from nova_baker import windows_commit
finally:
    del sys.path[:2]

TASK = "RFEDIT-03-LIVE"
frame, drive, current = pair.frame, pair.drive, pair.current
digest, require, inventory = pair.digest, pair.require, pair.inventory
SCENE = frame.f.SCENE_PATH


def _tools():
    files = [Path(__file__), *(Path(m.__file__) for m in (merge, windows_commit, trace))]
    return {**pair._tools(), **{p.relative_to(ROOT).as_posix(): digest(p) for p in files}}


def _pin(item):
    text = json.dumps(item, sort_keys=True, ensure_ascii=False, allow_nan=False, separators=(",", ":"))
    return frame.sha(text.encode())


def _scope(proof):
    row = proof["frames"][1]
    return dict(session=proof["session"], pid=row["pid"], frame=1, generation=1, receipt=deepcopy(row["receipt"]),
                source=proof["sourceDigest"], readback=row["readback"], livePin=current.proof_pin(proof),
                policyPin=current.proof_pin(pair.policy()))


def _authorize(review, request, versions, original, candidate, a, b, raw_a, raw_b, reordered):
    """Project-side checks against the declared goal and actual displays, before granting one write."""
    rule = pair.policy()
    require(len(original) == 11 and {name: v["sha256"] for name, v in versions["files"].items()}
            == {name: frame.sha(data) for name, data in original.items()}, "stale file inventory")
    before, after = _scope(a), _scope(b)
    expected = dict(schema=1, op="preview", base=before, readSet={k: frame.sha(v) for k, v in original.items()},
                    point=rule["point"], target=rule["target"], expected=rule["expected"], write=rule["write"])
    expected["requestId"] = current.proof_pin(expected)
    require(_pin(expected) == _pin(request), "unapproved request")
    require(before["session"] != after["session"] and before["pid"] != after["pid"]
            and before["receipt"]["applicationBuild"] == after["receipt"]["applicationBuild"]
            and before["receipt"]["presentQpc"] < after["receipt"]["presentQpc"], "unexpected preview host")
    for scope, files, raw in ((before, original, raw_a), (after, candidate, raw_b)):
        require(frame.digest(files) == scope["source"] and frame.sha(raw) == scope["readback"],
                "different project or display")
    delta = trace._source_delta(original, candidate, reordered)
    trace._semantics(a, b, delta["path"])
    pixels = trace._image_delta(raw_a, raw_b)
    require(pixels["changedPixels"] == 576 and pixels["rect"] == rule["region"], "wrong preview extent")
    proposal = review["proposal"]
    frame.match(proposal, dict(status="previewed", writesAuthorized=False), "proposal")
    require(_pin(proposal["request"]) == _pin(request) and _pin(proposal["before"]) == _pin(before)
            and _pin(proposal["after"]) == _pin(after), "unrelated preview")
    frame.match(proposal["edit"], dict(file=SCENE, start=delta["offset"], end=delta["offset"],
                                      replacement=delta["replacement"], address=rule["target"],
                                      relativePlacements=["4"], outer="17"), "edit")
    frame.match(proposal["edit"]["before"], dict(file=frame.f.SWORD_PATH, layer="default", effective=1.0,
                                                runtime=1.0, overrideExists=False), "prior value")
    frame.match(proposal["edit"]["after"], dict(file=SCENE, path=delta["path"], layer="placement", effective=.5,
                                               runtime=.5, overrideExists=True), "proposed value")
    frame.match(proposal["comparison"], dict(region=rule["region"], changedPixels=576, outsideChanges=0,
                                            red=rule["red"], tolerance=rule["tolerance"], size=rule["size"],
                                            instances=4, hits=["UI/17"], instance="Scene/17"), "image")
    exact = dict(schema=1, action="apply", proposal=proposal, versions=versions,
                 writeSet={SCENE: frame.sha(candidate[SCENE])}, scope="test-copy")
    exact["operation"] = _pin(exact)
    require(_pin(review) == _pin(exact), "wrong operation, write set or project version")
    grant = merge.approval(review, actor=TASK)
    expected_grant = dict(action="approve", actor=TASK, operation=exact["operation"], reviewPin=_pin(exact))
    require(_pin(grant) == _pin(expected_grant), "different approval")
    return grant


def _reorder(project, original):
    scene = frame.decode(original[SCENE])
    require([child["localId"] for child in scene["children"]] == ["16", "17"], "expected original order")
    scene["children"].reverse()
    new_bytes = (json.dumps(scene, ensure_ascii=False, indent=2) + "\n").encode()
    require(frame.snapshot(project) == original, "unexpected edit before conflict")
    (project / SCENE).write_bytes(new_bytes)
    files, versions = merge.capture(project)
    require(files == {**original, SCENE: new_bytes}, "unexpected concurrent edit")
    return versions


def _apply(root, project, journal, live, proof, request, pending, baseline, reordered, conflict):
    original, versions = baseline
    review = pending.review
    pins = {"request": pair._write(root / "request.json", request),
            "report": pair._write(root / "report.json", review["proposal"]),
            "review": pair._write(root / "review.json", review)}
    now = live._session.now
    timeline = {"applyQpc": now()}
    issued = {}

    def approve(offered):
        require(not issued and _pin(offered) == _pin(review), "repeated or different review")
        expected = dict(scope="test-copy", project=str(project),
                        identity={k: versions["project"][k] for k in ("volume", "id", "created")})
        require(frame.decode((journal / "test-copy.json").read_bytes()) == expected, "different test copy")
        require(merge.capture(project) == baseline, "project changed before approval")
        a = live.recheck(proof)
        _, b, candidate, raw_b, _ = trace._recording(root / "b", live._candidate, "b")
        raw_a = (live.root / "readbacks/1.rgba").read_bytes()
        grant = _authorize(offered, request, versions, original, candidate, a, b, raw_a, raw_b, reordered)
        issued["grant"] = grant
        pins["grant"] = pair._write(root / "grant.json", grant)
        timeline["approvedQpc"] = now()
        live.recheck(proof)
        require(merge.capture(project) == baseline, "project changed during approval")
        timeline["recheckedQpc"] = now()
        if conflict:
            issued["edited"] = _reorder(project, original)
            timeline["reorderedQpc"] = now()
        return grant

    operation = review["operation"]
    if conflict:
        try:
            pending.apply(approve=approve)
        except ValueError as exc:
            timeline["rejectedQpc"] = now()
            require("edited" in issued and "changed" in str(exc), "unexpected denial")
            queried = merge.query(project, journal, operation)
            timeline["queriedQpc"] = now()
            _, preserved = merge.capture(project)
            require(preserved == issued["edited"] and queried["state"] in ("missing", "not_committed"),
                    "concurrent edit not preserved")
            rejection = dict(status="rejected", reason=str(exc), edited=issued["edited"],
                             preserved=preserved, query=queried)
            pins["rejection"] = pair._write(root / "rejection.json", rejection)
        else:
            raise ValueError("unexpected commit over a concurrent edit")
    else:
        result = pending.apply(approve=approve)
        timeline["mergedQpc"] = now()
        require(result["state"] == "committed", "commit outcome requires inspection")
        committed = merge.capture(project)
        repeat = pending.apply(approve=approve)
        timeline["repeatedQpc"] = now()
        queried = merge.query(project, journal, operation)
        timeline["queriedQpc"] = now()
        require(_pin(result) == _pin(repeat) == _pin(queried), "different replay receipt")
        require(committed == merge.capture(project) and committed[0] == frame.snapshot(root / "b/work")
                and committed[1] == result["after"], "unexpected committed version")
        require(result["operation"] == operation and result["before"] == versions
                and result["record"] == dict(review=review, approval=issued["grant"]), "wrong commit binding")
        for key, value in (("result", result), ("repeat", repeat), ("query", queried)):
            pins[key] = pair._write(root / f"{key}.json", value)
    live.recheck(proof)
    return dict(**pins, timeline=timeline)


def _trial(build, pin, root, project, *, reordered=False, conflict=False):
    expected = "conflict" if conflict else ("reordered" if reordered else "normal")
    require(root.name == expected and (not conflict or root.parent.name == "reordered")
            and project == (root.parent if conflict else root) / "p/work"
            and project.resolve(strict=True) == project and not project.is_relative_to(ROOT), "wrong test copy")
    journal = root / "journal"
    journal.mkdir(parents=True)
    merge.register_test_copy(project, journal)
    baseline = merge.capture(project)
    a, b = root / "a", root / "b"
    shutil.copytree(project, a / "project")
    require(frame.snapshot(a / "project") == baseline[0], "wrong initial snapshot")
    with pair._recording(a, build, pin, reordered) as live:
        proof, rule = live.observe(), live.policy
        request = pair.preview_override.prepare_request(live, proof, point=rule["point"],
                                                        address=rule["target"], value=rule["write"])
        with merge.stage(project, journal, live, proof, request, live.preview) as pending:
            pins = _apply(root, project, journal, live, proof, request, pending, baseline, reordered, conflict)
        live.recheck(proof)
    pins.update(a=digest(a / "summary.json"), b=digest(b / "summary.json"))
    trace.compare(a, b, a_pin=pins["a"], b_pin=pins["b"])
    return pins


def _reload(build, pin, root, pins, reordered):
    # The third preview's actual NOVA_PREVIEW_ROOT is the same p/work
    # directory registered before approval. Only its evidence copy is new.
    out = root / "p"
    project = out / "work"
    inputs = merge.capture(project)
    result = frame.decode((root / "result.json").read_bytes())
    require(inputs[1] == result["after"] and inputs[0] == frame.snapshot(root / "b/work"),
            "committed project changed before reload")
    report = current.host(build, pin)
    scripts = _tools()
    shutil.copytree(project, out / "project")
    shutil.copytree(build / "app", out / "app")
    expected = inventory(project)
    require(expected == inventory(out / "project") and inventory(out / "app") == report["files"],
            "wrong host or reload snapshot")
    with pair._open_b(out, expected, report) as session:
        live = pair._Candidate(session)
        try:
            require(live.project == project, "reader used another project")
            proof = live.observe()
            observed = session.now()
            for side in ("a", "b"):
                original = trace._summary(root / side, pins[side])
                require(session.session != original["session"] and session.proc.pid != original["pid"],
                        "missing independent process")
            before = frame.inspect_trace(root / "a", pin=pins["a"])
            preview = frame.inspect_trace(root / "b", pin=pins["b"])
            trace._semantics(before, proof, result["record"]["review"]["proposal"]["edit"]["after"]["path"])
            require(proof["frames"][1]["instances"] == preview["frames"][1]["instances"]
                    and (out / "readbacks/1.rgba").read_bytes() == (root / "b/readbacks/1.rgba").read_bytes(),
                    "different reloaded values or pixels")
            live.recheck(proof)
            rechecked = session.now()
        finally:
            live._session = None
    pair._closed(live, proof)
    require(session.proc.returncode == 0 and session.seq == 2, "unclean reload shutdown")
    require(merge.capture(project) == inputs, "reload changed the committed project")
    require(inventory(out / "app") == report["files"] and inventory(out / "readbacks") == session.images
            and scripts == _tools() and current.host(build, pin) == report, "changed reload inputs or outputs")
    summary = dict(task=TASK, role="p", reordered=reordered, originPin=pins["a"], candidatePin=pins["b"],
                   project=str(project), operation=result["operation"], driver=digest(Path(__file__)),
                   build=pin, buildId=report["buildId"], sdk=report["sdk"], types=report["types"],
                   fixture=digest(Path(drive.fixture.__file__)), scripts=scripts,
                   records={name: digest(out / name) for name in current.RECORDS},
                   before=proof["projectDigest"], after=proof["projectDigest"],
                   pid=session.proc.pid, session=session.session, processes=1, qpcFrequency=session.frequency,
                   frames=session.frame, saves=session.saved, commands=session.seq,
                   clicks=session.clicks, timings=session.timings, readbacks=session.images,
                   observedQpc=observed, recheckedQpc=rechecked, hostClosed=True, livePin=live.pin)
    record = pair._write(out / "summary.json", summary)
    require(current.proof_pin(frame.inspect_trace(out, pin=record)) == live.pin, "different reload replay")
    return record


def _run_case(build, pin, types, root, reordered):
    project = root / "p/work"
    require(not root.exists(), "use a new disposable copy")
    pair._source(project, types, False)
    if reordered:
        conflict = _trial(build, pin, root / "conflict", project, conflict=True)
        refusal = frame.decode((root / "conflict/rejection.json").read_bytes())
        require(merge.capture(project)[1] == refusal["preserved"], "concurrent edit lost before restart")
    pins = _trial(build, pin, root, project, reordered=reordered)
    if reordered:
        review = frame.decode((root / "review.json").read_bytes())
        require(review["versions"] == refusal["preserved"], "previewed a different concurrent edit")
        pins["conflict"] = conflict
    pins["p"] = _reload(build, pin, root, pins, reordered)
    return pins


def run(build, pin, types, out):
    build, types, out = pair._output(build, types, out)
    scripts = _tools()
    current.host(build, pin)
    out.mkdir(parents=True)
    try:
        cases = {name: _run_case(build, pin, types, out / name, name == "reordered")
                 for name in ("normal", "reordered")}
        require(_tools() == scripts, "changed experiment")
        summary = dict(task=TASK, build=pin, scripts=scripts, cases=cases)
        return dict(out=str(out), pin=pair._write(out / "summary.json", summary))
    except Exception as exc:
        pair._write(out / "failure.json", dict(task=TASK, build=pin, scripts=scripts, error=str(exc)))
        raise


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("build", "types", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--pin", required=True, help="SHA-256 of RFLOAD-02 report.json")
    print(json.dumps(run(**vars(parser.parse_args()))))
