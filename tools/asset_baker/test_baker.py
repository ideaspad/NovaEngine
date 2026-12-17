import json
import os
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch

from fixtures.demo import base, image, populate, update
from nova_baker.cook import cook, tree_hash
from nova_baker.prefab import decode, resolve
from nova_baker.registry import MAX_ASSETS, TARGETS, Asset, CookError, canonical, guid, move, plan, register, scan

OUTPUT = Path(os.environ.get("NOVA_COOK_TEST_ROOT", "C:/AA/.temp/NovaEngine/TASK-005-07/cook-20261215"))
DEFAULT = "web_webgl2"


def ids(*numbers):
    return {guid(str(n)) for n in numbers}


class BakerTests(unittest.TestCase):
    def setUp(self):
        OUTPUT.mkdir(parents=True, exist_ok=True)
        temp = tempfile.TemporaryDirectory(dir=OUTPUT)
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.source = self.root / "src"
        self.out = self.root / "out"
        self.cache = self.root / "cache"
        populate(self.source)

    def build(self, profile=DEFAULT, **options):
        return cook(self.source, self.out, self.cache, profile, **options)

    def read(self, report, n):
        return (self.out / "versions" / report.manifest["tree"] / (guid(str(n)) + ".bin")).read_bytes()

    def write(self, name, value):
        (self.source / name).write_bytes(canonical(value))

    def change_meta(self, name, **values):
        file = name + ".meta"
        self.write(file, json.loads((self.source / file).read_bytes()) | values)

    def error(self, code):
        with self.assertRaises(CookError) as failure:
            self.build()
        self.assertEqual(failure.exception.diagnostic["code"], code)
        return failure.exception.diagnostic

    def test_deep_chain_and_cycle_at_limit(self):
        assets = {i: Asset(i, str(i), "Scene", b"{}", (i + 1,) if i < MAX_ASSETS else (), {})
                  for i in range(1, MAX_ASSETS + 1)}
        self.assertEqual(plan(assets), list(range(MAX_ASSETS, 0, -1)))
        assets[MAX_ASSETS] = Asset(MAX_ASSETS, "tail", "Scene", b"{}", (MAX_ASSETS - 1,), {})
        with self.assertRaises(CookError) as failure:
            plan(assets)
        self.assertEqual(failure.exception.diagnostic["guids"], [MAX_ASSETS - 1, MAX_ASSETS, MAX_ASSETS - 1])

    def test_budget_failures_preserve_last_publication(self):
        report = self.build()
        before = tree_hash(self.out)
        for key, value, code in (
                ("registry.MAX_ASSETS", 7, "asset_limit"),
                ("registry.MAX_METADATA_BYTES", 1, "metadata_budget"),
                ("registry.MAX_SOURCE_BYTES", 1, "source_budget"),
                ("cook.MAX_ARTIFACT_BYTES", sum(a["size"] for a in report.manifest["assets"]) - 1, "artifact_budget"),
                ("cook.MAX_MANIFEST_BYTES", len(canonical(report.manifest)), "manifest_budget")):
            with self.subTest(key=key), patch("nova_baker." + key, value):
                self.error(code)
                self.assertEqual(tree_hash(self.out), before)
        self.assertEqual(len(self.build().hits), 8)

    def test_rename_preserves_downstream(self):
        previous = self.build()
        self.assertEqual(move(self.source, "hero.png", "art/player.png"), guid("1"))
        self.assertEqual(register(self.source, "art/player.png", "Texture"), guid("1"))
        self.assertEqual(scan(self.source)[guid("1")].name, "art/player.png")
        new = self.build()
        self.assertEqual(new.manifest, previous.manifest)
        self.assertEqual(len(new.hits), 8)

    def test_auto_register_and_move_guards(self):
        (self.source / "test.png").write_bytes(image([1, 2, 3, 4]))
        key = register(self.source, "test.png", "Texture")
        self.assertEqual(key, register(self.source, "test.png", "Texture"))
        for dest in ("star.png", "../outside.png"):
            with self.assertRaises(CookError):
                move(self.source, "test.png", dest)
        self.assertIn(key, scan(self.source))

    def test_reuse_old_path_after_move(self):
        path = self.source / "other.png"
        path.write_bytes(image([10, 20, 30, 40]))
        original = register(self.source, path.name, "Texture")
        self.assertEqual(move(self.source, path.name, "moved.png"), original)
        path.write_bytes(image([50, 60, 70, 80]))
        replacement = register(self.source, path.name, "Texture")
        self.assertNotEqual(original, replacement)
        self.assertEqual(scan(self.source)[original].name, "moved.png")

    def test_duplicate_paths(self):
        self.change_meta("star.png", guid="0x01")
        self.assertEqual(self.error("duplicate_guid")["paths"], ["hero.png", "star.png"])

    def test_missing_dependency_cannot_hit_cache(self):
        self.build()
        before = tree_hash(self.out)
        (self.source / "hero.png.meta").unlink()
        diag = self.error("missing_dependency")
        self.assertEqual(diag["guid"], guid("1"))
        self.assertIn("chain", diag)
        self.assertEqual(diag["guids"][-1], guid("1"))
        self.assertEqual(tree_hash(self.out), before)

    def test_incremental_and_cache_factors(self):
        cold = self.build()
        self.assertEqual(len(cold.rebuilt), 8)
        self.assertEqual(len(self.build().hits), 8)
        self.assertEqual(len(self.build(version="next").rebuilt), 8)
        self.assertTrue(all(len(self.build(target).rebuilt) == 8 for target in list(TARGETS)[1:]))
        with self.assertRaises(CookError) as retired:
            self.build("windows_vulkan")
        self.assertEqual(retired.exception.diagnostic["code"], "bad_target")
        self.change_meta("sprites.atlas", **{"import": {"premultiply": False, "maxSize": 8}})
        changed = self.build()
        self.assertEqual(set(changed.rebuilt), ids(3, 4, 5, 6, 8))
        self.assertEqual(struct.unpack_from("<I", self.read(changed, 3), 8)[0], 0)
        self.change_meta("sprites.atlas", dependencies=["1", "2"], **{"import": {"maxSize": 8, "premultiply": False}})
        self.assertEqual(self.build().manifest, changed.manifest)

    def test_leaf_rebuilds_only_closure(self):
        self.build()
        (self.source / "hero.png").write_bytes(image([1, 2, 3, 4]))
        changed = self.build()
        self.assertEqual(set(changed.rebuilt), ids(1, 3, 4, 5, 6, 8))
        self.assertEqual(set(changed.hits), ids(2, 7))

    def test_corrupt_cache_entry_rebuilt(self):
        old = self.build()
        key = old.manifest["assets"][0]["key"]
        (self.cache / (key + ".cache")).write_bytes(b"x"*128)
        new = self.build()
        self.assertEqual(new.rebuilt, (guid("1"),))
        self.assertEqual(new.manifest, old.manifest)

    def test_exact_cycle(self):
        self.build()
        self.change_meta("sprites.atlas", dependencies=["4"])
        self.change_meta("paint.material", dependencies=["5"])
        self.assertEqual(self.error("dependency_cycle")["chain"],
                         "sprites.atlas -> paint.material -> hero.prefab -> sprites.atlas")

    def test_pixels_padding_and_formats(self):
        update(self.source)
        for profile, fmt in TARGETS.items():
            result = self.build(profile)
            atlas = self.read(result, 3)
            self.assertEqual(struct.unpack_from("<4sHHII", atlas), (b"NAT1", 7, 4, 1, 2))
            self.assertEqual(struct.unpack_from("<QHHHH", atlas, 16), (1, 1, 1, 2, 2))
            self.assertEqual(struct.unpack_from("<QHHHH", atlas, 32), (2, 5, 1, 1, 2))
            self.assertEqual(atlas[48+32:48+36], bytes([100, 50, 25, 128]))
            self.assertEqual(atlas[48:48+28], bytes(28))
            self.assertEqual(atlas[48+40:48+48], bytes(8))
            self.assertEqual([row["format"] for row in result.manifest["assets"] if row["type"] == "Atlas"], [fmt])

    def test_crop_and_multi_shelf(self):
        self.write("sprites.atlas", {"maxSize": 6, "crops": {"1": [0, 0, 2, 1], "2": [0, 1, 1, 1]}})
        packed = self.read(self.build(), 3)
        self.assertEqual(struct.unpack_from("<HH", packed, 4), (4, 6))
        self.assertEqual(struct.unpack_from("<QHHHH", packed, 32), (2, 1, 4, 1, 1))

    def test_invalid_tile_diagnostics(self):
        self.write("sprites.atlas", {"maxSize": 3})
        self.error("oversized_tile")
        self.write("sprites.atlas", {"maxSize": 4})
        self.error("atlas_full")
        for rect in ([0, 0, 3, 1], [-1, 0, 1, 1], [0, 0, 0, 2]):
            self.write("sprites.atlas", {"crops": {"1": rect}})
            self.error("crop_bounds")
        (self.source / "hero.png").write_bytes(image([1, 2, 3, 4])[:-2])
        self.error("invalid_png_chunk")

    def test_rebase_and_removed_field(self):
        self.build()
        target = base(2)
        self.write("hero.prefab", target)
        rebased = self.build()
        self.assertEqual(set(rebased.rebuilt), ids(5, 6, 8))
        resolved = decode(self.read(rebased, 6))
        self.assertEqual(resolved["fields"], target["fields"] | {"101": 42})
        self.assertEqual(resolved["overrides"], {"101": 42})
        before = tree_hash(self.out)
        del target["fields"]["101"]
        self.write("hero.prefab", target)
        problem = self.error("prefab_conflict")
        self.assertEqual(problem["conflicts"], [{"reason": "removed", "stableFieldId": "101"}])
        self.assertEqual(problem["path"], "runner.prefab")
        self.assertEqual(tree_hash(self.out), before)

    def test_field_type_conflict(self):
        with self.assertRaises(CookError) as failed:
            resolve(base(1), {"101": False, "109": 9})
        self.assertEqual([c["reason"] for c in failed.exception.diagnostic["conflicts"]], ["type_changed", "removed"])

    def test_clean_equivalence_and_interruption(self):
        self.build()
        update(self.source)
        changed = self.build()
        clean_root = self.root / "fresh"
        clean = cook(self.source, clean_root, self.root / "cold", DEFAULT, clean=True)
        self.assertEqual(changed.manifest, clean.manifest)
        index = self.out / "cooked_manifest.json"
        self.assertEqual(index.read_bytes(), (clean_root / index.name).read_bytes())
        tree = changed.manifest["tree"]
        self.assertEqual(tree_hash(self.out / "versions" / tree), tree_hash(clean_root / "versions" / tree))
        before = tree_hash(self.out)
        (self.source / "hero.png").write_bytes(image([255, 255, 255, 255]))
        with self.assertRaises(CookError) as failure:
            self.build(fail_last=True)
        self.assertEqual(failure.exception.diagnostic["guid"], guid("8"))
        self.assertEqual(tree_hash(self.out), before)
        self.assertNotEqual(self.build().manifest["tree"], tree)


if __name__ == "__main__":
    unittest.main()
