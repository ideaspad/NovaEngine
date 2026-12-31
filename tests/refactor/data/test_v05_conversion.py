"""RFDATA-03 inclusive V05 -> independent REF project conversion tests."""
from hashlib import sha256
import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / "tools/asset_baker"), str(ROOT / "tools/binding_generator"),
                str(Path(__file__).resolve().parent)]
try:
    import v05_source as old_api
    from card_fixture import TYPES_SHA256
    from type_catalog import Catalog
    from nova_baker.v05_conversion import ConversionError, convert_v05
    from nova_baker.structured_graph import build_graph
finally:
    del sys.path[:3]


MAIN, PREVIEW = "prefabs/main.json", "prefabs/preview.json"
IDS = {(p, "1", 0): "11" for p in (MAIN, PREVIEW)}
TYPES = os.environ.get("NOVA_REF_TYPES")


def encoded(obj):
    return (json.dumps(obj, indent=2) + "\n").encode()


def pinned(raw):
    return Catalog.from_bytes(raw, digest=TYPES_SHA256, version=1)


def readback(old, destination, catalog):
    def read(names):
        return {name: (destination / name).read_bytes() for name in names}

    return build_graph(read(old.sources), read(old.metadata), (destination / "assets.ids.json").read_bytes(),
                       catalog, old.namespace)


def snapshot(root):
    return {p.relative_to(root).as_posix(): p.read_bytes() for p in root.rglob("*") if p.is_file()}


def missing_number(raw):
    types = json.loads(raw)
    halo = next(t for t in types["types"] if t["name"] == "Halo")
    next(field for field in halo["fields"] if field["name"] == "texture")["stableId"] = "77"
    changed = encoded(types)
    return changed, Catalog.from_bytes(changed, digest=sha256(changed).hexdigest(), version=1)


def exercise(work):
    """Retain source, NBL1, mismatched catalog, rejection, retry and old-readback evidence."""
    work.mkdir(parents=True)
    tools = old_api.stage_tools(work / "tools")
    raw = Path(TYPES).read_bytes()
    selected = pinned(raw)
    report = {}
    for label, create, ids in (("base", old_api.write_project, {}),
                                ("halo", old_api.write_halo_project, IDS)):
        batch = work / label
        source = create(batch / "project")
        original = snapshot(source)
        old = old_api.read_v05(source, tools=tools, out=batch / "nbl1")
        target = batch / "converted"
        if ids:
            invalid, changed = missing_number(raw)
            (batch / "mismatch.json").write_bytes(invalid)
            try:
                convert_v05(old, target, catalog=changed, catalog_bytes=invalid,
                            component_ids=ids, compare=old_api.compare_v05)
            except ConversionError as exc:
                if exc.code != "unmapped_field" or exc.path[-1] != "1" or target.exists():
                    raise
                report["failure"] = vars(exc)
            else:
                raise AssertionError("missing stable field was silently accepted")
        result = convert_v05(old, target, catalog=selected, catalog_bytes=raw, component_ids=ids,
                             compare=old_api.compare_v05)
        replay = old_api.read_v05(source, tools=tools, out=batch / "replayed")
        if snapshot(source) != original or snapshot(batch / "nbl1") != snapshot(batch / "replayed"):
            raise AssertionError("old project or NBL1 changed")
        compared = old_api.compare_v05(replay, readback(old, target, selected),
                                       (target / "assets.ids.json").read_bytes(), ids)
        if compared != result.report:
            raise AssertionError("comparison changed after publication")
        report[label] = compared
    (work / "summary.json").write_bytes(encoded(report))
    (work / "files.json").write_bytes(encoded({k: sha256(v).hexdigest() for k, v in snapshot(work).items()}))
    return report


@unittest.skipUnless(TYPES, "requires RFTYPE-03 full/types.json")
class ConversionTests(unittest.TestCase):
    def setUp(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.target = self.root / "新项目"
        self.raw = Path(TYPES).read_bytes()
        self.catalog = pinned(self.raw)
        self.tools = old_api.stage_tools(self.root / "tools")
        self.project = old_api.write_halo_project(self.root / "旧项目")

    def freeze(self):
        self.old = old_api.read_v05(self.project, tools=self.tools, out=self.root / "nbl1")

    def migrate(self, **kwargs):
        defaults = dict(catalog=self.catalog, catalog_bytes=self.raw, compare=old_api.compare_v05,
                        component_ids=IDS)
        return convert_v05(self.old, self.target, **(defaults | kwargs))

    def test_original_and_declared_assemblies(self):
        report = exercise(self.root / "dual")
        for case in ("base", "halo"):
            self.assertEqual(report[case]["assets"], 3)
            self.assertEqual(list(report[case]["instances"].values()), [1, 1])
            self.assertEqual(list(report[case]["nodes"].values()), [1, 1])
        self.assertEqual(report["halo"]["defaults"], 1)
        self.assertEqual(report["failure"]["path"], ("nodes", 0, "components", 0, "fields", "1"))
        self.assertGreater(report["failure"]["offset"], 0)
        before = self.root / "dual/base/project/assets.ids.json"
        after = self.root / "dual/base/converted/assets.ids.json"
        self.assertEqual(before.read_bytes(), after.read_bytes())

    def test_raw_lexeme_identity_and_copied_sources(self):
        preview = self.project / PREVIEW
        preview.write_bytes(preview.read_bytes().replace(b"0.25", b"2.50000000000000001e-1"))
        self.freeze()
        result = self.migrate()
        files = snapshot(self.target)
        self.assertEqual(files.keys(), self.old.files.keys() | {"types.json"})
        self.assertIn(b'"opacity": 2.50000000000000001e-1', files[PREVIEW])
        self.assertNotIn(b'"opacity"', files[MAIN])
        self.assertNotIn(b'"typeGuid"', files[MAIN])
        self.assertEqual(files["art/blade.png"], self.old.files["art/blade.png"])
        self.assertEqual(files["src/game.cpp"], self.old.files["src/game.cpp"])
        self.assertEqual(files["types.json"], self.raw)
        self.assertEqual(json.loads(files["nova.project.json"])["declarations"]["sha256"], TYPES_SHA256)
        additions = json.loads(result.history)["events"]
        self.assertEqual(additions[:-2], json.loads(self.old.history)["events"])
        self.assertEqual([item["localId"] for item in additions[-2:]], ["11", "11"])
        root = json.loads(files[MAIN])["guid"]
        self.assertEqual(result.graph.resolve(root, (), "1", "11", "opacity").layer, "default")
        self.assertEqual(result.graph.resolve(root, (), "1", "11", "texture").value["localId"], "7")
        self.assertEqual(result.graph.assets[root].document.value["children"][0]["image"]["key"], "gear/blade")
        self.assertEqual(snapshot(self.project), self.old.files)


    def test_component_address_must_be_explicit_and_exhaustive(self):
        self.freeze()
        for supplied, code in (({}, "missing_component_id"),
                               (IDS | {(MAIN, "1", 1): "12"}, "unused_component_id"),
                               ({(MAIN, "1", False): "11"}, "invalid_component_address")):
            with self.subTest(code=code), self.assertRaises(ConversionError) as failure:
                self.migrate(component_ids=supplied)
            self.assertEqual(failure.exception.code, code)
            self.assertFalse(self.target.exists())
        for invalid in ("1", "0", "012", 11):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                self.migrate(component_ids=IDS | {(MAIN, "1", 0): invalid})
            self.assertFalse(self.target.exists())
        self.migrate()

    def test_repeated_placement_keeps_order_and_explicit_default(self):
        main = self.project / MAIN
        prefab = json.loads(main.read_bytes())
        placement = {"key": "unit/preview"}
        prefab["nodes"][0].update(prefab=placement)
        prefab["nodes"][0]["components"][0]["fields"]["2"] = 1
        prefab["nodes"].insert(0, dict(localId="2", prefab=placement))
        main.write_bytes(encoded(prefab))
        ledger = self.project / "assets.ids.json"
        history = json.loads(ledger.read_bytes())
        history["events"].append(dict(addLocal=prefab["guid"], localId="2"))
        ledger.write_bytes(encoded(history))
        self.freeze()
        ids = IDS | {(MAIN, "1", 0): "9007199254740993"}
        result = self.migrate(component_ids=ids)
        nodes = json.loads((self.target / MAIN).read_bytes())["children"]
        self.assertEqual([node["localId"] for node in nodes], ["2", "1"])
        self.assertEqual(nodes[1]["components"][0]["fields"]["opacity"], 1)
        self.assertEqual(result.report["defaults"], 0)
        self.assertEqual(result.report["instances"][prefab["guid"]], 3)
        self.assertEqual(result.report["nodes"][prefab["guid"]], 4)

    def test_no_overwrite_no_in_place(self):
        self.freeze()
        self.target = self.project / "converted"
        with self.assertRaisesRegex(ConversionError, "invalid_destination"):
            self.migrate()
        self.target = self.project
        with self.assertRaises(FileExistsError):
            self.migrate()
        self.assertEqual(snapshot(self.project), self.old.files)

    def test_stale_input_before_and_during_compare(self):
        self.freeze()
        path = self.project / MAIN
        original = path.read_bytes()

        def modify(*args):
            path.write_bytes(original + b" ")
            return old_api.compare_v05(*args)

        with self.assertRaisesRegex(ConversionError, "stale_source"):
            self.migrate(compare=modify)
        with self.assertRaisesRegex(ConversionError, "stale_source"):
            self.migrate()
        self.assertFalse(self.target.exists())
        self.assertEqual(path.read_bytes(), original + b" ")
        path.write_bytes(original)
        self.migrate()

    def test_readback_rejected_publish_failed_and_retry(self):
        self.freeze()
        with self.assertRaisesRegex(ConversionError, "catalog_digest_mismatch"):
            self.migrate(catalog_bytes=self.raw + b" ")
        with self.assertRaisesRegex(ConversionError, "comparison_failed"):
            self.migrate(compare=lambda *_: {})
        with patch("nova_baker.v05_conversion.os.rename", side_effect=PermissionError):
            with self.assertRaises(PermissionError):
                self.migrate()
        self.assertFalse(self.target.exists())
        self.assertEqual(list(self.root.glob(".convert-*")), [])
        self.assertEqual(snapshot(self.project), self.old.files)
        self.migrate()

    def test_provider_default_and_field_signature_mismatch(self):
        self.freeze()
        for change, code in (({"defaultText": "0"}, "default_mismatch"),
                             ({"unit": "seconds"}, "field_signature_mismatch"),
                             ({"provider": "Other"}, "provider_mismatch")):
            types = json.loads(self.raw)
            halo = next(t for t in types["types"] if t["name"] == "Halo")
            target = halo if "provider" in change else next(f for f in halo["fields"] if f["name"] == "opacity")
            target.update(change)
            raw = encoded(types)
            catalog = Catalog.from_bytes(raw, digest=sha256(raw).hexdigest(), version=1)
            with self.subTest(code=code), self.assertRaisesRegex(ConversionError, code):
                self.migrate(catalog=catalog, catalog_bytes=raw)
            self.assertFalse(self.target.exists())


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--out":
        out = Path(sys.argv[2]).resolve()
        if out.is_relative_to(ROOT) or not TYPES:
            raise SystemExit("Set NOVA_REF_TYPES and choose a fresh output directory outside the checkout")
        print(json.dumps(exercise(out), sort_keys=True))
    else:
        unittest.main()
