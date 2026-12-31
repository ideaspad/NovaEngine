"""CPU-only source checks. Supply an actual edited project to also check both shipping deliveries."""
import argparse
from hashlib import sha256
import importlib.util
import json
from pathlib import Path
import shutil
import struct
import sys
import unittest


HERE = Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("counter_project", HERE / "project.py")
project = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(project)
SCENE, IMAGE = "assets/scene.json", "art/blade.png"
SCENE_ID, TEXTURE_ID = "c300000000000021", "c300000000000012"
ADDRESS = ("9", "11", "opacity")
EXPECTED = {"nova.project.json", "assets.ids.json", "types.json", IMAGE, IMAGE + ".meta",
            SCENE, "assets/panel.json", "assets/card.json", "assets/sword.json", "assets/stars.json",
            "assets/health.json"}


def check(ok, message):
    if not ok:
        raise AssertionError(message)


def digest(data):
    return sha256(data).hexdigest()


def snapshot(root):
    return {p.relative_to(root).as_posix(): p.read_bytes() for p in sorted(root.rglob("*")) if p.is_file()}


def inventory(files):
    return {name: digest(data) for name, data in files.items()}


class InitialScene(unittest.TestCase):
    def test_order_and_missing_override(self):
        first = json.loads(project._scene("normal"))["children"]
        self.assertEqual([n["localId"] for n in first], ["16", "17"])
        self.assertTrue(all(n["prefab"] == {"key": "ui/card"} and "overrides" not in n for n in first))
        self.assertEqual(json.loads(project._scene("reordered"))["children"], first[::-1])

    def test_bad_edits_are_distinct(self):
        normal = json.loads(project._scene("normal"))
        broken = json.loads(project._scene("broken"))
        stale = json.loads(project._scene("stale"))
        self.assertEqual(broken["children"][1]["prefab"], {"guid": "c300000000000099"})
        broken["children"][1]["prefab"] = normal["children"][1]["prefab"]
        self.assertEqual(broken, normal)
        (invalid,) = stale["children"][1].pop("overrides")
        self.assertEqual(invalid["node"], "99")
        self.assertEqual(stale, normal)

    def test_reject_destination_and_wrong_declaration(self):
        with self.assertRaises(ValueError):
            project.prepare(HERE, HERE / "missing.json", "a" * 64)
        with self.assertRaises(ValueError):
            project._sources(b"{}")


def graph_checks(sources):
    search = [str(project.ROOT / "tools" / name) for name in ("asset_baker", "binding_generator")]
    sys.path[:0] = search
    try:
        from nova_baker.structured_graph import GraphError, build_graph
        from type_catalog import Catalog
    finally:
        del sys.path[:len(search)]
    normal = sources["normal"]
    check(set(normal) == EXPECTED, "unexpected editable files")
    decl = json.loads(normal["nova.project.json"])["declarations"]
    catalog = Catalog.from_bytes(normal["types.json"], digest=decl["sha256"], version=decl["version"])

    def read(files):
        return build_graph({name: raw for name, raw in files.items() if name.startswith("assets/")},
                           {IMAGE + ".meta": files[IMAGE + ".meta"]}, files["assets.ids.json"], catalog)

    faults = {}
    for variant, files in sources.items():
        changed = {name for name in normal if files[name] != normal[name]}
        check(set(files) == EXPECTED and changed == (set() if variant == "normal" else {SCENE}),
              "only the scene may differ")
        try:
            graph = read(files)
        except GraphError as error:
            problems = {"broken": ("missing_target", ("children", 1, "prefab"), b'{"guid"'),
                        "stale": ("missing_node", ("children", 1, "overrides", 0, "node"), b'"99"')}
            code, path, start = problems[variant]
            check((error.code, error.file, error.path) == (code, SCENE, path), error)
            check(b"".join(files[SCENE][error.offset:].split()).startswith(start), "wrong fault offset")
            faults[variant] = dict(code=code, file=error.file, path=list(path), offset=error.offset)
            graph = read(files | {SCENE: normal[SCENE]})
        for card in ("16", "17"):
            hit = graph.resolve(SCENE_ID, [card, "4"], *ADDRESS)
            check((hit.type_guid, hit.stable_id, hit.layer, hit.runtime) == ("d100000000000001", "2", "default", 1),
                  "A or its repair already carries an override")
    check(faults.keys() == {"broken", "stale"}, "accepted invalid source")
    return faults


def unpack(raw, row):
    start, size = row["offset"], row["size"]
    block = raw[start:start + size]
    check(len(block) == size and digest(block) == row["sha256"], "bad block")
    return block


def check_delivery(root, edited, report):
    content, textures = snapshot(root / "bundle/delivery"), snapshot(root / "gpu")
    check(set(content) == {"catalog.json", "startup.pack", "onDemand.pack"}
          and set(textures) == {"catalog.json", "delivery.json", "startup.pack"}, "payload membership")
    check(report["files"] == inventory(content) and report["textures"] == inventory(textures)
          and report["source"] == inventory(edited), "evidence digests")
    catalog = json.loads(content["catalog.json"])
    check(catalog["buildId"] == report["buildId"]
          and digest(content["catalog.json"]) == report["contentRevision"], "delivery pin")
    check(unpack(content["startup.pack"], catalog["declarations"]) == edited["types.json"], "catalog bytes")
    origins = json.loads((root / "bundle/sources.json").read_bytes())["files"]
    check(len(origins) == 7 and origins.keys() == catalog["assets"].keys(), "missing assets")
    for name, count in (("startup", 5), ("onDemand", 2)):
        raw = content[name + ".pack"]
        check(catalog["packs"][name] == dict(size=len(raw), sha256=digest(raw)), "pack hash")
        group = [guid for guid, item in catalog["assets"].items() if item["pack"] == name]
        check(len(group) == count and group == report[name], "pack split")
        for guid in group:
            item = catalog["assets"][guid]
            origin = origins[guid]["document"]
            data = edited[origin["path"]]
            check(json.loads(unpack(raw, item["document"])) == json.loads(data)
                  and json.loads(data)["guid"] == guid and digest(data) == origin["sha256"], "document " + guid)
            if guid == TEXTURE_ID:
                check(unpack(raw, item["image"]) == edited[IMAGE], "changed image")

    gpu = json.loads(textures["catalog.json"])
    pin = json.loads(textures["delivery.json"])
    raw = textures["startup.pack"]
    check(report["gpu"] == dict(compatibility=gpu["compatibility"], delivery=digest(textures["delivery.json"]),
                                contentRevision=digest(textures["catalog.json"])), "GPU pins")
    check(pin["compatibility"] == gpu["compatibility"] and pin["contentRevision"] == report["gpu"]["contentRevision"]
          and pin["packs"]["startup"]["sha256"] == digest(raw), "GPU delivery")
    check(gpu["assets"].keys() == {"1720000000000001", TEXTURE_ID}, "GPU membership")
    for guid, entry in gpu["assets"].items():
        block = unpack(raw, entry)
        size, slices, rgba = (2, 1, b"\xff\0\0\xff") if guid == TEXTURE_ID else (1, 0, b"\xff" * 4)
        check(struct.unpack_from("<4sHBBQII", block) == (b"NBL1", 1, 1, 0, int(guid, 16), len(block), 0),
              "wrong texture header")
        check(struct.unpack_from("<IIII", block, 24) == (size, size, slices, size * size * 4), "dimensions")
        if slices:
            check(struct.unpack_from("<QIIII", block, 40) == (7, 0, 0, 1, 1), "wrong slice")
        offset = 40 + slices * 24
        check(block[offset:offset + size * size * 4] == rgba * size * size, "GPU pixels")


def reject(out, source, build_id):
    before = snapshot(source)
    try:
        project.pack(out, source, build_id)
    except ValueError as error:
        check(before == snapshot(source) and not out.exists(), "failed pack changed inputs or published files")
        return str(error)
    raise AssertionError("unexpected package for " + str(source))


def run(out, types, build_id, edited=None):
    out = project._fresh(out, build_id)
    if edited:
        check(not out.is_relative_to(edited.resolve()), "keep evidence outside input")
    initial = out / "initial"
    report = project.prepare(initial, types, build_id)
    check(report == json.loads((initial / "summary.json").read_bytes()), "source report")
    projects = {name: initial / name / "project" for name in ("normal", "reordered", "broken", "stale")}
    sources = {name: snapshot(path) for name, path in projects.items()}
    check(report["variants"] == {name: inventory(data) for name, data in sources.items()}, "source hashes")
    result = dict(buildId=build_id, tests=digest(Path(__file__).read_bytes()), inputs=report["inputs"],
                  faults=graph_checks(sources))
    refused = {name: reject(out / ("bad-" + name), path, build_id) for name, path in projects.items()}
    if edited:
        files = snapshot(edited)
        children = json.loads(files[SCENE])["children"]
        order = "normal" if children[0]["localId"] == "16" else "reordered"
        right = next(item for item in children if item["localId"] == "17")
        check(right.pop("overrides") == [dict(placements=["4"], node="9", component="11", field="opacity", value=.5)]
              and children == json.loads(sources[order][SCENE])["children"]
              and files == sources[order] | {SCENE: files[SCENE]}, "edit scope")
        for name, file, damage in (
                ("value", SCENE, files[SCENE].replace(b"0.5", b"0.4")),
                ("left", SCENE, files[SCENE].replace(b"LeftCard", b"LeftCard2")),
                ("template", "assets/sword.json", files["assets/sword.json"] + b" "),
                ("format", SCENE, files[SCENE] + b"\n"),
                ("extra", "cache.bin", b"unexpected")):
            copy = out / "rejected" / name
            shutil.copytree(edited, copy)
            (copy / file).write_bytes(damage)
            refused[name] = reject(out / ("bad-" + name), copy, build_id)
        shipping = out / "shipping"
        delivery = project.pack(shipping, edited, build_id)
        check(delivery == json.loads((shipping / "summary.json").read_bytes()), "delivery report")
        check(delivery["buildId"] == build_id and snapshot(edited) == files, "delivery source")
        check_delivery(shipping, files, delivery)
        result.update(order=order, contentRevision=delivery["contentRevision"], gpu=delivery["gpu"])
    result.update(refused=refused)
    (out / "result.json").write_bytes((json.dumps(result, indent=2) + "\n").encode())
    return result


if __name__ == "__main__":
    if len(sys.argv) == 1:
        unittest.main()
    else:
        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument("--out", type=Path, required=True)
        parser.add_argument("--types", type=Path, required=True)
        parser.add_argument("--build-id", default=digest(b"RFFLOW-01-DATA unit test"))
        parser.add_argument("--edited", type=Path, help="existing edit.propose output directory")
        print(json.dumps(run(**vars(parser.parse_args()))))
