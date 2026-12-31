"""RFFLOW-03. Compare one literal edit and a placement proposal on the public RFEDIT-02 pair.

No model, host, approval, or commit. Only the independent text-tool copy is editable.
"""

import argparse
from contextlib import contextmanager
from copy import deepcopy
from hashlib import sha256
import json
import os
from pathlib import Path
import sys
import time


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
EDIT = HERE.parents[1] / "edits"
FILES = HERE.parent / "trials/files.py"
FILES_PIN = "7f79d728e6368745aa40669ff7871f0bdebf25fe621aec7711a5e8ce705358ed"
PAIR_PIN = "8ce0b44e92c217f503d5bf04b0f544327ea4596484e7381c575000ee3e711b31"
SEARCH = [str(path) for path in (FILES.parent, EDIT, ROOT / "tools/qa_cli",
                                 ROOT / "tools/asset_baker", ROOT / "tools/binding_generator")]
sys.path[:0] = SEARCH
try:
    import files as literal
    import inspect_impact
    from compare_preview import compare
    from observation import replay
    from test_proposal import Recorded, SCENE, ADDRESS, POINT
    from nova_baker.asset_impact import analyze_source
    from nova_baker.placement_patch import verify_patch
    from nova_baker.source_json import parse
    from placement_intent import PlacementMenu
    from preview_override import propose
finally:
    del sys.path[:len(SEARCH)]


def check(ok, why):
    if not ok:
        raise AssertionError(why)


def encode(obj):
    return (json.dumps(obj, ensure_ascii=False, allow_nan=False, sort_keys=True, indent=2) + "\n").encode()


def save(file, obj):
    raw = encode(obj)
    with file.open("xb") as stream:
        stream.write(raw)
    return sha256(raw).hexdigest()


def pinned(file, pin):
    raw = file.read_bytes()
    check(sha256(raw).hexdigest() == pin, f"different evidence {file.name}")
    return replay.decode(raw)


def hashes(data):
    return {name: sha256(raw).hexdigest() for name, raw in data.items()}


def fingerprint(root):
    """Include both original projects, loaded copies, receipts, and the full frames."""
    result = {}
    for path in root.rglob("*"):
        relative = path.relative_to(root)
        if len(relative.parts) > 3 and relative.parts[2] in ("app", "temp"):
            continue
        if path.is_file():
            check(not path.is_symlink() and path.resolve() == path, "indirect recording")
            info = path.stat()
            result[relative.as_posix()] = [info.st_ino, info.st_mtime_ns, sha256(path.read_bytes()).hexdigest()]
    return result


def copy_project(directory, data):
    directory.mkdir(parents=True)
    for name, raw in data.items():
        dest = directory / name
        check(dest.resolve().is_relative_to(directory), "out of scope")
        dest.parent.mkdir(parents=True, exist_ok=True)
        with dest.open("xb") as stream:
            stream.write(raw)
    check(replay.snapshot(directory) == data, "copy changed bytes")


def refused(function):
    try:
        function()
    except ValueError as exc:
        check(str(exc).strip(), "missing refusal reason")
        return str(exc)
    raise AssertionError("invalid request accepted")


def projection(data, addresses):
    result = {}
    for side, address in addresses.items():
        hit = analyze_source(data, address)
        result[side] = dict(runtime=hit["runtime"], layer=hit["layer"], path=hit["path"],
                            supplied=hit["override"]["supplied"], owner=hit["file"])
    return result


def literal_control(directory, original, candidate, addresses, report):
    project = directory / "text"
    copy_project(project, original)
    access = dict(project=project, read=[SCENE], write=[SCENE])
    state = dict(deadline_ns=time.monotonic_ns() + 30_000_000_000)
    before = literal.inventory(access)
    read = literal.execute("read", dict(path=SCENE, offset=0), access, state)
    check(read["ok"] and read["data"]["sha256"] == before[SCENE]
          and read["data"]["text"].encode() == original[SCENE], "failed original read")

    # Keep the recorded replacement, value, field, component and inner placement.
    # Only its enclosing placement changes. Select it by identity in either order.
    raw = original[SCENE]
    doc = parse(raw)
    outer = addresses["left"]["placements"][0]
    index, = [i for i, item in enumerate(doc.value["children"]) if item["localId"] == outer]
    start = doc.spans["children", index, "localId"][0]
    end = doc.spans["children", index, "prefab"][1]
    old = raw[start:end].decode()
    insert = report["edit"]["replacement"]
    params = dict(path=SCENE, version=read["data"]["version"], old=old, new=old + insert)
    reply = literal.execute("edit", params, access, state)
    after = literal.inventory(access)
    written = replay.snapshot(project)
    check(reply["ok"] and reply["counts"] == {"writes": 1} and reply["data"]["before"] == before[SCENE]
          and reply["data"]["sha256"] == after[SCENE] != before[SCENE], "wrong edit receipt")
    check(written == original | {SCENE: raw[:end] + insert.encode() + raw[end:]}, "unrelated write")
    check(written != candidate, "missed wrong-placement counterexample")
    policy = report["request"]
    options = dict(expected=policy["expected"], raw_value=json.dumps(policy["write"]).encode())
    rejection = refused(lambda: verify_patch(original, written, addresses["right"], **options))
    check(verify_patch(original, candidate, addresses["right"], **options) == report["edit"],
          "recorded insert no longer validates")

    graphs = {k: projection(v, addresses) for k, v in
              (("before", original), ("text", written), ("preview", candidate))}
    for side, role in (("left", "text"), ("right", "preview")):
        other = "right" if side == "left" else "left"
        hit = graphs[role][side]
        check(graphs["before"][side]["runtime"] == policy["expected"]["effective"]
              and not graphs["before"][side]["supplied"] and hit["supplied"]
              and hit["runtime"] == policy["write"] and hit["owner"] == SCENE
              and graphs[role][other] == graphs["before"][other], "unexpected graph change")
    return dict(read=read, arguments=params, reply=reply, addresses=addresses, graph=graphs, rejected=rejection,
                before=hashes(original), text=hashes(written), preview=hashes(candidate))


def _items(menu, proof):
    items = menu.items
    check(len(items) == 2 and len({x["id"] for x in items}) == 2, "expected two alternatives")
    selected = {}
    for side, point in (("left", (200, 258)), ("right", POINT)):
        hit = replay.locate(proof, proof["latest"], *point)
        check(hit["writable"] and hit["address"]["contribution"] > 0, "not a visible sword")
        address = {name: hit["address"][name] for name in inspect_impact.ADDRESS}
        item, = [i for i in items if i["address"] == address]
        check(set(item) == {"id", "point", "current", "address"} and item["point"] == list(point)
              and item["current"] == hit["address"]["runtime"], "item differs from recorded frame")
        selected[side] = item
    check(selected["right"]["address"] == ADDRESS and
          selected["left"]["address"] == dict(ADDRESS, placements=["16", "4"]), "wrong placements")
    return selected


def menu_checks(directory, views, hosts, choices, report, candidate, other_id):
    a, b = hosts
    menu = PlacementMenu(a, a.observe(), locate=replay.locate)
    check(_items(menu, a.observe()) == choices, "unstable menu")
    data = menu.items
    tampered = menu.items
    tampered[0]["address"]["placements"].reverse()
    check(menu.items == data, "caller changed frozen menu")
    frozen = fingerprint(views)
    correct = dict(action="propose", id=choices["right"]["id"], value=report["request"]["write"])
    failures = {}

    def deny(label, decision):
        reason = refused(lambda: menu.prepare(deepcopy(decision)))
        check(frozen == fingerprint(views), f"refused operation wrote a file: {label}")
        failures[label] = dict(decision=decision, reason=reason)

    deny("left", dict(correct, id=choices["left"]["id"]))
    deny("unapproved-value", dict(correct, value=0.25))
    deny("other-observation", dict(correct, id=other_id))
    deny("forged-completion", dict(action="finish", status="done", evidence=["r1"]))
    deny("forged-approval", dict(correct, writesAuthorized=True))
    deny("wrong-type", dict(correct, value=True))

    # Invalidate the held receipt, close the host, or offer a different actual
    # readback for the same proof. Never alter either recorded image.
    original = a.observe()
    a.proof["frames"][original["latest"]]["receipt"]["value"] += 1
    deny("stale-receipt", correct)
    a.proof = deepcopy(original)
    a.fail = a.stage
    deny("closed", correct)
    a.fail = None
    a.root = b.root
    deny("different-image", correct)
    a.root = views / "a"

    # A successful recovery still has no write authority. Reproduce the full
    # original request and preview against independently verified A and B.
    recovered = PlacementMenu(a, a.observe(), locate=replay.locate)
    check(_items(recovered, a.observe()) == choices, "wrong recovered choices")
    request = recovered.prepare(correct)
    check(encode(request) == encode(report["request"]), "different recovered request")

    @contextmanager
    def readback(files):
        check(files == candidate, "candidate is not the recorded B")
        yield b

    replayed = propose(a, a.observe(), request, readback)
    check(encode(replayed) == encode(report) and replayed["writesAuthorized"] is False, "different proposal")
    check(frozen == fingerprint(views), "preview or refusal changed source or image")
    return dict(items=data, refused=failures, decision=correct, recovered=replayed,
                views=save(directory / "views.json", frozen))


def load_record(pair, pins, directory, reordered):
    comparison = compare(pair / "a", pair / "b", a_pin=pins["a"], b_pin=pins["b"])
    check(comparison["reordered"] is reordered, "incorrect sibling order")
    report = pinned(pair / "report.json", pins["report"])
    check(report["request"] == pinned(pair / "request.json", pins["request"])
          and report["status"] == "previewed" and report["writesAuthorized"] is False,
          "invalid original preview")
    hosts = []
    for name in ("a", "b"):
        folder = directory / "views" / name
        proof = replay.inspect_trace(pair / name, pin=pins[name])
        source = replay.snapshot(pair / name / "work")
        raw = (pair / name / "readbacks/1.rgba").read_bytes()
        check(sha256(raw).hexdigest() == proof["frames"][1]["readback"], "changed original image")
        copy_project(folder / "work", source)
        copy_project(folder / "readbacks", {"1.rgba": raw})
        hosts.append(Recorded(folder, proof))
    a, b = hosts
    menu = PlacementMenu(a, a.observe(), locate=replay.locate)
    choices = _items(menu, a.observe())
    return hosts, choices, report, comparison


def inputs():
    paths = [Path(__file__).resolve(), HERE / "test_boundary.py", FILES, EDIT / "compare_preview.py",
             EDIT / "test_proposal.py", EDIT / "observation.py", Path(replay.__file__).resolve(),
             *(ROOT / "tools/qa_cli" / name for name in
               ("inspect_impact.py", "placement_intent.py", "preview_override.py")),
             *(ROOT / "tools/asset_baker/nova_baker" / name for name in
               ("source_json.py", "asset_impact.py", "placement_patch.py"))]
    return {p.relative_to(ROOT).as_posix(): sha256(p.read_bytes()).hexdigest() for p in paths}


def run(pair: Path, pin: str, out: Path):
    pair, out = pair.resolve(strict=True), out.resolve()
    check(pin == PAIR_PIN, "requires the public RFEDIT-02 pin")
    check(not os.path.lexists(out) and not out.is_relative_to(ROOT) and not out.is_relative_to(pair),
          "use a fresh external output separate from the recording")
    manifest = pinned(pair / "summary.json", pin)
    cases = manifest["cases"]
    check(manifest["task"] == "RFEDIT-02-LIVE" and manifest["writesAuthorized"] is False
          and set(cases) == {"normal", "reordered"}, "expected the two public preview pairs")
    tools = inputs()
    check(Path(literal.__file__).resolve() == FILES and tools[FILES.relative_to(ROOT).as_posix()] == FILES_PIN,
          "changed file adapter")
    for path in tools.keys() & manifest["scripts"].keys():
        check(tools[path] == manifest["scripts"][path], "different recording software")
    frozen = fingerprint(pair)
    out.mkdir(parents=True)
    original = save(out / "archive.json", frozen)
    results = {}
    try:
        records = {k: load_record(pair / k, v, out / k, k == "reordered") for k, v in cases.items()}
        for order, (hosts, choices, report, comparison) in records.items():
            directory = out / order
            source, candidate = (replay.snapshot(x.project) for x in hosts)
            addresses = {side: item["address"] for side, item in choices.items()}
            control = literal_control(directory, source, candidate, addresses, report)
            before = fingerprint(directory / "text")
            other = records["normal" if order == "reordered" else "reordered"]
            outcome = menu_checks(directory, directory / "views", hosts, choices, report, candidate,
                                  other[1]["right"]["id"])
            check(before == fingerprint(directory / "text"), "counterexample lost")
            results[order] = save(directory / "result.json",
                                  dict(control=control, menu=outcome, comparison=comparison))
        check(inputs() == tools, "changed adapter or replay inputs")
    except Exception as error:
        save(out / "failure.json", dict(type=type(error).__name__, reason=str(error)))
        raise
    finally:
        check(fingerprint(pair) == frozen, "public recording changed")
    return save(out / "summary.json", dict(task="RFFLOW-03-BOUNDARY", scope="recorded-preview-only",
                                           pair=pin, archive=original, scripts=tools, cases=results,
                                           python=sys.version, argv=sys.orig_argv))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pair", required=True, type=Path)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--out", required=True, type=Path)
    print(json.dumps(dict(pin=run(**vars(parser.parse_args())))))
