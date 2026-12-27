"""HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED: Target::Ios (target code 4) content cooking,
NPK1/NBL1 binary layout verification, catalog readback, 4-target cache-key partitioning,
ABI 1 vs 3 separation, and truncated/tampered pack rejection.

Scope boundary: exercises host-side Python baker (library_catalog.py & ImportCache) for
target="ios" (code 4) only. Makes zero macOS/Xcode compilation, IPA packaging, or
physical iOS device execution claims.
"""
from copy import deepcopy
from hashlib import sha256
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[3]
for _path in (ROOT / "tests/library/build", ROOT / "tools/asset_baker"):
    _text = str(_path)
    if _text not in sys.path:
        sys.path.insert(0, _text)

from nova_baker import library_catalog
from nova_baker.library_cache import ImportCache
from nova_baker.library_catalog import read_catalog, write_catalog
from nova_baker.library_graph import build_import_graph
from nova_baker.library_groups import resolve_groups
from nova_baker.library_types import check_resources
from nova_baker.registry import CookError, canonical
from nova_baker.source_index import scan_project
from project_fixture import BLADE, MAIN, PREVIEW, write_project


# Independent v1 binary struct decoders matching NovaEngine's NPK1 / NBL1 contract.
PACK_HEADER = struct.Struct("<4sHBBII32s32s")
BLOCK_HEADER = struct.Struct("<4sHBBQII")
TARGET_CODES = {"windows": 1, "web": 2, "android": 3, "ios": 4}
GROUP_CODES = {"startup": 1, "onDemand": 2}
IOS_TARGET_CODE = 4
V05_GUIDS = {BLADE, MAIN, PREVIEW}
RED = bytes((255, 0, 0, 255))


def _read_json(path: Path) -> dict:
    return json.loads(path.read_bytes())


def _snapshot(directory: Path) -> dict[str, bytes]:
    return {p.relative_to(directory).as_posix(): p.read_bytes()
            for p in directory.rglob("*") if p.is_file()}


def _semantic_binding(catalog: dict) -> bytes:
    unsealed = deepcopy(catalog)
    for pack in unsealed["packs"].values():
        pack.pop("sha256", None)
    return sha256(canonical(unsealed)).digest()


def _reseal_candidate(directory: Path, catalog: dict, packs: dict[str, bytearray]) -> None:
    """Refresh semantic binding and pack digests so stale hashes cannot mask structural faults."""
    binding = _semantic_binding(catalog)
    for group, raw in packs.items():
        raw[PACK_HEADER.size - 32:PACK_HEADER.size] = binding
        catalog["packs"][group]["sha256"] = sha256(raw).hexdigest()
        (directory / (group + ".pack")).write_bytes(raw)
    (directory / "catalog.json").write_bytes(canonical(catalog))


_RESOURCE_DESCRIPTIONS = {
    "resourceTypes": {
        "Texture": {"typeGuid": "b500000000000001", "module": "Resources", "fields": {}},
        "Prefab": {
            "typeGuid": "b500000000000002",
            "module": "Scene",
            "fields": {
                "image": {"stableFieldId": "1", "target": "Texture", "requireLocal": True},
                "prefab": {"stableFieldId": "2", "target": "Prefab", "requireLocal": False},
            },
        },
    },
    "types": {},
}
_V05_TOOL_PLAN = {"target": "tool", "types": [], "modules": ["RuntimeCore", "Resources", "Scene", "Renderer2D"]}


def _v05_edges(index) -> list[dict]:
    """Resolve canonical V05 Texture and Prefab edges via nova_baker.library_types."""
    return check_resources(index, _V05_TOOL_PLAN, _RESOURCE_DESCRIPTIONS)


def _compatibility(target: str, *, profile: str = "development", abi: int = 1) -> str:
    return sha256(canonical({
        "format": 1,
        "target": target,
        "profile": profile,
        "abi": abi,
        "schema": 1,
    })).hexdigest()


class IosTargetCookTests(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory(prefix="nova-ios-cook-")
        self.addCleanup(scratch.cleanup)
        self.work = Path(scratch.name)
        self.project = write_project(self.work / "project")
        self.cache = self.work / "cache"

    def _reject(self, code: str, fn, *args, field=None, path=None, **kwargs) -> dict:
        with self.assertRaises(CookError) as ctx:
            fn(*args, **kwargs)
        diag = ctx.exception.diagnostic
        self.assertEqual(diag["code"], code, diag)
        if field is not None:
            self.assertEqual(diag.get("field"), field, diag)
        if path is not None:
            self.assertEqual(diag.get("path"), path, diag)
        return diag

    def _cook(self, stage: Path, *, project: Path | None = None, target: str = "ios",
              profile: str = "development", abi: int = 1, cache_root: Path | None = None):
        index = scan_project(project or self.project)
        graph = build_import_graph(index, resolve_groups(index), _v05_edges(index))
        compat = _compatibility(target, profile=profile, abi=abi)
        cache = None
        if cache_root is not None:
            cache = ImportCache(
                cache_root,
                index,
                graph,
                target=target,
                compatibility=compat,
                tool_hashes={"test-tool": sha256(b"ios-host-contract").hexdigest()},
            )
        catalog = write_catalog(stage, index, graph, target=target, compatibility=compat, cache=cache)
        return catalog, compat, (cache.report() if cache is not None else None)

    def _assert_pack_binary(self, directory: Path, catalog: dict, group: str,
                            expected_guids: list[str]) -> None:
        descriptor = catalog["packs"][group]
        self.assertEqual(descriptor["file"], group + ".pack")
        raw = (directory / descriptor["file"]).read_bytes()
        self.assertEqual(descriptor["size"], len(raw))
        self.assertEqual(descriptor["sha256"], sha256(raw).hexdigest())

        magic, version, target_code, group_code, count, reserved, compat_bytes, binding_bytes = (
            PACK_HEADER.unpack_from(raw, 0)
        )
        self.assertEqual(magic, b"NPK1")
        self.assertEqual(version, 1)
        self.assertEqual(target_code, TARGET_CODES[catalog["target"]])
        self.assertEqual(group_code, GROUP_CODES[group])
        self.assertEqual(count, len(expected_guids))
        self.assertEqual(reserved, 0)
        self.assertEqual(compat_bytes, bytes.fromhex(catalog["compatibility"]))
        self.assertEqual(binding_bytes, _semantic_binding(catalog))

        pos = PACK_HEADER.size
        for guid in expected_guids:
            row = catalog["assets"][guid]
            self.assertEqual((row["pack"], row["offset"]), (group, pos))
            size = row["size"]
            block = raw[pos:pos + size]
            self.assertEqual((len(block), size % 8), (size, 0))
            self.assertEqual(sha256(block).hexdigest(), row["sha256"])

            kind_code = 1 if row["type"] == "Texture" else 2
            self.assertEqual((row["typeGuid"], row["version"]), (f"b50000000000000{kind_code}", 1))
            self.assertEqual(
                BLOCK_HEADER.unpack_from(block, 0),
                (b"NBL1", 1, kind_code, 0, int(guid, 16), size, 0),
            )
            if row["type"] == "Texture":
                self.assertEqual((row["width"], row["height"]), (2, 2))
                self.assertEqual([(s["localId"], s["rect"]) for s in row["slices"]], [("7", [0, 0, 1, 1])])
                expected_body = struct.pack("<IIIIQIIII", 2, 2, 1, 16, 7, 0, 0, 1, 1) + RED * 4
                self.assertEqual(block[BLOCK_HEADER.size:], expected_body)
            else:
                self.assertEqual([node["localId"] for node in row["nodes"]], ["1"])
                expected_tables = (
                    struct.pack("<IIII", 1, 1, 1, 0)
                    + struct.pack("<QII", 1, 0, 1)
                    + struct.pack("<QII", 0xB500000000000002, 0, 1)
                    + struct.pack("<QQQBB6x", 1, int(BLADE, 16), 7, 1, 1)
                )
                self.assertEqual(block[BLOCK_HEADER.size:], expected_tables)
            pos += size
        self.assertEqual(pos, len(raw))

    def test_ios_target_code_4_write_and_read_catalog_binary_layout(self):
        """Target::Ios cooks NPK1 byte 6 == 4 for both startup and onDemand packs and passes readback."""
        stage = self.work / "ios-v05"
        before = _snapshot(self.project)
        catalog, compat, _ = self._cook(stage, target="ios", profile="development", abi=1)
        self.assertEqual(_snapshot(self.project), before)

        self.assertEqual(catalog["schema"], "nova.library.catalog")
        self.assertEqual(catalog["version"], 1)
        self.assertEqual(catalog["target"], "ios")
        self.assertEqual(catalog["compatibility"], compat)
        self.assertEqual(catalog["graph"]["startup"], [BLADE, MAIN])
        self.assertEqual(catalog["graph"]["onDemand"], [PREVIEW])
        self.assertEqual(set(catalog["packs"]), {"startup", "onDemand"})

        for group, guids in (("startup", [BLADE, MAIN]), ("onDemand", [PREVIEW])):
            raw = (stage / f"{group}.pack").read_bytes()
            self.assertEqual(raw[6], IOS_TARGET_CODE)
            self._assert_pack_binary(stage, catalog, group, guids)

        # Full and startup-only readback succeed with matching target & compatibility.
        self.assertEqual(read_catalog(stage, target="ios", compatibility=compat), catalog)
        self.assertEqual(read_catalog(stage, startup_only=True, target="ios", compatibility=compat), catalog)

        # startup_only succeeds without onDemand.pack; full readback rejects pack_missing.
        demand = stage / "onDemand.pack"
        parked = self.work / "parked-ondemand.pack"
        demand.rename(parked)
        self.assertEqual(read_catalog(stage, startup_only=True, target="ios", compatibility=compat), catalog)
        self._reject("pack_missing", read_catalog, stage, target="ios", compatibility=compat, path="onDemand.pack")
        parked.rename(demand)
        self.assertEqual(read_catalog(stage, target="ios", compatibility=compat), catalog)

    def test_ios_cross_target_and_invalid_target_rejection(self):
        """Cross-target readback pins and invalid write_catalog target names fail closed."""
        stage = self.work / "ios-pins"
        catalog, compat, _ = self._cook(stage, target="ios")
        self.assertEqual(catalog["target"], "ios")

        for wrong_target in ("windows", "web", "android"):
            with self.subTest(wrong_target=wrong_target):
                self._reject("catalog_mismatch", read_catalog, stage,
                             target=wrong_target, compatibility=compat, field="target")
        self._reject("catalog_mismatch", read_catalog, stage,
                     target="ios", compatibility="0" * 64, field="compatibility")

        index = scan_project(self.project)
        graph = build_import_graph(index, resolve_groups(index), _v05_edges(index))
        for bad_target in ("IOS", "macos", "iphone", "ios-arm64", "", None, 4):
            with self.subTest(bad_target=bad_target):
                bad_dir = self.work / f"bad-target-{abs(hash(str(bad_target)))}"
                self._reject("catalog_invalid", write_catalog, bad_dir, index, graph,
                             target=bad_target, compatibility=compat, field="target/compatibility")

    def test_ios_dynamic_collection_and_nested_prefab_promotion(self):
        """iOS cooking handles dynamic collections and nested prefab promotion into startup.pack only."""
        dyn_project = write_project(self.work / "dyn-ios", variant="dynamic")
        dyn_stage = self.work / "dyn-stage"
        catalog, compat, _ = self._cook(dyn_stage, project=dyn_project, target="ios")
        root, = catalog["graph"]["groups"]["onDemand"]
        self.assertEqual((root["guid"], root["field"], root["collection"]),
                         (PREVIEW, "collections.gear[0]", "gear"))
        self._assert_pack_binary(dyn_stage, catalog, "startup", [BLADE, MAIN])
        self._assert_pack_binary(dyn_stage, catalog, "onDemand", [PREVIEW])
        self.assertEqual(read_catalog(dyn_stage, target="ios", compatibility=compat), catalog)

        # Nested prefab: MAIN references PREVIEW -> promotes entire closure to startup.pack.
        main_path = dyn_project / "prefabs/main.json"
        main_doc = _read_json(main_path)
        main_doc["nodes"] = [{"localId": "1", "prefab": {"guid": PREVIEW}}]
        main_path.write_bytes(canonical(main_doc))
        nested_stage = self.work / "nested-stage"
        nested_catalog, nested_compat, _ = self._cook(nested_stage, project=dyn_project, target="ios")
        self.assertEqual(nested_catalog["graph"]["startup"], [BLADE, PREVIEW, MAIN])
        self.assertEqual(nested_catalog["graph"]["onDemand"], [])
        self.assertEqual(set(nested_catalog["packs"]), {"startup"})
        self.assertFalse((nested_stage / "onDemand.pack").exists())
        self.assertEqual((nested_stage / "startup.pack").read_bytes()[6], IOS_TARGET_CODE)
        self.assertEqual(read_catalog(nested_stage, target="ios", compatibility=nested_compat), nested_catalog)
        self.assertEqual(
            read_catalog(nested_stage, startup_only=True, target="ios", compatibility=nested_compat),
            nested_catalog,
        )

    def test_ios_cache_keys_disjoint_from_windows_web_and_android(self):
        """iOS ImportCache keys are strictly disjoint from windows/web/android and independently reusable."""
        reports = {}
        key_sets = {}
        stages = {}

        for target in ("windows", "web", "android", "ios"):
            stage = self.work / f"cache-stage-{target}"
            with (patch.object(library_catalog, "_import_block", wraps=library_catalog._import_block) as imp,
                  patch.object(library_catalog.atlas, "texture", wraps=library_catalog.atlas.texture) as tex):
                catalog, _, report = self._cook(stage, target=target, cache_root=self.cache)
            self.assertEqual((stage / "startup.pack").read_bytes()[6], TARGET_CODES[target])
            self.assertEqual((stage / "onDemand.pack").read_bytes()[6], TARGET_CODES[target])
            self.assertEqual(set(report["misses"]), V05_GUIDS)
            self.assertEqual(report["hits"], [])
            self.assertEqual(imp.call_count, 3)
            self.assertEqual(tex.call_count, 1)

            values = set(report["keys"].values())
            self.assertEqual(len(values), 3)
            for other, other_values in key_sets.items():
                self.assertTrue(values.isdisjoint(other_values), f"{target} overlapped {other}")
            key_sets[target] = values
            reports[target] = report
            stages[target] = stage
            self.assertEqual(read_catalog(stage, target=target), catalog)

        # 4 targets x 3 assets = 12 distinct cache files in imports-v1/.
        self.assertEqual(len(list((self.cache / "imports-v1").glob("*.cache"))), 12)

        # Warm iOS cook hits all 3 blocks without invoking _import_block or atlas.texture,
        # and produces byte-for-byte identical output to a fresh cold iOS cook.
        warm_stage = self.work / "ios-warm"
        with (patch.object(library_catalog, "_import_block", wraps=library_catalog._import_block) as imp,
              patch.object(library_catalog.atlas, "texture", wraps=library_catalog.atlas.texture) as tex):
            _, _, warm_report = self._cook(warm_stage, target="ios", cache_root=self.cache)
        self.assertEqual(imp.call_count, 0)
        self.assertEqual(tex.call_count, 0)
        self.assertEqual(set(warm_report["hits"]), V05_GUIDS)
        self.assertEqual(warm_report["misses"], [])
        self.assertEqual(warm_report["keys"], reports["ios"]["keys"])
        self.assertEqual(_snapshot(warm_stage), _snapshot(stages["ios"]))

        cold_stage = self.work / "ios-cold"
        self._cook(cold_stage, target="ios", cache_root=self.work / "cold-cache")
        self.assertEqual(_snapshot(warm_stage), _snapshot(cold_stage))

        # Corrupting a single iOS cache entry repairs only iOS BLADE without impacting windows/web/android.
        ios_blade_key = reports["ios"]["keys"][BLADE]
        blade_cache = self.cache / "imports-v1" / (ios_blade_key + ".cache")
        orig_cache = blade_cache.read_bytes()
        blade_cache.write_bytes(orig_cache[:-1] + bytes([orig_cache[-1] ^ 0xFF]))

        for other in ("windows", "web", "android"):
            _, _, rep = self._cook(self.work / f"verify-hit-{other}", target=other, cache_root=self.cache)
            self.assertEqual(set(rep["hits"]), V05_GUIDS)
            self.assertEqual(rep["repaired"], [])

        _, _, repaired = self._cook(self.work / "ios-repaired", target="ios", cache_root=self.cache)
        self.assertEqual(repaired["misses"], [BLADE])
        self.assertEqual(repaired["repaired"], [BLADE])
        self.assertEqual(set(repaired["hits"]), {MAIN, PREVIEW})
        self.assertEqual(blade_cache.read_bytes(), orig_cache)

    def test_ios_abi_1_vs_3_and_profile_compatibility_separation(self):
        """iOS (development/shipping) x (ABI 1/ABI 3) produce separate compatibility, headers, and caches."""
        cells = {}
        for profile in ("development", "shipping"):
            for abi in (1, 3):
                stage = self.work / f"ios-{profile}-abi{abi}"
                catalog, compat, report = self._cook(
                    stage, target="ios", profile=profile, abi=abi, cache_root=self.cache
                )
                cells[(profile, abi)] = (stage, catalog, compat, report)
                self.assertEqual(set(report["misses"]), V05_GUIDS)
                raw = (stage / "startup.pack").read_bytes()
                self.assertEqual(raw[6], IOS_TARGET_CODE)
                self.assertEqual(raw[16:48], bytes.fromhex(compat))

        # All 4 cells have distinct compatibility digests and 12 disjoint cache keys.
        self.assertEqual(len({c[2] for c in cells.values()}), 4)
        union_keys = set().union(*(set(c[3]["keys"].values()) for c in cells.values()))
        self.assertEqual(len(union_keys), 12)

        # Cross-ABI compatibility pin rejection and cross-ABI pack swap rejection.
        stage_abi1, _, compat_abi1, _ = cells[("development", 1)]
        stage_abi3, _, compat_abi3, _ = cells[("development", 3)]
        self._reject("catalog_mismatch", read_catalog, stage_abi3,
                     target="ios", compatibility=compat_abi1, field="compatibility")
        self._reject("catalog_mismatch", read_catalog, stage_abi1,
                     target="ios", compatibility=compat_abi3, field="compatibility")

        mixed = self.work / "ios-mixed-abi"
        mixed.mkdir()
        for name in ("catalog.json", "onDemand.pack"):
            (mixed / name).write_bytes((stage_abi3 / name).read_bytes())
        (mixed / "startup.pack").write_bytes((stage_abi1 / "startup.pack").read_bytes())
        self._reject("pack_mismatch", read_catalog, mixed,
                     target="ios", compatibility=compat_abi3, path="startup.pack", field="header")

    def test_ios_truncated_and_trailing_pack_rejection(self):
        """Truncated, empty, trailing-byte, and swapped iOS packs are rejected."""
        stage = self.work / "ios-trunc"
        catalog, compat, _ = self._cook(stage, target="ios", profile="shipping", abi=3)
        startup_path = stage / "startup.pack"
        demand_path = stage / "onDemand.pack"
        startup_orig = startup_path.read_bytes()
        demand_orig = demand_path.read_bytes()

        for name, damaged, expected_code in (
            ("empty", b"", "pack_mismatch"),
            ("short_magic", startup_orig[:3], "pack_mismatch"),
            ("short_header", startup_orig[:PACK_HEADER.size - 1], "pack_mismatch"),
            ("header_only", startup_orig[:PACK_HEADER.size], "pack_invalid"),
            ("mid_block", startup_orig[:PACK_HEADER.size + 12], "pack_invalid"),
            ("minus_one_byte", startup_orig[:-1], "pack_invalid"),
            ("trailing_zero", startup_orig + b"\x00", "pack_mismatch"),
            ("swapped_with_ondemand", demand_orig, "pack_mismatch"),
        ):
            with self.subTest(pack="startup.pack", case=name):
                startup_path.write_bytes(damaged)
                for startup_only in (False, True):
                    self._reject(expected_code, read_catalog, stage, startup_only=startup_only,
                                 target="ios", compatibility=compat, path="startup.pack")
                startup_path.write_bytes(startup_orig)
        self.assertEqual(read_catalog(stage, target="ios", compatibility=compat), catalog)

        for name, damaged, expected_code in (
            ("empty", b"", "pack_mismatch"),
            ("short_header", demand_orig[:PACK_HEADER.size - 1], "pack_mismatch"),
            ("minus_one_byte", demand_orig[:-1], "pack_invalid"),
            ("trailing_byte", demand_orig + b"\x01", "pack_mismatch"),
            ("swapped_with_startup", startup_orig, "pack_mismatch"),
        ):
            with self.subTest(pack="onDemand.pack", case=name):
                demand_path.write_bytes(damaged)
                self._reject(expected_code, read_catalog, stage, startup_only=False,
                             target="ios", compatibility=compat, path="onDemand.pack")
                self.assertEqual(read_catalog(stage, startup_only=True, target="ios", compatibility=compat), catalog)
                demand_path.write_bytes(demand_orig)
        self.assertEqual(read_catalog(stage, target="ios", compatibility=compat), catalog)

    def test_ios_tampered_pack_header_payload_and_resealed_forgeries(self):
        """Raw bit-flips and re-sealed structural forgeries in iOS packs are rejected."""
        stage = self.work / "ios-tamper"
        original_catalog, compat, _ = self._cook(stage, target="ios", profile="development", abi=1)
        startup_path = stage / "startup.pack"
        startup_orig = startup_path.read_bytes()
        blade_row = original_catalog["assets"][BLADE]
        main_row = original_catalog["assets"][MAIN]

        # 1. Single-byte bit flips across NPK1 header and NBL1 blocks.
        flips = (
            ("magic", 0, 0x01, "pack_mismatch"),
            ("version", 4, 0x01, "pack_mismatch"),
            ("target_to_zero", 6, IOS_TARGET_CODE ^ 0, "pack_mismatch"),
            ("target_to_windows", 6, IOS_TARGET_CODE ^ 1, "pack_mismatch"),
            ("target_to_web", 6, IOS_TARGET_CODE ^ 2, "pack_mismatch"),
            ("target_to_android", 6, IOS_TARGET_CODE ^ 3, "pack_mismatch"),
            ("target_to_invalid_5", 6, IOS_TARGET_CODE ^ 5, "pack_mismatch"),
            ("target_to_255", 6, IOS_TARGET_CODE ^ 255, "pack_mismatch"),
            ("group_code", 7, 0x03, "pack_mismatch"),
            ("block_count", 8, 0x01, "pack_mismatch"),
            ("reserved_nonzero", 12, 0x01, "pack_mismatch"),
            ("compatibility_byte", 16, 0x80, "pack_mismatch"),
            ("binding_byte", 48, 0x01, "pack_mismatch"),
            ("nbl1_magic", blade_row["offset"], 0x01, "pack_invalid"),
            ("texture_pixel_byte", blade_row["offset"] + blade_row["size"] - 1, 0x01, "pack_invalid"),
            ("prefab_ref_byte", main_row["offset"] + main_row["size"] - 16, 0x01, "pack_invalid"),
        )
        for label, offset, xor_mask, expected_code in flips:
            with self.subTest(flip=label):
                mutated = bytearray(startup_orig)
                mutated[offset] ^= xor_mask
                startup_path.write_bytes(mutated)
                self._reject(expected_code, read_catalog, stage, target="ios",
                             compatibility=compat, path="startup.pack")
                startup_path.write_bytes(startup_orig)
        self.assertEqual(read_catalog(stage, target="ios", compatibility=compat), original_catalog)

        # 2. Re-sealed structural forgeries (refreshed block sha256, catalog binding, and pack sha256).
        candidate = self.work / "resealed-ios"
        candidate.mkdir()
        base_packs = {g: (stage / f"{g}.pack").read_bytes() for g in original_catalog["packs"]}

        def restore_candidate():
            _reseal_candidate(candidate, deepcopy(original_catalog),
                              {g: bytearray(b) for g, b in base_packs.items()})
            self.assertEqual(read_catalog(candidate, target="ios"), original_catalog)

        restore_candidate()

        for case, expected_code in (
            ("header_target_forged_to_windows", "pack_mismatch"),
            ("header_target_forged_to_web", "pack_mismatch"),
            ("header_target_forged_to_android", "pack_mismatch"),
            ("catalog_target_forged_to_android", "pack_mismatch"),
            ("catalog_target_forged_to_windows", "pack_mismatch"),
            ("slice_rect_mismatch", "pack_invalid"),
            ("prefab_local_id_tampered", "pack_invalid"),
            ("prefab_reserved_padding_nonzero", "pack_invalid"),
        ):
            with self.subTest(forgery=case):
                cat = deepcopy(original_catalog)
                packs = {g: bytearray(b) for g, b in base_packs.items()}
                startup = packs["startup"]
                main_meta = cat["assets"][MAIN]
                if case == "header_target_forged_to_windows":
                    startup[6] = 1
                elif case == "header_target_forged_to_web":
                    startup[6] = 2
                elif case == "header_target_forged_to_android":
                    startup[6] = 3
                elif case == "catalog_target_forged_to_android":
                    cat["target"] = "android"
                elif case == "catalog_target_forged_to_windows":
                    cat["target"] = "windows"
                elif case == "slice_rect_mismatch":
                    cat["assets"][BLADE]["slices"][0]["rect"] = [1, 0, 1, 1]
                elif case == "prefab_local_id_tampered":
                    start = main_meta["offset"]
                    end = start + main_meta["size"]
                    struct.pack_into("<Q", startup, end - 16, 8)
                    main_meta["sha256"] = sha256(startup[start:end]).hexdigest()
                elif case == "prefab_reserved_padding_nonzero":
                    start = main_meta["offset"]
                    end = start + main_meta["size"]
                    startup[end - 1] = 1
                    main_meta["sha256"] = sha256(startup[start:end]).hexdigest()
                _reseal_candidate(candidate, cat, packs)
                for startup_only in (False, True):
                    self._reject(expected_code, read_catalog, candidate, startup_only=startup_only)
                restore_candidate()


if __name__ == "__main__":
    unittest.main()
