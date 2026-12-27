"""TEST-010-12 / V07. Offline source queries against real V05 development deliveries.

NOVA_TRACE_DATA points to the fixtures.py --out directory. Frames and draw records
are protocol inputs to resolve(), independent of the live session's history.
"""
from hashlib import sha256
import json
import os
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools/qa_cli"))
from trace_catalog import load
from trace_sources import resolve

TARGETS = ("windows", "web")
PATHS = {"A": "art/blade.png", "M": "art/weapons/b.png"}
MAIN = "c300000000000021"
PREVIEW = "c300000000000022"
BLADE = "c300000000000012"
IMAGE = "b500000000000002"
RUNTIME_TYPE = "b720000000000010"


def scene(asset=MAIN):
    world = 0 if asset == MAIN else 1
    return {
        "kind": "scene", "view": 0, "span": world, "item": 0, "batch": None,
        "tag": "17", "field": "1", "opacityField": "0", "localId": "11", "source": "image",
        "texture": {"guid": BLADE, "localId": "7", "variant": 0},
        "origin": {"root": asset, "asset": asset, "node": "1", "sites": []},
        "component": {
            "type": RUNTIME_TYPE, "store": "1", "world": world, "worldGeneration": 1,
            "entity": 0, "entityGeneration": 1, "slot": 0, "generation": 1,
        },
    }


def overlay(kind):
    return dict(scene(), kind=kind, source="unknown", field="0", localId="0",
                component=None, origin=None, span=2 if kind == "direct" else 3,
                batch="9007199254740993" if kind == "direct" else None)


class Publication:
    """Use original files as the oracle, including the exact bytes of both digests."""

    def __init__(self, directory, target, version):
        raw = (directory / "delivery.json").read_bytes()
        mapping = (directory / "sources.json").read_bytes()
        delivery = json.loads(raw)
        self.assets = json.loads(mapping)["assets"]
        value = "1" if version == "A" else "2"
        self.frame = {
            "platform": target, "buildId": delivery["buildId"], "contentRevision": delivery["contentRevision"],
            "delivery": sha256(raw).hexdigest(), "sourceMap": sha256(mapping).hexdigest(), "mount": value,
            "frame": value, "submission": value, "target": "1", "targetGeneration": "1",
            "device": "1", "epoch": "1", "value": value, "width": 64, "height": 32,
            "records": 4, "presented": True, "readback": "ready",
        }
        blade = self.assets[BLADE]
        self.texture = {
            "guid": BLADE, "localId": "7", "key": "game:gear/blade", "path": PATHS[version],
            "declaredAt": PATHS[version] + ".meta", "sha256": blade["sha256"],
            "declarationSha256": blade["declarationSha256"],
            "slice": {"field": "import.slices[0]", "localId": "7", "rect": [0, 0, 1, 1]},
        }
        self.index = load(directory, target=target)

    def image(self, asset):
        row = self.assets[asset]
        original = {"key": "gear/blade"} if asset == MAIN else {"guid": BLADE}
        return {
            "source": asset, "path": row["path"], "key": row["key"], "sha256": row["sha256"],
            "field": "nodes[0].image", "nodeLocalId": "1", "typeGuid": IMAGE, "stableFieldId": "1",
            "expectedType": "Texture", "target": BLADE, "localId": "7",
            "original": {**original, "localId": "7"},
        }


class TraceSources(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        root = Path(os.environ["NOVA_TRACE_DATA"]).resolve(strict=True) / "out/d"
        cls.data = {(target, v): Publication(root / target / v, target, v)
                    for target in TARGETS for v in PATHS}

    def check(self, frame, record, index, status, reason, texture=None, candidates=()):
        before = json.dumps((frame, record, index), sort_keys=True)
        result = resolve(frame, record, index)
        self.assertEqual(json.dumps((frame, record, index), sort_keys=True), before)
        self.assertEqual(result, {
            "status": status, "reason": reason, "owner": record,
            "texture": texture, "candidates": list(candidates),
        })
        return result

    def check_scene(self, data, asset=MAIN):
        return self.check(data.frame, scene(asset), data.index, "resolved", "ok",
                          data.texture, [data.image(asset)])

    def test_same_slice_distinct_scene_components(self):
        for key, data in self.data.items():
            with self.subTest(key=key):
                main = self.check_scene(data)
                preview = self.check_scene(data, PREVIEW)
                self.assertEqual(main["texture"], preview["texture"])
                self.assertNotEqual(main["owner"], preview["owner"])
                self.assertNotEqual(main["candidates"], preview["candidates"])
                self.assertEqual(self.check_scene(data), main)

    def test_same_prefab_reused_entity_slot_keeps_each_generation(self):
        first = scene()
        second = dict(first, component=dict(first["component"], entityGeneration=2, generation=2))
        for target in TARGETS:
            with self.subTest(target=target):
                old, current = (self.data[target, v] for v in ("A", "M"))
                before = self.check_scene(old)
                after = self.check(current.frame, second, current.index, "resolved", "ok",
                                   current.texture, [current.image(MAIN)])
                self.assertEqual(before["owner"]["origin"], after["owner"]["origin"])
                self.assertNotEqual(before["owner"]["component"], after["owner"]["component"])
                self.assertEqual(self.check_scene(old), before)

    def test_runtime_image_field_maps_to_the_intrinsic_image(self):
        # An image adapter can remap the field. A regular component cannot.
        for key, data in self.data.items():
            with self.subTest(key=key):
                image = dict(scene(), field="23", component=dict(scene()["component"], type="a001002003004005"))
                self.check(data.frame, dict(image, source="component"), data.index,
                           "missing", "field_missing", data.texture)
                self.check(data.frame, image, data.index, "resolved", "ok",
                           data.texture, [data.image(MAIN)])

    def test_moved_paths_and_evicted_map(self):
        for target in TARGETS:
            with self.subTest(target=target):
                old, moved = (self.data[target, v] for v in ("A", "M"))
                for name in ("buildId", "contentRevision"):
                    self.assertEqual(old.frame[name], moved.frame[name])
                for name in ("sourceMap", "delivery"):
                    self.assertNotEqual(old.frame[name], moved.frame[name])
                first = self.check_scene(old)
                latest = self.check_scene(moved)
                self.assertNotEqual(first["texture"]["path"], latest["texture"]["path"])
                for data, other in ((old, moved), (moved, old)):
                    self.check(data.frame, scene(), None, "missing", "map_missing")
                    self.check(data.frame, scene(), other.index, "mismatch", "map_mismatch")
                self.assertEqual(self.check_scene(old), first)
                self.assertEqual(self.check_scene(moved), latest)

    def test_frame_identity_checked_one_field_at_a_time(self):
        for key, data in self.data.items():
            target, version = key
            other = self.data["web" if target == "windows" else "windows", version]
            self.check(data.frame, scene(), other.index, "mismatch", "map_mismatch")
            for name in ("platform", "buildId", "contentRevision", "delivery", "sourceMap"):
                with self.subTest(key=key, field=name):
                    frame = dict(data.frame)
                    frame.pop(name)
                    self.check(frame, scene(), data.index, "mismatch", "map_mismatch")
                    frame[name] = other.frame[name]
                    self.assertNotEqual(frame[name], data.frame[name])
                    self.check(frame, scene(), data.index, "mismatch", "map_mismatch")
                    self.check_scene(data)

    def test_direct_and_ui_keep_tags_without_inferred_component(self):
        for key, data in self.data.items():
            for kind in ("direct", "ui"):
                with self.subTest(key=key, kind=kind):
                    record = overlay(kind)
                    self.assertEqual(record["tag"], scene()["tag"])
                    self.check(data.frame, record, None, "missing", "map_missing")
                    for name in ("component", "origin"):
                        mixed = {**record, name: scene()[name]}
                        self.check(data.frame, mixed, data.index, "mismatch", "owner_mismatch", data.texture)
                    self.check(data.frame, record, data.index, "resolved", "ok", data.texture)
                    self.check_scene(data)

    def test_missing_field_and_unrelated_component(self):
        origin = scene()["origin"]
        changes = {
            "wrong component": {"source": "component"},
            "attached": {"source": "attached"},
            "undeclared": {"source": "unknown"},
            "no origin": {"origin": None},
            "wrong node": {"origin": dict(origin, node="2")},
        }
        for key, data in self.data.items():
            for case, change in changes.items():
                with self.subTest(key=key, case=case):
                    self.check(data.frame, dict(scene(), **change), data.index,
                               "missing", "field_missing", data.texture)
                    self.check_scene(data)

    def test_inconsistent_owner_and_placement_chain(self):
        origin = scene()["origin"]
        changes = {
            "no component": {"component": None},
            "no local component": {"localId": "0"},
            "invalid field": {"field": "0"},
            "unknown type": {"component": dict(scene()["component"], type="0" * 16)},
            "wrong asset": {"origin": dict(origin, asset=PREVIEW)},
            "wrong site": {"origin": dict(origin, sites=["1"])},
        }
        for key, data in self.data.items():
            for case, change in changes.items():
                with self.subTest(key=key, case=case):
                    self.check(data.frame, dict(scene(), **change), data.index,
                               "mismatch", "owner_mismatch", data.texture)
                    self.check_scene(data)

    def test_reserved_resource_type_is_never_a_runtime_component(self):
        for key, data in self.data.items():
            for source in ("image", "component"):
                for guid in ("b500000000000001", IMAGE):
                    with self.subTest(key=key, source=source, guid=guid):
                        bad = dict(scene(), source=source, component=dict(scene()["component"], type=guid))
                        self.check(data.frame, bad, data.index, "mismatch", "owner_mismatch", data.texture)
                        self.check_scene(data)

    def test_missing_texture_and_explicit_slice_identity(self):
        for key, data in self.data.items():
            with self.subTest(key=key):
                texture = scene()["texture"]
                for guid in (MAIN, "c300000000000099"):
                    bad = dict(scene(), texture=dict(texture, guid=guid))
                    self.check(data.frame, bad, data.index, "missing", "texture_missing")
                for local in ("0", "8", "07", 7):
                    bad = dict(scene(), texture=dict(texture, localId=local))
                    self.check(data.frame, bad, data.index, "missing", "slice_missing")
                variant = dict(scene(), texture=dict(texture, variant=1))
                self.check(data.frame, variant, data.index, "mismatch", "owner_mismatch")
                full = dict(texture, localId=None)
                whole = dict(data.texture, localId=None, slice=None)
                self.check(data.frame, dict(overlay("direct"), texture=full), data.index,
                           "resolved", "ok", whole)
                self.check(data.frame, dict(scene(), texture=full), data.index,
                           "mismatch", "owner_mismatch", whole)
                self.check_scene(data)

    def test_results_do_not_alias_inputs_or_future_results(self):
        for key, data in self.data.items():
            with self.subTest(key=key):
                record = scene()
                result = self.check(data.frame, record, data.index, "resolved", "ok",
                                    data.texture, [data.image(MAIN)])
                result["owner"]["origin"]["sites"].append("2")
                result["texture"]["slice"]["rect"][0] = 10
                result["candidates"][0]["original"]["key"] = "unrelated"
                self.assertEqual(record, scene())
                self.check_scene(data)


if __name__ == "__main__":
    unittest.main()
