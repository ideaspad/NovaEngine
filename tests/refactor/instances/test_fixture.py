"""Check RFSCENE-01 projects with the independent RFDATA graph and optional installed Rooms game."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path[:0] = [str(HERE), str(ROOT / "tools/asset_baker"), str(ROOT / "tools/binding_generator")]
try:
    import fixture as f
    from nova_baker.structured_graph import GraphError, build_graph
    from type_catalog import Catalog
finally:
    del sys.path[:3]


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def snapshot(root):
    return {p.relative_to(root).as_posix(): p.read_bytes() for p in root.rglob("*") if p.is_file()}


def digest(files):
    return {name: sha256(raw).hexdigest() for name, raw in sorted(files.items())}


def graph(files, declarations):
    project = json.loads(files["nova.project.json"])
    decl = project["declarations"]
    check(files[decl["path"]] == declarations, "types.json was regenerated")
    catalog = Catalog.from_bytes(declarations, digest=decl["sha256"], version=decl["version"])
    check(catalog.field("Door", "channel")["type"] == "uint32", "wrong channel type")
    check(catalog.field("Switch", "targetChannel")["type"] == "uint32", "wrong target type")
    check(catalog.field("Door", "speed")["type"] == "float32", "wrong speed type")
    sources = {name: raw for name, raw in files.items() if name.startswith("assets/")}
    return build_graph(sources, {}, files["assets.ids.json"], catalog, namespace=project["namespace"])


def rejected(files, declarations, code, file, path):
    try:
        graph(files, declarations)
    except GraphError as error:
        check((error.code, error.file, error.path) == (code, file, path), error)
        return dict(code=error.code, file=error.file, path=error.path, offset=error.offset, chain=error.chain)
    raise AssertionError(f"accepted {code}")


def verify(files, declarations, variant):
    check(len(files) == 8, "unexpected project membership")
    if variant == "unknown_node":
        site = rejected(files, declarations, "missing_node", "assets/extra.json",
                        ("children", 0, "overrides", 0, "node"))
        check(site["chain"] == (f.EXTRA, f.ROOM, f.GATE), "lost template chain")
        check(files[site["file"]][site["offset"]:].startswith(b'"999"'), "wrong byte offset")
        return site

    actual = graph(files, declarations)
    check(actual.dependencies == {f.MAIN: (f.ROOM,), f.EXTRA: (f.ROOM,), f.PAIR: (f.ROOM,),
                                  f.ROOM: (f.GATE,), f.GATE: ()}, "wrong room dependency closure")
    check(len(actual.targets) == 5, "merged repeated placement sites")
    pair = list(actual.assets[f.PAIR].entries)
    gate = actual.assets[f.GATE]
    order = [f.SECOND, f.FIRST] if variant == "reordered" else [f.FIRST, f.SECOND]
    check(pair == order and {int(item) for item in pair} == {2**53, 2**53 + 1}, "lost placement identity")
    nodes = [key for key, row in gate.entries.items() if row.kind == "node"]
    check(nodes == (["10", "9"] if variant == "reordered" else ["9", "10"]), "wrong sibling order")
    check([int(key) for key in (f.DOOR, f.SWITCH)] == [2**64 - 1, 2**64 - 2], "low component IDs")
    check((gate.entries[f.DOOR].parent, gate.entries[f.SWITCH].parent) == ("9", "10"), "wrong component owner")
    check(list(actual.assets[f.ROOM].entries) == [f.INNER], "room must have one root")

    values = []
    for root, placements, speed in ((f.MAIN, [f.FIRST, f.INNER], 1), (f.EXTRA, [f.SECOND, f.INNER], 2),
                                    (f.PAIR, [f.FIRST, f.INNER], 1), (f.PAIR, [f.SECOND, f.INNER], 2),
                                    (f.ROOM, [f.INNER], 1)):
        door = actual.resolve(root, placements, f.DOOR_NODE, f.DOOR, "channel")
        switch = actual.resolve(root, placements, f.SWITCH_NODE, f.SWITCH, "targetChannel")
        rate = actual.resolve(root, placements, f.DOOR_NODE, f.DOOR, "speed")
        chain = (root, f.ROOM, f.GATE) if root != f.ROOM else (f.ROOM, f.GATE)
        check(door.chain == switch.chain == rate.chain == chain, "wrong placement chain")
        check((door.type_guid, door.stable_id) == ("d400000000000001", "1") and
              (switch.type_guid, switch.stable_id) == ("d400000000000002", "1"),
              "wrong device or channel declaration")
        check(door.runtime == 7 and switch.runtime == (8 if variant == "missing_target" else 7),
              "wrong channel data")
        check((rate.type_guid, rate.stable_id, rate.runtime, rate.layer) ==
              ("d400000000000001", "2", speed, "default" if speed == 1 else "placement"), "wrong speed")
        check(rate.location.guid == (root if speed == 2 else f.GATE), "wrong effective location")
        values.append(dict(root=root, placements=placements, chain=chain, channel=door.runtime,
                           target=switch.runtime, speed=rate.runtime, source=rate.location.path))
    return dict(order=pair, nodes=nodes, values=values)


def run(out, types, dotnet=None, rooms=None):
    if (dotnet is None) != (rooms is None):
        raise ValueError("pass both the installed --rooms assembly and --dotnet to exercise gameplay")
    out, types = out.resolve(), types.resolve(strict=True)
    if out.is_relative_to(ROOT) or out.is_relative_to(types.parent):
        raise ValueError("choose a new output directory separate from source and declaration inputs")
    out.mkdir(parents=True)
    declarations = types.read_bytes()
    report = {"inputs": digest({p.name: p.read_bytes() for p in (Path(__file__), HERE / "fixture.py", types)})}
    cases = {}
    for name in f.VARIANTS:
        root = out / name
        f.make_project(root, types, variant=name)
        files = cases[name] = snapshot(root)
        result = verify(files, declarations, name)
        report[name] = dict(files=digest(files), result=result)

    original = cases["normal"]
    try:
        f.make_project(out / "normal", types)
    except FileExistsError:
        check(snapshot(out / "normal") == original, "overwrote an existing project")
    else:
        raise AssertionError("accepted occupied project")
    for name, changed in [("reordered", {"assets/pair.json", "assets/gate.json"}),
                          ("missing_target", {"assets/gate.json"}), ("unknown_node", {"assets/extra.json"})]:
        check({path for path, raw in original.items() if cases[name][path] != raw} == changed, name)
    gate = "assets/gate.json"
    overflow = original[gate].replace(b'"18446744073709551615"', b'"18446744073709551616"')
    report["overflow"] = rejected(original | {gate: overflow}, declarations, "invalid_local_id",
                                  gate, ("children", 0, "components", 0, "localId"))
    left = ([f.FIRST, f.INNER], f.DOOR_NODE, f.DOOR, "speed")
    right = ([f.SECOND, f.INNER], f.DOOR_NODE, f.DOOR, "speed")
    for mode in ("normal", "reordered"):
        prior = graph(cases[mode], declarations)
        candidate = prior.edit_override(f.PAIR, *right, b"3")
        check(candidate.resolve(f.PAIR, *left).runtime == 1 and candidate.resolve(f.PAIR, *right).runtime == 3,
              "edit changed a different placement")
        check(candidate.resolve(f.EXTRA, *right).runtime == 2 and prior.resolve(f.PAIR, *right).runtime == 2,
              "edit leaked into another scene or the old snapshot")
        check(candidate.edit_override(f.PAIR, *right, None).resolve(f.PAIR, *right).runtime == 1,
              "clear did not reveal the template default")
    retry = out / "retry"
    f.make_project(retry, types)
    check(snapshot(retry) == original, "recovery changed the baseline")
    if rooms:
        dotnet, rooms = dotnet.resolve(strict=True), rooms.resolve(strict=True)
        report["rooms"] = digest({rooms.name: rooms.read_bytes()})
        for name, failure in (("normal", None), ("reordered", None), ("missing_target", "missing_door"),
                              ("unknown_node", "missing_node"), ("retry", None)):
            command = [str(dotnet), str(rooms), str(out / name)]
            result = subprocess.run(command, cwd=out, capture_output=True, timeout=90)
            (out / (name + ".stdout")).write_bytes(result.stdout)
            (out / (name + ".stderr")).write_bytes(result.stderr)
            check(result.returncode == (1 if failure else 0), f"{name} exit {result.returncode}")
            if failure:
                check(not result.stdout and failure.encode() in result.stderr, f"{name} lost {failure} diagnostic")
            else:
                check(not result.stderr and result.stdout.startswith(b"Rooms main=") and
                      b"Failures routes=" in result.stdout, f"{name} did not run the game and recovery checks")
            report["rooms"][name] = dict(command=command, exit=result.returncode, expected=failure)
    for name, expected in cases.items():
        check(snapshot(out / name) == expected, f"{name} wrote source files")
    check(snapshot(retry) == original, "retry wrote to the baseline")
    result = out / "summary.json"
    result.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"RFSCENE-01 fixture passed. Rooms exercised: {bool(rooms)}. {result} {sha256(result.read_bytes()).hexdigest()}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("out", "types", "dotnet", "rooms"):
        parser.add_argument("--" + name, type=Path, required=name in ("out", "types"))
    run(**vars(parser.parse_args()))
