"""TEST-011-03. Resolve declared fields by stable identity in the dual-card project."""
from copy import deepcopy
from decimal import Decimal
from hashlib import sha256
import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / "tools/asset_baker"), str(ROOT / "tools/binding_generator"),
                str(Path(__file__).resolve().parent)]
try:
    import card_fixture as f
    from nova_baker.structured_graph import build_graph, GraphError, SourceError
    from type_catalog import Catalog
finally:
    del sys.path[:3]


def encode(value):
    return json.dumps(value, ensure_ascii=False, indent=2).encode() + b"\n"


def overlay(value=0.5, **changes):
    return dict(placements=["4"], node="9", component="11", field="opacity", value=value) | changes


SCENE, UI = f.SCENE_GUID, f.UI_GUID
LEFT, RIGHT = (("16", "4"), "9", "11", "opacity"), (("17", "4"), "9", "11", "opacity")


@unittest.skipUnless(os.environ.get("NOVA_REF_TYPES"), "requires RFTYPE-03 full/types.json")
class GraphTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        f.make_project(self.root, Path(os.environ["NOVA_REF_TYPES"]))
        raw = (self.root / f.TYPES_PATH).read_bytes()
        self.catalog = Catalog.from_bytes(raw, digest=f.TYPES_SHA256, version=1)
        self.sources, self.meta, self.history = f.snapshots(self.root)
        self.graph = build_graph(self.sources, self.meta, self.history, self.catalog)

    def reject(self, sources, code, *, meta=None, history=None, catalog=None):
        with self.assertRaises(GraphError) as caught:
            build_graph(sources, self.meta if meta is None else meta, history or self.history,
                        catalog or self.catalog)
        exc = caught.exception
        self.assertEqual(exc.code, code)
        self.assertTrue(0 <= exc.offset < len(sources[exc.file]))
        self.assertEqual(self.graph.resolve(SCENE, *RIGHT).value, Decimal("0.5"))
        fresh = build_graph(*f.snapshots(self.root), self.catalog)
        self.assertEqual(fresh.resolve(SCENE, *LEFT).value, 1)
        return exc

    def test_dependencies_and_resolution(self):
        graph = self.graph
        self.assertEqual(graph.dependencies[SCENE], (f.CARD_GUID,))
        self.assertEqual(set(graph.dependencies[UI]), {f.CARD_GUID, f.FX_GUID})
        self.assertEqual(graph.dependencies[f.FX_GUID], (f.IMAGE_GUID,))
        self.assertEqual(graph.dependencies[f.DATA_GUID], ())
        for guid, deps in graph.dependencies.items():
            for target in deps:
                self.assertLess(graph.order.index(target), graph.order.index(guid))
        self.assertEqual(graph.resolve(SCENE, *LEFT).layer, "default")
        right = graph.resolve(SCENE, *RIGHT)
        self.assertEqual((right.type_guid, right.stable_id, right.runtime), ("d100000000000001", "2", 0.5))
        self.assertEqual(right.chain, (SCENE, f.CARD_GUID, f.SWORD_GUID))
        self.assertEqual(right.location.file, f.SCENE_PATH)
        self.assertEqual(right.location.path, ("children", 1, "overrides", 0, "value"))
        self.assertEqual(self.sources[right.location.file][slice(*right.location.span)], b"0.5")
        texture = graph.resolve(UI, ["17", "4"], "9", "12", "texture")
        self.assertEqual(texture.target, f.IMAGE_GUID)
        self.assertEqual(texture.value["localId"], "7")

    def test_insert_edit_clear_only_outer_layer(self):
        graph = self.graph
        revised = graph.edit_override(UI, *RIGHT, b"0.5000")
        self.assertEqual(revised.resolve(UI, *LEFT).runtime, 1)
        self.assertEqual(revised.resolve(UI, *RIGHT).runtime, 0.5)
        for key, item in graph.assets.items():
            if key != UI:
                self.assertEqual(revised.assets[key].document.raw, item.document.raw)
        doc = revised.assets[UI].document
        self.assertIn(b"0.5000", doc.raw)
        replaced = revised.edit_override(UI, *RIGHT, b"0.25")
        self.assertEqual(replaced.assets[UI].document.raw, doc.raw.replace(b"0.5000", b"0.25"))
        cleared = replaced.edit_override(UI, *RIGHT, None)
        self.assertEqual(cleared.assets[UI].document.raw, graph.assets[UI].document.raw)
        self.assertEqual(cleared.resolve(UI, *RIGHT).runtime, 1)
        with self.assertRaisesRegex(GraphError, "missing_override"):
            cleared.edit_override(UI, *RIGHT, None)
        for value, reason in [(b"1.1", "field_out_of_range"), (b'0.3, "extra": 4', "invalid_replacement")]:
            with self.subTest(value=value), self.assertRaisesRegex(SourceError, reason):
                graph.edit_override(UI, *RIGHT, value)
        self.assertEqual(graph.resolve(UI, *RIGHT).runtime, 1)

    def test_multiple_overrides_clear_one(self):
        target = (("17", "4"), "9", "12", "texture")
        raw = b'{"guid":"' + f.IMAGE_GUID.encode() + b'","localId":"7"}'
        changed = self.graph.edit_override(SCENE, *target, raw)
        self.assertEqual(changed.resolve(SCENE, *target).target, f.IMAGE_GUID)
        self.assertEqual(changed.resolve(SCENE, *target).location.guid, SCENE)
        first = changed.edit_override(SCENE, *RIGHT, None)
        self.assertEqual(first.resolve(SCENE, *RIGHT).runtime, 1)
        self.assertEqual(first.resolve(SCENE, *target).location.guid, SCENE)
        last = changed.edit_override(SCENE, *target, None)
        self.assertEqual(last.resolve(SCENE, *RIGHT).runtime, 0.5)
        self.assertEqual(last.resolve(SCENE, *target).location.guid, f.SWORD_GUID)

    def test_nested_layers_inner_before_outer(self):
        card = json.loads(self.sources[f.CARD_PATH])
        card["children"][0]["overrides"] = [overlay(0.75, placements=[])]
        sword = json.loads(self.sources[f.SWORD_PATH])
        sword["children"][0]["components"][0]["fields"]["opacity"] = 0.875
        src = self.sources | {f.CARD_PATH: encode(card), f.SWORD_PATH: encode(sword)}
        graph = build_graph(src, self.meta, self.history, self.catalog)
        self.assertEqual(graph.resolve(SCENE, *LEFT).runtime, 0.75)
        self.assertEqual(graph.resolve(UI, *RIGHT).runtime, 0.75)
        values = graph.resolve(SCENE, *RIGHT).layers
        self.assertEqual([v.runtime for v in values], [0.875, 0.75, 0.5])
        self.assertEqual([v.location.guid for v in values], [f.SWORD_GUID, f.CARD_GUID, SCENE])
        self.assertEqual(graph.edit_override(SCENE, *RIGHT, None).resolve(SCENE, *RIGHT).runtime, 0.75)

    def test_move_rename_reparent_then_change_right(self):
        scene = json.loads(self.sources[f.SCENE_PATH])
        left, right = scene["children"]
        left["name"] = right["name"] = "重复名"
        scene["children"] = [dict(localId="18", children=[right]), left]
        ledger = json.loads(self.history)
        ledger["events"].extend([dict(addLocal=SCENE, localId="18"),
                                 dict(rename=f.SWORD_GUID, old="game:ui/sword",
                                      new="game:ui/gear", redirect=True)])
        sword = json.loads(self.sources[f.SWORD_PATH])
        sword["key"] = "ui/gear"
        src = self.sources | {f.SCENE_PATH: encode(scene), "assets/新目录/剑.json": encode(sword)}
        del src[f.SWORD_PATH]
        graph = build_graph(src, self.meta, encode(ledger), self.catalog)
        changed = graph.edit_override(SCENE, *RIGHT, b"0.25")
        self.assertEqual(changed.resolve(SCENE, *RIGHT).runtime, 0.25)
        self.assertEqual(changed.resolve(SCENE, *LEFT).runtime, 1)
        self.assertEqual(changed.resolve(UI, *RIGHT).runtime, 1)
        self.assertEqual(changed.assets[SCENE].document.raw, src[f.SCENE_PATH].replace(b"0.5", b"0.25"))
        self.assertEqual(changed.assets[f.SWORD_GUID].document.raw, src["assets/新目录/剑.json"])

    def test_conflict_dangling_and_type_errors(self):
        for rows, code in (
            ([overlay(), overlay(0.75)], "duplicate_override"),
            ([overlay(placements=["40"])], "missing_placement"),
            ([overlay(node="99")], "missing_node"),
            ([overlay(component="111")], "missing_component"),
            ([overlay(field="removed")], "unknown_field"),
            ([overlay(value=1.01)], "field_out_of_range"),
            ([overlay(value={"key": "gear/blade"})], "invalid_field_value"),
        ):
            with self.subTest(code=code):
                scene = json.loads(self.sources[f.SCENE_PATH])
                scene["children"][1]["overrides"] = rows
                exc = self.reject(self.sources | {f.SCENE_PATH: encode(scene)}, code)
                self.assertEqual(exc.file, f.SCENE_PATH)
                self.assertEqual(exc.path[:3], ("children", 1, "overrides"))
        sword = json.loads(self.sources[f.SWORD_PATH])
        sibling = sword["children"][0]["components"].pop(0)
        sword["children"].append(dict(localId="10", components=[sibling]))
        history = json.loads(self.history)
        history["events"].append(dict(addLocal=f.SWORD_GUID, localId="10"))
        self.reject(self.sources | {f.SWORD_PATH: encode(sword)}, "wrong_component_owner",
                    history=encode(history))

    def test_alias_collision(self):
        schema = json.loads((self.root / f.TYPES_PATH).read_bytes())
        sprite = next(t for t in schema["types"] if t["name"] == "Sprite")
        sprite["fields"][0]["aliases"] = ["alpha"]
        raw = encode(schema)
        catalog = Catalog.from_bytes(raw, digest=sha256(raw).hexdigest(), version=1)
        scene = json.loads(self.sources[f.SCENE_PATH])
        scene["children"][1]["overrides"].append(overlay(field="alpha"))
        self.reject(self.sources | {f.SCENE_PATH: encode(scene)}, "duplicate_override", catalog=catalog)

    def test_cycle_missing_and_retired_slice(self):
        sword = json.loads(self.sources[f.SWORD_PATH])
        sword["children"][0]["prefab"] = {"key": "ui/card"}
        exc = self.reject(self.sources | {f.SWORD_PATH: encode(sword)}, "asset_cycle")
        self.assertEqual(exc.chain, (f.CARD_GUID, f.SWORD_GUID, f.CARD_GUID))
        for ref, code in (({"key": "gear/blade", "localId": "8"}, "missing_slice"),
                          ({"key": "not/found"}, "missing_target"),
                          ({"guid": f.DATA_GUID}, "wrong_type")):
            with self.subTest(code=code):
                sword = json.loads(self.sources[f.SWORD_PATH])
                sword["children"][0]["components"][1]["fields"]["texture"] = ref
                exc = self.reject(self.sources | {f.SWORD_PATH: encode(sword)}, code)
                self.assertEqual(exc.chain[-2:], (f.CARD_GUID, f.SWORD_GUID))
                self.assertEqual(exc.path[-1], "texture")
        meta = json.loads(self.meta[f.META_PATH])
        meta["import"]["slices"].clear()
        events = json.loads(self.history)
        events["events"].append(dict(retireLocal=f.IMAGE_GUID, localId="7"))
        self.reject(self.sources, "retired_slice", meta={f.META_PATH: encode(meta)}, history=encode(events))

    def test_vfx_dependencies(self):
        fx = json.loads(self.sources[f.FX_PATH])
        first = fx["emitters"][0]
        second = deepcopy(first)
        second["localId"] = "9007199254740993"
        fx["emitters"].append(second)
        ledger = json.loads(self.history)
        ledger["events"].append(dict(addLocal=f.FX_GUID, localId=second["localId"]))
        history = encode(ledger)
        first["dependencies"] = [second["localId"]]
        src = self.sources | {f.FX_PATH: encode(fx)}
        graph = build_graph(src, self.meta, history, self.catalog)
        self.assertEqual(graph.emitter_order[f.FX_GUID], (second["localId"], first["localId"]))
        for deps, code in ((["7"], "missing_emitter"), ([first["localId"]], "emitter_cycle"),
                           ([first["localId"]] * 2, "duplicate_dependency")):
            second["dependencies"] = deps
            self.reject(self.sources | {f.FX_PATH: encode(fx)}, code, history=history)

    def test_deep_shared_templates_without_recursive_expansion(self):
        # Two placements at each level; only resolve the requested chain.
        count = 1024
        sources = dict(self.sources)
        ledger = json.loads(self.history)
        target = f.SWORD_GUID
        for i in reversed(range(count)):
            guid = f"{i + 1:016x}"
            rows = [dict(localId=local, prefab={"guid": target}) for local in ("1", "2")]
            sources[f"assets/deep/{i}.json"] = encode(dict(schemaVersion=1, type="Prefab",
                                                          guid=guid, children=rows))
            ledger["events"].append(dict(allocate=guid, locals=["1", "2"]))
            target = guid
        graph = build_graph(sources, self.meta, encode(ledger), self.catalog)
        result = graph.resolve(target, ("2",) * count, "9", "11", "opacity")
        self.assertEqual(len(result.chain), count + 1)
        self.assertEqual(result.chain[-1], f.SWORD_GUID)
        self.assertEqual(result.runtime, 1)


if __name__ == "__main__":
    unittest.main()
