"""Generate V05 updates from an installed 09 SDK, without an application or device.

Use --sdk <zip> --out <fresh directory outside the checkout>. The six strings in
each argv.json row are relative to out/. projects/{A,B,P,Q} retain the sources.
"""
import argparse
import importlib.util
import json
import shutil
import sys
import zipfile
from pathlib import Path


def load_helper(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


TRACE = Path(__file__).resolve().parents[1]
base = load_helper("nova_trace_v05_fixtures", TRACE / "fixtures.py")
resources = load_helper("nova_resource_inputs", TRACE.parent / "resources/make_inputs.py")
read, write, sha, hashes, require = base.read, base.write, base.sha, base.hashes, base.require
BLADE, MAIN, PREVIEW = base.BLADE, base.MAIN, base.PREVIEW
GREEN = "c300000000000013"
LAYOUT = "c300000000000023"
IMAGE = "art/blade.png"
SECOND = "art/green.png"
PLACEMENT = "prefabs/layout.json"
RED_REF = dict(guid=BLADE, localId="7")
GREEN_REF = dict(guid=GREEN, localId="8")
RED = bytes((255, 0, 0, 255))
CHANGED = bytes((0, 255, 0, 255)) + RED * 3


def source(path, value):
    # The placement sample was authored with CRLF. Match its source digests on every host.
    path.write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf-8", newline="\r\n")


def different(first, second):
    return sorted(k for k in first.keys() | second.keys() if first.get(k) != second.get(k))


def projects(builder):
    root = builder.root / "projects"
    root.mkdir()
    a, b, p, q = (root / phase for phase in "ABPQ")
    builder.run("init", "init", a, "--variant", "content")
    require(sha(a / IMAGE) == "de11064a1fe6798bb786999d9c0ed73dc92aa15971772899eaebf7df62bb1fe0",
            "expected the original V05 image")
    shutil.copytree(a, b)
    resources.change_pixel(b)

    shutil.copytree(a, p)
    shutil.copyfile(b / IMAGE, p / SECOND)
    meta = read(a / (IMAGE + ".meta"))
    meta.update(guid=GREEN, key="gear/green")
    meta["import"]["slices"][0]["localId"] = "8"
    source(p / (SECOND + ".meta"), meta)
    config = read(p / "nova.project.json")
    config["groups"]["onDemand"] = ["game:unit/layout", "game:gear/green"]
    source(p / "nova.project.json", config)
    history = read(p / "assets.ids.json")
    history["events"].extend([dict(allocate=GREEN, key="game:gear/green", locals=["8"]),
                              dict(allocate=LAYOUT, key="game:unit/layout", locals=["10", "20"])])
    source(p / "assets.ids.json", history)
    layout = dict(type="Prefab", guid=LAYOUT, key="unit/layout", nodes=[
        dict(localId="10", prefab=dict(guid=PREVIEW)),
        dict(localId="20", prefab=dict(guid=PREVIEW), image=RED_REF)])
    source(p / PLACEMENT, layout)
    shutil.copytree(p, q)
    layout["nodes"][1]["image"] = GREEN_REF
    source(q / PLACEMENT, layout)

    inputs = {phase: hashes(root / phase) for phase in "ABPQ"}
    require(different(inputs["A"], inputs["B"]) == [IMAGE]
            and different(inputs["P"], inputs["Q"]) == [PLACEMENT]
            and different(inputs["A"], inputs["P"]) == [SECOND, SECOND + ".meta", "assets.ids.json",
                                                        "nova.project.json", PLACEMENT]
            and inputs["B"][IMAGE] == inputs["P"][SECOND], "unexpected project changes")
    write(builder.root / "inputs.json", dict(hashes=inputs))
    return inputs


def check_catalog(directory, phase, catalog):
    graph, assets = catalog["graph"], catalog["assets"]
    placed = phase in "PQ"
    demand = [GREEN, PREVIEW, LAYOUT] if placed else [PREVIEW]
    require(graph["startup"] == [BLADE, MAIN] and graph["onDemand"] == demand
            and set(assets) == {BLADE, MAIN, *demand}, f"unexpected packs {phase}")
    expected = [(MAIN, "1", "nodes[0].image", BLADE, "7"), (PREVIEW, "1", "nodes[0].image", BLADE, "7")]
    if placed:
        ref = RED_REF if phase == "P" else GREEN_REF
        expected.extend([(LAYOUT, "10", "nodes[0].prefab", PREVIEW, None),
                         (LAYOUT, "20", "nodes[1].prefab", PREVIEW, None),
                         (LAYOUT, "20", "nodes[1].image", ref["guid"], ref["localId"])])
    actual = []
    for edge in graph["edges"]:
        actual.append(tuple(edge[k] for k in ("source", "nodeLocalId", "field", "target", "localId")))
        child = edge["target"] == PREVIEW
        require(edge["typeGuid"] == "b500000000000002" and edge["stableFieldId"] == ("2" if child else "1")
                and edge["expectedType"] == ("Prefab" if child else "Texture"), f"wrong edge {edge}")
    require(sorted(actual) == sorted(expected), f"wrong references {phase}")
    for guid in ([BLADE, GREEN] if placed else [BLADE]):
        entry = assets[guid]
        package = (directory / (entry["pack"] + ".pack")).read_bytes()
        start = entry["offset"]
        block = package[start:start + entry["size"]]
        # Verified NBL1, one slice, 2 by 2 RGBA8, no trailing padding.
        pixels = CHANGED if guid == GREEN or phase == "B" else RED * 4
        require(entry["width"] == entry["height"] == 2 and entry["slices"] == [
            dict(localId="8" if guid == GREEN else "7", name="tip", rect=[0, 0, 1, 1])]
            and block[:4] == b"NBL1" and len(block) == 80 and block[-16:] == pixels, f"wrong pixels {phase} {guid}")


def check_sources(path, phase, receipt, inputs, catalog):
    base.check_map(path, receipt, IMAGE, inputs)
    sources = read(path)["assets"]
    require(sources.keys() == catalog["assets"].keys(), f"missing source {phase}")
    for guid, item in sources.items():
        require(item["sha256"] == inputs[item["path"]] and item["declarationSha256"] == inputs[item["declaredAt"]],
                f"wrong source file {phase} {guid}")
    if phase in "PQ":
        require(sources[GREEN]["path"] == SECOND and sources[GREEN]["localIds"] == ["8"]
                and sources[LAYOUT]["path"] == PLACEMENT and sources[LAYOUT]["localIds"] == ["10", "20"],
                f"wrong placement source {phase}")
        refs = sources[LAYOUT]["references"]
        expected = [e for e in catalog["graph"]["edges"] if e["source"] == LAYOUT]
        require([{k: v for k, v in ref.items() if k != "original"} for ref in refs] == expected,
                f"wrong placement references {phase}")
        for ref in refs:
            original = dict(guid=PREVIEW) if ref["target"] == PREVIEW else (RED_REF if phase == "P" else GREEN_REF)
            require(ref["original"] == original, f"wrong original value {phase}")


def build(builder, label, project, publish, args, error=None):
    target, profile, abi = args
    return builder.run(label, "build", project, "--out", publish, "--target", target,
                       "--profile", profile, "--abi", abi, error=error)


def export(builder, key, project, publish, args, inputs):
    phase = key[-1]
    label = key.replace("/", "-")
    target, profile, abi = args
    require(hashes(project) == inputs, f"wrong project {key}")
    receipt = build(builder, label + "-build", project, publish, args)
    require(receipt == read(publish / "current.json") and receipt["linked"] is False, f"bad receipt {key}")
    directory = builder.root / "out" / key
    shutil.copytree(publish / receipt["directory"], directory)
    files = hashes(directory)
    dev = profile == "development"
    require(set(files) == (base.PACKAGED | {"sources.json"} if dev else base.PACKAGED), f"wrong files {key}")
    pin, compatibility = receipt["delivery"]["sha256"], receipt["compatibility"]
    delivery = builder.run(label + "-verify", "verify", directory, "--target", target,
                           "--compatibility", compatibility, "--sha256", pin)
    require(delivery == read(directory / "delivery.json") and pin == files["delivery.json"]
            and (delivery["target"], delivery["profile"], delivery["abi"]) == (target, profile, int(abi))
            and receipt["contentRevision"] == delivery["contentRevision"] == files["catalog.json"]
            and receipt["buildId"] == delivery["buildId"] and receipt["compatibility"] == delivery["compatibility"]
            and ("sourceMap" in delivery) == ("sourceMap" in receipt) == dev, f"wrong delivery {key}")
    catalog = read(directory / "catalog.json")
    check_catalog(directory, phase, catalog)
    if dev:
        require(receipt["sourceMap"] == delivery["sourceMap"], f"wrong source receipt {key}")
        check_sources(directory / "sources.json", phase, receipt, inputs, catalog)

    cold = builder.root / "cold" / key
    frozen = builder.root / "projects" / phase
    result = build(builder, label + "-cold", frozen, cold, args)
    require(result["imports"]["misses"] == sorted(catalog["assets"])
            and result["imports"]["keys"] == receipt["imports"]["keys"]
            and hashes(cold / result["directory"]) == files and hashes(project) == inputs,
            f"cold comparison failed {key}")
    return [key, target, profile, abi, compatibility, pin], receipt, catalog


def reject_slice(builder, label, project, publish, args, prior):
    invalid = read(builder.root / "projects/Q" / PLACEMENT)
    invalid["nodes"][1]["image"]["localId"] = "9"
    source(project / PLACEMENT, invalid)
    shutil.copyfile(project / PLACEMENT, builder.logs / (label + "-invalid-layout.json"))
    before = hashes(publish)
    error = build(builder, label + "-reject", project, publish, args, error="invalid_references")
    row, = error["errors"]
    require(row["path"] == PLACEMENT and row["field"] == "nodes[1].image" and row["reason"] == "missing_slice"
            and row["value"] == dict(guid=GREEN, localId="9"), f"wrong diagnostic {label}")
    prior_catalog = read(publish / prior["directory"] / "catalog.json")
    require(builder.run(label + "-retained", "inspect", publish) == prior_catalog
            and read(publish / "current.json") == prior and before == hashes(publish), f"lost P {label}")
    return dict(before=before, after=hashes(publish))


def group(builder, prefix, args, inputs, argv, cases):
    target, profile, _ = args
    name = f"{prefix}/{target}"
    label = name.replace("/", "-")
    kept = {}
    for branch in (("AB", "PQ") if profile == "development" else ("A",)):
        project = builder.root / "work" / name / branch
        publish = builder.root / "build" / name / branch
        original = builder.root / "projects" / branch[0]
        shutil.copytree(original, project)
        previous = None
        for phase in branch:
            key = name + "/" + phase
            if phase == "Q":
                kept["rejected"] = reject_slice(builder, label, project, publish, args, previous)
            if previous:
                path = IMAGE if phase == "B" else PLACEMENT
                shutil.copyfile(builder.root / "projects" / phase / path, project / path)
            argv[key], receipt, catalog = export(builder, key, project, publish, args, inputs[phase])
            blocks = {guid: item["sha256"] for guid, item in catalog["assets"].items()}
            cases[key] = dict(buildId=receipt["buildId"], revision=receipt["contentRevision"],
                              compatibility=receipt["compatibility"], delivery=receipt["delivery"]["sha256"],
                              sourceMap=receipt.get("sourceMap", {}).get("sha256"), blocks=blocks,
                              imports=receipt["imports"], changes=receipt["changes"])
            if previous:
                first = cases[name + "/" + branch[0]]
                invalidated = base.GUIDS if phase == "B" else [LAYOUT]
                require(different(first["blocks"], blocks) == ([BLADE] if phase == "B" else [LAYOUT])
                        and receipt["changes"]["invalidated"] == receipt["imports"]["misses"] == invalidated
                        and receipt["imports"]["hits"] == sorted(set(blocks) - set(invalidated))
                        and first["sourceMap"] != cases[key]["sourceMap"], f"unexpected invalidation {key}")
                stale = builder.run(label + "-" + phase + "-stale", "verify", builder.root / "out" / key,
                                    "--sha256", first["delivery"], error="delivery_mismatch")
                require(stale["field"] == "sha256", f"stale pin {key}")
                require(hashes(publish / previous["directory"]) == hashes(builder.root / "out" / name / branch[0]),
                        f"changed older publication {key}")
            previous = receipt
        if branch == "AB":
            shutil.copyfile(original / IMAGE, project / IMAGE)
            restored = build(builder, label + "-restore-A", project, publish, args)
            require(hashes(project) == inputs["A"] and restored["imports"]["hits"] == base.GUIDS
                    and hashes(publish / restored["directory"]) == hashes(builder.root / "out" / name / "A"),
                    f"A restoration failed {name}")
            kept["restored"] = restored["delivery"]["sha256"]
    rows = [row for key, row in cases.items() if key.startswith(name + "/")]
    require(len({row["buildId"] for row in rows}) == len({row["compatibility"] for row in rows}) == 1
            and len({row["revision"] for row in rows}) == len(rows), f"version mismatch {name}")
    return kept


def generate(archive, root):
    require(not any((p / "AGENTS.md").is_file() and (p / "engine").is_dir() for p in (root, *root.parents)),
            "choose a fresh output directory outside the repository")
    root.mkdir(parents=True)
    base.relocate(archive, root)
    sdk = hashes(root / "sdk")
    builder = base.Builder(root)
    argv, cases, retained = {}, {}, {}
    try:
        builder.run("sdk", "check-sdk")
        inputs = projects(builder)
        for prefix, profile, abi in base.PROFILES:
            for target in base.TARGETS:
                result = group(builder, prefix, (target, profile, abi), inputs, argv, cases)
                if result:
                    retained[f"{prefix}/{target}"] = result
        require(sdk == hashes(root / "sdk") and all(hashes(root / "projects" / k) == v for k, v in inputs.items()),
                "SDK or projects changed during export")
    finally:
        write(root / "commands.json", builder.commands)
    write(root / "retained.json", retained)
    write(root / "argv.json", argv)
    write(root / "summary.json", dict(
        sdk=sha(archive), script=sha(Path(__file__)), python=sys.version,
        helpers={"trace/fixtures.py": sha(Path(base.__file__)),
                 "resources/make_inputs.py": sha(Path(resources.__file__))},
        cases=len(cases), byCase=cases, commands=sha(root / "commands.json"), receipts=hashes(builder.logs),
        retained=sha(root / "retained.json"), argv=sha(root / "argv.json"), inputs=inputs, files=hashes(root / "out")))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    try:
        generate(args.sdk.resolve(strict=True), args.out.resolve())
    except (OSError, ValueError, KeyError, zipfile.BadZipFile) as exc:
        parser.error(str(exc))
    print("update_fixtures=ok")


if __name__ == "__main__":
    main()
