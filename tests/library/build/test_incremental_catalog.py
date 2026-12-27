"""TEST-010-09. Compare actual imports and published bytes with independent cold exports."""
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import zlib

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path[:0] = [str(HERE), str(ROOT / "tools/asset_baker"), str(ROOT / "tools/project_builder")]

from nova_baker import library_catalog
from nova_baker.registry import CookError
from nova_builder import library_project as builder
from project_fixture import BLADE, MAIN, PREVIEW, write_project


V05 = {BLADE, MAIN, PREVIEW}
IDLE = "c300000000000013"
RED = bytes((255, 0, 0, 255))
GREEN = bytes((0, 255, 0, 255))


def changed_png():
    """V05 changes only pixel (0, 0) from red to green in a 2x2 RGBA8 PNG."""
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    header = struct.pack(">IIBBBBB", 2, 2, 8, 6, 0, 0, 0)
    rows = b"\x00" + GREEN + RED + b"\x00" + RED * 2
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def read(path):
    return json.loads(path.read_bytes())


def write(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def files(directory):
    return {p.relative_to(directory): p.read_bytes() for p in directory.rglob("*") if p.is_file()}


class IncrementalCatalog(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory(prefix="nova incremental ")
        self.addCleanup(scratch.cleanup)
        self.work = Path(scratch.name)
        self.project = write_project(self.work / "source")
        self.out = self.work / "output"
        self.cache = self.work / "import cache"
        self.png = self.project / "art/blade.png"
        self.sidecar = self.project / "art/blade.png.meta"
        self.history = self.project / "assets.ids.json"
        prefix = os.environ.get("NOVA_LIBRARY_TOOLS")
        self.tools = Path(prefix).resolve() if prefix else self.work / "tools"
        if not prefix:
            for name, source in (("NovaModules", "engine/bridges/registration/generate.py"),
                                 ("NovaMetadata", "tools/binding_generator/library_metadata.py")):
                folder = self.tools / "share" / name
                folder.mkdir(parents=True)
                shutil.copyfile(ROOT / source, folder / Path(source).name)

    def add_unrelated_texture(self):
        # Identical source bytes with a different identity, reachable only as an independent root.
        (self.project / "art/idle.png").write_bytes(self.png.read_bytes())
        write(self.project / "art/idle.png.meta", dict(read(self.sidecar), guid=IDLE, key="gear/idle"))
        history = read(self.history)
        history["events"].append({"allocate": IDLE, "key": "game:gear/idle", "locals": ["7"]})
        write(self.history, history)
        path = self.project / "nova.project.json"
        project = read(path)
        project["groups"]["onDemand"].append("game:gear/idle")
        write(path, project)

    def export(self, out, cache, options, *, misses, repaired=()):
        # Wrappers observe the real importer and PNG decoder. Neither returns test data.
        with (patch.object(library_catalog, "_import_block", wraps=library_catalog._import_block) as imports,
              patch.object(library_catalog.atlas, "texture", wraps=library_catalog.atlas.texture) as textures):
            receipt = builder.build_project(self.project, out, tools=self.tools, cache=cache, **options)
        self.assertEqual(read(out / "current.json"), receipt)
        self.assertIs(receipt["linked"], False)
        for key, value in options.items():
            self.assertEqual(receipt[key], value)
        catalog = builder.inspect_project(out)
        order = catalog["graph"]["order"]
        report = receipt["imports"]
        self.assertEqual(set(report["keys"]), set(order))
        self.assertEqual(len(set(report["keys"].values())), len(order))
        self.assertEqual(report["misses"], [guid for guid in order if guid in misses])
        self.assertEqual(report["hits"], [guid for guid in order if guid not in misses])
        self.assertEqual(report["repaired"], [guid for guid in order if guid in repaired])
        self.assertCountEqual([call.args[0].guid for call in imports.call_args_list], misses)
        self.assertCountEqual([call.args[0].id for call in textures.call_args_list],
                              [guid for guid in misses if catalog["assets"][guid]["type"] == "Texture"])
        directory = out / receipt["directory"]
        self.assertEqual(sha256((directory / "catalog.json").read_bytes()).hexdigest(), receipt["contentRevision"])
        return receipt, directory, catalog

    def build(self, misses, *, repaired=(), target="windows", profile="development", abi=1):
        options = dict(target=target, profile=profile, abi=abi)
        actual, directory, catalog = self.export(self.out, self.cache, options, misses=misses, repaired=repaired)
        self.directory = directory
        self.catalog = catalog
        with tempfile.TemporaryDirectory(dir=self.work, prefix="cold ") as scratch:
            cold = Path(scratch)
            reference, other, decoded = self.export(cold / "out", cold / "cache", options,
                                                    misses=set(catalog["assets"]))
            for key in ("buildId", "compatibility", "contentRevision"):
                self.assertEqual(actual[key], reference[key])
            self.assertEqual(actual["imports"]["keys"], reference["imports"]["keys"])
            self.assertEqual(catalog, decoded)
            self.assertEqual(files(directory), files(other))
        return actual

    def check_changes(self, receipt, *, added=(), removed=(), invalidated=(), code=False, content=False,
                      compatibility=False):
        report = receipt["changes"]
        unchanged = set(receipt["imports"]["keys"]) - set(added) - set(invalidated)
        self.assertEqual(report["added"], sorted(added))
        self.assertEqual(report["removed"], sorted(removed))
        self.assertEqual(report["invalidated"], sorted(invalidated))
        self.assertEqual(report["unchanged"], sorted(unchanged))
        self.assertIs(report["codeChanged"], code)
        self.assertIs(report["contentChanged"], content)
        self.assertIs(report["compatibilityChanged"], compatibility)

    def assert_pixels(self, guid, pixels):
        row = self.catalog["assets"][guid]
        data = (self.directory / (row["pack"] + ".pack")).read_bytes()
        # NBL1 header, texture header, then one <QIIII> per slice.
        offset = row["offset"] + 24
        width, height, count, size = struct.unpack_from("<IIII", data, offset)
        self.assertEqual((width, height, count, size), (2, 2, 1, 16))
        offset += 16 + 24 * count
        self.assertEqual(data[offset:offset + size], pixels)

    def test_target_profile_and_abi_partition_the_cache(self):
        first = self.build(V05)
        self.check_changes(first, added=V05, code=True, content=True, compatibility=True)
        self.check_changes(self.build(set()))
        keys = [set(first["imports"]["keys"].values())]
        for change in ({"target": "web"}, {"profile": "shipping"}, {"abi": 2}):
            with self.subTest(change=change):
                current = self.build(V05, **change)
                self.check_changes(current, invalidated=V05, code=True, content=True, compatibility=True)
                new = set(current["imports"]["keys"].values())
                self.assertTrue(all(group.isdisjoint(new) for group in keys))
                keys.append(new)
                self.check_changes(self.build(set(), **change))
                # Selecting an earlier target changes the active version even on a complete cache hit.
                restored = self.build(set())
                self.check_changes(restored, invalidated=V05, code=True, content=True, compatibility=True)
                self.assertEqual(restored["contentRevision"], first["contentRevision"])
                self.assertEqual(restored["imports"]["keys"], first["imports"]["keys"])

    def test_shared_pixels_and_slice_change_only_the_reverse_closure(self):
        self.add_unrelated_texture()
        first = self.build(V05 | {IDLE})
        self.assert_pixels(BLADE, RED * 4)
        self.assert_pixels(IDLE, RED * 4)
        self.png.write_bytes(changed_png())
        pixels = self.build(V05)
        self.check_changes(pixels, invalidated=V05, content=True)
        self.assertEqual(pixels["buildId"], first["buildId"])
        self.assert_pixels(BLADE, GREEN + RED * 3)
        self.assert_pixels(IDLE, RED * 4)
        meta = read(self.sidecar)
        meta["import"]["slices"][0]["rect"] = [1, 0, 1, 1]
        write(self.sidecar, meta)
        slice_change = self.build(V05)
        self.check_changes(slice_change, invalidated=V05, content=True)
        self.assertNotEqual(pixels["contentRevision"], slice_change["contentRevision"])
        self.assertEqual(self.catalog["assets"][BLADE]["slices"][0]["rect"], [1, 0, 1, 1])
        self.assert_pixels(BLADE, GREEN + RED * 3)
        self.check_changes(self.build(set()))

    def test_pack_membership_changes_without_reimport(self):
        first = self.build(V05)
        config = self.project / "nova.project.json"
        project = read(config)
        project["groups"]["startup"].append("game:unit/preview")
        write(config, project)
        promoted = self.build(set())
        self.check_changes(promoted, content=True)
        self.assertEqual(promoted["imports"]["keys"], first["imports"]["keys"])
        self.assertEqual(self.catalog["graph"]["startup"], [BLADE, MAIN, PREVIEW])
        self.assertEqual(self.catalog["graph"]["onDemand"], [])
        self.assertFalse((self.directory / "onDemand.pack").exists())

    def test_shared_leaf_invalidates_the_transitive_consumer(self):
        self.add_unrelated_texture()
        path = self.project / "prefabs/main.json"
        root = read(path)
        root["nodes"] = [{"localId": "1", "prefab": {"guid": PREVIEW}}]
        write(path, root)
        self.build(V05 | {IDLE}, target="web")
        self.assertEqual(self.catalog["graph"]["startup"], [BLADE, PREVIEW, MAIN])
        old_main = self.catalog["assets"][MAIN]["sha256"]
        self.png.write_bytes(changed_png())
        changed = self.build(V05, target="web")
        self.check_changes(changed, invalidated=V05, content=True)
        # Revalidating the importer need not change the encoded direct reference to PREVIEW.
        self.assertEqual(self.catalog["assets"][MAIN]["sha256"], old_main)
        self.assert_pixels(BLADE, GREEN + RED * 3)
        self.assert_pixels(IDLE, RED * 4)

    def test_guid_alone_changes_references_with_unchanged_source_bytes(self):
        self.add_unrelated_texture()
        # Keep both consumers by Key so neither file changes when the test swaps identity.
        preview = self.project / "prefabs/preview.json"
        node = read(preview)
        node["nodes"][0]["image"] = {"key": "gear/blade", "localId": "7"}
        write(preview, node)
        first = self.build(V05 | {IDLE})
        old_files = files(self.project)
        replacement = "c300000000000011"
        # Two self-consistent identity snapshots. Do not retire and reuse a public Key.
        for path in (self.sidecar, self.history):
            data = path.read_bytes()
            self.assertEqual(data.count(BLADE.encode()), 1)
            path.write_bytes(data.replace(BLADE.encode(), replacement.encode()))
        self.assertEqual({p for p, data in files(self.project).items() if old_files[p] != data},
                         {Path("art/blade.png.meta"), Path("assets.ids.json")})
        changed = self.build({replacement, MAIN, PREVIEW})
        self.check_changes(changed, added={replacement}, removed={BLADE}, invalidated={MAIN, PREVIEW}, content=True)
        self.assertNotEqual(changed["imports"]["keys"][replacement], first["imports"]["keys"][BLADE])
        self.assertNotIn(BLADE, self.catalog["assets"])
        for guid in (MAIN, PREVIEW):
            self.assertEqual(self.catalog["graph"]["dependencies"][guid], [replacement])
        self.assert_pixels(replacement, RED * 4)

    def test_move_and_application_code_reuse_all_imports(self):
        first = self.build(V05)
        for file in (self.png, self.sidecar):
            file.rename(file.with_name("moved." + file.name))
        moved = self.build(set())
        self.check_changes(moved)
        self.assertTrue(moved["changes"]["mappingChanged"])
        code = self.project / "src/game.cpp"
        code.write_bytes(code.read_bytes() + b"\nint NovaFixtureRevision() { return 2; }\n")
        compiled_plan = self.build(set())
        self.check_changes(compiled_plan, code=True)
        self.assertNotEqual(compiled_plan["buildId"], first["buildId"])
        self.assertEqual(compiled_plan["contentRevision"], first["contentRevision"])
        self.assertEqual(compiled_plan["imports"]["keys"], first["imports"]["keys"])

    def test_damaged_and_absent_entries_reimport_only_the_affected_block(self):
        first = self.build(V05)
        keys = first["imports"]["keys"]
        blade, = self.cache.rglob(keys[BLADE] + ".cache")
        main, = self.cache.rglob(keys[MAIN] + ".cache")
        original = blade.read_bytes()
        for damage in ("truncated", "corrupt", "other_key", "missing"):
            with self.subTest(damage=damage):
                if damage == "missing":
                    blade.unlink()
                elif damage == "corrupt":
                    blade.write_bytes(original[:-1] + bytes([original[-1] ^ 1]))
                else:
                    blade.write_bytes(original[:-1] if damage == "truncated" else main.read_bytes())
                repaired = self.build({BLADE}, repaired=() if damage == "missing" else {BLADE})
                self.check_changes(repaired)
                self.assertEqual(repaired["contentRevision"], first["contentRevision"])
                self.assertEqual(blade.read_bytes(), original)
                self.check_changes(self.build(set()))

    def test_missing_on_demand_pack_rebuilds_from_verified_cache(self):
        first = self.build(V05)
        missing = self.directory / "onDemand.pack"
        missing.unlink()
        self.assertEqual(builder.inspect_project(self.out, startup_only=True), self.catalog)
        with self.assertRaises(CookError) as error:
            builder.inspect_project(self.out)
        self.assertEqual(error.exception.diagnostic["code"], "pack_missing")
        repaired = self.build(set())
        self.check_changes(repaired, added=V05, code=True, content=True, compatibility=True)
        self.assertEqual(repaired["contentRevision"], first["contentRevision"])
        self.assertFalse(missing.exists())
        self.assertTrue((self.directory / "onDemand.pack").is_file())

    def test_truncated_candidate_preserves_old_bytes_and_retry_publishes_new_pixels(self):
        self.add_unrelated_texture()
        first = self.build(V05 | {IDLE})
        previous = files(self.out)
        previous_cache = files(self.cache)
        old_directory = self.directory
        old_catalog = self.catalog
        self.png.write_bytes(changed_png())
        write_catalog = builder.write_catalog

        def truncate(directory, *args, **kwargs):
            result = write_catalog(directory, *args, **kwargs)
            file = directory / "onDemand.pack"
            file.write_bytes(file.read_bytes()[:-1])
            return result

        with patch.object(builder, "write_catalog", truncate), self.assertRaises(CookError) as error:
            builder.build_project(self.project, self.out, target="windows", tools=self.tools, cache=self.cache)
        self.assertEqual(error.exception.diagnostic["code"], "pack_invalid")
        self.assertEqual(error.exception.diagnostic["path"], "onDemand.pack")
        self.assertEqual(files(self.out), previous)
        self.assertEqual(files(self.cache), previous_cache)
        self.assertEqual(builder.inspect_project(self.out), old_catalog)
        self.assert_pixels(BLADE, RED * 4)
        # Failed candidates do not promote imports. A retry must reimport the changed closure.
        recovered = self.build(V05)
        self.check_changes(recovered, invalidated=V05, content=True)
        self.assertNotEqual(recovered["contentRevision"], first["contentRevision"])
        self.assert_pixels(BLADE, GREEN + RED * 3)
        self.assertEqual(library_catalog.read_catalog(old_directory), old_catalog)


if __name__ == "__main__":
    unittest.main()
