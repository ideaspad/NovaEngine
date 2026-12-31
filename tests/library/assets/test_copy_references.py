"""LBASSET-02. Resolve and copy direct field sites in the V05 project."""
import tempfile
import unittest
from pathlib import Path

from test_source_index import (BLADE, HISTORY, KEY, MAIN, META, PREVIEW, CookError,
                               create_sample, scan_project, snapshot, write)
from nova_baker.source_edits import commit_copy, plan_copy, referrers


UNIT = {"guid": "c300000000000034", "key": "other:main", "path": "prefabs/copy/main.json"}
SWORD = {"guid": "c300000000000035", "key": "other:gear/blade", "path": "art/copy/blade.png"}
CHILD = {"guid": "c300000000000036", "key": "other:unit/preview", "path": "prefabs/copy/preview.json"}
FIELD = "nodes[0].components[0].fields.1"


class CopyReferences(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.files = create_sample(self.root)
        self.main = self.files[MAIN]["guid"]
        self.child = self.files[PREVIEW]["guid"]
        self.node = self.files[MAIN]["nodes"][0]
        self.texture = {"key": "gear/blade", "localId": "7"}
        self.node.update(prefab={"key": "unit/preview"}, components=[
            {"typeGuid": "a001002003004005", "fields": {"1": self.texture, "2": 0.25}}])

    def copy(self, copies):
        write(self.root, MAIN, self.files[MAIN])
        before = snapshot(self.root)
        plan = plan_copy(self.root, copies)
        self.assertEqual(snapshot(self.root), before)
        index = commit_copy(self.root, plan)
        for path in before.keys() - {HISTORY}:
            self.assertEqual(index.inputs[path], before[path])
        self.assertEqual(scan_project(self.root).references, index.references)
        return index

    def test_redirects_and_nested_group_copy(self):
        for guid, old, new, path in ((BLADE, KEY, "game:sword", META),
                                     (self.child, "game:unit/preview", "game:thumbnail", PREVIEW)):
            self.files[HISTORY]["events"].append(
                {"rename": guid, "old": old, "new": new, "redirect": True})
            write(self.root, path, dict(self.files[path], key=new))
        write(self.root, HISTORY, self.files[HISTORY])
        index = self.copy({self.main: UNIT, BLADE: SWORD, self.child: CHILD})
        self.assertEqual({(r.source, r.field) for r in referrers(index, SWORD["guid"], "7")}, {
            (UNIT["guid"], "nodes[0].image"), (UNIT["guid"], FIELD), (CHILD["guid"], "nodes[0].image")})
        self.assertEqual([(r.source, r.field, r.local_id) for r in referrers(index, CHILD["guid"])],
                         [(UNIT["guid"], "nodes[0].prefab", None)])
        self.assertEqual({r.source for r in referrers(index, BLADE)}, {self.main, self.child})
        self.assertEqual({r.source for r in referrers(index, self.child)}, {self.main})

    def test_external_keys_survive_namespace_change_and_new_shadow_names(self):
        # Same spelling in the destination namespace must not capture an external reference.
        self.copy({BLADE: SWORD, self.child: CHILD})
        index = self.copy({self.main: UNIT})
        node = index.assets[UNIT["guid"]].metadata["nodes"][0]
        self.assertEqual(node["components"][0]["fields"]["1"]["key"], KEY)
        self.assertEqual(node["prefab"], {"key": "game:unit/preview"})
        self.assertEqual({r.target for r in index.references if r.source == UNIT["guid"]}, {self.child, BLADE})

    def test_whole_zero_large_local_and_exact_decimals(self):
        self.node["prefab"] = {"guid": self.child}
        self.node["components"][0]["fields"]["1"] = {"guid": BLADE}
        for i, local in enumerate(("0", "18446744073709551615"), 2):
            self.files[HISTORY]["events"].extend([
                {"addLocal": BLADE, "localId": local}, {"addLocal": self.main, "localId": str(i)}])
            self.files[META]["import"]["slices"].append({"localId": local})
            self.files[MAIN]["nodes"].append({"localId": str(i), "components": [
                {"typeGuid": "a001002003004005", "fields": {"1": {"guid": BLADE, "localId": local}}}]})
        for path in (HISTORY, META, MAIN):
            write(self.root, path, self.files[path])
        path = self.root / MAIN
        token = b"0.500000029802322387695312500001"
        path.write_bytes(path.read_bytes().replace(b"0.25", token))
        index = commit_copy(self.root, plan_copy(self.root, {self.main: UNIT, BLADE: SWORD}))
        self.assertIn(token, index.assets[UNIT["guid"]].declaration)
        self.assertEqual([r.local_id for r in referrers(index, SWORD["guid"])],
                         ["7", None, "0", "18446744073709551615"])
        self.assertEqual(len(referrers(index, SWORD["guid"], "0")), 1)
        self.assertEqual(index.assets[UNIT["guid"]].metadata["nodes"][0]["prefab"], {"guid": self.child})

    def test_copy_rejects_broken_references_without_publishing(self):
        self.texture["localId"] = "8"
        self.node["prefab"] = {"guid": BLADE}
        write(self.root, MAIN, self.files[MAIN])
        before = snapshot(self.root)
        with self.assertRaises(CookError) as caught:
            plan_copy(self.root, {self.main: UNIT, BLADE: SWORD})
        self.assertEqual([(e["field"], e["reason"]) for e in caught.exception.diagnostic["errors"]],
                         [("nodes[0].prefab", "wrong_type"), (FIELD, "missing_slice")])
        self.assertEqual(snapshot(self.root), before)
        self.texture["localId"] = "7"
        self.node["prefab"] = {"guid": self.child}
        self.copy({self.main: UNIT, BLADE: SWORD})


if __name__ == "__main__":
    unittest.main()
