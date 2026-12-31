"""RFLOAD-03: compare two pinned runs against the original source definitions.

The verifier does not invoke either pack writer or package loader. It reconstructs
the expected block layout and resolves the game slots with the RFDATA reader.
"""
import argparse
from collections import Counter
import json
from pathlib import Path, PureWindowsPath
import sys

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parent / "windows")]
try:
    import inspect_frame as view
    from inspect_frame import decode, f, match, require, sha, snapshot
    from nova_baker.source_json import parse
finally:
    del sys.path[:2]


SEGMENTS = ("A", "missing", "mixed", "corrupt", "incompatible", "B", "A")
PARTS = ("startup", "onDemand")
CATALOG = "catalog.json"
SOURCES = "sources.json"
RECEIPT = "receipt.json"
SCENE = f.SCENE_GUID
FILES = {f.PROJECT_PATH, f.TYPES_PATH, f.HISTORY_PATH, f.UI_PATH, f.CARD_PATH, f.SWORD_PATH,
         f.SCENE_PATH, f.DATA_PATH, f.IMAGE_PATH, f.META_PATH, f.FX_PATH}


def canonical(doc):
    return json.dumps(doc, ensure_ascii=False, sort_keys=True, separators=(",", ":"), allow_nan=False).encode()


def equivalent(actual, expected):
    # Managed floating values can be printed as 1 or 1.0. A JSON flag is
    # never interchangeable with a numeric value, including 0 and 1.
    if isinstance(expected, float):
        return type(actual) in (int, float) and actual == expected
    if type(actual) is not type(expected):
        return False
    if isinstance(expected, dict):
        return actual.keys() == expected.keys() and all(equivalent(actual[k], v) for k, v in expected.items())
    if isinstance(expected, list):
        return len(actual) == len(expected) and all(equivalent(a, e) for a, e in zip(actual, expected))
    return actual == expected


def compact(raw):
    """Remove whitespace only outside tokens. Preserve string escapes and number lexemes."""
    parse(raw)
    out = bytearray()
    quoted = escaped = False
    for char in raw:
        if not quoted and char in b" \t\r\n":
            continue
        out.append(char)
        if escaped:
            escaped = False
        elif char == 92:
            escaped = True
        elif char == 34:
            quoted = not quoted
    return bytes(out)


def hashes(files):
    return {key: sha(data) for key, data in files.items()}


def pinned(path, digest):
    raw = path.read_bytes()
    require(sha(raw) == digest, "digest mismatch: " + str(path))
    return decode(raw)


def model(files):
    require(set(files) == FILES, "unexpected source membership")
    project = decode(files[f.PROJECT_PATH])
    require(project["namespace"] == "game" and project["declarations"]["sha256"] == f.TYPES_SHA256,
            "source declarations")
    types = view.Catalog.from_bytes(files[f.TYPES_PATH], digest=f.TYPES_SHA256, version=1)
    graph = view.build_graph({k: v for k, v in files.items() if k.startswith("assets/")},
                             {f.META_PATH: files[f.META_PATH]}, files[f.HISTORY_PATH], types)
    groups = {group: [graph.identities.keys[key] for key in project["groups"][group]] for group in PARTS}
    require(groups == {"startup": [f.UI_GUID], "onDemand": [SCENE, f.DATA_GUID]}, "unexpected load roots")
    closure = {}
    remaining = set(graph.identities.paths)
    for group in PARTS:
        pending = list(groups[group])
        entries = set()
        while pending:
            key = pending.pop()
            if key in remaining:
                remaining.remove(key)
                entries.add(key)
                pending.extend(graph.dependencies[key])
        closure[group] = sorted(entries)
    require(not remaining, "uncovered assets")
    return graph, groups, closure


def check_transition(before, after):
    for key in FILES - {f.UI_PATH, f.SWORD_PATH, f.SCENE_PATH, f.FX_PATH}:
        require(before[key] == after[key], "unexpected change: " + key)
    ui = decode(before[f.UI_PATH])
    scene = decode(before[f.SCENE_PATH])
    sword = decode(before[f.SWORD_PATH])
    stars = decode(before[f.FX_PATH])
    require([n["localId"] for n in scene["children"]] == ["16", "17"] and
            all("overrides" not in n for n in scene["children"]), "expected unmodified A")
    require([n["localId"] for n in ui["children"]] == ["16", "17"]
            and ui["children"][1]["layout"]["width"] == 80 and stars["emitters"][0]["count"] == 12
            and sword["children"][0]["components"][0]["fields"] == {}, "unexpected A input")
    ui["children"][1]["layout"]["width"] = 120
    scene["children"][1]["overrides"] = [dict(placements=["4"], node="9", component="11", field="opacity", value=.5)]
    scene["children"].reverse()
    sword["children"][0]["components"][0]["fields"]["opacity"] = .75
    stars["emitters"][0]["count"] = 8
    for path, expected in ((f.UI_PATH, ui), (f.SCENE_PATH, scene), (f.SWORD_PATH, sword), (f.FX_PATH, stars)):
        require(canonical(decode(after[path])) == canonical(expected), "unexpected B input: " + path)


def reconstruct(files, build_id):
    """Compute all expected offsets, hashes, dependencies and mappings from source, not the catalog."""
    graph, groups, closure = model(files)
    payloads = {g: bytearray() for g in PARTS}
    origins, assets = {}, {}

    def add(group, data):
        body = payloads[group]
        start = 40 + len(body)
        body.extend(data)
        return dict(offset=start, size=len(data), sha256=sha(data))

    def origin(path):
        return dict(path=path, sha256=sha(files[path]))

    decl = dict(version=1, **add("startup", files[f.TYPES_PATH]))
    for guid, path in sorted(graph.identities.paths.items()):
        group = "startup" if guid in closure["startup"] else "onDemand"
        doc = decode(files[path])
        texture = doc["type"] == "Texture"
        local = ([s["localId"] for s in doc["import"]["slices"]] if texture else graph.assets[guid].entries)
        keys = [k for k, target in graph.identities.keys.items() if target == guid]
        key = doc.get("key")
        if key and ":" not in key:
            key = graph.identities.namespace + ":" + key
        entry = dict(type=doc["type"], key=key, aliases=sorted(k for k in keys if k != key),
                     locals=sorted(local), dependencies=sorted(graph.dependencies[guid]), pack=group,
                     document=add(group, compact(files[path])))
        source = dict(document=origin(path))
        if texture:
            entry["image"] = add(group, files[path[:-5]])
            source["image"] = origin(path[:-5])
        assets[guid] = entry
        origins[guid] = source
    catalog = dict(schema="nova.ref.delivery", version=1, target="windows", profile="shipping", abi=1,
                   buildId=build_id, namespace="game", declarations=decl, groups=groups, assets=assets)
    binding = sha(canonical(catalog))
    catalog.update(binding=binding, packs={})
    delivery = {}
    for number, group in enumerate(PARTS, 1):
        data = b"RFP1" + bytes([number, 0, 0, 0]) + bytes.fromhex(binding) + payloads[group]
        delivery[group + ".pack"] = data
        catalog["packs"][group] = dict(size=len(data), sha256=sha(data))
    delivery[CATALOG] = canonical(catalog)
    revision = sha(delivery[CATALOG])
    sources = dict(contentRevision=revision, declarations=origin(f.TYPES_PATH), files=origins)
    receipt = dict(contentRevision=revision, buildId=build_id, target="windows", profile="shipping", abi=1, **closure)
    return delivery, sources, receipt


def check_variants(a, b, variants):
    """Verify that all four negative cases contain exactly their intended fault."""
    require(variants["missing"] == {k: v for k, v in b.items() if k != "onDemand.pack"}, "missing case")
    require(variants["mixed"] == b | {"onDemand.pack": a["onDemand.pack"]}, "mixed case")
    catalog = decode(b[CATALOG])
    incompatible = canonical(catalog | {"version": 2})
    require(variants["incompatible"] == b | {CATALOG: incompatible}, "incompatible case")
    block = catalog["assets"][SCENE]["document"]
    start, size = block["offset"], block["size"]
    raw = b["onDemand.pack"]
    doc = parse(raw[start:start + size])
    path = ("children", 0, "overrides", 0, "value")
    off, end = doc.spans[path]
    require(doc.value["children"][0]["localId"] == "17" and raw[start + off:start + end] == b"0.5",
            "scene override slot")
    corrupt = raw[:start + off] + b"0.4" + raw[start + end:]
    require(variants["corrupt"] == b | {"onDemand.pack": corrupt}, "wrong corrupted document")
    return start, start + off, path


def check_deployments(root, summary):
    originals = {version: snapshot(root / "source/data" / version) for version in ("A", "B")}
    check_transition(originals["A"], originals["B"])
    bundles = {name: snapshot(root / "package/data" / name) for name in dict.fromkeys(SEGMENTS)}
    for mode, directories in (("source", originals), ("package", bundles)):
        base = root / mode / "data"
        require(set(directories) == {p.name for p in base.iterdir()}, mode + " data membership")
    revisions = {k: sha(bundles[k][CATALOG]) for k in ("A", "B", "incompatible")}
    require(revisions == summary["catalogs"], "unexpected catalog pins")
    mappings = {}
    for version, files in originals.items():
        real = bundles[version]
        archive = root / "build" / version
        expected, sources, receipt = reconstruct(files, summary["buildId"])
        require(real == expected and real == snapshot(archive / "delivery"), version + ": unexpected delivery bytes")
        for name, expected_doc in ((SOURCES, sources), (RECEIPT, receipt)):
            doc = pinned(archive / name, summary["indexes"][version][name])
            require(equivalent(doc, expected_doc), "off-device index mismatch: " + name)
        mappings[version] = sources
    offset, value, source_path = check_variants(bundles["A"], bundles["B"], bundles)
    # Locate an original token through the external source map. Compacted
    # package offsets cannot be used as byte offsets in the original file.
    source = mappings["B"]["files"][SCENE]["document"]
    raw = originals["B"][source["path"]]
    start, end = parse(raw).spans[source_path]
    require(raw[start:end] == b"0.5", "corrupt case original token")
    return originals, dict(guid=SCENE, package="onDemand.pack", blockOffset=offset, valueOffset=value,
                           file=source["path"], sourceSha256=source["sha256"], path=view.pointer(source_path),
                           span=[start, end], before="0.5", corrupt="0.4")


def source_snapshot(files):
    graph, _, closure = model(files)
    draws = view.projection(files)
    scene = [row["localId"] for row in graph.assets[SCENE].document.value["children"]]
    emitter = graph.assets[f.FX_GUID].document.value["emitters"][0]
    cards = []

    def field(draw):
        return {k: draw[k] for k in ("rootGuid", "placements", "node", "component", "typeGuid", "stableId",
                                      "authored", "runtime", "layer", "chain")}

    for index, button in enumerate(graph.assets[f.UI_GUID].document.value["children"]):
        panel, sword = draws[index * 2:index * 2 + 2]
        image = dict(guid=sword["textureGuid"], localId=sword["slice"], digest=sword["digest"], rect=[0, 0, 1, 1])
        effect = graph.targets[f.UI_GUID, ("children", index, "effect")]
        require(effect == f.FX_GUID, "unexpected card effect")
        cards.append(dict(id=int(button["localId"]), text=button["text"], action=button["action"], effect=effect,
                          count=emitter["count"], rect=panel["rect"], image=image,
                          panel=field(panel), sword=field(sword)))
    health = {v.name: v.runtime for v in graph.assets[f.DATA_GUID].fields[None].values()}
    state = dict(order=sorted(graph.identities.paths),
                 dependencies={k: sorted(v) for k, v in graph.dependencies.items()},
                 health=health, scene=scene, cards=cards)
    return dict(state=state, draws=draws, emitter=emitter,
                startup=dict(assets=closure["startup"], opacity=cards[1]["panel"]["runtime"]))


def instance(state, clicks):
    cards = state["cards"]
    return dict(clicks=clicks, panel=[item["panel"]["runtime"] for item in cards],
                sword=[item["sword"]["runtime"] for item in cards], count=[item["count"] for item in cards])


def command(frame, step):
    if not step:
        return ["OPEN" if frame == 1 else "RELOAD"]
    if step > 8:
        return ["TICK"]
    return ["DOWN" if step % 2 else "UP", (760, 780, 240, 720)[(step - 1) // 2], 270]


def load_check(mode, game, step, candidate, models, bad):
    published = not step and candidate in models
    expected = []
    startup = fault = None
    if mode == "source" and published:
        expected = list(FILES) * 2
    if mode == "package" and not step:
        expected = [CATALOG]
        if candidate != "incompatible":
            expected.append("startup.pack")
            startup = models[candidate if published else "B"]["startup"]
            if candidate != "missing":
                expected.append("onDemand.pack")
        if published:
            expected *= 2
        else:
            code, file = {
                "missing": ("missing_pack", "onDemand.pack"), "mixed": ("pack_binding", "onDemand.pack"),
                "corrupt": ("pack_block_digest", "onDemand.pack"), "incompatible": ("incompatible_catalog", CATALOG),
            }[candidate]
            fault = dict(code=code, file=file)
            if candidate == "mixed":
                fault.update(path="/binding", offset=8)
            if candidate == "corrupt":
                fault.update(path=f"/assets/{SCENE}/document", offset=bad["blockOffset"])
            if candidate == "incompatible":
                fault.update(path="/version")
    require(Counter(game["reads"]) == Counter(expected), f"{mode} {candidate} read set: {game['reads']}")
    if mode == "package":
        require(game["reads"] == expected, "startup must precede on-demand loading")
    require(equivalent(game["startup"], startup), f"{mode} {candidate} wrong startup closure")
    if fault:
        match(game["error"], fault, "package fault")
    else:
        require(game["error"] is None, "unexpected load failure")
    return published


def check_events(root, mode, summary, models, bad):
    packets = view.events(root, summary["session"])
    require(list(packets) == list(range(1, 93)), "event coverage")
    require([kind for kind, _ in packets[92]] == ["RF_REPLY"], "missing close")
    match(packets[92][0][1], dict(command="CLOSE", ok=True, reason=None), "close")
    pointer = view.Pointer()
    previous = None
    current = ""
    layout = total = 0
    normalized, rejected, transitions = [], {}, {}
    first = {}
    for serial in range(1, 92):
        segment, step = divmod(serial - 1, 13)
        candidate = SEGMENTS[segment]
        batch = packets[serial]
        require([tag for tag, _ in batch] == ["RF_GAME", "RF_FRAME"], "event order")
        game, frame = (e for _, e in batch)
        published = load_check(mode, game, step, candidate, models, bad)
        if game["error"]:
            rejected[candidate] = game["error"]
        input_layout = layout
        transition = None
        if published:
            if current:
                old = instance(models[current]["state"], pointer.clicks)
                transition = dict(before=old, retained=old, created=instance(models[candidate]["state"], 0))
                transitions[str(serial)] = transition
            layout += 1
            current = candidate
            require(not pointer.held, "transition while pressed")
            pointer.clicks = 0
        expected = models[current]
        clock = dict(frame=serial, layout=layout, inputFrame=serial - 1, inputLayout=input_layout,
                     timeNs=(serial - 1) * 125_000_000, elapsedNs=125_000_000 if serial > 1 else 0)
        match(game, dict(**clock, step=step, segment=segment, candidate=candidate, version=current,
                         published=published, definitions=transition), "game")
        require(equivalent(game["snapshot"], expected["state"]), f"{mode} frame {serial} incorrect graph or instance")
        require(equivalent(game["definitions"], transition), f"{mode} frame {serial} changed retained instance")
        action = command(serial, step)
        pointer.route(frame["input"], game, action, expected["draws"])
        view.bursts(game, serial, 1, [expected["emitter"]] * 2)
        total += int(bool(game["clicked"]))
        match(frame, dict(**clock, gameFrames=serial, pid=summary["pid"], applicationBuild=summary["buildId"],
                          command=action[0], width=960, height=540, drawLayout=layout, stageAttempted=published,
                          staged=published, useCandidate=published, submitted=True, presented=True, readback=True,
                          file=f"{serial}.rgba", qpcFrequency=summary["qpcFrequency"],
                          present=serial, submission=serial), "frame")
        if previous:
            match(frame, {k: previous[k] for k in ("device", "target", "targetGeneration", "textureGeneration",
                                                 "runtimeGeneration", "id", "vendor", "adapter", "languageBuild")},
                  "changed device or runtime")
            require((frame["epoch"], frame["value"]) > (previous["epoch"], previous["value"])
                    and frame["presentQpc"] > previous["presentQpc"], "stale GPU receipt")
        if frame["input"] is not None:
            match(frame["input"], dict(generation=frame["runtimeGeneration"]), "input generation")
        view.check_draws(frame["draws"][:4], expected["draws"])
        require(game["drawn"] == [burst["live"] for burst in game["bursts"]]
                and len(frame["draws"]) == 4 + sum(game["drawn"]), "unexpected draw count")
        if not step:
            first[str(serial)] = dict(candidate=candidate, version=current, clicks=pointer.clicks, published=published)
        normalized.append(({k: v for k, v in game.items() if k not in ("reads", "session", "startup", "error")},
                           frame["input"], frame["draws"]))
        previous = frame
    return normalized, dict(clicks=total, transitions=transitions, checkpoints=first, errors=rejected)


def archive(root, top, mode):
    child = root / mode
    cold = mode == "cold"
    info = pinned(child / "summary.json", top["cold"] if cold else top["pins"][mode])
    match(info, dict(mode=mode, frames=0 if cold else 91, exit=3 if cold else 0,
                     processes=1, catalogs=top["catalogs"], buildId=top["buildId"]), "run")
    records = {k: sha((child / k).read_bytes()) for k in ("events.jsonl", "processes.jsonl", "stderr.log")}
    require(records == info["records"], "changed run records")
    jobs = view.rows(child, "processes")
    require(len(jobs) == 1 and jobs[0]["pid"] == info["pid"]
            and PureWindowsPath(jobs[0]["image"]).name == "NovaFixture.exe", "unexpected process")
    require(hashes(snapshot(child / "data")) == info["data"], "changed deployment files")
    return info


def validate_apps(root):
    # Also check outside data/. A second source project placed next to the
    # executable could otherwise escape the catalog and pack inventory checks.
    assemblies = {}
    for mode in ("cold", "package", "source"):
        child = root / mode
        assemblies[mode] = sha((child / "app/Game.dll").read_bytes())
        for path in child.rglob("*"):
            require(path.resolve() == path and not path.is_symlink(), "redirected deployment path")
            if not path.is_file() or (child / "data") in path.parents:
                continue
            require(path.suffix.lower() not in (".png", ".meta", ".pack", ".cs"), "extra content: " + str(path))
            if path.suffix.lower() == ".json":
                require(path == child / "summary.json" or path.name.endswith((".runtimeconfig.json", ".deps.json")),
                        "unexpected source or index: " + str(path))
    require(assemblies["cold"] == assemblies["package"] != assemblies["source"], "wrong managed consumers")
    return assemblies


def check_cold(root, info, startup):
    """Initial package failure has no previous game to present or advance."""
    files = snapshot(root / "package/data/A")
    require(snapshot(root / "cold/data") == {"A/" + k: v for k, v in files.items() if k != "onDemand.pack"},
            "wrong startup fault")
    require(info["readbacks"] == {} and not snapshot(root / "cold/readbacks"), "cold failure presented")
    groups = view.events(root / "cold", info["session"])
    require(list(groups) == [1] and [tag for tag, _ in groups[1]] == ["RF_ERROR"], "unexpected startup events")
    error = groups[1][0][1]
    match(error, dict(frame=1, candidate="A", startup=startup, reads=[CATALOG, "startup.pack"]), "startup")
    match(error["error"], dict(code="missing_pack", file="onDemand.pack"), "cold error")
    return error["error"]


def inspect_pack(root: Path, *, pin: str):
    sys.path.insert(0, str(HERE))
    try:
        from pixels import verify
    finally:
        sys.path.pop(0)
    root = Path(root).resolve()
    top = pinned(root / "summary.json", pin)
    match(top, dict(task="RFLOAD-03-DRIVE", runs={"source": "source", "package": "package"}), "driver")
    apps = validate_apps(root)
    originals, corrupt = check_deployments(root, top)
    models = {version: source_snapshot(files) for version, files in originals.items()}
    cold = archive(root, top, "cold")
    failure = check_cold(root, cold, models["A"]["startup"])
    states, runs, sessions = {}, {}, {cold["session"]}
    for mode in ("source", "package"):
        info = archive(root, top, mode)
        sessions.add(info["session"])
        states[mode], runs[mode] = check_events(root / mode, mode, info, models, corrupt)
    require(len(sessions) == 3 and states["source"] == states["package"], "expected equivalent independent runs")
    pixels = verify(root / "source", root / "package")
    return dict(summary=pin, buildId=top["buildId"], catalogs=top["catalogs"], runs=runs, corrupt=corrupt, cold=failure,
                consumers=apps, observedFrames=len(states["package"]), pixels=pixels)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("--pin", required=True)
    print(json.dumps(inspect_pack(**vars(parser.parse_args())), ensure_ascii=False, indent=2))
