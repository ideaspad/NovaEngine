"""RFFLOW-01. Reconcile archived game frames with independent source and package readers.

No game, builder, recorder, or editing implementation is imported. The pixel
verifier independently checks the rendered image. Here the focus is the
identity chain from each draw and hit back to its authored value.
"""
import argparse
from collections import Counter
from hashlib import file_digest
import json
from pathlib import Path, PureWindowsPath
import re
import stat
import sys

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE.parent / p) for p in ("load/pack", "edits")]
try:
    import inspect_pack as pkg
    from inspect_frame import decode, digest, f, match, require, sha, snapshot
    from compare_preview import _source_delta
    from nova_baker.source_json import parse
finally:
    del sys.path[:2]

MAIN = (("initial", "frame"), ("broken", "reload"), ("repaired", "reload"),
        ("stale", "reload"), ("restored", "reload"), ("occluded", "occlude"),
        ("clear", "frame"), ("applied", "reload"))
SINGLE = MAIN[:1]
SLOTS = ("16", "17")
SCENE = f.SCENE_PATH
SPRITE = "d100000000000001"
CHAIN = [f.SCENE_GUID, f.CARD_GUID, f.SWORD_GUID]
RIGHT = dict(rootGuid=f.SCENE_GUID, placements=["17", "4"], node="9", component="11",
             typeGuid=SPRITE, stableId="2", field="opacity")
CLOSURE = {f.PROJECT_PATH, f.HISTORY_PATH, f.TYPES_PATH, f.META_PATH, f.IMAGE_PATH,
           SCENE, f.CARD_PATH, f.SWORD_PATH}
POINT = [680, 258]


def same(actual, expected, why):
    require(pkg.canonical(actual) == pkg.canonical(expected), why)


def inventory(root):
    files = {}
    for path in root.rglob("*"):
        require(not path.is_symlink() and not getattr(path.lstat(), "st_file_attributes", 0)
                & stat.FILE_ATTRIBUTE_REPARSE_POINT, "indirect evidence path")
        if path.is_file():
            with path.open("rb") as stream:
                files[path.relative_to(root).as_posix()] = file_digest(stream, "sha256").hexdigest()
    return files


def positive(n):
    return type(n) is int and n > 0


def _address(local):
    return dict(RIGHT, placements=[local, "4"])


def _file(name, guid, pack):
    return f"assets/{guid}.json" if pack else name


def _layers(local, index, applied, pack):
    base = dict(placements=[local, "4"], chain=CHAIN, typeGuid=SPRITE, stableId="2", target=None)
    layers = [dict(base, layer="default", file="catalog:" + f.TYPES_SHA256,
                   path=f"/types/{SPRITE}/fields/2/defaultText", value=1., runtime=1.)]
    if applied and local == "17":
        layers.append(dict(base, layer="placement", file=_file(SCENE, f.SCENE_GUID, pack),
                           path=f"/children/{index}/overrides/0/value", value=.5, runtime=.5))
    return layers


def _game(game, index, applied, pack):
    match(game, dict(requests=0, grants=0, bursts=0), "unexpected business state")
    identities = [game["world"], game["scene"]]
    for name, local in zip(("left", "right"), SLOTS):
        item = game[name]
        layers = _layers(local, index, applied, pack)
        match(item, dict(placements=[local, "4"], node="9", component="11",
                         typeGuid=SPRITE, fieldId="2", field="opacity"), name)
        require(pkg.equivalent(item["layers"], layers)
                and pkg.equivalent(item["opacity"], layers[-1]["runtime"]), f"{name} source or opacity")
        identities.extend((item["instance"], item["componentInstance"]))
    # Each object has its own component namespace, with Card as its first component.
    require(all(map(positive, identities)) and identities[2] != identities[4]
            and identities[3] == identities[5] == 1, "invalid or shared instance identity")
    # The frozen project creates three objects per placement in traversal order.
    require(identities[:2] == [1, 1] and identities[2::2] == ([3, 6] if index else [6, 3]),
            "runtime IDs not associated with the corresponding placement")
    return identities


def _pick(view, blocked, applied):
    """Weights follow the submitted order, including fully obscured contributors."""
    pick = view["pick"]
    match(pick, dict(x=680, y=258, occluded=blocked, address=None if blocked else RIGHT), "selected point")
    layers = []
    visible = 1.
    for i in reversed(range(len(view["quads"]))):
        q = view["quads"][i]
        if q["x"] <= 680 < q["x"] + q["width"] and q["y"] <= 258 < q["y"] + q["height"]:
            alpha = q["rgba"] & 255
            layers.append(dict(quad=i, row=q["row"], alpha=alpha, contribution=visible * (alpha / 255)))
            visible *= 1 - alpha / 255
    require(pkg.equivalent(pick["contributors"], layers), "reported contributors differ from submitted quads")
    require([p["row"] for p in layers] == ([4294967295] if blocked else []) + [6, 5],
            "unexpected contributors at the selected point")
    sword = layers[int(blocked)]
    require(sword["alpha"] == (128 if applied else 255), "unexpected sword alpha")
    if blocked:
        match(view["quads"][-1], dict(x=676, y=254, width=8, height=8, guid=0, slice=0,
                                      rgba=0x405878ff, row=4294967295), "occluder")
    return pick["contributors"][int(blocked)]


def _view(frame, index, applied, pack):
    view, game = frame["view"], frame["game"]
    match(view, dict(version=frame["sequence"], submission=frame["sequence"]), "stale layout")
    rows, origins = view["rows"], view["origins"]
    require(len(rows) == len(origins) == 10 and not view["particles"], "unexpected UI or effects")
    bindings = []
    for side, (name, local) in enumerate(zip(("left", "right"), SLOTS)):
        path = f"/children/{side}"
        for offset, suffix in enumerate(("", "/children/0", "/children/1", "/children/1/children/0", "/children/2")):
            row = side * 5 + offset
            key = int(local + (str(offset) if offset else ""))
            match(rows[row], dict(localId=key, rootGuid=int(f.UI_GUID, 16)), "UI row")
            match(origins[row], dict(localId=key, path=path + suffix, file=_file(f.UI_PATH, f.UI_GUID, pack)),
                  "UI source")
        node = side * 5 + 1
        match(rows[side * 5], dict(kind="Button", action=1, input="Receive"), "input route")
        match(rows[node], dict(kind="Image", parent=side * 5, input="Pass"), "image route")
        value = _layers(local, index, applied, pack)[-1]
        if value["layer"] == "default":
            value.update(file=_file(f.SWORD_PATH, f.SWORD_GUID, pack), path="/children/0/components/0")
        require(pkg.equivalent(origins[node]["opacity"], value)
                and pkg.equivalent(rows[node]["opacity"], value["runtime"]), "image opacity origin")
        bindings.append(dict(row=node, button=local, localId=local + "1",
                             address=_address(local), instance=game[name]["instance"]))
        icon, = [q for q in view["quads"] if q["row"] == node]
        match(icon, dict(guid=int(f.IMAGE_GUID, 16), slice=7, x=668 if side else 188,
                         y=246, width=24, height=24), "submitted slice")
    same(view["bindings"], bindings, "UI image mapped to wrong instance")
    probes = [(680, 258, 5, "17"), (224, 262, 0, "16"), (704, 262, 5, "17")]
    same(view["hits"], [dict(x=x, y=y, row=row, localId=key, input="Receive", action=1)
                        for x, y, row, key in probes], "hit stack")
    return _pick(view, frame["name"] == "occluded", applied)


def _reads(frame, files, fault, pack_revision):
    if pack_revision:
        match(frame, dict(reads=[], hashes={}, revision=pack_revision, fault=None), "package read scope")
        return
    names = set(files) if frame["sequence"] == 1 else CLOSURE if frame["action"] == "reload" else set()
    match(frame, dict(hashes=pkg.hashes(files), revision=digest(files), fault=fault), "active source")
    expected = Counter(names)
    if not fault:
        expected = expected + expected + expected
    require(type(frame["reads"]) is list and Counter(frame["reads"]) == expected, "wrong capture or verification set")


def _inputs(root, build_id):
    baseline = decode((root / "summary.json").read_bytes())
    require(baseline["buildId"] == build_id, "wrong project build")
    # Fixed before the client run. Covers PNG bytes, identity ledger, types, both
    # controls and all source templates, including absent Sprite fields.
    projects = {k: snapshot(root / k / "project") for k in ("normal", "reordered", "broken", "stale")}
    normal = projects["normal"]
    require(digest(normal) == "8fb0e9b9e2a270ba12980a6ac52901dc0a80aa7548dbe64f48068a59802cf98b",
            "changed reference project")
    same(baseline["variants"], {k: pkg.hashes(v) for k, v in projects.items()}, "input manifest")
    faults = {}
    for case, files in projects.items():
        scene = decode(normal[SCENE])
        right = scene["children"][1]
        if case == "reordered":
            scene["children"].reverse()
        elif case == "broken":
            right["prefab"] = dict(guid="c300000000000099")
        elif case == "stale":
            right["overrides"] = [dict(placements=["4"], node="99", component="11", field="opacity", value=.5)]
        exact = (json.dumps(scene, ensure_ascii=False, indent=2) + "\n").encode()
        require(files == {**normal, SCENE: exact}, "wrong inputs for " + case)
        try:
            graph = pkg.model(files)[0]
        except pkg.view.GraphError as exc:
            require(case in ("broken", "stale"), "invalid reference scene")
            faults[case] = dict(code=exc.code, file=exc.file, path=pkg.view.pointer(exc.path), offset=exc.offset)
        else:
            for key in SLOTS:
                hit = graph.resolve(f.SCENE_GUID, [key, "4"], "9", "11", "opacity")
                require(list(hit.chain) == CHAIN and hit.runtime == 1 and hit.layer == "default", "wrong initial value")
    require(set(faults) == {"broken", "stale"}, "expected two distinct defective sources")
    return projects, faults


def _receipt(frame, previous):
    receipt = frame["receipt"]
    match(receipt, dict(frame=frame["sequence"], status=0, records=len(frame["view"]["quads"]),
                        vendor=0x10DE, adapter=0x24C9), "receipt")
    match(receipt, dict(submitted=1, readback=1, presented=1), "presentation flags")
    require(positive(receipt["mount"]) if frame["mode"] == "pack" else receipt["mount"] == 0, "wrong mount")
    require(all(positive(receipt[k]) for k in ("device", "epoch", "completion", "drawCalls", "beginQpc", "endQpc"))
            and receipt["beginQpc"] <= receipt["endQpc"], "invalid submission receipt")
    if previous:
        match(receipt, {key: previous[key] for key in ("device", "mount", "texture")}, "changed device")
        require(receipt["beginQpc"] >= previous["endQpc"] and
                (receipt["epoch"], receipt["completion"]) > (previous["epoch"], previous["completion"]),
                "stale submission")


def _capture(directory, steps, inputs, index, faults, *, pack_revision=None):
    pack = pack_revision is not None
    evidence = directory / "evidence"
    process = decode((directory / "process.json").read_bytes())
    commands = [decode(line) for line in (directory / "commands.jsonl").read_bytes().splitlines()]
    require(len(commands) == len(steps) and positive(process["pid"]) and
            re.fullmatch("[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}", process["session"]), "process identity")
    match(process, dict(exit=0, frames=len(steps)), "game process")
    same([decode(line) for line in (directory / "stdout.log").read_bytes().splitlines()],
         [e["reply"] for e in commands], "different stdout receipts")
    expected = {name + ext for name, _ in steps for ext in (".rgba", ".json")}
    require(set(inventory(evidence)) == expected, "unexpected frame set")
    frames = {}
    previous = ids = None
    start = process["startedNs"]
    for i, (name, action) in enumerate(steps, 1):
        event = commands[i-1]
        match(event, dict(name=name, action=action), "command order")
        require(start <= event["sentNs"] <= event["receivedNs"] <= process["finishedNs"], "command time")
        start = event["receivedNs"]
        raw = (evidence / (name + ".json")).read_bytes()
        match(event["reply"], dict(name=name, file=name + ".json", sha256=sha(raw)), "handshake")
        image = (evidence / (name + ".rgba")).read_bytes()
        frame = decode(raw)
        require(len(image) == 960 * 540 * 4, "incomplete readback")
        match(frame, dict(schema=1, mode="pack" if pack else "source", pid=process["pid"],
                          session=process["session"], name=name, sequence=i, action=action,
                          width=960, height=540, file=name + ".rgba", sha256=sha(image)), "unexpected frame")
        applied = steps == SINGLE or name == "applied"
        _reads(frame, inputs[applied], faults.get(name), pack_revision)
        _receipt(frame, previous)
        previous = frame["receipt"]
        identity = _game(frame["game"], index, applied, pack)
        require(ids is None or ids == identity, "instance changed on reload")
        ids = identity
        _view(frame, index, applied, pack)
        frames[name] = frame
    return frames, process


def _source(files, index):
    """Expected source metadata, without calling edit or impact."""
    prefix = "/children/0/components/0"
    item = dict(layer="default", guid=f.SWORD_GUID, file=f.SWORD_PATH, path=prefix,
                span=list(parse(files[f.SWORD_PATH]).spans["children", 0, "components", 0]), value=1.)
    placement = {k: v for k, v in RIGHT.items() if k != "typeGuid"}
    site = dict(placement, file=SCENE, path=f"/children/{index}", supplied=False,
                span=list(parse(files[SCENE]).spans["children", index]))
    return dict(rootType="Scene", fieldType="float32", authoredText="1", chain=CHAIN, layers=[item],
                layer="default", file=f.SWORD_PATH, path=prefix, authored=1., runtime=1., override=site,
                permissions=["create", "prefab", "read", "update"],
                references=dict(direct=1, inRoot=2, project=4, placement=1), readSet=pkg.hashes(files))


def _ticket(frame, folder, files, index):
    image = (folder / "evidence" / frame["file"]).read_bytes()
    start = (258 * 960 + 680) * 4
    right = frame["game"]["right"]
    value = {k: frame[k] for k in ("session", "pid", "sequence", "name", "revision", "sha256")}
    value.update(schema=1, framePin=sha(pkg.canonical(frame)), point=POINT, pixel=list(image[start:start+4]),
                 world=frame["game"]["world"], scene=frame["game"]["scene"], instance=right["instance"],
                 componentInstance=right["componentInstance"], address=RIGHT, hit=frame["view"]["hits"][0],
                 contributor=_pick(frame["view"], False, False), source=_source(files, index), readSet=pkg.hashes(files))
    value["ticketId"] = sha(pkg.canonical(value))
    return value


def _edit(folder, frames, initial, final, index):
    report = decode((folder / "edit.json").read_bytes())
    delta = _source_delta(initial, final, index == 0)
    placement = dict(file=SCENE, outer="17", start=delta["offset"], end=delta["offset"],
                     replacement=delta["replacement"], relativePlacements=["4"], address=RIGHT,
                     before=dict(authoredText="1", effective=1., runtime=1., file=f.SWORD_PATH, layer="default",
                                 overrideExists=False, path="/children/0/components/0"),
                     after=dict(authoredText="0.5", effective=.5, runtime=.5, file=SCENE, layer="placement",
                                overrideExists=True, path=delta["path"]))
    same(report["original"], _ticket(frames["initial"], folder, initial, index), "original ticket")
    ticket = _ticket(frames["clear"], folder, initial, index)
    same(report["ticket"], ticket, "wrong frame, revision or visible instance")
    expected = dict(ticketId=ticket["ticketId"], edit=placement, readSet=pkg.hashes(initial),
                    writeSet={SCENE: sha(final[SCENE])}, before=digest(initial), after=digest(final),
                    writesAuthorized=False)
    for key in ("verified", "proposal"):
        same(report[key], expected, f"wrong {key} scope")
    match(report["write"], dict(file=SCENE, before=sha(initial[SCENE]), after=sha(final[SCENE])), "write")
    require(set(report["rejected"]) == {"broken", "stale", "occluded", "old", "duplicate"},
            "wrong refusal set")
    for name, code in (("broken", "faulted_frame"), ("stale", "faulted_frame"), ("occluded", "occluded"),
                       ("old", "stale_ticket")):
        match(report["rejected"][name], dict(code=code), "wrong refusal " + name)
    for name in ("broken", "stale"):
        same(decode(report["rejected"][name]["detail"]), frames[name]["fault"], "wrong failure location")
    match(report["rejected"]["duplicate"], dict(code="stale_ticket"), "duplicate applied")
    return delta


def _project_trial(root, name, projects, faults):
    case = root / name
    index = int(name == "normal")
    a = snapshot(case / "initial")
    b = snapshot(case / "work")
    require(a == projects[name] and b == snapshot(case / "candidate") and not (case / "duplicate").exists(),
            "wrong baseline, changed candidate or duplicate write")
    pkg.model(b)
    frames, proc = _capture(case, MAIN, (a, b), index, faults)
    proposal, preview = _capture(case / "preview", SINGLE, (a, b), index, {})
    opened, restart = _capture(case / "restart", SINGLE, (a, b), index, {})
    for path, inputs, step in ((case, "work", proc), (case / "preview", "candidate", preview),
                               (case / "restart", "work", restart)):
        _args(step, path.relative_to(root), Path(name) / inputs)
    delta = _edit(case, frames, a, b, index)
    approval = decode((case / "edit.json").read_bytes())
    write = approval["write"]
    match(write, dict(scope="disposable-test-copy", ticketId=approval["ticket"]["ticketId"]), "approval scope")
    commands = [decode(line) for line in (case / "commands.jsonl").read_bytes().splitlines()]
    times = [commands[6]["receivedNs"], preview["startedNs"], preview["finishedNs"], write["approvedNs"],
             write["appliedNs"], commands[7]["sentNs"], proc["finishedNs"], restart["startedNs"]]
    require(all(map(positive, times)) and times == sorted(times) and proc["pid"] != preview["pid"],
            "wrong preview, approval, reload or restart order")
    for key in ("broken", "repaired", "stale", "restored", "clear"):
        require(frames[key]["sha256"] == frames["initial"]["sha256"], "old view or repair differs")
        same(frames[key]["game"], frames["initial"]["game"], "unexpected game change")
    require(frames["occluded"]["sha256"] != frames["clear"]["sha256"], "occlusion not displayed")
    final = frames["applied"]
    same(final["game"]["left"], frames["initial"]["game"]["left"], "left hand changed")
    require(final["sha256"] != frames["initial"]["sha256"], "right sword did not change")
    for other in proposal["initial"], opened["initial"]:
        same(other["game"], final["game"], "different game after reload")
        require(other["sha256"] == final["sha256"], "different image after reload")
    return dict(offset=delta["offset"], inserted=delta["size"], path=delta["path"], revision=digest(b),
                initial=frames["initial"]["sha256"], applied=final["sha256"],
                sessions=[p["session"] for p in (proc, preview, restart)],
                left=final["game"]["left"]["instance"], right=final["game"]["right"]["instance"])


def _args(process, where, project, pack=None):
    app = "delivery" if pack else "source"
    base = PureWindowsPath(process["cwd"]).parent
    root = base.parent
    argv = [str(base / "runtime/dotnet.exe"), "Counter.dll", "--capture", "--input", str(root / project),
            "--out", str(root / where / "evidence")]
    if pack:
        argv += ["--revision", pack["contentRevision"], "--build-id", pack["buildId"], "--content",
                 str(base / "content"), "--compatibility", pack["gpu"]["compatibility"],
                 "--delivery", pack["gpu"]["delivery"]]
    require(base.is_absolute() and base.name == app and process["cwd"] == str(base / "app")
            and process["argv"] == argv, "unexpected client profile or input location")


def _delivery(root, build, normal):
    pack, delivery = root / "pack", root / "delivery"
    source = snapshot(root / "normal/work")
    files, origins, receipt = pkg.reconstruct(source, build["buildId"])
    summary = decode((pack / "summary.json").read_bytes())
    match(summary, receipt, "delivery summary")
    same(summary["source"], pkg.hashes(source), "different sources in release")
    require(snapshot(delivery / "data") == snapshot(pack / "bundle/delivery") == files
            and pkg.hashes(files) == summary["files"], "packed graph differs from edited scene")
    same(decode((pack / "bundle/sources.json").read_bytes()), origins, "different package origin")
    same(decode((pack / "bundle/receipt.json").read_bytes()), receipt, "delivery evidence")
    gpu = snapshot(delivery / "content")
    require(gpu == snapshot(pack / "gpu") and set(gpu) == {"catalog.json", "delivery.json", "startup.pack"}
            and pkg.hashes(gpu) == summary["textures"], "unexpected GPU artifacts")
    catalog = decode(gpu["catalog.json"])
    # The 2x2 blade and white brush yield a deterministic 208-byte resource pack.
    require(sha(gpu["startup.pack"]) == "b55ec2bccd7d954e9288992db588d02c3edf0b5f2b7446524efcc159b8327a54",
            "different texture bytes")
    same(catalog["assets"][f.IMAGE_GUID]["slices"], decode(source[f.META_PATH])["import"]["slices"],
         "wrong blade slice")
    expected = dict(compatibility=catalog["compatibility"], contentRevision=sha(gpu["catalog.json"]))
    match(decode(gpu["delivery.json"]), dict(expected, profile="shipping", target="windows",
                                             abi=3, packs=catalog["packs"]), "texture delivery")
    same(summary["gpu"], dict(expected, delivery=sha(gpu["delivery.json"])), "wrong GPU pins")
    frames, proc = _capture(pack, SINGLE, (source, source), 1, {}, pack_revision=receipt["contentRevision"])
    _args(proc, Path("pack"), Path("delivery/data"), summary)
    require(frames["initial"]["sha256"] == normal["applied"], "different packaged rendering")
    return dict(session=proc["session"], revision=receipt["contentRevision"], image=normal["applied"])


def _profiles(root, build):
    common = {"Counter.dll", "Counter.deps.json", "Counter.runtimeconfig.json", "Game.Types.dll",
              "NovaCounter.dll", "NovaGlyphs.dll", "NovaUiBinding.dll", "NovaEffects.dll",
              *("Nova." + name + ".dll" for name in
                ("Language", "Scene", "SceneAssets", "Assets", "Ui", "Effects", "Composition"))}
    for mode, directory in (("source", "source"), ("pack", "delivery")):
        names = common | ({"NovaDirectPreview.dll"} if mode == "source" else set())
        require(set(build["apps"][mode]) == names and inventory(root / directory / "app") == build["apps"][mode],
                "unexpected deployment profile " + mode)
        expected = {"app", "runtime"} | ({"data", "content"} if mode == "pack" else set())
        require({p.name for p in (root / directory).iterdir()} == expected, "unexpected deployment folder")
        require(inventory(root / directory / "runtime") == build["runtime"], "different .NET runtime")
    require(build["apps"]["pack"]["Counter.dll"] == build["buildId"] and all(
        build["apps"]["source"][k] != build["apps"]["pack"][k]
        for k in ("Counter.dll", "Nova.Assets.dll", "NovaCounter.dll")), "package includes source app")


def verify(root: Path, *, pin: str) -> dict:
    """Check all evidence under an externally pinned capture root without writing to it."""
    try:
        root = Path(root)
        manifest = pkg.pinned(root / "summary.json", pin)
        match(manifest, dict(schema=1, task="RFFLOW-01"), "capture")
        files = inventory(root)
        require(files.pop("summary.json") == pin and files == manifest["files"], "changed evidence")
        build = pkg.pinned(root / "build.json", manifest["buildPin"])
        match(build, dict(task="RFFLOW-01", schema=1, buildId=manifest["buildId"]), "build")
        _profiles(root, build)
        projects, faults = _inputs(root / "project", build["buildId"])
        require(build["variants"] == {k: pkg.hashes(v) for k, v in projects.items()}, "build source mismatch")
        trials = {case: _project_trial(root, case, projects, faults) for case in ("normal", "reordered")}
        package = _delivery(root, build, trials["normal"])
        first, second = trials.values()
        require(first["initial"] == second["initial"] and first["applied"] == second["applied"]
                and first["left"] == second["right"] and first["right"] == second["left"],
                "source order was confused with runtime identity")
        require(len(set(first["sessions"] + second["sessions"] + [package["session"]])) == 7,
                "sessions not isolated")
        return dict(task="RFFLOW-01-TRACE", pin=pin, faults=faults, trials=trials, package=package)
    except (LookupError, TypeError, OSError, ArithmeticError, AttributeError, RecursionError) as exc:
        raise ValueError(f"invalid source recording: {exc}") from exc


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("--pin", required=True)
    args = parser.parse_args()
    print(json.dumps(verify(args.root, pin=args.pin), sort_keys=True, allow_nan=False))
