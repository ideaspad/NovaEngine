"""Verify the cold project inputs shared by RFDATA-02 and RFLOAD."""

import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest

import card_fixture as fixture

sys.path[:0] = [str(fixture.ROOT / "tools/asset_baker"), str(fixture.ROOT / "tools/binding_generator")]
try:
    from nova_baker.structured_asset import read_asset, save_value
    from type_catalog import Catalog
finally:
    del sys.path[:2]


class FixtureTests(unittest.TestCase):
    def test_bad_catalog_creates_nothing(self):
        with TemporaryDirectory() as work:
            path = Path(work) / "types.json"
            path.write_bytes(b"{}")
            with self.assertRaisesRegex(ValueError, "RFTYPE-03"):
                fixture.make_project(Path(work) / "project", path)
            self.assertFalse((Path(work) / "project").exists())


@unittest.skipUnless(os.environ.get("NOVA_REF_TYPES"), "requires RFTYPE-03 full/types.json")
class FullProjectTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory(prefix="nova-card-fixture-")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name) / "未打包工程"
        self.types = Path(os.environ["NOVA_REF_TYPES"])
        fixture.make_project(self.root, self.types)
        project = json.loads((self.root / fixture.PROJECT_PATH).read_bytes())
        decl = project["declarations"]
        self.catalog = Catalog.from_bytes((self.root / decl["path"]).read_bytes(),
                                          digest=decl["sha256"], version=decl["version"])

    def test_sources_match_allocations_and_defaults(self):
        sources, metadata, history = fixture.snapshots(self.root)
        assets = [read_asset(raw, self.catalog) for raw in sources.values()]
        by_guid = {a.at(("guid",)): a for a in assets}
        self.assertEqual(len(by_guid), 6)
        meta = json.loads(metadata[fixture.META_PATH])
        self.assertEqual(meta["import"]["slices"][0]["localId"], "7")
        allocated = {a.at(("guid",)): ("game:" + a.at(("key",)), list(a.entries)) for a in assets}
        allocated[meta["guid"]] = ("game:gear/blade", ["7"])
        events = json.loads(history)["events"]
        self.assertEqual(len(events), len(allocated))
        self.assertEqual({e["allocate"]: (e["key"], e["locals"]) for e in events}, allocated)
        scene, ui = by_guid[fixture.SCENE_GUID], by_guid[fixture.UI_GUID]
        for root in (ui, scene):
            self.assertEqual(list(root.entries), ["16", "17"])
            self.assertEqual([c["prefab"] for c in root.at(("children",))], [{"key": "ui/card"}] * 2)
        self.assertNotIn("overrides", ui.at(("children", 1)))
        self.assertEqual(scene.at(("children", 1, "overrides")), [
            dict(placements=["4"], node="9", component="11", field="opacity", value=0.5)])
        self.assertEqual(by_guid[fixture.CARD_GUID].at(("children", 0, "prefab")), {"key": "ui/sword"})
        sword = by_guid[fixture.SWORD_GUID]
        self.assertEqual(sword.entries["11"].parent, "9")
        self.assertFalse(sword.fields["11"]["2"].supplied)
        self.assertEqual(sword.fields["11"]["2"].value, 1)
        self.assertEqual(sword.fields["12"]["1"].value, {"key": "gear/blade", "localId": "7"})
        self.assertEqual(by_guid[fixture.FX_GUID].at(("emitters", 0, "count")), 12)
        fields = by_guid[fixture.DATA_GUID].fields[None]
        self.assertEqual((fields["1"].value, fields["2"].value, fields["2"].supplied), (150, 5, False))

    def test_cold_width_edit_and_source_move(self):
        sources, meta, history = fixture.snapshots(self.root)
        expected = {*sources, *meta, fixture.IMAGE_PATH, fixture.HISTORY_PATH,
                    fixture.TYPES_PATH, fixture.PROJECT_PATH}
        self.assertEqual({p.relative_to(self.root).as_posix() for p in self.root.rglob("*")
                          if p.is_file()}, expected)
        path = self.root / fixture.UI_PATH
        ui = json.loads(sources[fixture.UI_PATH])
        self.assertEqual([c["text"] for c in ui["children"]], ["左卡", "右卡"])
        self.assertEqual(ui["children"][1]["layout"], dict(x=660, y=238, width=80, height=64))
        save_value(path, sources[fixture.UI_PATH], self.catalog, "17", ("layout", "width"), b"120")
        with self.assertRaises(FileExistsError):
            fixture.make_project(self.root, self.types)
        sources[fixture.UI_PATH] = sources[fixture.UI_PATH].replace(b'"width": 80', b'"width": 120')
        self.assertEqual(fixture.snapshots(self.root), (sources, meta, history))
        moved = "assets/嵌套/武器.json"
        (self.root / moved).parent.mkdir()
        (self.root / fixture.SWORD_PATH).rename(self.root / moved)
        sources[moved] = sources.pop(fixture.SWORD_PATH)
        self.assertEqual(fixture.snapshots(self.root), (sources, meta, history))

    def test_orphaned_texture_or_sidecar(self):
        expected = fixture.snapshots(self.root)
        for name in (fixture.IMAGE_PATH, fixture.META_PATH):
            with self.subTest(path=name):
                path = self.root / name
                saved = self.root / "isolated"
                path.rename(saved)
                with self.assertRaises(FileNotFoundError):
                    fixture.snapshots(self.root)
                saved.rename(path)
                self.assertEqual(fixture.snapshots(self.root), expected)


if __name__ == "__main__":
    unittest.main()
