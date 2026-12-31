"""Revise one explicitly approved local override on a disposable Windows project.

Reserve the same four Windows resources as merge_live.py. All eight displays use
the real preview executable. Approval and journal access stay in this process.
"""
import argparse
from contextlib import contextmanager
from copy import copy, deepcopy
import json
from pathlib import Path
import shutil
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path[:0] = [str(HERE), str(ROOT / "tools/qa_cli")]
try:
    import merge_live as host
    import placement_intent
finally:
    del sys.path[:2]

TASK = "RFEDIT-03-REVISE-LIVE"
pair, frame, merge, current = host.pair, host.frame, host.merge, host.current
save, digest, require, inventory = pair._write, host.digest, host.require, host.inventory
SCENE = frame.f.SCENE_PATH


def inputs():
    files = [Path(__file__).resolve(), Path(placement_intent.__file__), Path(placement_intent.impact.__file__)]
    return host._tools() | {p.relative_to(ROOT).as_posix(): digest(p) for p in files}


def policy(replace, red):
    rule = pair.policy()
    if replace:
        require(abs(red - 143) <= 1, "unexpected first readback")
        rule.update(expected=dict(effective=0.3, overrideExists=True), replaceLocal=True,
                    write=0.25, red=[red, 136])
    else:
        rule.update(write=0.3, red=[255, 143])
    return rule


def _first(s):
    # RFLOAD's original OPEN helper assumes 1 or 0.5. Use its standard
    # command log, graph projection and full-frame receipt check instead.
    s.seq = 1
    sent = s.now()
    s.proc.stdin.write("1 OPEN\n")
    s.proc.stdin.flush()
    game, shown, reply = s.read("RF_GAME"), s.read("RF_FRAME"), s.read("RF_REPLY")
    cmd = dict(seq=1, command="1 OPEN", sendQpc=sent, receivedQpc=s.now(), processes=s.processes())
    host.drive.log(s.commands, **cmd)
    frame.match(cmd, dict(processes=1), "job")
    frame.match(reply, dict(command="OPEN", ok=True, reason=None), "open")
    frame.match(shown, dict(command="OPEN", pid=s.proc.pid, frame=1, gameFrames=1, layout=1, drawLayout=1,
                            input=None, inputFrame=0, inputLayout=0, qpcFrequency=s.frequency,
                            applicationBuild=s.report["buildId"], languageBuild=s.report["languageBuildId"],
                            width=frame.WIDTH, height=frame.HEIGHT, staged=True, stageAttempted=True,
                            useCandidate=True, vendor=0x10de, adapter=0x24c9), "host")
    files = frame.snapshot(s.work)
    revision = frame.digest(files)
    require(revision == host.drive.snapshot_id(s.files), "changed source")
    frame.match(game, dict(frame=1, inputFrame=0, inputLayout=0, layout=1, drawLayout=1, clicks=0,
                           clicked=0, hit=0, consumed=False, published=True, sourceDigest=revision, error=None), "game")
    frame.verify_reads(files, "OPEN", game)
    frame.bursts(game, 1, 1, [frame.decode(files[frame.f.FX_PATH])["emitters"][0]] * 2)
    model = frame.projection(files)
    draws, instances = (frame.bindings(game[k], model, revision, 1, revision) for k in ("draws", "instances"))
    require(draws == instances, "different active and displayed bindings")
    frame.check_draws(shown["draws"], draws)
    image = frame.check_receipt(s.out, shown, draws, None, cmd)
    s.images["1.rgba"] = image
    s.shown = s.layout = s.frame = 1
    row = {k: game[k] for k in ("session", "frame", "layout", "drawLayout", "inputFrame", "inputLayout",
                               "hit", "consumed", "clicked", "clicks", "published", "error", "bursts")}
    row.update(pid=s.proc.pid, input=None, activeDigest=revision, projectDigest=revision,
               draws=draws, instances=instances, readback=image, receipt={k: shown[k] for k in current.RECEIPT})
    return dict(session=s.session, frames={1: row}, latest=1, timings=[],
                projectDigest=revision, sourceDigest=revision, layout=1)


class Display(pair._Candidate):
    def __init__(self, session, rule):
        self._session, self.root, self.project = session, session.out, session.work
        self.policy = deepcopy(rule)
        self._proof = _first(session)
        self._pin = current.proof_pin(self._proof)
        self._records = {n: digest(self.root / n) for n in current.RECORDS[:3]}
        self._ensure_open()


@contextmanager
def _display(root, build, pin, rule, files, project=None):
    # P always runs against the registered work directory. After exit archive
    # its evidence next to A and B without replacing or renaming the project.
    out = project.parent if project is not None else root
    report = current.host(build, pin)
    if project is None:
        for name, data in files.items():
            file = out / "work" / name
            file.parent.mkdir(parents=True, exist_ok=True)
            with file.open("xb") as stream:
                stream.write(data)
    else:
        require(project == root.parents[1] / "p/work" and project.resolve(strict=True) == project
                and set(out.iterdir()) == {project}, "wrong reload project")
    work = out / "work"
    shutil.copytree(work, out / "project")
    shutil.copytree(build / "app", out / "app")
    require(files == frame.snapshot(work) == frame.snapshot(out / "project")
            and inventory(out / "app") == report["files"], "wrong deployment")
    with pair._open_b(out, inventory(work), report) as session:
        live = Display(session, rule)
        try:
            proof = live.observe()
            observed = session.now()
            yield live
            live.recheck(proof)
            rechecked = session.now()
        finally:
            live._session = None
    pair._closed(live, proof)
    require(session.proc.returncode == 0 and session.seq == 2 and session.frame == 1, "unclean shutdown")
    require(current.host(build, pin) == report and inventory(out / "app") == report["files"]
            and files == frame.snapshot(work) and inventory(out / "readbacks") == session.images, "changed display")
    if project is not None:
        require(root.resolve() == root and root.parent.parent == out.parent, "wrong archive")
        shutil.copytree(work, root / "work")
        for entry in list(out.iterdir()):
            if entry != work:
                require(entry.resolve() == entry and entry.parent == out, "invalid archive entry")
                entry.rename(root / entry.name)
    summary = dict(task=TASK, role=root.name, project=str(work), build=pin, buildId=report["buildId"],
                   types=report["types"], sdk=report["sdk"], livePin=live.pin, hostClosed=True,
                   records={k: digest(root / k) for k in current.RECORDS},
                   before=proof["projectDigest"], after=proof["projectDigest"], processes=1,
                   pid=session.proc.pid, session=session.session, qpcFrequency=session.frequency,
                   frames=session.frame, saves=session.saved, commands=session.seq, clicks=session.clicks,
                   timings=session.timings, readbacks=session.images, observedQpc=observed, recheckedQpc=rechecked)
    sealed = save(root / "summary.json", summary)
    require(current.proof_pin(frame.inspect_trace(root, pin=sealed)) == live.pin, "different archived view")


def _delta(original, candidate, replace):
    """Compute the permitted byte span independently of the patch writer."""
    require(len(original) == 11 and original.keys() == candidate.keys()
            and [k for k in original if original[k] != candidate[k]] == [SCENE], "unexpected write set")
    raw = original[SCENE]
    doc = host.trace.parse(raw)
    left, right = doc.value["children"]
    require([left["localId"], right["localId"]] == ["16", "17"] and "overrides" not in left,
            "wrong card placements")
    if replace:
        require(len(right["overrides"]) == 1, "wrong override count")
        start, end = doc.spans[("children", 1, "overrides", 0, "value")]
        require(raw[start:end] == b"0.3", "wrong old literal")
        new = b"0.25"
    else:
        require("overrides" not in right, "expected inherited value")
        start = end = doc.spans[("children", 1, next(reversed(right)))][1]
        new = (b', "overrides": [{"placements": ["4"], "node": "9", "component": "11", '
               b'"field": "opacity", "value": 0.3}]')
    require(candidate[SCENE] == raw[:start] + new + raw[end:], "unapproved Scene bytes")
    return dict(file=SCENE, start=start, end=end, replacement=new.decode(), outer="17", relativePlacements=["4"])


def _pixels(first, second, rule):
    require(len(first) == len(second) == 960 * 540 * 4, "truncated image")
    old, new = rule["red"]
    cursor = count = 0
    for y in range(246, 270):
        begin = (y * 960 + 668) * 4
        require(first[cursor:begin] == second[cursor:begin], "change outside right sword")
        cursor = begin + 24 * 4
        for i in range(begin, cursor, 4):
            require(first[i] == old and abs(second[i] - new) <= 1 and first[i] != second[i]
                    and first[i + 1:i + 4] == second[i + 1:i + 4] == b"\0\0\xff", "wrong sword pixel")
            count += 1
    require(first[cursor:] == second[cursor:] and count == 576, "wrong extent")
    return second[(258 * 960 + 680) * 4]


def _scope(view, rule):
    row = view["frames"][1]
    return dict(session=view["session"], pid=row["pid"], frame=1, generation=1,
                source=view["sourceDigest"], receipt=row["receipt"], readback=row["readback"],
                livePin=current.proof_pin(view), policyPin=current.proof_pin(rule))


def _inspect(root, review, rule, baseline, a, b):
    original, versions = baseline
    candidate = frame.snapshot(root / "b/work")
    delta = _delta(original, candidate, rule["expected"]["overrideExists"])
    before, after = _scope(a, rule), _scope(b, rule)
    require(before["session"] != after["session"] and before["pid"] != after["pid"]
            and before["receipt"]["presentQpc"] < after["receipt"]["presentQpc"], "reused preview")
    first, second = [(root / name / "readbacks/1.rgba").read_bytes() for name in ("a", "b")]
    for scope, files, raw in ((before, original, first), (after, candidate, second)):
        require(frame.digest(files) == scope["source"] and frame.sha(raw) == scope["readback"],
                "different displayed inputs")
    red = _pixels(first, second, rule)
    expected = dict(schema=1, op="preview", base=before, readSet={k: frame.sha(v) for k, v in original.items()},
                    point=rule["point"], target=rule["target"], expected=rule["expected"], write=rule["write"])
    expected["requestId"] = current.proof_pin(expected)
    require(expected["readSet"] == {k: v["sha256"] for k, v in versions["files"].items()}, "old read set")
    edit = review["proposal"]["edit"]
    frame.match(edit, dict(**delta, address=rule["target"]), "edit")
    for key, proof, value in (("before", a, rule["expected"]["effective"]), ("after", b, rule["write"])):
        item = frame.locate(proof, 1, 680, 258)["address"]
        local = value != 1
        require(item["placements"] == ["17", "4"] and item["override"]["supplied"] is local
                and item["authored"] == edit[key]["effective"] == value
                and item["runtime"] == edit[key]["runtime"] == frame.single(value), "wrong opacity projection")
        frame.match(edit[key], dict(overrideExists=local, layer="placement" if local else "default",
                                    file=SCENE if local else frame.f.SWORD_PATH), "source layer")
        if local:
            frame.match(edit[key], dict(path="/children/1/overrides/0/value", authoredText=str(value)), "literal")
    comparison = dict(changedPixels=576, region=rule["region"], size=rule["size"], red=rule["red"],
                      tolerance=1, outsideChanges=0, instance="Scene/17", hits=["UI/17"], instances=4)
    proposal = dict(status="previewed", request=expected, edit=edit, before=before, after=after,
                    comparison=comparison, writesAuthorized=False)
    exact = dict(schema=1, action="apply", proposal=proposal, versions=versions, scope="test-copy",
                 writeSet={SCENE: frame.sha(candidate[SCENE])})
    exact["operation"] = host._pin(exact)
    require(host._pin(review) == host._pin(exact), "unapproved review")
    return red


def _refuse(action, reason):
    try:
        action()
    except ValueError as error:
        require(reason in str(error), f"unexpected refusal: {error}")
        return str(error)
    raise ValueError("accepted invalid request: " + reason)


def _reject_old(live, proof, menu, decision, first, denied):
    old = first["decision"]
    errors = dict(
        staleObservation=_refuse(lambda: placement_intent.PlacementMenu(
            live, first["proof"], locate=frame.locate), "stale proof"),
        staleDecision=_refuse(lambda: menu.prepare(old), "unknown placement"),
        staleId=_refuse(lambda: menu.prepare(dict(decision, id=old["id"])), "unknown placement"),
        deniedDecision=_refuse(lambda: menu.prepare(denied["decision"]), "unknown placement"))
    for label in ("wrongExpected", "noReplaceLocal", "falseReplaceLocal"):
        alternate = copy(live)
        alternate.policy = deepcopy(live.policy)
        if label == "wrongExpected":
            alternate.policy["expected"]["effective"] = frame.single(0.3)
        elif label == "noReplaceLocal":
            del alternate.policy["replaceLocal"]
        else:
            alternate.policy["replaceLocal"] = False
        attempt = placement_intent.PlacementMenu(alternate, proof, locate=frame.locate)
        errors[label] = _refuse(lambda: attempt.prepare(decision), "outside approved intent")
    return errors


def _apply(root, project, journal, pending, live, proof, baseline, rule, wrong_grant):
    now = live._session.now
    review = pending.review
    save(root / "report.json", review["proposal"])
    save(root / "review.json", review)
    clock = {"reviewQpc": now()}
    previous = inventory(journal)
    issued = {}

    def approve(offered):
        require(not issued and host._pin(offered) == host._pin(review), "different or repeated approval")
        b = frame.inspect_trace(root / "b", pin=digest(root / "b/summary.json"))
        issued["red"] = _inspect(root, offered, rule, baseline, live.recheck(proof), b)
        require(merge.capture(project) == baseline and inventory(journal) == previous, "changed before approval")
        issued["grant"] = wrong_grant or merge.approval(offered, actor=TASK)
        save(root / ("wrong-grant.json" if wrong_grant else "grant.json"), issued["grant"])
        clock["approvedQpc" if not wrong_grant else "wrongGrantQpc"] = now()
        return issued["grant"]

    operation = review["operation"]
    if wrong_grant:
        error = _refuse(lambda: pending.apply(approve=approve), "explicit approval")
        clock["rejectedQpc"] = now()
        consumed = _refuse(lambda: pending.apply(approve=approve), "discarded proposal")
        clock["repeatedQpc"] = now()
        query = merge.query(project, journal, operation)
        require(query["state"] == "missing" and merge.capture(project) == baseline
                and inventory(journal) == previous, "wrong approval modified the project or journal")
        save(root / "rejection.json", dict(reason=error, repeat=consumed, preserved=baseline[1], journal=previous))
    else:
        result = pending.apply(approve=approve)
        clock["mergedQpc"] = now()
        save(root / "result.json", result)
        require(result["state"] == "committed" and result["operation"] == operation
                and result["before"] == baseline[1] and result["path"] == SCENE
                and result["record"] == dict(review=review, approval=issued["grant"]), "unexpected commit")
        after = merge.capture(project)
        require(after == (frame.snapshot(root / "b/work"), result["after"]), "different committed version")
        repeat = pending.apply(approve=approve)
        clock["repeatedQpc"] = now()
        save(root / "repeat.json", repeat)
        query = merge.query(project, journal, operation)
        require(query == result == repeat and after == merge.capture(project), "repeat issued a write")
    clock["queriedQpc"] = now()
    save(root / "query.json", query)
    save(root / "timeline.json", clock)
    return issued | dict(operation=operation, after=merge.capture(project))


def _round(root, build, pin, project, journal, first=None, denied=None):
    root.mkdir()
    rule = policy(first is not None, first["red"] if first else 255)
    save(root / "policy.json", rule)
    baseline = merge.capture(project)
    require(not first or baseline == first["after"], "changed between revisions")
    with _display(root / "a", build, pin, rule, baseline[0]) as live:
        proof = live.observe()
        menu = placement_intent.PlacementMenu(live, proof, locate=frame.locate)
        items = menu.items
        save(root / "items.json", items)
        require(len(items) == 2 and {tuple(x["point"]) for x in items} == {(200, 258), (680, 258)},
                "expected two distinct placements")
        right, = [x for x in items if x["address"] == rule["target"]]
        require(right["point"] == rule["point"] and right["current"] == rule["expected"]["effective"],
                "different selected field")
        decision = dict(action="propose", id=right["id"], value=rule["write"])
        save(root / "decision.json", decision)
        if denied is not None:
            save(root / "rejections.json", _reject_old(live, proof, menu, decision, first, denied))
            require(merge.capture(project) == baseline, "negative request changed the project")
        request = menu.prepare(decision)
        save(root / "request.json", request)

        def preview(files):
            _delta(baseline[0], files, first is not None)
            return _display(root / "b", build, pin, rule, files)

        wrong = first["grant"] if first and not denied else None
        with merge.stage(project, journal, live, proof, request, preview) as pending:
            require(pending.review["proposal"]["request"] == request, "different request")
            applied = _apply(root, project, journal, pending, live, proof, baseline, rule, wrong)
        live.recheck(proof)
    if not wrong:
        with _display(root / "p", build, pin, rule, applied["after"][0], project) as reader:
            actual = reader.observe()
            expected = frame.inspect_trace(root / "b", pin=digest(root / "b/summary.json"))
            require(actual["session"] not in (proof["session"], expected["session"])
                    and reader.project == project and actual["sourceDigest"] == expected["sourceDigest"],
                    "not a fresh read of the committed project")
            a, b, p = [view["frames"][1] for view in (proof, expected, actual)]
            require(p["pid"] not in (a["pid"], b["pid"]) and p["instances"] == b["instances"]
                    and p["readback"] == b["readback"] and p["bursts"] == b["bursts"],
                    "different reload process, values, pixels or gameplay")
        require(merge.capture(project) == applied["after"], "reload changed the project")
    else:
        require(merge.capture(project) == baseline, "denied operation changed the project")
    return applied | dict(proof=proof, decision=decision)


def run(build: Path, pin: str, types: Path, out: Path):
    build, types, out = pair._output(build, types, out)
    scripts = inputs()
    out.mkdir(parents=True)
    stage = "setup"
    try:
        report = current.host(build, pin)
        require(digest(types) == report["types"], "wrong declarations")
        project, journal = out / "p/work", out / "journal"
        pair._source(project, types, False)
        journal.mkdir()
        registration = merge.register_test_copy(project, journal)
        stage = "create"
        args = (build, pin, project, journal)
        first = _round(out / stage, *args)
        stage = "denied"
        denied = _round(out / stage, *args, first)
        stage = "replace"
        last = _round(out / stage, *args, first, denied)
        stage = "verify"
        operations = {name: data["operation"] for name, data in
                      (("create", first), ("denied", denied), ("replace", last))}
        require(len(set(operations.values())) == 3 and inputs() == scripts, "reused proposal or changed inputs")
        summary = dict(task=TASK, build=pin, types=report["types"], registration=registration, scripts=scripts,
                       operations=operations, files=inventory(out))
        return dict(out=str(out), pin=save(out / "summary.json", summary))
    except Exception as error:
        save(out / "failure.json", dict(task=TASK, build=pin, scripts=scripts, stage=stage,
                                        error=type(error).__name__, reason=str(error)))
        raise


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    for option in ("build", "types", "out"):
        cli.add_argument("--" + option, type=Path, required=True)
    cli.add_argument("--pin", required=True)
    print(json.dumps(run(**vars(cli.parse_args()))))
