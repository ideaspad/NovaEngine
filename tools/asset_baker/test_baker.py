import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from unittest.mock import patch

from fixtures.demo import base, chunk, image, populate, update
from nova_baker.cook import cook, tree_hash
from nova_baker.prefab import decode, resolve
from nova_baker.registry import (MAX_ASSETS, TARGETS, Asset, CookError, canonical, guid, move,
                                 plan, register, register_batch, scan)

OUTPUT = Path(os.environ.get("NOVA_COOK_TEST_ROOT", str(Path(tempfile.gettempdir()) / "nova-asset-baker-tests")))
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

    def test_target_cache_isolation_and_rejected_aliases(self):
        profiles = ("web_webgl2", "android_gles3", "android_vulkan", "windows_d3d12", "ios_metal")
        manifests = {}
        keys = set()
        for profile in profiles:
            result = self.build(profile)
            self.assertEqual(result.manifest["profile"], profile)
            self.assertEqual(len(result.rebuilt), 8)
            manifests[profile] = result.manifest
            for row in result.manifest["assets"]:
                self.assertNotIn(row["key"], keys)
                keys.add(row["key"])
        # The content tree hashes payload bytes only. These five variants share RGBA8.
        self.assertEqual(len({m["tree"] for m in manifests.values()}), 1)
        for profile in profiles:
            hit = self.build(profile)
            self.assertFalse(hit.rebuilt)
            self.assertEqual(hit.manifest, manifests[profile])
        last = (self.out / "cooked_manifest.json").read_bytes()
        for bad in ("windows_vulkan", "android_webgl2", "Windows_D3D12", "ios_simulator"):
            with self.assertRaises(CookError) as failure:
                self.build(bad)
            self.assertEqual(failure.exception.diagnostic["code"], "bad_target")
            self.assertEqual((self.out / "cooked_manifest.json").read_bytes(), last)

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

    def test_png_builder_profiles_and_corrupt_palette_rollback(self):
        path = self.source / "idle.png"

        def png(depth, color, payload, extra=b"", width=1, height=1, interlace=0):
            ihdr = struct.pack(">IIBBBBB", width, height, depth, color, 0, 0, interlace)
            return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + extra +
                    chunk(b"IDAT", zlib.compress(payload)) + chunk(b"IEND", b""))

        palette = chunk(b"PLTE", b"\x40\x80\xff\x01\x02\x03") + chunk(b"tRNS", b"\x80")
        for encoded, expected in (
            (png(8, 3, b"\0\0", palette), [64, 128, 255, 128]),
            (png(1, 3, b"\0\x40", palette, width=2), [64, 128, 255, 128, 1, 2, 3, 255]),
            (png(2, 0, b"\0\x80", chunk(b"tRNS", b"\0\2")), [170, 170, 170, 0]),
            (png(4, 0, b"\0\x50"), [85, 85, 85, 255]),
            (png(8, 4, b"\0\x30\x80"), [48, 48, 48, 128]),
            (png(8, 2, b"\1\1\2\3\4\5\6", width=2), [1, 2, 3, 255, 5, 7, 9, 255]),
            (png(16, 2, b"\0\x80\0\0\0\xff\xff", chunk(b"tRNS", b"\x80\1\0\0\xff\xff")),
             [128, 0, 255, 255]),
            (png(16, 6, b"\0\x80\0\0\0\xff\xff\x40\0"), [128, 0, 255, 64]),
        ):
            path.write_bytes(encoded)
            self.assertEqual(self.read(self.build(), 7)[8:], bytes(expected))
        # Adam7 passes for a 3x3 image emit (0,0), (2,0), (0,2)(2,2),
        # (1,0)(1,2), then (0,1)(1,1)(2,1). Empty passes have no filter byte.
        path.write_bytes(png(8, 0, bytes([0, 0, 0, 2, 0, 6, 8, 0, 1, 2, 6, 0, 3, 4, 5]),
                             width=3, height=3, interlace=1))
        good = self.build()
        expected = b"".join(bytes((i, i, i, 255)) for i in range(9))
        self.assertEqual(self.read(good, 7)[8:], expected)
        before = tree_hash(self.out)
        for invalid, code in (
            (png(8, 3, b"\0\0"), "invalid_png_chunk"),
            (png(8, 3, b"\0\2", palette), "invalid_png_index"),
            (png(1, 3, b"\0\0", chunk(b"PLTE", bytes(9))), "invalid_png_palette"),
            (png(8, 3, b"\0\0", palette + chunk(b"tRNS", b"\0")), "invalid_png_transparency"),
        ):
            path.write_bytes(invalid)
            self.error(code)
            self.assertEqual(tree_hash(self.out), before)
        path.write_bytes(png(8, 3, b"\0\0", palette))
        self.assertEqual(self.read(self.build(), 7)[8:], bytes([64, 128, 255, 128]))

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

    def test_atlas_edge_extrusion_bleed(self):
        # 2x2 texture with distinct pixels at all 4 corners to verify edge & corner clamping.
        # Build 2x2 PNG with 4 distinct RGBA pixels: TL=(10,20,30,255), TR=(40,50,60,255),
        # BL=(70,80,90,255), BR=(100,110,120,255).
        import zlib
        ihdr = struct.pack(">IIBBBBB", 2, 2, 8, 6, 0, 0, 0)
        row0 = b"\x00" + bytes([10, 20, 30, 255, 40, 50, 60, 255])
        row1 = b"\x00" + bytes([70, 80, 90, 255, 100, 110, 120, 255])
        def _chunk(name, payload):
            return struct.pack(">I", len(payload)) + name + payload + struct.pack(">I", zlib.crc32(name + payload))
        distinct_png = (b"\x89PNG\r\n\x1a\n" + _chunk(b"IHDR", ihdr)
                        + _chunk(b"IDAT", zlib.compress(row0 + row1, 0)) + _chunk(b"IEND", b""))
        (self.source / "hero.png").write_bytes(distinct_png)
        self.write("sprites.atlas", {"maxSize": 8, "premultiply": False, "extrude": True})
        packed = self.read(self.build(), 3)
        magic, w, h, premul, count = struct.unpack_from("<4sHHII", packed, 0)
        self.assertEqual((magic, w, h, premul, count), (b"NAT1", 7, 4, 0, 2))
        px = packed[16 + count * 16:]
        def at(x, y):
            off = (y * w + x) * 4
            return list(px[off:off + 4])
        # Hero tile sits at (1, 1, 2, 2); 1px bleed occupies [0..3] x [0..3].
        self.assertEqual(at(1, 1), [10, 20, 30, 255])
        self.assertEqual(at(2, 1), [40, 50, 60, 255])
        self.assertEqual(at(1, 2), [70, 80, 90, 255])
        self.assertEqual(at(2, 2), [100, 110, 120, 255])
        # Clamped corners and edges:
        self.assertEqual(at(0, 0), [10, 20, 30, 255])   # top-left corner
        self.assertEqual(at(1, 0), [10, 20, 30, 255])   # top edge
        self.assertEqual(at(2, 0), [40, 50, 60, 255])   # top edge
        self.assertEqual(at(3, 0), [40, 50, 60, 255])   # top-right corner
        self.assertEqual(at(0, 1), [10, 20, 30, 255])   # left edge
        self.assertEqual(at(3, 1), [40, 50, 60, 255])   # right edge
        self.assertEqual(at(0, 2), [70, 80, 90, 255])   # left edge
        self.assertEqual(at(3, 2), [100, 110, 120, 255]) # right edge
        self.assertEqual(at(0, 3), [70, 80, 90, 255])   # bottom-left corner
        self.assertEqual(at(1, 3), [70, 80, 90, 255])   # bottom edge
        self.assertEqual(at(2, 3), [100, 110, 120, 255]) # bottom edge
        self.assertEqual(at(3, 3), [100, 110, 120, 255]) # bottom-right corner

    def test_atlas_budget_rejected_before_pixel_allocation_and_retry(self):
        self.build()
        before = tree_hash(self.out)
        self.write("sprites.atlas", {"maxSize": 4, "maxPages": 2, "extrude": True})
        # Two NRG1 sources, then a NAT2 header, two page descriptors,
        # two tiles and both pixel slabs. Account for padding and metadata.
        sources = (8 + 2 * 2 * 4) + (8 + 1 * 2 * 4)
        atlas_bytes = 20 + 2 * 16 + 2 * 20 + (4 * 4 + 3 * 4) * 4
        for name, limit, code in (
            ("MAX_FILE_BYTES", atlas_bytes - 1, "artifact_size"),
            ("MAX_ARTIFACT_BYTES", sources + atlas_bytes - 1, "artifact_budget"),
        ):
            with self.subTest(name=name), patch("nova_baker.cook." + name, limit), \
                    patch("nova_baker.atlas._blit_tile") as blit:
                self.assertEqual(self.error(code)["guid"], guid("3"))
                blit.assert_not_called()
                self.assertEqual(tree_hash(self.out), before)
        rebuilt = self.build()
        self.assertEqual(len(self.read(rebuilt, 3)), atlas_bytes)
        self.assertEqual(self.build(clean=True).manifest, rebuilt.manifest)

    def test_multipage_nat2_atlas_and_over_64_tiles(self):
        # maxSize=4 fits 1 tile per page -> 2 tiles require 2 pages -> NAT2.
        self.write("sprites.atlas", {"maxSize": 4, "premultiply": True, "extrude": True, "maxPages": 4})
        packed = self.read(self.build(), 3)
        magic, flags, page_count, tile_count, reserved = struct.unpack_from("<4sIIII", packed, 0)
        self.assertEqual((magic, flags, page_count, tile_count, reserved), (b"NAT2", 3, 2, 2, 0))
        pages = [struct.unpack_from("<HHIII", packed, 20 + i * 16) for i in range(page_count)]
        self.assertEqual(pages[0][0:2], (4, 4))
        self.assertEqual(pages[1][0:2], (3, 4))
        self.assertEqual(pages[0][2], 20 + page_count * 16 + tile_count * 20)
        self.assertEqual(pages[1][2], pages[0][2] + pages[0][3])
        self.assertEqual(pages[1][2] + pages[1][3], len(packed))
        tiles = [struct.unpack_from("<QHHHHHH", packed, 20 + page_count * 16 + i * 20) for i in range(tile_count)]
        self.assertEqual([t[0] for t in tiles], [1, 2])
        self.assertEqual(tiles[0][5], 0)
        self.assertEqual(tiles[1][5], 1)
        # Verify tile 1 extruded corner on page 0 (red 255,0,0,255 premul)
        p0_off = pages[0][2]
        self.assertEqual(list(packed[p0_off:p0_off + 4]), [255, 0, 0, 255])
        # Verify maxPages overflow still raises atlas_full
        self.write("sprites.atlas", {"maxSize": 4, "maxPages": 1})
        self.error("atlas_full")

        # Pack 70 tiles (> 64 old cap) across multiple pages into NAT2 cleanly.
        many_src = self.root / "many_src"
        many_src.mkdir()
        deps = []
        for idx in range(1, 71):
            name = f"t{idx:03d}.png"
            (many_src / name).write_bytes(image([idx, 10, 20, 255], 2, 2))
            deps.append(register(many_src, name, "Texture", asset_id=hex(0x200 + idx)))
        (many_src / "big.atlas").write_bytes(canonical({"maxSize": 16, "maxPages": 8, "extrude": True}))
        atlas_id = register(many_src, "big.atlas", "Atlas", asset_id="0x300", dependencies=deps)
        rep = cook(many_src, self.root / "many_out", self.root / "many_cache", DEFAULT)
        blob = (self.root / "many_out/versions" / rep.manifest["tree"] / (atlas_id + ".bin")).read_bytes()
        magic, flags, page_count, tile_count, reserved = struct.unpack_from("<4sIIII", blob, 0)
        self.assertEqual(magic, b"NAT2")
        self.assertEqual(tile_count, 70)
        self.assertGreater(page_count, 1)
        self.assertEqual(reserved, 0)

    def test_font_and_ui_asset_packing(self):
        (self.source / "ui.ttf").write_bytes(b"\x00\x01\x00\x00" + b"\x00" * 32)
        font_id = register(self.source, "ui.ttf", "Font", asset_id="0x10")
        (self.source / "hud.rml").write_bytes(b"\xef\xbb\xbf<rml><body>HUD</body></rml>\n")
        rml_id = register(self.source, "hud.rml", "UIDocument", asset_id="0x11", dependencies=[font_id])
        (self.source / "hud.rcss").write_bytes(b"body { font-family: ui; }\n")
        rcss_id = register(self.source, "hud.rcss", "UIStyle", asset_id="0x12")
        (self.source / "game.das").write_bytes(b"def tick() {}\n")
        das_id = register(self.source, "game.das", "Script", asset_id="0x13")
        (self.source / "data.bin").write_bytes(b"DATA1234")
        blob_id = register(self.source, "data.bin", "Blob", asset_id="0x14")

        rep = self.build()
        by_guid = {row["guid"]: row for row in rep.manifest["assets"]}
        self.assertEqual(by_guid[font_id]["format"], "FONT")
        self.assertEqual(by_guid[rml_id]["format"], "RML")
        self.assertEqual(by_guid[rcss_id]["format"], "RCSS")
        self.assertEqual(by_guid[das_id]["format"], "DAS")
        self.assertEqual(by_guid[blob_id]["format"], "RAW")
        # BOM stripped on UTF-8 RML
        rml_cooked = (self.out / "versions" / rep.manifest["tree"] / (rml_id + ".bin")).read_bytes()
        self.assertEqual(rml_cooked, b"<rml><body>HUD</body></rml>\n")
        # Warm cache hit
        self.assertEqual(len(self.build().hits), 13)

        # Negative: corrupt font header & invalid UTF-8 UI document rejected
        (self.source / "ui.ttf").write_bytes(b"NOPE")
        self.error("invalid_font")
        (self.source / "ui.ttf").write_bytes(b"wOF2" + b"\x00" * 16)
        (self.source / "hud.rml").write_bytes(b"\xff\xfe<bad>")
        self.error("invalid_ui_document")

    def test_batch_registration_forward_references_and_failed_preflight(self):
        (self.source / "extra.png").write_bytes(image([20, 30, 40, 50]))
        self.write("extra.atlas", {"maxSize": 16})
        specs = [
            {"path": "extra.atlas", "kind": "Atlas", "guid": "0x10",
             "dependencies": ["extra.png", "1", "star.png"], "params": {"extrude": True}},
            {"path": "extra.png", "kind": "Texture", "guid": None, "params": None},
        ]
        batch = self.root / "registration.json"
        cmd = [sys.executable, "-B", Path(__file__).with_name("baker.py"), "register-batch", self.source, batch]
        before = tree_hash(self.source)
        for invalid, code in (
            ([*specs, specs[1]], "duplicate_path"),
            ([specs[0], specs[1] | {"guid": "10"}], "duplicate_guid"),
            ([specs[0], specs[1] | {"dependencies": ["missing.png"]}], "invalid_guid"),
            ([specs[0] | {"dependencies": ["hero.png", "0x01"]}, specs[1]], "duplicate_dependency"),
        ):
            batch.write_bytes(canonical(invalid))
            failed = subprocess.run(cmd, capture_output=True)
            self.assertEqual(failed.returncode, 2, failed.stderr)
            self.assertEqual(json.loads(failed.stderr)["code"], code)
            self.assertEqual(tree_hash(self.source), before)
        batch.write_bytes(canonical(specs))
        reply = json.loads(subprocess.check_output(cmd))["guids"]
        self.assertEqual(reply["extra.atlas"], guid("10"))
        self.assertEqual(json.loads(subprocess.check_output(cmd))["guids"], reply)
        assets = scan(self.source)
        self.assertEqual(set(assets[guid("10")].deps), {guid("1"), guid("2"), reply["extra.png"]})
        self.assertEqual(assets[guid("10")].params, {"extrude": True})
        self.assertEqual(len(self.build().rebuilt), 10)

    def test_batch_registration_failure_cleanup_and_retry(self):
        for name in ("a.bin", "b.bin"):
            (self.source / name).write_bytes(b"payload")
        specs = [{"path": "hero.png", "kind": "Texture"},
                 {"path": "a.bin", "kind": "Blob", "dependencies": ["b.bin"]},
                 {"path": "b.bin", "kind": "Blob"}]
        before = tree_hash(self.source)
        for operation in ("replace", "link"):
            original = getattr(os, operation)
            calls = 0

            def fail_second(src, dst):
                nonlocal calls
                calls += 1
                if calls == 2:
                    raise OSError("injected second write failure")
                original(src, dst)

            with self.subTest(operation=operation), patch.object(os, operation, fail_second):
                with self.assertRaisesRegex(OSError, "injected second write"):
                    register_batch(self.source, specs)
            self.assertEqual(tree_hash(self.source), before)
            self.assertFalse(list(self.source.glob(".register-*")))
        ids = register_batch(self.source, specs)
        self.assertEqual(scan(self.source)[ids["a.bin"]].deps, (ids["b.bin"],))

    def test_batch_registration_does_not_clobber_concurrent_sidecars(self):
        specs = [{"path": name, "kind": "Blob"} for name in ("a.bin", "b.bin")]
        for spec in specs:
            (self.source / spec["path"]).write_bytes(b"payload")
        first, second = (self.source / (s["path"] + ".meta") for s in specs)
        link = os.link

        def race(src, dst):
            if dst == second:
                first.unlink()
                first.write_bytes(b"replacement")
                second.write_bytes(b"new sidecar")
            link(src, dst)

        with patch.object(os, "link", race), self.assertRaises(FileExistsError):
            register_batch(self.source, specs)
        self.assertEqual(first.read_bytes(), b"replacement")
        self.assertEqual(second.read_bytes(), b"new sidecar")

    def test_cli_removes_prod_fail_last_and_supports_test_env_and_params(self):
        baker = Path(__file__).resolve().parent / "baker.py"
        help_res = subprocess.run([sys.executable, "-B", str(baker), "cook", "--help"],
                                  capture_output=True, text=True, check=False)
        self.assertEqual(help_res.returncode, 0)
        self.assertNotIn("--fail-last", help_res.stdout + help_res.stderr)

        bad_cli = subprocess.run(
            [sys.executable, "-B", str(baker), "cook", str(self.source),
             "--output", str(self.out), "--cache", str(self.cache), "--profile", DEFAULT, "--fail-last"],
            capture_output=True, text=True, check=False)
        self.assertNotEqual(bad_cli.returncode, 0)
        self.assertIn("unrecognized arguments: --fail-last", bad_cli.stderr)

        # Normal cook succeeds via CLI
        ok_cli = subprocess.run(
            [sys.executable, "-B", str(baker), "cook", str(self.source),
             "--output", str(self.out), "--cache", str(self.cache), "--profile", DEFAULT],
            capture_output=True, text=True, check=False)
        self.assertEqual(ok_cli.returncode, 0, ok_cli.stderr)
        before = tree_hash(self.out)

        # Test-only env hook exercises pre-commit interruption without mutating published output
        (self.source / "hero.png").write_bytes(image([12, 34, 56, 255]))
        env = dict(os.environ, NOVA_BAKER_TEST_FAIL_LAST="1")
        fail_cli = subprocess.run(
            [sys.executable, "-B", str(baker), "cook", str(self.source),
             "--output", str(self.out), "--cache", str(self.cache), "--profile", DEFAULT],
            env=env, capture_output=True, text=True, check=False)
        self.assertEqual(fail_cli.returncode, 2)
        self.assertEqual(json.loads(fail_cli.stderr)["code"], "interrupted_before_commit")
        self.assertEqual(tree_hash(self.out), before)

        # --params-json on register
        (self.source / "extra.atlas").write_bytes(canonical({"maxSize": 8}))
        reg_cli = subprocess.run(
            [sys.executable, "-B", str(baker), "register", str(self.source), "extra.atlas", "Atlas",
             "--dep", "1", "--params-json", '{"extrude":true,"maxPages":2}'],
            capture_output=True, text=True, check=False)
        self.assertEqual(reg_cli.returncode, 0, reg_cli.stderr)
        meta = json.loads((self.source / "extra.atlas.meta").read_text(encoding="utf-8"))
        self.assertEqual(meta["import"], {"extrude": True, "maxPages": 2})


if __name__ == "__main__":
    unittest.main()
