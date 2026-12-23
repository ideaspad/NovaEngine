"""P09 Asset Baker presentation writer verification tests (V01, V05, V09, P09.a)."""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

REPO_ROOT = Path(__file__).resolve().parents[3]
BAKER_ROOT = REPO_ROOT / "tools/asset_baker"
if str(BAKER_ROOT) not in sys.path:
    sys.path.insert(0, str(BAKER_ROOT))

from nova_baker.catalog import (  # noqa: E402
    KIND_ATLAS,
    KIND_EFFECT,
    KIND_MATERIAL,
    KIND_PREFAB_TREE,
    KIND_SPRITE_MAP,
    KIND_TEXTURE,
    CatalogInput,
    decode_and_validate_catalog,
    encode_catalog,
    join_guid_hi_lo,
    split_guid_hi_lo,
    wrap_nbl1,
)
from nova_baker.effect_hook import EffectCompilerTool, validate_nef1_envelope  # noqa: E402
from nova_baker.material import bake_material, decode_and_validate_nmt1  # noqa: E402
from nova_baker.prefab_tree import (  # noqa: E402
    bake_prefab_tree,
    decode_and_validate_nptr,
    derive_instance_uuid,
)
from nova_baker.presentation_cook import cook_presentation, validate_catalog_deep  # noqa: E402
from nova_baker.registry import CookError, canonical, digest, register  # noqa: E402
from nova_baker.sprite_map import (  # noqa: E402
    NSM1_FLAG_ROTATED_CW,
    NSM1_FLAG_TRANSPARENT,
    bake_sprite_map,
    decode_and_validate_nsm1,
    triangulate_contour,
    validate_nat2,
)

MOCK_HOST = Path(__file__).resolve().with_name("mock_p12_host.py")
MOCK_BUILD_DIGEST = "p12-mock-host-v1-" + ("a" * 47)
P00_FIXTURES = REPO_ROOT / "tests/presentation/contracts/fixtures"
OUT_ROOT = Path(os.environ.get("NOVA_P09_TEST_ROOT", str(Path(tempfile.gettempdir()) / "nova-swarm-p09")))


def _png_chunk(tag: bytes, payload: bytes) -> bytes:
    return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", zlib.crc32(tag + payload))


def _make_png(width: int, height: int, rgba_bytes: bytes | bytearray) -> bytes:
    assert len(rgba_bytes) == width * height * 4
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    rows = bytearray()
    stride = width * 4
    for y in range(height):
        rows.append(0)
        rows.extend(rgba_bytes[y * stride:(y + 1) * stride])
    return (b"\x89PNG\r\n\x1a\n" + _png_chunk(b"IHDR", ihdr)
            + _png_chunk(b"IDAT", zlib.compress(bytes(rows), 0)) + _png_chunk(b"IEND", b""))


def _solid_png(width: int, height: int, rgba: tuple[int, int, int, int]) -> bytes:
    return _make_png(width, height, bytes(rgba) * (width * height))


def _solid_nrg1(width: int, height: int, rgba: tuple[int, int, int, int]) -> bytes:
    return struct.pack("<4sHH", b"NRG1", width, height) + bytes(rgba) * (width * height)


def _dual_weapon_docs() -> dict[int, dict]:
    """Exact dual-weapon PrefabTree source documents from docs/architecture/presentation/components.md."""
    return {
        0x0020000000000004: {
            "asset": "0020000000000004",
            "schema": 1,
            "nodes": [
                {
                    "id": "00000000-0000-0000-0000-000000000009",
                    "components": [
                        {
                            "key": "0000000000000007",
                            "type": "0000000000000041",
                            "version": 1,
                            "fields": {
                                "101": [1, 1, 1, 1],
                                "102": {"local": "00000000-0000-0000-0000-000000000009"},
                            },
                        }
                    ],
                }
            ],
        },
        0x0020000000000003: {
            "asset": "0020000000000003",
            "schema": 1,
            "nodes": [{"id": "00000000-0000-0000-0000-000000000001"}],
            "includes": [
                {
                    "site": "00000000-0000-0000-0000-000000000002",
                    "parent": "00000000-0000-0000-0000-000000000001",
                    "order": 0,
                    "asset": "0020000000000004",
                },
                {
                    "site": "00000000-0000-0000-0000-000000000003",
                    "parent": "00000000-0000-0000-0000-000000000001",
                    "order": 1,
                    "asset": "0020000000000004",
                },
            ],
        },
        0x0020000000000002: {
            "asset": "0020000000000002",
            "schema": 1,
            "base": "0020000000000003",
            "overrides": [
                {
                    "sites": ["00000000-0000-0000-0000-000000000003"],
                    "node": "00000000-0000-0000-0000-000000000009",
                    "component": "0000000000000007",
                    "type": "0000000000000041",
                    "field": "101",
                    "value": [1, 0.25, 0.25, 1],
                }
            ],
        },
    }


def _four_node_effect_source_bytes() -> bytes:
    """Read frozen P00 four-node effect source or construct exact equivalent."""
    p00 = P00_FIXTURES / "effect_four_node_v2.json"
    if p00.is_file():
        return p00.read_bytes()
    return canonical({
        "schema": 2,
        "assetGuid": "ab00000000000001",
        "clock": "visual",
        "stepHz": 120,
        "seed": 424242,
        "mode": "auto",
        "recovery": "continuous",
        "emitters": [
            {
                "emitterId": 10, "space": "local", "maxParticles": 1,
                "bursts": [{"time": 0, "count": 1}],
                "lifetime": 0.75, "size": [48, 48], "angularVelocity": 2,
                "alpha": [[0, 0], [0.5, 1], [1, 0]],
                "outputs": [{"kind": "quad", "order": -2, "material": "ab00000000000101", "texture": "ab00000000000201"}],
            },
            {
                "emitterId": 20, "space": "world", "maxParticles": 1,
                "bursts": [{"time": 0.0125, "count": 1}, {"time": 0.2625, "count": 2}],
                "lifetime": 0.25, "size": [16, 16], "velocity": [0, -12], "speedLimit": 12,
                "outputs": [{"kind": "quad", "order": -1, "material": "ab00000000000102", "texture": "ab00000000000202"}],
            },
            {
                "emitterId": 30, "space": "world", "maxParticles": 2,
                "onDeath": {"source": 20, "count": 2, "inheritVelocity": 0.5},
                "lifetime": 0.25, "size": [3, 3], "velocity": [6, 0],
                "outputs": [{"kind": "quad", "order": 2, "material": "ab00000000000101", "texture": "ab00000000000203"}],
            },
            {
                "emitterId": 40, "space": "world", "maxParticles": 1,
                "bursts": [{"time": 0, "count": 1}],
                "lifetime": 0.5, "velocity": [120, 0],
                "outputs": [{"kind": "trail", "order": 1, "material": "ab00000000000102", "texture": "ab00000000000204",
                             "history": {"capacity": 32, "spacing": 1, "lifetime": 0.125, "width": 2, "keepTail": True}}],
            },
        ],
    })


class P09CatalogTests(unittest.TestCase):
    def test_empty_and_two_texture_golden_vectors_and_64bit_guid_isolation(self):
        # Empty catalog matches P00 frozen 32-byte vector.
        empty_cat, empty_pay, empty_closures = encode_catalog([], [], allow_empty=True)
        self.assertEqual(len(empty_cat), 32)
        self.assertEqual(empty_pay, b"")
        self.assertEqual(empty_closures, {})
        self.assertEqual(
            digest(empty_cat),
            "a59dd15094e5085e1ab7aefb492ddc9f8c18be2b76d53a441b002f980e2dcfd7",
        )
        decoded_empty = decode_and_validate_catalog(empty_cat, empty_pay, allow_empty=True)
        self.assertEqual(decoded_empty.records, ())

        # Exact 200-byte NPAC v1 golden vector (asset-catalog.md §5) using 2^53 and 2^53 + 1.
        g0 = 0x0020000000000000
        g1 = 0x0020000000000001
        self.assertEqual(split_guid_hi_lo(g0), (2097152, 0))
        self.assertEqual(split_guid_hi_lo(g1), (2097152, 1))
        self.assertEqual(join_guid_hi_lo(2097152, 0), g0)
        self.assertEqual(join_guid_hi_lo(2097152, 1), g1)
        self.assertNotEqual(g0, g1)

        red = _solid_nrg1(1, 1, (255, 0, 0, 255))
        green = _solid_nrg1(1, 1, (0, 255, 0, 255))
        self.assertEqual(digest(red), "09a24d75b62b40d60002e22bbdde901065ddf2e6c27b4a127d01762a0d4832bb")
        self.assertEqual(digest(green), "108708a5ae37759eb602f44816c29c679fc430816b6b3cb67d9929de38a1c4d7")

        # Pass entries out of order to verify deterministic ascending sort by (guid, variant).
        cat, pay, closures = encode_catalog(
            [
                CatalogInput(g1, 0, KIND_TEXTURE, 1, 1, green),
                CatalogInput(g0, 0, KIND_TEXTURE, 1, 1, red),
            ],
            [(g1, 0), (g0, 0)],
        )
        self.assertEqual(len(cat), 200)
        self.assertEqual(cat[:32].hex(), "4e50414301000000000000000200000000000000020000000000000000000000")
        self.assertEqual(digest(cat), "78eab86d7b1ea87256eecbfa020ccb7c06aa161ab1cecbe699ca88d63662dca4")
        decoded = validate_catalog_deep(cat, pay)
        self.assertEqual([r.guid for r in decoded.records], [g0, g1])
        self.assertEqual(decoded.closure_digests, closures)

    def test_catalog_negative_vectors(self):
        red = _solid_nrg1(1, 1, (255, 0, 0, 255))
        green = _solid_nrg1(1, 1, (0, 255, 0, 255))
        cat, pay, _ = encode_catalog(
            [
                CatalogInput(0x0020000000000000, 0, KIND_TEXTURE, 1, 1, red),
                CatalogInput(0x0020000000000001, 0, KIND_TEXTURE, 1, 1, green),
            ],
            [(0x0020000000000000, 0), (0x0020000000000001, 0)],
        )

        # 1. Record 1 payloadOffset mutated from 12 to 11 -> range conflict.
        bad_off = bytearray(cat)
        struct.pack_into("<Q", bad_off, 32 + 80 + 24, 11)
        with self.assertRaises(CookError) as exc:
            decode_and_validate_catalog(bytes(bad_off), pay)
        self.assertEqual(exc.exception.diagnostic["code"], "payload_range_conflict")

        # 2. Record 1 GUID mutated to match Record 0 -> duplicate_catalog_key.
        bad_dup = bytearray(cat)
        struct.pack_into("<Q", bad_dup, 32 + 80, 0x0020000000000000)
        with self.assertRaises(CookError) as exc:
            decode_and_validate_catalog(bytes(bad_dup), pay)
        self.assertEqual(exc.exception.diagnostic["code"], "duplicate_catalog_key")

        # 3. Payload 1-bit corruption -> payload_sha256_mismatch.
        bad_pay = bytearray(pay)
        bad_pay[0] ^= 0x01
        with self.assertRaises(CookError) as exc:
            decode_and_validate_catalog(cat, bytes(bad_pay))
        self.assertEqual(exc.exception.diagnostic["code"], "payload_sha256_mismatch")

        # 4. Mutual cycle A <-> B -> dependency_cycle naming both GUIDs.
        with self.assertRaises(CookError) as exc:
            encode_catalog(
                [
                    CatalogInput(0x10, 0, KIND_MATERIAL, 1, 1, wrap_nbl1(b"m1"), ((0x20, 0),)),
                    CatalogInput(0x20, 0, KIND_MATERIAL, 1, 1, wrap_nbl1(b"m2"), ((0x10, 0),)),
                ],
                [(0x10, 0)],
            )
        self.assertEqual(exc.exception.diagnostic["code"], "dependency_cycle")
        self.assertIn("0000000000000010", exc.exception.diagnostic["guids"])
        self.assertIn("0000000000000020", exc.exception.diagnostic["guids"])

        # 5. Legal NBL1 + 1 byte body rejected by module decoder.
        tiny_cat, tiny_pay, _ = encode_catalog(
            [CatalogInput(0x50, 0, KIND_PREFAB_TREE, 1, 1, wrap_nbl1(b"X"))],
            [(0x50, 0)],
        )
        with self.assertRaises(CookError) as exc:
            validate_catalog_deep(tiny_cat, tiny_pay)
        self.assertEqual(exc.exception.diagnostic["code"], "nptr_truncated_header")

        # 6. Zero GUID rejected.
        with self.assertRaises(CookError) as exc:
            encode_catalog([CatalogInput(0, 0, KIND_TEXTURE, 1, 1, red)], [(0, 0)])
        self.assertEqual(exc.exception.diagnostic["code"], "invalid_guid")


class P09SpriteMapTests(unittest.TestCase):
    def test_v05_half_size_rotated_packing_preserves_logical_pivot_crop_and_corners(self):
        # V05 source: 100x60 texture, pivot (0.25, 0.5), crop (10, 8, 40, 20), scale 1/2, forceRotate CW.
        w, h = 100, 60
        px = bytearray(w * h * 4)
        # Fill transparent background with red RGB + alpha=0 to verify zero red halo bleed!
        for i in range(0, len(px), 4):
            px[i:i + 4] = bytes((255, 0, 0, 0))
        # Paint 4 quadrants inside crop (10..49, 8..27) with distinct solid colors:
        # TL = Red(240,0,0,255), TR = Green(0,240,0,255), BL = Blue(0,0,240,255), BR = Yellow(240,240,0,255).
        for y in range(8, 28):
            for x in range(10, 50):
                top = y < 18
                left = x < 30
                color = (
                    (240, 0, 0, 255) if (top and left)
                    else (0, 240, 0, 255) if (top and not left)
                    else (0, 0, 240, 255) if (not top and left)
                    else (240, 240, 0, 255)
                )
                off = (y * w + x) * 4
                px[off:off + 4] = bytes(color)

        src_nrg1 = struct.pack("<4sHH", b"NRG1", w, h) + bytes(px)
        spec = {
            "schema": 1,
            "atlasGuid": "0030000000000099",
            "maxSize": 64,
            "premultiply": True,
            "extrude": True,
            "scale": [1, 2],
            "sprites": [
                {
                    "guid": "0030000000000001",
                    "sourceTexture": "0030000000000010",
                    "slice": [0, 0, 100, 60],
                    "crop": [10, 8, 40, 20],
                    "pixelsPerUnit": 1.0,
                    "pivot": [0.25, 0.5],
                    "pivotOrigin": "top_left",
                    "border": [4, 2, 4, 2],
                    "forceRotate": True,
                }
            ],
        }
        res = bake_sprite_map(spec, {0x0030000000000010: src_nrg1})
        self.assertIsNotNone(res.nat2_bytes)
        decoded = decode_and_validate_nsm1(res.nsm1_body, res.nat2_bytes)
        row = decoded["rows"][0]
        self.assertEqual(row["slice"], (0, 0, 100, 60))
        self.assertEqual(row["crop"], (10, 8, 40, 20))
        self.assertEqual(row["pivot"], (0.25, 0.5))
        self.assertEqual(row["scale"], (1, 2))
        self.assertEqual(row["flags"], NSM1_FLAG_ROTATED_CW)

        # Scaled 40x20 -> 20x10; rotated CW -> physical 10x20 in NAT2.
        tile = decoded["nat2"]["tiles"][0]
        self.assertEqual((tile["w"], tile["h"]), (10, 20))
        page = decoded["nat2"]["pages"][tile["page"]]
        pw = page["width"]
        p_off = page["pixel_offset"]
        nat2 = res.nat2_bytes
        assert nat2 is not None

        def px_at(x: int, y: int) -> tuple[int, int, int, int]:
            o = p_off + (y * pw + x) * 4
            return tuple(nat2[o:o + 4])  # type: ignore[return-value]

        tx, ty = tile["x"], tile["y"]
        # After 90 deg CW rotation:
        # Original TL (Red) -> Rotated TR (tx + 9, ty)
        # Original TR (Green) -> Rotated BR (tx + 9, ty + 19)
        # Original BR (Yellow) -> Rotated BL (tx, ty + 19)
        # Original BL (Blue) -> Rotated TL (tx, ty)
        self.assertEqual(px_at(tx + 9, ty), (240, 0, 0, 255))
        self.assertEqual(px_at(tx + 9, ty + 19), (0, 240, 0, 255))
        self.assertEqual(px_at(tx, ty + 19), (240, 240, 0, 255))
        self.assertEqual(px_at(tx, ty), (0, 0, 240, 255))
        # Verify 1px extrusion copied rotated corners accurately.
        self.assertEqual(px_at(tx - 1, ty - 1), (0, 0, 240, 255))
        self.assertEqual(px_at(tx + 10, ty - 1), (240, 0, 0, 255))
        self.assertEqual(px_at(tx + 10, ty + 20), (0, 240, 0, 255))
        self.assertEqual(px_at(tx - 1, ty + 20), (240, 240, 0, 255))

    def test_order_independence_contour_and_transparent_spritemap(self):
        # Two slices from one source texture in opposite order -> byte-identical NSM1 + NAT2.
        src_nrg1 = _solid_nrg1(32, 16, (100, 150, 200, 255))
        sp_a = {"guid": "00300000000000a1", "sourceTexture": "0030000000000010", "slice": [0, 0, 16, 16]}
        sp_b = {"guid": "00300000000000b2", "sourceTexture": "0030000000000010", "slice": [16, 0, 16, 16],
                "pivot": [0.5, 0.25], "pivotOrigin": "bottom_left"}
        r1 = bake_sprite_map({"atlasGuid": "00300000000000f0", "sprites": [sp_a, sp_b]}, {0x0030000000000010: src_nrg1})
        r2 = bake_sprite_map({"atlasGuid": "00300000000000f0", "sprites": [sp_b, sp_a]}, {0x0030000000000010: src_nrg1})
        self.assertEqual(r1.nsm1_body, r2.nsm1_body)
        self.assertEqual(r1.nat2_bytes, r2.nat2_bytes)
        dec = decode_and_validate_nsm1(r1.nsm1_body, r1.nat2_bytes)
        self.assertEqual(dec["rows"][1]["pivot"], (0.5, 0.75))  # converted bottom_left -> top_left

        # L-shape 6-point tight contour (sprite.md §4.2): 4 triangles, 12 indices, area 28.
        l_poly = [(0, 0), (8, 0), (8, 2), (2, 2), (2, 8), (0, 8)]
        verts, indices = triangulate_contour(l_poly, 16, 16)
        self.assertEqual(len(verts), 6)
        self.assertEqual(len(indices), 12)
        area = 0.0
        for i in range(0, len(indices), 3):
            a, b, c = verts[indices[i]], verts[indices[i + 1]], verts[indices[i + 2]]
            area += abs((b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])) * 0.5
        self.assertAlmostEqual(area, 28.0, places=5)

        # Bow-tie self-intersecting polygon rejected.
        with self.assertRaises(CookError) as exc:
            triangulate_contour([(0, 0), (8, 8), (8, 0), (0, 8)], 16, 16)
        self.assertEqual(exc.exception.diagnostic["code"], "self_intersecting_contour")

        # All-transparent SpriteMap emits zero atlas GUID, zero NAT2 digest, no NAT2 blob.
        empty_nrg1 = _solid_nrg1(8, 8, (0, 0, 0, 0))
        res_t = bake_sprite_map(
            {"sprites": [{"guid": "00300000000000c1", "sourceTexture": "0030000000000011"}]},
            {0x0030000000000011: empty_nrg1},
        )
        self.assertIsNone(res_t.nat2_bytes)
        self.assertEqual(res_t.atlas_guid, 0)
        dec_t = decode_and_validate_nsm1(res_t.nsm1_body, None)
        self.assertEqual(dec_t["rows"][0]["flags"], NSM1_FLAG_TRANSPARENT)

    def test_nat2_negative_vectors(self):
        src_nrg1 = _solid_nrg1(4, 4, (10, 20, 30, 255))
        # Force 2 pages (maxSize=6 fits 1 4x4 tile per page with 1px extrude).
        res = bake_sprite_map(
            {
                "atlasGuid": "00300000000000f1",
                "maxSize": 6,
                "maxPages": 4,
                "sprites": [
                    {"guid": "0030000000000001", "sourceTexture": "0030000000000010"},
                    {"guid": "0030000000000002", "sourceTexture": "0030000000000010"},
                ],
            },
            {0x0030000000000010: src_nrg1},
        )
        assert res.nat2_bytes is not None
        nat = res.nat2_bytes
        validate_nat2(nat)

        # Page 1 pixel offset - 1 -> rejected.
        bad_off = bytearray(nat)
        p1_off = struct.unpack_from("<I", bad_off, 20 + 16 + 4)[0]
        struct.pack_into("<I", bad_off, 20 + 16 + 4, p1_off - 1)
        with self.assertRaises(CookError) as exc:
            validate_nat2(bytes(bad_off))
        self.assertEqual(exc.exception.diagnostic["code"], "nat2_page_offset_invalid")

        # Last tile page index OOB -> rejected.
        bad_pg = bytearray(nat)
        struct.pack_into("<H", bad_pg, 20 + 2 * 16 + 20 + 16, 2)
        with self.assertRaises(CookError) as exc:
            validate_nat2(bytes(bad_pg))
        self.assertEqual(exc.exception.diagnostic["code"], "nat2_tile_page_oob")

        # Truncate last byte -> rejected.
        with self.assertRaises(CookError) as exc:
            validate_nat2(nat[:-1])
        self.assertEqual(exc.exception.diagnostic["code"], "nat2_page_offset_invalid")


class P09PrefabTreeTests(unittest.TestCase):
    def test_dual_weapon_variant_golden_vector_and_uuid_derivation(self):
        docs = _dual_weapon_docs()
        res = bake_prefab_tree(0x0020000000000002, docs)
        self.assertEqual(len(res.nptr_body), 568)
        self.assertEqual(res.nptr_body[552:556].hex(), "0000803e")
        wrapped = wrap_nbl1(res.nptr_body)
        self.assertEqual(len(wrapped), 572)
        self.assertEqual(
            digest(wrapped),
            "665daa8d87bef4db50d46f0bda164ec0b1d8f1271d8ab0db0f975258fb5406f6",
        )

        dec = decode_and_validate_nptr(res.nptr_body)
        self.assertEqual(len(dec["nodes"]), 3)
        self.assertEqual(dec["refs"][0]["node"], 1)
        self.assertEqual(dec["refs"][1]["node"], 2)
        self.assertEqual(dec["components"][0]["fields"][0]["value"], (1.0, 1.0, 1.0, 1.0))
        self.assertEqual(dec["components"][1]["fields"][0]["value"], (1.0, 0.25, 0.25, 1.0))

        # Swapping include order keeps right-weapon override bound to site 3, NOT left weapon.
        docs_swapped = _dual_weapon_docs()
        docs_swapped[0x0020000000000003]["includes"][0]["order"] = 1
        docs_swapped[0x0020000000000003]["includes"][1]["order"] = 0
        res_swapped = bake_prefab_tree(0x0020000000000002, docs_swapped)
        dec_swapped = decode_and_validate_nptr(res_swapped.nptr_body)
        # Now node 1 is site 3 (right weapon, tinted) and node 2 is site 2 (left weapon, white).
        self.assertEqual(dec_swapped["nodes"][1]["sites"], ((0, 3),))
        self.assertEqual(dec_swapped["components"][0]["fields"][0]["value"], (1.0, 0.25, 0.25, 1.0))
        self.assertEqual(dec_swapped["nodes"][2]["sites"], ((0, 2),))
        self.assertEqual(dec_swapped["components"][1]["fields"][0]["value"], (1.0, 1.0, 1.0, 1.0))

        # Verify Mix64 v1 instance UUID golden vectors (components.md).
        root_g = 0x0020000000000002
        self.assertEqual(
            derive_instance_uuid(7, 41, root_g, [], (0, 1)),
            (0x06577ce0bf6aa292, 0xad0bdf9483ac0e61),
        )
        self.assertEqual(
            derive_instance_uuid(7, 41, root_g, [(0, 2)], (0, 9)),
            (0x68d3c2ea50d622fb, 0x84f9edaa20dbf365),
        )
        self.assertEqual(
            derive_instance_uuid(7, 41, root_g, [(0, 3)], (0, 9)),
            (0x74febb0f231c2ece, 0x16398d6dd56676d1),
        )
        self.assertEqual(
            derive_instance_uuid(7, 42, root_g, [(0, 3)], (0, 9)),
            (0x52c579ef3b6fba7e, 0xffa963a1717dd05a),
        )

    def test_prefab_tree_override_errors_and_field_type_scoping(self):
        # Scalar override on vec4 field -> rejected.
        bad_type = _dual_weapon_docs()
        bad_type[0x0020000000000002]["overrides"][0]["value"] = 42
        with self.assertRaises(CookError) as exc:
            bake_prefab_tree(0x0020000000000002, bad_type)
        self.assertEqual(exc.exception.diagnostic["code"], "override_field_type_mismatch")

        # Duplicate override in same layer -> rejected.
        bad_dup = _dual_weapon_docs()
        bad_dup[0x0020000000000002]["overrides"].append(dict(bad_dup[0x0020000000000002]["overrides"][0]))
        with self.assertRaises(CookError) as exc:
            bake_prefab_tree(0x0020000000000002, bad_dup)
        self.assertEqual(exc.exception.diagnostic["code"], "duplicate_override")

        # Override targeting removed node -> rejected.
        bad_del = _dual_weapon_docs()
        bad_del[0x0020000000000002]["overrides"].insert(0, {
            "op": "remove_node",
            "sites": ["00000000-0000-0000-0000-000000000003"],
            "node": "00000000-0000-0000-0000-000000000009",
        })
        with self.assertRaises(CookError) as exc:
            bake_prefab_tree(0x0020000000000002, bad_del)
        self.assertEqual(exc.exception.diagnostic["code"], "override_deleted_node")

        # Cyclic prefab include -> rejected.
        bad_cyc = _dual_weapon_docs()
        bad_cyc[0x0020000000000004]["includes"] = [{
            "site": "00000000-0000-0000-0000-000000000005",
            "parent": "00000000-0000-0000-0000-000000000009",
            "order": 0,
            "asset": "0020000000000003",
        }]
        with self.assertRaises(CookError) as exc:
            bake_prefab_tree(0x0020000000000002, bad_cyc)
        self.assertEqual(exc.exception.diagnostic["code"], "prefab_cycle")

        # Birth attribute component using field 101 as i64=42 alongside weapon component using field 101 as vec4.
        birth_doc = _dual_weapon_docs()
        birth_doc[0x0020000000000003]["nodes"][0]["components"] = [{
            "key": "0000000000000008",
            "type": "0000000000000042",
            "version": 1,
            "fields": {"101": 42},
        }]
        dec = decode_and_validate_nptr(bake_prefab_tree(0x0020000000000002, birth_doc).nptr_body)
        self.assertEqual(dec["components"][0]["fields"][0]["value"], 42)
        self.assertEqual(dec["components"][2]["fields"][0]["value"], (1.0, 0.25, 0.25, 1.0))


class P09PresentationCookAndEffectHookTests(unittest.TestCase):
    def setUp(self):
        OUT_ROOT.mkdir(parents=True, exist_ok=True)
        tmp = tempfile.TemporaryDirectory(prefix="p09-case-", dir=OUT_ROOT)
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.src = self.root / "src"
        self.out = self.root / "out"
        self.cache = self.root / "cache"
        self.work = self.root / "work"
        self.src.mkdir()
        self.tool = EffectCompilerTool(
            executable=MOCK_HOST,
            build_digest=MOCK_BUILD_DIGEST,
            command_prefix=(sys.executable, "-B"),
        )

    def _populate_7entry_effect_project(self, src_dir: Path, *, reverse_order: bool = False) -> None:
        items = [
            ("tex_halo.png", "Texture", "ab00000000000201", _solid_png(4, 4, (255, 255, 255, 255))),
            ("tex_smoke.png", "Texture", "ab00000000000202", _solid_png(4, 4, (180, 180, 180, 200))),
            ("tex_spark.png", "Texture", "ab00000000000203", _solid_png(4, 4, (255, 200, 50, 255))),
            ("tex_trail.png", "Texture", "ab00000000000204", _solid_png(4, 4, (50, 200, 255, 255))),
            ("mat_add.mat.json", "Material", "ab00000000000101", canonical({
                "schema": 1, "asset": "ab00000000000101", "materialId": "vfx.add",
                "passId": "add.quad", "blend": "Additive", "fields": [],
            })),
            ("mat_pma.mat.json", "Material", "ab00000000000102", canonical({
                "schema": 1, "asset": "ab00000000000102", "materialId": "vfx.pma",
                "passId": "pma.quad_trail", "blend": "Premul", "fields": [],
            })),
            ("slash.effect.json", "Effect", "ab00000000000001", _four_node_effect_source_bytes()),
        ]
        if reverse_order:
            items = list(reversed(items))
        for fname, kind, g_hex, raw in items:
            (src_dir / fname).write_bytes(raw)
            register(src_dir, fname, kind, asset_id=g_hex)

    def test_7entry_effect_catalog_closure_delta_cache_invalidation_and_readback_on_hit(self):
        self._populate_7entry_effect_project(self.src)
        log_path = self.root / "hook.log"
        old_log = os.environ.get("MOCK_P12_LOG")
        os.environ["MOCK_P12_LOG"] = str(log_path)
        self.addCleanup(lambda: os.environ.pop("MOCK_P12_LOG", None) if old_log is None else os.environ.__setitem__("MOCK_P12_LOG", old_log))

        # Cold cook: 7 records, 6 edges, 1 root, 620-byte NPAC catalog, 1092-byte NBL1+NEF1.
        rep1 = cook_presentation(
            self.src, self.out, self.cache, "web_webgl2",
            roots=["ab00000000000001"],
            effect_tool=self.tool,
            work_root=self.work,
        )
        self.assertEqual(len(rep1.catalog_path.read_bytes()), 620)
        self.assertEqual(list(rep1.decoded.topo_order), [1, 2, 3, 4, 5, 6, 0])
        self.assertEqual(len(rep1.rebuilt), 7)
        self.assertEqual(len(rep1.hits), 0)
        eff_rec = rep1.decoded.records[0]
        self.assertEqual(eff_rec.payload_bytes, 1092)
        self.assertEqual(eff_rec.sha256.hex(), "af7eac9417e902e748ad3b3b8d5224ee0b3254bd9f140ec7f0cc11e1aae9cadb")
        self.assertEqual(log_path.read_text(encoding="utf-8").splitlines(), ["scan", "compile", "verify"])

        # Warm rebuild: 100% cache hit, identical catalog/contentVersion, AND native verify STILL executes!
        log_path.unlink()
        rep2 = cook_presentation(
            self.src, self.out, self.cache, "web_webgl2",
            roots=["ab00000000000001"],
            effect_tool=self.tool,
            work_root=self.work,
        )
        self.assertEqual(len(rep2.hits), 7)
        self.assertEqual(len(rep2.rebuilt), 0)
        self.assertEqual(rep2.catalog_sha256, rep1.catalog_sha256)
        self.assertEqual(rep2.payload_sha256, rep1.payload_sha256)
        self.assertEqual([r.content_version for r in rep2.decoded.records], [1] * 7)
        self.assertEqual(log_path.read_text(encoding="utf-8").splitlines(), ["scan", "verify"])

        # Mutate smoke texture (record 4, ab00000000000202): ONLY rows 0 and 4 closure digests change!
        (self.src / "tex_smoke.png").write_bytes(_solid_png(4, 4, (90, 90, 90, 255)))
        rep3 = cook_presentation(
            self.src, self.out, self.cache, "web_webgl2",
            roots=["ab00000000000001"],
            effect_tool=self.tool,
            work_root=self.work,
        )
        self.assertEqual(set(rep3.rebuilt), {"ab00000000000202", "ab00000000000001"})
        self.assertEqual(len(rep3.hits), 5)
        changed_idx = [
            i for i, r in enumerate(rep3.decoded.records)
            if rep3.closure_digests[r.key] != rep1.closure_digests[r.key]
        ]
        unchanged_idx = [
            i for i, r in enumerate(rep3.decoded.records)
            if rep3.closure_digests[r.key] == rep1.closure_digests[r.key]
        ]
        self.assertEqual(changed_idx, [0, 4])
        self.assertEqual(unchanged_idx, [1, 2, 3, 5, 6])
        self.assertEqual(rep3.decoded.records[4].content_version, 2)
        self.assertEqual(rep3.decoded.records[0].content_version, 2)
        self.assertEqual(rep3.decoded.records[6].content_version, 1)

        # Mutate LAST texture (record 6, ab00000000000204): invalidates cache for texture + Effect!
        (self.src / "tex_trail.png").write_bytes(_solid_png(4, 4, (10, 250, 120, 255)))
        rep4 = cook_presentation(
            self.src, self.out, self.cache, "web_webgl2",
            roots=["ab00000000000001"],
            effect_tool=self.tool,
            work_root=self.work,
        )
        self.assertEqual(set(rep4.rebuilt), {"ab00000000000204", "ab00000000000001"})

    def test_corrupted_cache_corrupted_payload_and_tool_guard_never_activate(self):
        self._populate_7entry_effect_project(self.src)
        good = cook_presentation(
            self.src, self.out, self.cache, "web_webgl2",
            roots=["ab00000000000001"],
            effect_tool=self.tool,
            work_root=self.work,
        )
        good_cat = good.catalog_path.read_bytes()
        good_pay = good.payload_path.read_bytes()

        # 1. Corrupt all cache files -> automatically detected, rebuilt, never activated corrupted!
        for cf in self.cache.glob("*.pcache"):
            cf.write_bytes(b"CORRUPTED_CACHE_BYTES" * 16)
        recovered = cook_presentation(
            self.src, self.out, self.cache, "web_webgl2",
            roots=["ab00000000000001"],
            effect_tool=self.tool,
            work_root=self.work,
        )
        self.assertEqual(len(recovered.rebuilt), 7)
        self.assertEqual(recovered.catalog_path.read_bytes(), good_cat)

        # 2. Compiler build digest mismatch -> rejected, previous publication preserved.
        bad_digest_tool = EffectCompilerTool(
            executable=MOCK_HOST,
            build_digest="wrong-digest-" + ("0" * 51),
            command_prefix=(sys.executable, "-B"),
        )
        with self.assertRaises(CookError) as exc:
            cook_presentation(
                self.src, self.out, self.cache, "web_webgl2",
                roots=["ab00000000000001"],
                effect_tool=bad_digest_tool,
                clean=True,
                work_root=self.work,
            )
        self.assertEqual(exc.exception.diagnostic["code"], "effect_tool_digest_mismatch")
        self.assertEqual(good.catalog_path.read_bytes(), good_cat)
        self.assertEqual(good.payload_path.read_bytes(), good_pay)

        # 3. Rogue host tool vectors: path_escape, corrupt_v_count (offset 132), corrupt_o3_v_span (offset 752),
        #    drop_last_dep, verify_fail -> all rejected cleanly and preserve previous good catalog!
        for inject_mode, expected_code in (
            ("path_escape", "effect_tool_path_escape"),
            ("corrupt_v_count", "nef1_section_bounds"),
            ("corrupt_o3_v_span", "nef1_output_v_span_oob"),
            ("drop_last_dep", "effect_dependency_mismatch_between_scan_and_compile"),
            ("verify_fail", "effect_tool_failed"),
        ):
            with self.subTest(inject=inject_mode):
                os.environ["MOCK_P12_INJECT"] = inject_mode
                try:
                    with self.assertRaises(CookError) as exc:
                        cook_presentation(
                            self.src, self.out, self.cache, "web_webgl2",
                            roots=["ab00000000000001"],
                            effect_tool=self.tool,
                            clean=True,
                            work_root=self.work,
                        )
                    self.assertEqual(exc.exception.diagnostic["code"], expected_code)
                    self.assertEqual(good.catalog_path.read_bytes(), good_cat)
                    self.assertEqual(good.payload_path.read_bytes(), good_pay)
                finally:
                    os.environ.pop("MOCK_P12_INJECT", None)

        # 4. Parent ID 99 in effect source -> fails scan with exact fieldPath diagnostic!
        bad_eff = json.loads(_four_node_effect_source_bytes().decode("utf-8"))
        bad_eff["emitters"][2]["onDeath"]["source"] = 99
        (self.src / "slash.effect.json").write_bytes(canonical(bad_eff))
        with self.assertRaises(CookError) as exc:
            cook_presentation(
                self.src, self.out, self.cache, "web_webgl2",
                roots=["ab00000000000001"],
                effect_tool=self.tool,
                work_root=self.work,
            )
        self.assertEqual(exc.exception.diagnostic["code"], "effect_tool_failed")
        self.assertEqual(exc.exception.diagnostic["diagnostics"][0]["fieldPath"], "/emitters/2/onDeath/source")
        self.assertEqual(good.catalog_path.read_bytes(), good_cat)

        # 5. Edge/body mismatch negative from catalog_effect_7entry_v1.json (drop edge 4, list 4 as root).
        # Build an NPAC where record 0 drops edge to record 4, while record 4 is added to roots.
        entries = []
        for idx, rec in enumerate(good.decoded.records):
            deps = tuple(good.decoded.records[di].key for di in rec.dependencies if not (idx == 0 and di == 4))
            entries.append(CatalogInput(
                rec.guid, rec.variant, rec.kind, rec.body_version, rec.content_version,
                good.decoded.payload_for(rec, good_pay), deps,
            ))
        bad_edge_cat, bad_edge_pay, _ = encode_catalog(
            entries,
            [(0xab00000000000001, 0), (0xab00000000000202, 0)],
        )
        with self.assertRaises(CookError) as exc:
            validate_catalog_deep(bad_edge_cat, bad_edge_pay)
        self.assertEqual(exc.exception.diagnostic["code"], "effect_catalog_edge_mismatch")

    def test_clean_determinism_reversed_registration_and_cli_integration(self):
        src_a = self.root / "src_a"
        src_b = self.root / "src_b"
        src_a.mkdir()
        src_b.mkdir()
        self._populate_7entry_effect_project(src_a, reverse_order=False)
        self._populate_7entry_effect_project(src_b, reverse_order=True)

        # Also add PrefabTree, SpriteMap, and Material with fields (hero.fx from material.md §2.2).
        for sdir, rev in ((src_a, False), (src_b, True)):
            docs = _dual_weapon_docs()
            p_items = [
                ("weapon.ptree.json", "0020000000000004", docs[0x0020000000000004]),
                ("hero.ptree.json", "0020000000000003", docs[0x0020000000000003]),
                ("hero_red.ptree.json", "0020000000000002", docs[0x0020000000000002]),
            ]
            if rev:
                p_items.reverse()
            for fn, gid, doc in p_items:
                (sdir / fn).write_bytes(canonical(doc))
                register(sdir, fn, "PrefabTree", asset_id=gid)

            (sdir / "sheet.png").write_bytes(_solid_png(32, 16, (80, 120, 200, 255)))
            register(sdir, "sheet.png", "Texture", asset_id="0030000000000010")
            sprites = [
                {"guid": "0030000000000001", "sourceTexture": "0030000000000010", "slice": [0, 0, 16, 16]},
                {"guid": "0030000000000002", "sourceTexture": "0030000000000010", "slice": [16, 0, 16, 16]},
            ]
            if rev:
                sprites.reverse()
            (sdir / "hero.smap.json").write_bytes(canonical({
                "schema": 1, "atlasGuid": "0030000000000099", "maxSize": 64, "sprites": sprites,
            }))
            register(sdir, "hero.smap.json", "SpriteMap", asset_id="0030000000000080")

            (sdir / "mask.png").write_bytes(_solid_png(4, 4, (255, 255, 255, 255)))
            register(sdir, "mask.png", "Texture", asset_id="0000000000000043")
            (sdir / "hero_fx.mat.json").write_bytes(canonical({
                "schema": 1,
                "asset": "0000000000000042",
                "materialId": "hero.fx",
                "passId": "pma.inline",
                "blend": "Premul",
                "fixedBlockBytes": 16,
                "fields": [
                    {"id": 1, "type": "vec4", "frequency": "fixed_block", "encoding": "straight_rgba",
                     "slot": 0, "offset": 0, "size": 16, "default": [1, 1, 1, 1]},
                    {"id": 2, "type": "texture", "frequency": "fixed_texture", "encoding": "raw",
                     "slot": 1, "defaultTexture": "0000000000000043"},
                    {"id": 3, "type": "unorm8", "frequency": "inline_word", "encoding": "unorm8_0_1",
                     "offset": 0, "size": 8, "default": 0.0, "min": 0.0, "max": 1.0},
                    {"id": 4, "type": "unorm8", "frequency": "inline_word", "encoding": "unorm8_0_1",
                     "offset": 8, "size": 8, "default": 0.0, "min": 0.0, "max": 1.0},
                    {"id": 5, "type": "unorm8", "frequency": "inline_word", "encoding": "unorm8_0_1",
                     "offset": 16, "size": 8, "default": 1.0, "min": 0.0, "max": 1.0},
                    {"id": 6, "type": "u32", "frequency": "inline_word", "encoding": "enum_u32",
                     "offset": 24, "size": 8, "default": 0, "min": 0.0, "max": 1.0},
                ],
            }))
            register(sdir, "hero_fx.mat.json", "Material", asset_id="0000000000000042")

        rep_a = cook_presentation(
            src_a, self.root / "out_a", self.root / "cache_a", "windows_d3d12",
            effect_tool=self.tool, clean=True, work_root=self.work,
        )
        rep_b = cook_presentation(
            src_b, self.root / "out_b", self.root / "cache_b", "windows_d3d12",
            effect_tool=self.tool, clean=True, work_root=self.work,
        )
        self.assertEqual(rep_a.catalog_path.read_bytes(), rep_b.catalog_path.read_bytes())
        self.assertEqual(rep_a.payload_path.read_bytes(), rep_b.payload_path.read_bytes())
        self.assertEqual(rep_a.manifest_path.read_bytes(), rep_b.manifest_path.read_bytes())

        # Spine entry rejected when allow_spine=False, accepted when allow_spine=True.
        (src_a / "hero.spine").write_bytes(b"SPN1-MOCK-PAYLOAD")
        register(src_a, "hero.spine", "Spine", asset_id="0040000000000001")
        with self.assertRaises(CookError) as exc:
            cook_presentation(src_a, self.root / "out_sp", self.root / "cache_sp", "web_webgl2",
                              effect_tool=self.tool, work_root=self.work)
        self.assertEqual(exc.exception.diagnostic["code"], "spine_extension_disabled")
        rep_sp = cook_presentation(src_a, self.root / "out_sp", self.root / "cache_sp", "web_webgl2",
                                   effect_tool=self.tool, allow_spine=True, work_root=self.work)
        self.assertIn((0x0040000000000001, 0), rep_sp.decoded.by_key)

        # CLI integration: baker.py cook-presentation on empty dir with --allow-empty.
        empty_src = self.root / "empty_src"
        empty_src.mkdir()
        cli_out = self.root / "cli_out"
        cli_cache = self.root / "cli_cache"
        proc = subprocess.run(
            [sys.executable, "-B", str(BAKER_ROOT / "baker.py"), "cook-presentation",
             str(empty_src), "--output", str(cli_out), "--cache", str(cli_cache),
             "--profile", "web_webgl2", "--allow-empty"],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        reply = json.loads(proc.stdout)
        self.assertEqual(reply["catalogSha256"], "a59dd15094e5085e1ab7aefb492ddc9f8c18be2b76d53a441b002f980e2dcfd7")

    @unittest.skipUnless(
        os.environ.get("NOVA_P12_COOK_CLI") and Path(os.environ["NOVA_P12_COOK_CLI"]).is_file(),
        "Set NOVA_P12_COOK_CLI to compiled P12 nova_vfx_cook_cli binary for live native integration test",
    )
    def test_live_p12_native_cli_scan_compile_readback_and_negatives(self):
        cli_path = Path(os.environ["NOVA_P12_COOK_CLI"]).resolve()
        cmd_prefix = ("node",) if cli_path.suffix.lower() == ".js" else ()
        live_tool = EffectCompilerTool.for_p12_cli(cli_path, command_prefix=cmd_prefix)

        self._populate_7entry_effect_project(self.src)
        # The same host executable can emit synthetic reflection for the
        # golden test. Never publish that variant from a production cache hit.
        test_tool = EffectCompilerTool.for_p12_cli(cli_path, command_prefix=cmd_prefix, use_test_reflection=True)
        self.assertFalse(live_tool.use_test_reflection)
        self.assertEqual(test_tool.build_digest, live_tool.build_digest)
        golden = cook_presentation(
            self.src, self.out, self.cache, "web_webgl2",
            roots=["ab00000000000001"], effect_tool=test_tool, work_root=self.work,
        )
        self.assertEqual(len(golden.rebuilt), 7)
        eff_rec = golden.decoded.records[0]
        self.assertEqual(eff_rec.payload_bytes, 1092)
        self.assertEqual(eff_rec.sha256.hex(), "af7eac9417e902e748ad3b3b8d5224ee0b3254bd9f140ec7f0cc11e1aae9cadb")
        rep1 = cook_presentation(
            self.src, self.out, self.cache, "web_webgl2",
            roots=["ab00000000000001"],
            effect_tool=live_tool,
            work_root=self.work,
        )
        self.assertEqual(len(rep1.catalog_path.read_bytes()), 620)
        self.assertEqual(set(rep1.rebuilt), {"ab00000000000001"})
        self.assertNotEqual(rep1.payload_sha256, golden.payload_sha256)
        self.assertNotEqual(rep1.decoded.records[0].sha256, eff_rec.sha256)

        # Warm rebuild: 7/7 cache hits + live native readback passes.
        rep2 = cook_presentation(
            self.src, self.out, self.cache, "web_webgl2",
            roots=["ab00000000000001"],
            effect_tool=live_tool,
            work_root=self.work,
        )
        self.assertEqual(len(rep2.hits), 7)
        self.assertEqual(rep2.catalog_sha256, rep1.catalog_sha256)

        golden_again = cook_presentation(
            self.src, self.out, self.cache, "web_webgl2",
            roots=["ab00000000000001"], effect_tool=test_tool, work_root=self.work,
        )
        self.assertEqual(len(golden_again.hits), 7)
        self.assertEqual(golden_again.payload_sha256, golden.payload_sha256)

        # Mutate last texture (0204): invalidates texture + effect, recomputes ONLY rows 0 & 6 closures.
        (self.src / "tex_trail.png").write_bytes(_solid_png(4, 4, (20, 240, 180, 255)))
        rep3 = cook_presentation(
            self.src, self.out, self.cache, "web_webgl2",
            roots=["ab00000000000001"],
            effect_tool=live_tool,
            work_root=self.work,
        )
        self.assertEqual(set(rep3.rebuilt), {"ab00000000000204", "ab00000000000001"})
        changed_idx = [
            i for i, r in enumerate(rep3.decoded.records)
            if rep3.closure_digests[r.key] != rep1.closure_digests[r.key]
        ]
        self.assertEqual(changed_idx, [0, 6])

        # Binary digest mismatch rejected before launch.
        with self.assertRaises(CookError) as exc:
            EffectCompilerTool.for_p12_cli(cli_path, build_digest="0" * 64, command_prefix=cmd_prefix)
        self.assertEqual(exc.exception.diagnostic["code"], "effect_tool_digest_mismatch")

        # Parent ID 99 rejected by LIVE native P12 scanner with exact fieldPath, preserving last publication.
        good_cat = rep3.catalog_path.read_bytes()
        bad_eff = json.loads(_four_node_effect_source_bytes().decode("utf-8"))
        bad_eff["emitters"][2]["onDeath"]["source"] = 99
        (self.src / "slash.effect.json").write_bytes(canonical(bad_eff))
        with self.assertRaises(CookError) as exc:
            cook_presentation(
                self.src, self.out, self.cache, "web_webgl2",
                roots=["ab00000000000001"],
                effect_tool=live_tool,
                work_root=self.work,
            )
        self.assertEqual(exc.exception.diagnostic["code"], "effect_tool_failed")
        self.assertTrue(exc.exception.diagnostic["diagnostics"])
        self.assertEqual(exc.exception.diagnostic["diagnostics"][0]["fieldPath"], "/emitters/2/onDeath/source")
        self.assertEqual(rep3.catalog_path.read_bytes(), good_cat)

        # CLI test: baker.py cook-presentation --effect-compiler <native exe> (when native binary, not .js).
        if not cmd_prefix:
            (self.src / "slash.effect.json").write_bytes(_four_node_effect_source_bytes())
            cli_out = self.root / "live_cli_out"
            cli_cache = self.root / "live_cli_cache"
            proc = subprocess.run(
                [sys.executable, "-B", str(BAKER_ROOT / "baker.py"), "cook-presentation",
                 str(self.src), "--output", str(cli_out), "--cache", str(cli_cache),
                 "--profile", "web_webgl2", "--root", "ab00000000000001",
                 "--effect-compiler", str(cli_path), "--effect-compiler-digest", live_tool.build_digest],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr)
            reply = json.loads(proc.stdout)
            self.assertEqual(len((cli_out / "catalog.npac").read_bytes()), 620)
            self.assertEqual(reply["payloadSha256"], rep3.payload_sha256)
            # Re-running via CLI with the shared cache (same contentVersion history) matches rep3 catalog bit-for-bit!
            cli_out_warm = self.root / "live_cli_out_warm"
            proc_warm = subprocess.run(
                [sys.executable, "-B", str(BAKER_ROOT / "baker.py"), "cook-presentation",
                 str(self.src), "--output", str(cli_out_warm), "--cache", str(self.cache),
                 "--profile", "web_webgl2", "--root", "ab00000000000001",
                 "--effect-compiler", str(cli_path), "--effect-compiler-digest", live_tool.build_digest],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(proc_warm.returncode, 0, proc_warm.stderr)
            reply_warm = json.loads(proc_warm.stdout)
            self.assertEqual(reply_warm["catalogSha256"], rep3.catalog_sha256)
            self.assertEqual(reply_warm["payloadSha256"], rep3.payload_sha256)


if __name__ == "__main__":
    unittest.main()
