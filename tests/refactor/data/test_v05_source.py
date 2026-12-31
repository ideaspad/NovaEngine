"""TEST-011-03 legacy oracle, exercised without the migration implementation."""
from hashlib import sha256
import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / d) for d in ("tests/refactor/data", "tools/binding_generator", "tools/asset_baker")]
try:
    from card_fixture import TYPES_SHA256
    from declared_types import build_catalog
    from nova_baker.structured_graph import build_graph
    from type_catalog import Catalog
    from v05_source import (CookError, compare_v05, read_catalog, read_v05, stage_tools,
                            write_halo_project, write_project)
finally:
    del sys.path[:3]


BLADE, MAIN, PREVIEW = "c300000000000012", "c300000000000021", "c300000000000022"
MAIN_PATH, PREVIEW_PATH = "prefabs/main.json", "prefabs/preview.json"
LEFT = {"key": "gear/blade", "localId": "7"}
RIGHT = {"guid": BLADE, "localId": "7"}
IDS = {(MAIN_PATH, "1", 0): "9007199254740993", (PREVIEW_PATH, "1", 0): "11"}


def encode(value):
    return (json.dumps(value, indent=2) + "\n").encode()


def candidates(main, preview):
    return {MAIN_PATH: encode(dict(schemaVersion=1, type="Prefab", guid=MAIN, key="unit/main", children=main)),
            PREVIEW_PATH: encode(dict(schemaVersion=1, type="Prefab", guid=PREVIEW, key="unit/preview",
                                      children=preview))}


def inventory(root):
    return {path.relative_to(root).as_posix(): path.read_bytes() for path in root.rglob("*") if path.is_file()}


class LegacyTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if path := os.environ.get("NOVA_REF_TYPES"):
            raw, digest = Path(path).read_bytes(), TYPES_SHA256
        else:
            raw = encode(build_catalog(native=[ROOT / "tests/library/metadata/halo.json"]))
            digest = sha256(raw).hexdigest()
        cls.raw = raw
        cls.catalog = Catalog.from_bytes(raw, digest=digest, version=1)

    def setUp(self):
        scratch = TemporaryDirectory(prefix="V05 source ")
        self.addCleanup(scratch.cleanup)
        self.work = Path(scratch.name)
        self.tools = stage_tools(self.work / "tools")
        self.project, self.out = self.work / "project", self.work / "out"

    def freeze(self):
        before = inventory(self.project)
        source = read_v05(self.project, tools=self.tools, out=self.out)
        self.assertEqual(source.files, before)
        self.assertEqual(inventory(self.project), before)
        return source

    def test_real_blocks_and_failed_read_then_recovery(self):
        write_project(self.project)
        with self.assertRaises(ValueError):
            read_v05(self.project, tools=self.tools, out=self.project / "inside")
        self.assertFalse((self.project / "inside").exists())
        source = self.freeze()
        self.assertEqual(source.types, {})
        self.assertEqual(source.catalog["assets"][BLADE]["slices"][0]["rect"], [0, 0, 1, 1])
        for guid in (MAIN, PREVIEW):
            row = source.catalog["assets"][guid]
            data = (self.out / (row["pack"] + ".pack")).read_bytes()
            block = data[row["offset"]:row["offset"] + row["size"]]
            self.assertEqual((len(block), block[:4], sha256(block).hexdigest()), (104, b"NBL1", row["sha256"]))
        path = self.out / "onDemand.pack"
        data = path.read_bytes()
        path.write_bytes(data[:-1] + bytes([data[-1] ^ 1]))
        with self.assertRaises(CookError) as error:
            read_catalog(self.out)
        self.assertEqual(error.exception.diagnostic["code"], "pack_invalid")
        path.write_bytes(data)
        self.assertEqual(read_catalog(self.out), source.catalog)
        self.assertEqual(inventory(self.project), source.files)

    def test_retired_field_diagnostic_and_repair(self):
        write_halo_project(self.project)
        path = self.project / PREVIEW_PATH
        saved = path.read_bytes()
        document = json.loads(saved)
        document["nodes"][0]["components"][0]["fields"]["4"] = 1
        path.write_bytes(encode(document))
        invalid = inventory(self.project)
        with self.assertRaises(CookError) as error:
            read_v05(self.project, tools=self.tools, out=self.out)
        issue = error.exception.diagnostic
        self.assertEqual((issue["code"], issue["path"], issue["field"], issue["stableFieldId"]),
                         ("invalid_field", PREVIEW_PATH, "nodes[0].components[0].fields.4", "4"))
        self.assertEqual(inventory(self.project), invalid)
        self.assertFalse(self.out.exists())
        path.write_bytes(saved)
        old = self.freeze()
        self.assertEqual(old.types["a001002003004005"]["fields"][1]["default"], 1.0)
        slots = old.catalog["assets"][PREVIEW]["nodes"][0]["components"][1]["fields"]
        self.assertEqual(slots[1]["bits"], 0x3e800000)

    def test_independent_halo_values_and_registration(self):
        write_halo_project(self.project)
        old = self.freeze()
        events = json.loads(old.history)["events"]
        events.extend([dict(addLocal=MAIN, localId="9007199254740993"), dict(addLocal=PREVIEW, localId="11")])
        history = encode({"events": events})

        def evaluate(main, preview, ids=IDS, catalog=self.catalog):
            left = dict(localId="9007199254740993", type="Halo", fields=dict(texture=LEFT, **main))
            right = dict(localId="11", type="Halo", fields=dict(texture=RIGHT, opacity=preview))
            sources = candidates([dict(localId="1", image=LEFT, components=[left])],
                                 [dict(localId="1", image=RIGHT, components=[right])])
            graph = build_graph(sources, old.metadata, history, catalog)
            return compare_v05(old, graph, history, ids)

        with self.assertRaisesRegex(ValueError, "components"):
            evaluate({}, 0.25, {})
        with self.assertRaisesRegex(ValueError, "components"):
            evaluate({"opacity": 1}, 0.25)  # Equal runtime value, different omission.
        with self.assertRaisesRegex(ValueError, "fields.2"):
            evaluate({}, 0.250000001)  # Different decimals that round to the same float32.
        changed = json.loads(self.raw)
        halo = next(t for t in changed["types"] if t["name"] == "Halo")
        next(f for f in halo["fields"] if f["stableId"] == "2")["defaultText"] = "0.999999999"
        raw = encode(changed)
        with self.assertRaisesRegex(ValueError, "fields.2"):
            evaluate({}, 0.25, catalog=Catalog.from_bytes(raw, digest=sha256(raw).hexdigest(), version=1))
        self.assertEqual(evaluate({}, 0.25), dict(assets=3, edges=4, defaults=1, instances={MAIN: 1, PREVIEW: 1},
                                                  nodes={MAIN: 1, PREVIEW: 1}))

    def test_repeated_placement_keeps_its_own_image_and_ordered_history(self):
        write_project(self.project)
        path = self.project / MAIN_PATH
        main = json.loads(path.read_bytes())
        placement = {"key": "unit/preview"}
        first, second = dict(localId="1", prefab=placement), dict(localId="2", prefab=placement, image=LEFT)
        path.write_bytes(encode(main | {"nodes": [first, second]}))
        ledger = self.project / "assets.ids.json"
        events = json.loads(ledger.read_bytes())["events"]
        meta = self.project / "art/blade.png.meta"
        meta.write_bytes(encode(json.loads(meta.read_bytes()) | {"key": "gear/sword"}))
        events.extend([dict(rename=BLADE, old="game:gear/blade", new="game:gear/sword", redirect=True),
                       dict(addLocal=MAIN, localId="2"), dict(addLocal=BLADE, localId="8"),
                       dict(retireLocal=BLADE, localId="8")])
        ledger.write_bytes(encode({"events": events}))
        old = self.freeze()
        self.assertEqual(old.catalog["assets"][BLADE]["aliases"], ["game:gear/blade"])

        def evaluate(children, history=old.history):
            sources = candidates(children, [dict(localId="1", image=RIGHT)])
            graph = build_graph(sources, old.metadata, history, self.catalog)
            return compare_v05(old, graph, history, {})

        with self.assertRaisesRegex(ValueError, "identity history"):
            evaluate([first, second], encode({"events": events[:-2]}))
        with self.assertRaisesRegex(ValueError, MAIN_PATH):
            evaluate([second, first])
        with self.assertRaisesRegex(ValueError, "dependencies"):
            evaluate([first, dict(localId="2", prefab=placement)])
        with self.assertRaisesRegex(ValueError, "image"):
            evaluate([dict(first, image=LEFT), dict(localId="2", prefab=placement)])
        report = evaluate([first, second])
        self.assertEqual((report["instances"][MAIN], report["nodes"][MAIN], report["edges"]), (3, 4, 4))


if __name__ == "__main__":
    unittest.main()
