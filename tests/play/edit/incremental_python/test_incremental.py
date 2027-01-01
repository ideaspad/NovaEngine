"""PLEDIT-03. Check work actually done, cold parity and version isolation."""
from hashlib import sha256
import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[4]
sys.path[:0] = [str(ROOT / item) for item in ("tools/asset_baker", "tools/binding_generator")]
try:
    from declared_types import build_catalog
    from nova_baker import incremental, structured_graph
    from nova_baker.incremental import SourceSession
    from nova_baker.structured_graph import GraphError
    from type_catalog import Catalog
finally:
    del sys.path[:2]


SCENE, CARD, LEAF, OTHER, IMAGE, FX = (f"{i:016x}" for i in range(1, 7))
MAIN, CHILD, UNUSED = "assets/main.json", "assets/leaf.json", "assets/unused.json"
LEFT, RIGHT = (("16", "4"), "9", "11", "opacity"), (("17", "4"), "9", "11", "opacity")


def write(path, value):
    path.write_bytes(json.dumps(value, ensure_ascii=False, indent=2).encode())


def project(root):
    """Native sample metadata keeps the unit test independent of a managed SDK build."""
    (root / "assets").mkdir()
    catalog = build_catalog(native=[ROOT / "tests/library/metadata/halo.json"])
    write(root / "types.json", catalog)
    pin = sha256((root / "types.json").read_bytes()).hexdigest()
    write(root / "nova.project.json", dict(namespace="demo", assetRoots=["assets"],
          identityFiles=["assets.ids.json"], declarations=dict(version=1, path="types.json", sha256=pin),
          groups=dict(startup=["main"], onDemand=["fx"])))
    events = []

    def define(key, guid, kind, locals_, **fields):
        events.append(dict(allocate=guid, key="demo:" + key, locals=locals_))
        obj = dict(guid=guid, key=key, type=kind, **fields)
        if kind == "Texture":
            png = ROOT / "tests/authoring/fixture_project/assets_src/hero.png"
            (root / "assets/image.png").write_bytes(png.read_bytes())
            write(root / "assets/image.png.meta", obj)
        else:
            write(root / f"assets/{key}.json", dict(schemaVersion=1, **obj))

    override = dict(placements=["4"], node="9", component="11", field="opacity", value=0.25)
    define("main", SCENE, "Scene", ["16", "17"], children=[
        dict(localId="16", prefab={"key": "card"}),
        dict(localId="17", prefab={"key": "card"}, overrides=[override])])
    define("card", CARD, "Prefab", ["4"], children=[dict(localId="4", prefab={"guid": LEAF})])
    define("leaf", LEAF, "Prefab", ["9", "11"], children=[dict(localId="9", components=[
        dict(localId="11", type="Halo", fields=dict(texture={"key": "image"}, opacity=0.5))])])
    define("unused", OTHER, "Prefab", ["8"], children=[dict(localId="8", prefab={"key": "card"})])
    define("image", IMAGE, "Texture", [])
    define("fx", FX, "VFX", ["1", "2"], emitters=[
        dict(localId="1", count=2, lifetimeMs=4, capacity=8, seed=10),
        dict(localId="2", count=1, lifetimeMs=4, capacity=8, seed=4, dependencies=["1"])])
    write(root / "assets.ids.json", dict(events=events))


def rewrite(path, before, after):
    original = path.read_bytes()
    assert before in original
    path.write_bytes(original.replace(before, after))


class IncrementalTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory(prefix="Incremental REF ")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        project(self.root)
        self.session = SourceSession(self.root)
        self.before = self.session.refresh(SCENE)

    def parity(self, code, guid=SCENE):
        old, hashes = self.session.graph, self.session.inputs
        failures = []
        for session in (self.session, SourceSession(self.root)):
            with self.assertRaises(GraphError) as caught:
                session.refresh(guid)
            exc = caught.exception
            failures.append((exc.code, exc.file, exc.path, exc.offset, exc.chain))
        self.assertEqual(failures[0], failures[1])
        self.assertEqual(failures[0][0], code)
        self.assertIs(self.session.graph, old)
        self.assertIs(self.session.inputs, hashes)
        return failures[0]

    def test_count_real_io_reuse_graph_and_catalog(self):
        s = self.session
        self.assertEqual((s.stats["mode"], s.stats["readCount"], s.stats["parsedCount"],
                          s.stats["linkedCount"]), ("full", 20, 5, 5))
        old_hashes = s.inputs
        path = self.root / CHILD
        stamp = path.stat()
        rewrite(path, b"0.5", b"0.8")
        os.utime(path, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
        with (patch.object(incremental, "_read_bounded", wraps=incremental._read_bounded) as read,
              patch.object(structured_graph, "read_asset", wraps=structured_graph.read_asset) as decode,
              patch.object(structured_graph, "check_identities", side_effect=AssertionError),
              patch.object(structured_graph, "_order", side_effect=AssertionError),
              patch.object(Catalog, "from_bytes", side_effect=AssertionError)):
            after = s.refresh(SCENE)
        observed = [call.args[-1] for call in read.call_args_list]
        self.assertEqual(s.stats["readFiles"], observed)
        self.assertEqual(s.stats["readCount"], len(observed))
        self.assertEqual(s.stats["inventoryCount"], 20)
        self.assertEqual(s.stats["bytesRead"], sum((self.root / f).stat().st_size for f in observed))
        self.assertEqual(len(observed), 16)  # Two passes through pins, scene, card, leaf, PNG and sidecar.
        self.assertNotIn(UNUSED, observed)
        self.assertNotIn("assets/fx.json", observed)
        self.assertEqual(s.stats["parsedFiles"], [CHILD])
        self.assertEqual(decode.call_count, 1)
        self.assertEqual(s.stats["linkedFiles"], [])
        self.assertIs(after.identities, self.before.identities)
        self.assertIs(after.assets[OTHER], self.before.assets[OTHER])
        self.assertIs(after.dependencies, self.before.dependencies)
        self.assertAlmostEqual(after.resolve(SCENE, *LEFT).runtime, 0.8)
        self.assertEqual(after.resolve(SCENE, *RIGHT).runtime, 0.25)
        self.assertEqual(self.before.resolve(SCENE, *LEFT).runtime, 0.5)
        self.assertNotEqual(s.inputs[CHILD], old_hashes[CHILD])
        self.assertIs(s.refresh(SCENE), after)
        self.assertEqual(s.stats["parsedCount"], 0)
        s.clear_index()
        self.assertIs(s.graph, after)
        full = s.refresh(SCENE)
        self.assertEqual(s.stats["reason"], "missing_index")
        self.assertEqual(after.resolve(SCENE, *LEFT), full.resolve(SCENE, *LEFT))

    def test_edit_override_reindexes_only_changed_owner(self):
        with patch.object(structured_graph, "read_asset", wraps=structured_graph.read_asset) as decode:
            changed = self.before.edit_override(SCENE, *LEFT, b"0.875")
            revised = changed.edit_override(SCENE, *LEFT, b"0.125")
            cleared = revised.edit_override(SCENE, *LEFT, None)
        self.assertEqual(decode.call_count, 3)
        for graph, expected in ((self.before, 0.5), (changed, 0.875), (revised, 0.125), (cleared, 0.5)):
            self.assertEqual(graph.resolve(SCENE, *LEFT).runtime, expected)
            self.assertEqual(graph.resolve(SCENE, *RIGHT).runtime, 0.25)
            self.assertIs(graph.assets[OTHER], self.before.assets[OTHER])
        (self.root / MAIN).write_bytes(changed.assets[SCENE].document.raw)
        result = self.session.refresh()
        self.assertEqual(self.session.stats["linkedFiles"], [MAIN])
        self.assertEqual(result.resolve(SCENE, *LEFT), changed.resolve(SCENE, *LEFT))
        self.assertEqual(result.resolve(SCENE, *RIGHT), changed.resolve(SCENE, *RIGHT))
        self.assertNotEqual(self.before.resolve(SCENE, *RIGHT).location, result.resolve(SCENE, *RIGHT).location)

    def test_invalid_value_recovery_and_clear(self):
        rewrite(self.root / CHILD, b"0.5", b"-1")
        error = self.parity("field_out_of_range")
        self.assertEqual(error[1:3], (CHILD, ("children", 0, "components", 0, "fields", "opacity")))
        self.assertEqual(self.session.stats["parsedFiles"], [CHILD])
        self.session.clear_index()
        self.parity("field_out_of_range")
        self.assertEqual(self.session.stats["mode"], "full")
        data = json.loads((self.root / CHILD).read_bytes())
        del data["children"][0]["components"][0]["fields"]["opacity"]
        write(self.root / CHILD, data)
        value = self.session.refresh().resolve(SCENE, *LEFT)
        self.assertEqual((value.layer, value.runtime), ("default", 1))

    def test_moved_dependency_bad_edge_then_restored(self):
        (self.root / CHILD).rename(self.root / "assets/moved.json")
        scene = self.session.refresh(SCENE)
        self.assertEqual(self.session.stats["reason"], "inventory_changed")
        self.assertEqual(scene.resolve(SCENE, *LEFT).location.file, "assets/moved.json")
        self.assertEqual(self.before.resolve(SCENE, *LEFT).location.file, CHILD)
        rewrite(self.root / MAIN, b'"card"', b'"gone"')
        self.parity("missing_target")
        self.assertEqual(self.session.stats["reason"], "links_changed")
        rewrite(self.root / MAIN, b'"gone"', b'"card"')
        self.assertEqual(self.session.refresh(SCENE).resolve(SCENE, *LEFT).runtime, 0.5)

    def test_outside_closure_same_length_and_restored_write_time(self):
        path = self.root / UNUSED
        stamp = path.stat()
        rewrite(path, b'"card"', b'"gone"')
        os.utime(path, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
        self.assertEqual(self.parity("missing_target")[1], UNUSED)
        self.assertEqual(self.session.stats["reason"], "inactive_changed")

    def test_bad_override_placement_and_emitter_cycle(self):
        rewrite(self.root / MAIN, b'"4"', b'"5"')
        self.parity("missing_placement")
        rewrite(self.root / MAIN, b'"5"', b'"4"')
        path = self.root / "assets/fx.json"
        rewrite(path, b'"seed": 10', b'"seed": 15')
        fresh = self.session.refresh()
        self.assertEqual(fresh.emitter_order[FX], ("1", "2"))
        self.assertEqual(self.session.stats["parsedFiles"], ["assets/fx.json"])
        rewrite(path, b'"seed": 15', b'"seed": 15, "dependencies": ["2"]')
        self.parity("emitter_cycle", FX)

    def test_bad_history_and_catalog_are_never_cached(self):
        history = self.root / "assets.ids.json"
        rewrite(history, b'"11"', b'"31"')
        self.parity("identity_mismatch")
        rewrite(history, b'"31"', b'"11"')
        types = self.root / "types.json"
        types.write_bytes(types.read_bytes() + b" ")
        self.assertEqual(self.parity("catalog_digest_mismatch")[1:3], ("types.json", ()))

    def test_group_errors_point_into_the_project(self):
        path = self.root / "nova.project.json"
        manifest = json.loads(path.read_bytes())
        for values, code, at in ((["main", "demo:main"], "duplicate_root", ()),
                                 (["missing"], "missing_target", (0,)),
                                 (["!"], "invalid_key", (0,)),
                                 ([1.5], "invalid_key", (0,))):
            with self.subTest(values=values):
                manifest["groups"]["startup"] = values
                write(path, manifest)
                location = self.parity(code)[1:3]
                self.assertEqual(location, (path.name, ("groups", "startup", *at)))

    def test_delete_file_or_add_empty_directory(self):
        (self.root / "assets/empty").mkdir()
        self.session.refresh()
        self.assertEqual(self.session.stats["reason"], "inventory_changed")
        (self.root / UNUSED).unlink()
        self.parity("missing_asset")

    def test_intervening_save_blocks_publication(self):
        before = self.session.inputs
        rewrite(self.root / CHILD, b"0.5", b"0.8")
        decode = structured_graph.read_asset

        def save_during_validation(raw, catalog):
            result = decode(raw, catalog)
            rewrite(self.root / CHILD, b"0.8", b"0.9")
            return result

        with patch.object(structured_graph, "read_asset", side_effect=save_during_validation):
            with self.assertRaisesRegex(GraphError, "source_changed"):
                self.session.refresh(SCENE)
        self.assertIs(self.session.graph, self.before)
        self.assertIs(self.session.inputs, before)
        self.assertAlmostEqual(self.session.refresh(SCENE).resolve(SCENE, *LEFT).runtime, 0.9)


if __name__ == "__main__":
    unittest.main()
