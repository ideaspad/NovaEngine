"""Compare the precompiled graph with the RFDATA reader on identical bytes."""
import argparse
import base64
from hashlib import sha256
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path[:0] = [str(p) for p in (HERE.parent, HERE.parents[1] / "data", ROOT / "tools/asset_baker",
                                ROOT / "tools/binding_generator")]
try:
    import card_fixture as f
    import prepare
    from nova_baker.structured_graph import build_graph, GraphError
    from type_catalog import Catalog
finally:
    del sys.path[:4]


def encode(obj):
    return (json.dumps(obj, ensure_ascii=False, indent=2) + "\n").encode()


def pointer(path):
    return "".join("/" + str(p).replace("~", "~0").replace("/", "~1") for p in path)


QUERIES = [(root, [side, "4"], "9", comp, name)
           for root in (f.SCENE_GUID, f.UI_GUID) for side in ("16", "17")
           for comp, name in (("11", "opacity"), ("12", "texture"), ("12", "opacity"))]
QUERIES.extend([(f.DATA_GUID, "maxHp"), (f.DATA_GUID, "recoverySpeed")])


def cases(files):
    scene, card, sword, fx = f.SCENE_PATH, f.CARD_PATH, f.SWORD_PATH, f.FX_PATH
    manifest, history = f.PROJECT_PATH, f.HISTORY_PATH
    yield "original", {}, None

    def changed(name, path, value):
        doc = item = json.loads(files[name])
        for key in path[:-1]:
            item = item[key]
        item[path[-1]] = value
        return {name: encode(doc)}

    row = ("children", 1, "overrides", 0)
    fields = ("children", 0, "components", 0, "fields")
    inner = dict(placements=[], node="9", component="11", field="opacity", value=0.25)
    overlay = inner | {"placements": ["4"], "value": 0.5}
    yield "inner", changed(card, ("children", 0, "overrides"), [inner]), None
    yield "explicit", changed(sword, fields, {"opacity": 1}), None
    yield "signedZero", {fx: files[fx].replace(b'"count": 12', b'"count": -0')}, "invalid_emitter_parameter"
    yield "zeroCount", changed(fx, ["emitters", 0, "count"], 0), None
    yield "precision", {scene: files[scene].replace(b"0.5", b"5.00000000000000000000001e-1")}, None
    yield "texture", changed(scene, row[:-1], [overlay, overlay | {
        "component": "12", "field": "texture", "value": {"guid": f.IMAGE_GUID, "localId": "7"}}]), None
    yield "reorder", changed(scene, ["children"], json.loads(files[scene])["children"][::-1]), None
    yield "relocate", {sword: None, "assets/装备/剑.json": files[sword]}, None
    yield "duplicate", changed(scene, row[:-1], [overlay, overlay]), "duplicate_override"
    for key, value, error in (
        ("placements", ["33"], "missing_placement"), ("node", "11", "missing_node"),
        ("component", "9", "missing_component"), ("field", "Opacity", "unknown_field"),
        ("value", 2, "field_out_of_range"), ("value", "0.5", "invalid_field_value"),
        ("component", 11, "invalid_local_id"), ("component", "18446744073709551616", "invalid_local_id"),
    ):
        yield key + str(value), changed(scene, row + (key,), value), error
    yield "assetCycle", changed(sword, ("children", 0, "prefab"), {"key": "ui/card"}), "asset_cycle"
    for ref, code in (({"key": "gear/blade", "localId": "8"}, "missing_slice"),
                      ({"key": "bad/missing"}, "missing_target"), ({"guid": f.CARD_GUID}, "wrong_type")):
        yield code, changed(sword, ("children", 0, "components", 1, "fields", "texture"), ref), code

    ledger = json.loads(files[history])
    ledger["events"].append(dict(addLocal=f.SWORD_GUID, localId="10"))
    nodes = json.loads(files[sword])["children"]
    nodes.append(dict(localId="10", components=[nodes[0]["components"].pop(0)]))
    yield "owner", changed(sword, ["children"], nodes) | {history: encode(ledger)}, "wrong_component_owner"
    ledger = json.loads(files[history])
    first = json.loads(files[fx])["emitters"][0]
    second = first | dict(localId="9007199254740993")
    first["dependencies"] = [second["localId"]]
    ledger["events"].append(dict(addLocal=f.FX_GUID, localId=second["localId"]))
    for deps, code in (([], None), (["5"], "missing_emitter"), ([first["localId"]], "emitter_cycle"),
                       ([first["localId"]] * 2, "duplicate_dependency")):
        second["dependencies"] = deps
        yield "emitters" + str(deps), {history: encode(ledger), fx: changed(fx, ["emitters"], [first, second])[fx]}, code
    for key, number in (("lifetimeMs", 0), ("capacity", 0), ("seed", 2**32), ("count", -1), ("count", 1.0)):
        yield key + str(number), changed(fx, ["emitters", 0, key], number), "invalid_emitter_parameter"

    yield "utf8", {sword: files[sword].replace("星光剑".encode(), b"\xff")}, "invalid_json"
    yield "surrogate", {sword: files[sword].replace("星光剑".encode(), b"\\udfff")}, "invalid_json"
    yield "partial", {scene: files[scene][:-4]}, "invalid_json"
    yield "negative", {f.UI_PATH: files[f.UI_PATH].replace(b'"width": 80', b'"width": -1e-200')}, "invalid_layout"
    for name in (manifest, history, f.META_PATH, scene):
        yield "duplicate " + name, {name: b'{"k":1,"\\u006b":2,' + files[name][1:]}, "duplicate_key"
    yield "startup", changed(manifest, ["groups", "startup"], []), "invalid_group"
    yield "bad_group", changed(manifest, ["groups", "startup"], ["game:shop/unknown"]), "missing_target"
    yield "version", changed(manifest, ["declarations", "version"], 2), "catalog_version_mismatch"
    yield "digest", {f.TYPES_PATH: files[f.TYPES_PATH] + b" "}, "catalog_digest_mismatch"
    yield "roots", changed(manifest, ["assetRoots"], ["art", "art/sub"]), "duplicate_path"
    yield "outside", {"old/assets.json": files[sword]}, "invalid_path"
    yield "depth", {scene: b'{"x":' + b'[' * 256 + b']' * 256 + b'}'}, "depth_limit"
    yield "index", {scene: b'{"x":[' + b'0,' * 524287 + b'0]}'}, "index_limit"

    # The requested path is linear in the source depth despite exponential instances.
    ledger = json.loads(files[history])
    many = {}
    target = f.SWORD_GUID
    for i in reversed(range(1024)):
        guid = f"{i + 1:016x}"
        rows = [dict(localId=local, prefab={"guid": target}) for local in ("1", "2")]
        many[f"assets/branch{i}.json"] = encode(dict(schemaVersion=1, guid=guid, type="Prefab", children=rows))
        ledger["events"].append(dict(allocate=guid, locals=["1", "2"]))
        target = guid
    yield "deep", many | {history: encode(ledger)}, None
    yield "retry", {}, None


def verify(files, catalog, name, changes, expected, result, queries):
    current = {key: raw for key, raw in (files | changes).items() if raw is not None}
    if expected:
        assert result["Code"] == expected, (name, result)
        assert 0 <= result["Offset"] <= len(current[result["File"]])
        if name == "signedZero":
            assert (result["File"], result["Path"]) == (f.FX_PATH, "/emitters/0/count")
            assert current[f.FX_PATH][result["Offset"]:].startswith(b"-0")
        if "duplicate " in name:
            assert result["Offset"] == 7 and result["Path"] == "/k"
        if expected in ("asset_cycle", "emitter_cycle"):
            assert result["Chain"][0] == result["Chain"][-1]
        if expected == "missing_slice":
            assert result["Chain"][-2:] == [f.CARD_GUID, f.SWORD_GUID]
            assert current[result["File"]][result["Offset"]:].startswith(b'"8"')
        if expected in ("index_limit", "depth_limit") or f.PROJECT_PATH in changes or f.TYPES_PATH in changes:
            return
        if name in ("outside", "duplicate " + f.HISTORY_PATH, "duplicate " + f.META_PATH):
            return
    assets = {k: v for k, v in current.items() if k.startswith("assets/")}
    try:
        graph = build_graph(assets, {f.META_PATH: current[f.META_PATH]}, current[f.HISTORY_PATH], catalog)
    except GraphError as exc:
        assert expected and exc.code == expected and result["File"] == exc.file, (name, result, exc)
        if name == "signedZero":
            assert pointer(exc.path) == result["Path"]
        assert result["Path"].startswith(pointer(exc.path)) or expected == "invalid_json", (name, exc, result)
        return
    assert not expected and "Code" not in result, (name, result)
    assert graph.identities.paths == result["Paths"] and len(graph.targets) == result["Sites"]
    assert list(graph.order) == result["Order"]
    assert {k: list(row) for k, row in graph.dependencies.items()} == result["Dependencies"]
    assert {k: list(row) for k, row in graph.emitter_order.items()} == result["EmitterOrder"]
    counts = int(result["Instances"]), int(result["Nodes"])
    assert counts == ((2**1025 - 1, 3 * 2**1024 - 2) if name == "deep" else (5, 6))
    for query, actual in zip(queries, result["Values"], strict=True):
        if len(query) == 2:
            fid = catalog.field("Health", query[1])["stableId"]
            hit = graph.assets[f.DATA_GUID].fields[None][fid]
            file, path, layer = f.DATA_PATH, "/fields/" + query[1] if hit.supplied else "", (
                "field" if hit.supplied else "default")
            chain, target, type_guid = [f.DATA_GUID], None, catalog.describe("Health")["guid"]
        else:
            hit = graph.resolve(*query)
            file, path, layer = hit.location.file, pointer(hit.location.path), hit.layer
            chain, target, type_guid, fid = list(hit.chain), hit.target, hit.type_guid, hit.stable_id
            if hit.layer != "default":
                assert current[file][slice(*hit.location.span)].decode() == actual["Raw"]
        runtime = hit.runtime
        if isinstance(runtime, float):
            runtime = int.from_bytes(struct.pack("<f", runtime), "little")
        assert actual == dict(TypeGuid=type_guid, StableId=fid, Layer=layer, File=file, Path=path, Chain=chain,
                              Placements=query[1] if len(query) == 5 else [], Target=target,
                              Raw=actual["Raw"], Runtime=runtime), (name, actual, hit)


def run(out, types, dotnet):
    out, types, dotnet = out.resolve(), types.resolve(strict=True), dotnet.resolve(strict=True)
    if not __debug__ or any(out.is_relative_to(p) for p in (ROOT, types.parent, dotnet.parent)):
        raise ValueError("run without -O in an isolated output directory")
    out.mkdir(parents=True)
    src, tmp, project = (out / p for p in ("src", "tmp", "project"))
    src.mkdir()
    tmp.mkdir()
    f.make_project(project, types)
    files = {p.relative_to(project).as_posix(): p.read_bytes() for p in project.rglob("*") if p.is_file()}
    catalog = Catalog.from_bytes(files[f.TYPES_PATH], digest=f.TYPES_SHA256, version=1)
    env = prepare._environment(dotnet, tmp)
    (out / "NuGet.Config").write_text("<configuration><packageSources><clear/></packageSources></configuration>")
    bindings = types.with_name("Nova.Types.g.cs")
    assert sha256(bindings.read_bytes()).hexdigest() == prepare.BINDINGS
    for p in [HERE / "GraphTest.cs", HERE / "GraphTest.csproj", bindings,
              ROOT / "engine/reflection/managed/Nova.Declarations.cs",
              ROOT / "tests/refactor/types/Health.cs", ROOT / "tests/refactor/types/Sprite.cs",
              *(prepare.PREVIEW / (name + ".cs") for name in
                ("SourceStore", "SourceIdentity", "FieldCatalog", "AssetReader", "AssetGraph"))]:
        shutil.copyfile(p, src / p.name)
    with (out / "build.log").open("wb") as log:
        subprocess.run([dotnet, "build", "GraphTest.csproj", "--disable-build-servers", "-m:1",
                        "-p:UseSharedCompilation=false", "-c", "Release"], cwd=src, env=env, check=True,
                       stdout=log, stderr=subprocess.STDOUT, timeout=90)
    rows = list(cases(files))
    counts = dict(cases=len(rows), rejected=0, queries=0)
    inputs = []
    for name, changes, expected in rows:
        queries = [] if expected else QUERIES
        root = f.SCENE_GUID
        if name == "deep":
            root = f"{1:016x}"
            queries = [*QUERIES, (root, ["2"] * 1024, "9", "11", "opacity")]
        data = {k: base64.b64encode(raw).decode() if raw is not None else None for k, raw in changes.items()}
        inputs.append(dict(changes=data, name=name, root=root, queries=queries))
        counts["queries"] += len(queries)
        counts["rejected"] += expected is not None
    payload = b"".join(json.dumps(item).encode() + b"\n" for item in inputs)
    (out / "inputs.jsonl").write_bytes(payload)
    with (out / "results.jsonl").open("wb") as log:
        subprocess.run([dotnet, src / "bin/Release/net10.0/GraphTest.dll", project], cwd=out, env=env,
                       input=payload, stdout=log, timeout=60, check=True)
    results = (out / "results.jsonl").read_bytes().splitlines()
    for (name, changes, expected), row, line in zip(rows, inputs, results, strict=True):
        verify(files, catalog, name, changes, expected, json.loads(line), row["queries"])
    assert results[0] == results[-1]
    (out / "summary.json").write_bytes(encode(counts))
    print(json.dumps(counts))


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    for key in ("out", "types", "dotnet"):
        parser.add_argument("--" + key, type=Path, required=True)
    run(**vars(parser.parse_args()))
