"""PLEDIT-04. Read each frozen project in C#, publish it and reopen only the detached packs."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import shutil
import sys


HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]
sys.path[:0] = [str(p) for p in (HERE, REPO / "tests/play/types/consumer",
                                 REPO / "tools/asset_baker", REPO / "tools/binding_generator")]
from nova_baker.ref_delivery import build_delivery
from nova_baker.source_json import parse
from nova_baker.structured_graph import GraphError
from parity_cases import CASES, GAMES, expected, require, variant
from probe import LIBRARIES, Probe, build_probe
import project_types


def read(root):
    return {p.relative_to(root).as_posix(): p.read_bytes() for p in root.rglob("*") if p.is_file()}


def consumer_inputs():
    # The test host links the public scene client after building the four project profiles.
    files = [REPO / "tests/play/types/consumer" / name
             for name in ("probe.py", "Probe.csproj", "Program.cs", "Consumer.cs")]
    files.append(REPO / "sdk/packaging/authoring/SceneClient/ProjectScene.cs")
    return {p.relative_to(REPO).as_posix(): sha256(p.read_bytes()).hexdigest() for p in files}


def revision(files):
    # PreviewSnapshot hashes the ordinal name, a zero byte and the raw digest of each input.
    stream = sha256()
    for name, raw in sorted(files.items()):
        stream.update(name.encode() + b"\0" + sha256(raw).digest())
    return stream.hexdigest()


def verify_pair(roots):
    builds = {profile: project_types.verify(root) for profile, root in roots.items()}
    for profile, info in builds.items():
        require(info["profile"] == profile, f"wrong reader profile {profile}")
    for name in ("namespace", "sdkPin", "digest"):
        require(builds["preview"][name] == builds["pack"][name], f"different {name}")
    source = read(roots["preview"] / "project")
    require(source == read(roots["pack"] / "project"), "project bytes differ across profiles")
    # The C# sources have already been compiled. Keep precisely the declared preview read set.
    return builds, {name: data for name, data in source.items() if name.endswith(".json")}


def factory_build_id(receipt, verified_pin, factory):
    """Use the pack receipt already checked by project_types.verify, including its exact bytes."""
    require(sha256(receipt).hexdigest() == verified_pin, "build receipt changed after verification")
    factory_id = json.loads(receipt)["files"]["bin/Game.Factory.dll"]
    require(sha256(factory).hexdigest() == factory_id, "factory differs from verified build")
    return factory_id


def check_loaded(view, previous, pin, digest, oracle, paths):
    require(view.get("ok") is True and view.get("active") is True, f"load failed {view}")
    require(view["revision"] == pin and view["catalog"] == digest, "wrong revision or catalog")
    require(view["session"] == "main" and all(type(view[k]) is int and view[k] > 0 for k in
            ("process", "world", "generation", "instance", "frame")), "incomplete session")
    if previous:
        require(all(view[k] == previous[k] for k in ("process", "world", "session"))
                and view["generation"] > previous["generation"] and view["instance"] != previous["instance"]
                and view["frame"] == previous["frame"] + 1, "scene was not replaced in the active World")
    items = view["items"]
    require(len({row["objectId"] for row in items}) == len(items), "reused object")
    result = []
    for item, wanted in zip(items, oracle, strict=True):
        require(all(type(item[key]) is int and item[key] > 0 for key in ("componentId", "objectId")),
                "missing instance ID")
        require(item["runtimeOverride"] is False and not item.get("dynamic"), "masked authored value")
        actual = {key: item[key] for key in wanted}
        actual["layers"] = [dict(layer) for layer in item["layers"]]
        for layer in [actual, *actual["layers"]]:
            require(type(layer["value"]) in (int, float), "non-numeric value")
            # Only the physical filenames change in PackReader. Preserve every JSON pointer.
            if layer["layer"] != "default" and paths:
                layer["file"] = paths[layer["file"]]
        require(type(actual["state"]) is type(wanted["state"]) and type(actual["dx"]) in (int, float)
                and actual == wanted,
                f"wrong observation {actual}, expected {wanted}")
        result.append(actual)
    return result


def check_rejected(view, previous, code):
    require(view.get("ok") is False and view["code"] == code, f"expected {code}, received {view}")
    for key in ("process", "session", "world", "generation", "instance", "frame",
                "active", "revision", "catalog", "items"):
        require(view[key] == previous[key], f"rejected candidate changed {key}")


def check_fault(case, files, view, error):
    code, name, path = case.fault
    require((error.code, error.file, error.path) == case.fault, f"publisher diagnostic {error}")
    pointer = "/" + "/".join(map(str, path))
    require((view["code"], view["file"], view["path"]) == (code, name, pointer),
            f"preview diagnostic {view['message']}")
    doc = parse(files[name])
    offsets = {doc.spans[path][0]: "value"}
    if code == "duplicate_field":
        # The two readers can point at the key or the value of the same duplicate member.
        offsets[doc.key_spans[path][0]] = "key"
    require(error.offset in offsets and view["offset"] in offsets, "offset outside the failing token")
    return dict(code=code, file=name, path=pointer, previewOffset=view["offset"], buildOffset=error.offset,
                previewToken=offsets[view["offset"]], buildToken=offsets[error.offset])


def publish(game, case, source, files, out, build, build_id, view):
    bundle = out / "bundles" / case.name
    try:
        receipt = build_delivery(source, bundle, target="windows", abi=1, build_id=build_id,
                                 types_sha256=build["digest"])
    except GraphError as error:
        if not case.fault:
            raise
        require(not bundle.exists(), "published an invalid snapshot")
        return dict(rejected=check_fault(case, files, view, error))
    require(not case.fault, f"publisher accepted {case.name}")
    origins = json.loads((bundle / "sources.json").read_bytes())
    delivery = bundle / "delivery"
    raw = (delivery / "catalog.json").read_bytes()
    pin = sha256(raw).hexdigest()
    require(pin == receipt["contentRevision"] == origins["contentRevision"], "catalog digest mismatch")
    catalog = json.loads(raw)
    require(receipt["buildId"] == catalog["buildId"] == build_id, "wrong published factory")
    aliases = [build["namespace"] + ":classic"] if case.redirect else []
    require(catalog["assets"][game.prefab]["aliases"] == aliases, "wrong packed aliases")
    names = {game.root: game.scene, game.prefab: game.template}
    documents = {guid: {"document": dict(path=name, sha256=sha256(files[name]).hexdigest())}
                 for guid, name in names.items()}
    require(origins["files"] == documents and origins["declarations"]["sha256"] == build["digest"],
            "publisher consumed a different source revision")
    require({p.name for p in delivery.iterdir()} == {"catalog.json", "startup.pack"}, "delivery inventory")
    shutil.copytree(delivery, out / "runtime" / "packs" / case.name)
    return dict(contentRevision=pin)


def run(preview, pack, dotnet, out):
    roots = dict(preview=preview.resolve(strict=True), pack=pack.resolve(strict=True))
    dotnet, out = dotnet.resolve(strict=True), out.resolve()
    require(not any(out.is_relative_to(path) for path in (REPO, dotnet.parent, *roots.values())),
            "use a fresh output outside the repository, SDK and input builds")
    out.mkdir(parents=True)
    builds, source = verify_pair(roots)
    build_id = factory_build_id((roots["pack"] / "build.json").read_bytes(), builds["pack"]["pin"],
                                (roots["pack"] / "bin/Game.Factory.dll").read_bytes())
    title = builds["preview"]["namespace"]
    game, digest = GAMES[title], builds["preview"]["digest"]
    linked = consumer_inputs()
    dlls = {profile: build_probe(dotnet, root / "bin", title, profile, out / profile)
            for profile, root in roots.items()}
    require(consumer_inputs() == linked, "consumer inputs changed during build")
    probes = {profile: sha256(dll.read_bytes()).hexdigest() for profile, dll in dlls.items()}
    inputs, runtime = out / "inputs", out / "runtime"
    results, previous = {}, None
    with Probe(dotnet, dlls["preview"], out / "direct") as probe:
        for case in CASES[game]:
            project = inputs / case.name
            files = variant(source, game, case)
            for name, data in files.items():
                path = project / name
                path.parent.mkdir(exist_ok=True, parents=True)
                path.write_bytes(data)
            row = results[case.name] = dict(sourceRevision=revision(files))
            view = probe.request({"project": str(project)})
            if case.fault:
                check_rejected(view, previous, case.fault[0])
            else:
                row["items"] = check_loaded(view, previous, row["sourceRevision"], digest,
                                            expected(game, case, digest), {})
                previous = view
            require(read(project) == files, "source changed during preview")
            row.update(publish(game, case, project, files, out, builds["pack"], build_id, view))
            require(read(project) == files, "source changed during publishing")

    # Remove every preview request path before starting a new pack-only process.
    require(inputs.resolve() == out / "inputs", "unexpected source root")
    inputs.rename(out / "archived")
    require(not inputs.exists(), "source still in place")
    app = runtime / "app"
    app.mkdir()
    for name in ("Probe.dll", "Probe.deps.json", "Probe.runtimeconfig.json", *(x + ".dll" for x in LIBRARIES)):
        shutil.copyfile(dlls["pack"].parent / name, app / name)
    require(sha256((app / "Game.Factory.dll").read_bytes()).hexdigest() == build_id, "wrong detached factory")
    paths = {f"assets/{game.root}.json": game.scene, f"assets/{game.prefab}.json": game.template}
    previous, stale = None, 0
    with Probe(dotnet, app / "Probe.dll", runtime / "reader") as probe:
        for case in CASES[game]:
            if case.fault:
                continue
            row = results[case.name]
            request = dict(pack=str(runtime / "packs" / case.name), buildId=build_id,
                           pin=row["contentRevision"])
            if previous:
                # Reusing a pin from the last accepted package must preserve that entire view.
                bad = probe.request(request | dict(pin=previous["revision"]))
                check_rejected(bad, previous, "delivery_digest_mismatch")
                stale += 1
            view = probe.request(request)
            same = check_loaded(view, previous, request["pin"], digest, expected(game, case, digest), paths)
            require(same == row["items"], f"preview/pack disagreement in {case.name}")
            if previous is None:
                # The old test used the build.json digest here. Even a correct content pin cannot fix it.
                wrong = probe.request(request | dict(buildId=builds["pack"]["pin"]))
                check_rejected(wrong, view, "incompatible_catalog")
                require((wrong["file"], wrong["path"]) == ("catalog.json", "/buildId"), "wrong ID diagnostic")
                row["rejectedBuildId"] = {key: wrong[key] for key in ("code", "file", "path")}
            previous = view
            # Matching the warm session is insufficient if a pack silently depends on an earlier load.
            with Probe(dotnet, app / "Probe.dll", runtime / "cold" / case.name) as cold:
                first = cold.request(request)
                isolated = check_loaded(first, None, request["pin"], digest, row["items"], paths)
                require(first["frame"] == 1 and first["process"] != view["process"] and isolated == same,
                        f"cold start disagreement in {case.name}")
                row["coldFrame"] = first["frame"]
    for profile, root in roots.items():
        project_types.verify(root, builds[profile]["pin"])
    require(sha256((app / "Probe.dll").read_bytes()).hexdigest() == probes["pack"], "wrong detached reader")
    require(sha256((app / "Game.Factory.dll").read_bytes()).hexdigest() == build_id, "detached factory changed")
    count = sum("items" in row for row in results.values())
    summary = dict(game=title, matched=count, rejected=len(results) - count, stalePins=stale,
                   coldStarts=sum("coldFrame" in row for row in results.values()))
    report = dict(summary=summary, buildId=build_id, builds=builds, consumerSources=linked, probes=probes,
                  cases=results)
    (out / "result.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    return summary


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("preview", "pack", "dotnet", "out"):
        parser.add_argument("--" + option, type=Path, required=True)
    print(json.dumps(run(**vars(parser.parse_args()))))
