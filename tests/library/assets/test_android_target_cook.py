"""Target::Android (target code 3) content cooking, catalog readback, cache separation,
profile provenance boundaries, ABI 1 vs 3 partitioning, and pack integrity checks.
"""
from copy import deepcopy
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import zlib

ROOT = Path(__file__).resolve().parents[3]
for _path in (ROOT / "tests/library/build", ROOT / "tools/asset_baker", ROOT / "tools/project_builder"):
    _text = str(_path)
    if _text not in sys.path:
        sys.path.insert(0, _text)

from nova_baker import library_catalog
from nova_baker.library_catalog import read_catalog, write_catalog
from nova_baker.library_graph import build_import_graph
from nova_baker.library_groups import resolve_groups
from nova_baker.registry import CookError, canonical
from nova_baker.source_index import scan_project
from nova_builder import library_project as builder
from project_fixture import BLADE, MAIN, PREVIEW, write_project


# Independent v1 binary struct decoders matching NovaEngine's NPK1 / NBL1 contract.
PACK_HEADER = struct.Struct("<4sHBBII32s32s")
BLOCK_HEADER = struct.Struct("<4sHBBQII")
TARGET_CODES = {"windows": 1, "web": 2, "android": 3}
GROUP_CODES = {"startup": 1, "onDemand": 2}
ANDROID_TARGET_CODE = 3
V05_GUIDS = {BLADE, MAIN, PREVIEW}
CLI = ROOT / "tools/project_builder/nova_library.py"
RED = bytes((255, 0, 0, 255))
GREEN = bytes((0, 255, 0, 255))


def _changed_png() -> bytes:
    """2x2 RGBA8 PNG with pixel (0, 0) changed from red to green."""
    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    header = struct.pack(">IIBBBBB", 2, 2, 8, 6, 0, 0, 0)
    rows = b"\x00" + GREEN + RED + b"\x00" + RED * 2
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def _read_json(path: Path) -> dict:
    return json.loads(path.read_bytes())


def _write_json(path: Path, value: dict) -> None:
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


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


class AndroidTargetCookTests(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory(prefix="nova-android-cook-")
        self.addCleanup(scratch.cleanup)
        self.work = Path(scratch.name)
        self.project = write_project(self.work / "project")
        self.out = self.work / "out"
        self.cache = self.work / "cache"
        self.tools = self._stage_tools(self.work / "tools")

    def _stage_tools(self, destination: Path) -> Path:
        prefix = os.environ.get("NOVA_LIBRARY_TOOLS")
        if prefix:
            return Path(prefix).resolve()
        for rel, source in (("share/NovaModules/generate.py", "engine/bridges/registration/generate.py"),
                            ("share/NovaMetadata/library_metadata.py", "tools/binding_generator/library_metadata.py")):
            dst = destination / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / source, dst)
        return destination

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

    def _build(self, *, project=None, out=None, cache=None, target="android",
               profile="development", abi=1) -> dict:
        return builder.build_project(
            project or self.project,
            out or self.out,
            target=target,
            tools=self.tools,
            cache=self.cache if cache is None else cache,
            profile=profile,
            abi=abi,
        )

    def _run_cli(self, *args, success: bool = True) -> dict:
        proc = subprocess.run(
            [sys.executable, "-B", "-X", "utf8", str(CLI), *map(str, args)],
            cwd=self.work,
            capture_output=True,
            encoding="utf-8",
            timeout=120,
        )
        self.assertEqual(proc.returncode, 0 if success else 2, proc.stdout + proc.stderr)
        payload = json.loads(proc.stdout)
        self.assertIs(payload["ok"], success, payload)
        self.assertTrue(payload["requestId"])
        self.assertEqual(payload["stage"], args[0])
        return payload["result" if success else "error"]

    def _assert_pack_binary(self, directory: Path, catalog: dict, group: str,
                            expected_guids: list[str], *, expected_pixels: bytes = RED * 4) -> None:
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
            self.assertEqual(len(block), size)
            self.assertEqual(size % 8, 0)
            self.assertEqual(sha256(block).hexdigest(), row["sha256"])

            kind_code = 1 if row["type"] == "Texture" else 2
            self.assertEqual(row["typeGuid"], f"b50000000000000{kind_code}")
            self.assertEqual(row["version"], 1)
            self.assertEqual(
                BLOCK_HEADER.unpack_from(block, 0),
                (b"NBL1", 1, kind_code, 0, int(guid, 16), size, 0),
            )
            if row["type"] == "Texture":
                self.assertEqual((row["width"], row["height"]), (2, 2))
                self.assertEqual([(s["localId"], s["rect"]) for s in row["slices"]], [("7", [0, 0, 1, 1])])
                expected_body = struct.pack("<IIIIQIIII", 2, 2, 1, 16, 7, 0, 0, 1, 1) + expected_pixels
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

    def test_android_target_code_3_direct_catalog_write_and_readback(self):
        """Direct library_catalog.write_catalog/read_catalog roundtrip for Target::Android (code 3)."""
        tex_project = write_project(self.work / "tex-only")
        cfg_path = tex_project / "nova.project.json"
        cfg = _read_json(cfg_path)
        cfg.update(assetRoots=["art"], groups={"startup": ["game:gear/blade"]})
        cfg_path.write_bytes(canonical(cfg))
        ids_path = tex_project / "assets.ids.json"
        ids_path.write_bytes(canonical({
            "events": [e for e in _read_json(ids_path)["events"] if e["allocate"] == BLADE]
        }))

        index = scan_project(tex_project)
        self.assertFalse(index.references)
        graph = build_import_graph(index, resolve_groups(index), [])
        compat = sha256(b"android-direct-catalog-v1").hexdigest()
        stage = self.work / "direct-android"

        catalog = write_catalog(stage, index, graph, target="android", compatibility=compat)
        self.assertEqual(catalog["schema"], "nova.library.catalog")
        self.assertEqual(catalog["version"], 1)
        self.assertEqual(catalog["target"], "android")
        self.assertEqual(catalog["compatibility"], compat)
        self.assertEqual(set(catalog["assets"]), {BLADE})
        self.assertEqual(set(catalog["packs"]), {"startup"})

        raw_pack = (stage / "startup.pack").read_bytes()
        self.assertEqual(raw_pack[6], ANDROID_TARGET_CODE)
        self._assert_pack_binary(stage, catalog, "startup", [BLADE])

        # Exact readback succeeds with target="android" and matching compatibility.
        self.assertEqual(read_catalog(stage, target="android", compatibility=compat), catalog)
        self.assertEqual(read_catalog(stage, startup_only=True, target="android", compatibility=compat), catalog)

        # Cross-target and compatibility pins reject mismatch cleanly.
        for wrong_target in ("windows", "web"):
            self._reject("catalog_mismatch", read_catalog, stage, target=wrong_target, field="target")
        self._reject("catalog_mismatch", read_catalog, stage, target="android",
                     compatibility="0" * 64, field="compatibility")

    def test_android_full_build_binary_verification_and_relocated_readback(self):
        """Full Android build emits target code 3 packs, passes relocated delivery verification and CLI."""
        before = _snapshot(self.project)
        planned = builder.plan_project(self.project, target="android", tools=self.tools)
        receipt = self._build(target="android", profile="development", abi=1)
        self.assertEqual(_snapshot(self.project), before)
        self.assertEqual(receipt["target"], "android")
        self.assertEqual(receipt["profile"], "development")
        self.assertEqual(receipt["abi"], 1)
        self.assertIs(receipt["linked"], False)
        self.assertEqual(receipt["compatibility"], planned["compatibility"])
        self.assertEqual(receipt["buildId"], planned["buildId"])

        directory = self.out / receipt["directory"]
        catalog = builder.inspect_project(self.out)
        self.assertEqual(catalog["target"], "android")
        self.assertEqual(catalog["graph"], planned["graph"])
        self.assertEqual(catalog["graph"]["startup"], [BLADE, MAIN])
        self.assertEqual(catalog["graph"]["onDemand"], [PREVIEW])
        self.assertEqual(set(catalog["packs"]), {"startup", "onDemand"})

        # Both startup.pack and onDemand.pack must encode Target::Android == 3 at offset 6.
        for group, guids in (("startup", [BLADE, MAIN]), ("onDemand", [PREVIEW])):
            pack_bytes = (directory / f"{group}.pack").read_bytes()
            self.assertEqual(pack_bytes[6], ANDROID_TARGET_CODE)
            self._assert_pack_binary(directory, catalog, group, guids)

        # Ensure no host paths leak into published catalog or delivery manifests.
        for name in ("catalog.json", "delivery.json", "sources.json"):
            text = (directory / name).read_bytes()
            for leaked in (str(self.work), self.work.as_posix()):
                self.assertNotIn(canonical(leaked)[1:-1], text)

        # Copy to a detached location and hide project/output/tools to prove self-contained readback.
        detached = self.work / "detached-android"
        shutil.copytree(directory, detached)
        pins = dict(target="android", compatibility=receipt["compatibility"],
                    delivery_sha256=receipt["delivery"]["sha256"])

        parked = []
        try:
            for folder in (self.project, self.out, self.tools):
                dst = self.work / ("parked-" + folder.name)
                folder.rename(dst)
                parked.append((dst, folder))

            verified = builder.inspect_delivery(detached, **pins)
            self.assertEqual(verified, _read_json(detached / "delivery.json"))
            self.assertEqual(verified["target"], "android")
            self.assertNotIn("imports", verified)

            for wrong_target in ("windows", "web"):
                self._reject("delivery_mismatch", builder.inspect_delivery, detached,
                             **{**pins, "target": wrong_target}, field="target")
            self._reject("delivery_mismatch", builder.inspect_delivery, detached,
                         **{**pins, "compatibility": "f" * 64}, field="compatibility")
            self._reject("delivery_mismatch", builder.inspect_delivery, detached,
                         **{**pins, "delivery_sha256": "f" * 64}, field="sha256")

            # startup_only succeeds without onDemand.pack; full readback rejects pack_missing.
            demand = detached / "onDemand.pack"
            held = self.work / "held-ondemand.pack"
            demand.rename(held)
            self.assertEqual(builder.inspect_delivery(detached, startup_only=True, **pins), verified)
            self._reject("pack_missing", builder.inspect_delivery, detached, **pins, path="onDemand.pack")
            held.rename(demand)
            self.assertEqual(builder.inspect_delivery(detached, **pins), verified)

            # Verify via CLI verify command against the detached directory.
            cli_verified = self._run_cli(
                "verify", detached, "--target", "android",
                "--compatibility", receipt["compatibility"],
                "--sha256", receipt["delivery"]["sha256"],
            )
            self.assertEqual(cli_verified, verified)
            self.assertEqual(
                self._run_cli("verify", detached, "--target", "windows", success=False)["code"],
                "delivery_mismatch",
            )
        finally:
            for dst, original in reversed(parked):
                dst.rename(original)

        # CLI build + inspect end-to-end with --target android --profile shipping --abi 3.
        cli_out = self.work / "cli-out"
        cli_receipt = self._run_cli(
            "build", self.project, "--out", cli_out, "--target", "android",
            "--profile", "shipping", "--abi", "3", "--tools", self.tools,
        )
        self.assertEqual((cli_receipt["target"], cli_receipt["profile"], cli_receipt["abi"]),
                         ("android", "shipping", 3))
        self.assertNotIn("sourceMap", cli_receipt)
        cli_catalog = self._run_cli("inspect", cli_out)
        self.assertEqual(cli_catalog["target"], "android")
        self.assertEqual(self._run_cli("inspect", cli_out, "--startup-only"), cli_catalog)

    def test_android_dynamic_collections_nested_prefab_and_custom_metadata(self):
        """Android cooking handles dynamic collections, nested prefab promotion, and custom components."""
        dyn_project = write_project(self.work / "dynamic-android", variant="dynamic")
        dyn_out = self.work / "dynamic-out"
        receipt = self._build(project=dyn_project, out=dyn_out, cache=self.work / "dyn-cache", target="android")
        directory = dyn_out / receipt["directory"]
        catalog = builder.inspect_project(dyn_out)
        root, = catalog["graph"]["groups"]["onDemand"]
        self.assertEqual((root["guid"], root["field"], root["collection"]),
                         (PREVIEW, "collections.gear[0]", "gear"))
        self._assert_pack_binary(directory, catalog, "startup", [BLADE, MAIN])
        self._assert_pack_binary(directory, catalog, "onDemand", [PREVIEW])

        # Nested prefab: MAIN references PREVIEW, promoting full closure into startup.pack only.
        main_path = dyn_project / "prefabs/main.json"
        main_doc = _read_json(main_path)
        main_doc["nodes"] = [{"localId": "1", "prefab": {"guid": PREVIEW}}]
        main_path.write_bytes(canonical(main_doc))
        nested_receipt = self._build(project=dyn_project, out=dyn_out, cache=self.work / "dyn-cache", target="android")
        nested_dir = dyn_out / nested_receipt["directory"]
        nested_catalog = builder.inspect_project(dyn_out)
        self.assertEqual(nested_catalog["graph"]["startup"], [BLADE, PREVIEW, MAIN])
        self.assertEqual(nested_catalog["graph"]["onDemand"], [])
        self.assertEqual(set(nested_catalog["packs"]), {"startup"})
        self.assertFalse((nested_dir / "onDemand.pack").exists())
        self.assertEqual((nested_dir / "startup.pack").read_bytes()[6], ANDROID_TARGET_CODE)

        # Custom component metadata (Glow module with Texture + float32 fields) on Android target.
        meta_project = write_project(self.work / "meta-android")
        for name in ("halo.json", "history.json"):
            shutil.copyfile(ROOT / "tests/library/metadata" / name, meta_project / name)
        proj_cfg = _read_json(meta_project / "nova.project.json")
        proj_cfg["modules"].append("Glow")
        proj_cfg["metadata"] = {"project": "halo.json", "history": "history.json"}
        _write_json(meta_project / "nova.project.json", proj_cfg)
        glow_guid = "a001002003004005"
        m_path = meta_project / "prefabs/main.json"
        m_doc = _read_json(m_path)
        m_doc["nodes"][0]["components"] = [
            {"typeGuid": glow_guid, "fields": {"1": {"guid": BLADE, "localId": "7"}, "2": 0.25}}
        ]
        _write_json(m_path, m_doc)
        meta_out = self.work / "meta-out"
        meta_receipt = self._build(project=meta_project, out=meta_out, cache=self.work / "meta-cache",
                                   target="android", abi=3)
        meta_dir = meta_out / meta_receipt["directory"]
        meta_catalog = builder.inspect_project(meta_out)
        self.assertEqual(meta_catalog["target"], "android")
        self.assertEqual((meta_dir / "startup.pack").read_bytes()[6], ANDROID_TARGET_CODE)
        main_row = meta_catalog["assets"][MAIN]
        self.assertEqual(len(main_row["nodes"][0]["components"]), 2)
        glow_comp = main_row["nodes"][0]["components"][1]
        self.assertEqual(glow_comp["typeGuid"], glow_guid)
        self.assertEqual(glow_comp["fields"][1]["bits"],
                         int.from_bytes(struct.pack("<f", 0.25), "little"))

    def test_android_cache_keys_separate_from_windows_and_web(self):
        """Android import cache keys are strictly disjoint from windows and web and independently reusable."""
        receipts = {}
        key_sets = {}

        for target in ("windows", "web", "android"):
            with (patch.object(library_catalog, "_import_block", wraps=library_catalog._import_block) as imp,
                  patch.object(library_catalog.atlas, "texture", wraps=library_catalog.atlas.texture) as tex):
                receipt = self._build(target=target, profile="development", abi=1)
            receipts[target] = receipt
            keys = receipt["imports"]["keys"]
            self.assertEqual(set(keys), V05_GUIDS)
            self.assertEqual(set(receipt["imports"]["misses"]), V05_GUIDS)
            self.assertEqual(receipt["imports"]["hits"], [])
            self.assertEqual(imp.call_count, 3)
            self.assertEqual(tex.call_count, 1)

            # Verify target code byte in NPK1 header matches target enum value.
            directory = self.out / receipt["directory"]
            self.assertEqual((directory / "startup.pack").read_bytes()[6], TARGET_CODES[target])
            self.assertEqual((directory / "onDemand.pack").read_bytes()[6], TARGET_CODES[target])

            values = set(keys.values())
            self.assertEqual(len(values), 3)
            for other_target, other_values in key_sets.items():
                self.assertTrue(
                    values.isdisjoint(other_values),
                    f"{target} cache keys overlapped with {other_target}",
                )
            key_sets[target] = values

        # Distinct compatibility, buildId, and contentRevision across all 3 targets.
        for field in ("compatibility", "buildId", "contentRevision"):
            self.assertEqual(len({receipts[t][field] for t in ("windows", "web", "android")}), 3, field)

        # Nine distinct .cache files exist in the shared cache (3 assets x 3 targets).
        cache_files = list((self.cache / "imports-v1").glob("*.cache"))
        self.assertEqual(len(cache_files), 9)

        # Warm Android rebuild produces 100% cache hits with zero reimports and matches a cold Android build.
        with (patch.object(library_catalog, "_import_block", wraps=library_catalog._import_block) as imp,
              patch.object(library_catalog.atlas, "texture", wraps=library_catalog.atlas.texture) as tex):
            warm = self._build(target="android", profile="development", abi=1)
        self.assertEqual(imp.call_count, 0)
        self.assertEqual(tex.call_count, 0)
        self.assertEqual(set(warm["imports"]["hits"]), V05_GUIDS)
        self.assertEqual(warm["imports"]["misses"], [])
        self.assertEqual(warm["contentRevision"], receipts["android"]["contentRevision"])
        self.assertFalse(warm["changes"]["contentChanged"])
        self.assertFalse(warm["changes"]["compatibilityChanged"])

        # Compare warm Android output byte-for-byte with an independent cold Android build.
        cold_receipt = self._build(
            out=self.work / "cold-android-out",
            cache=self.work / "cold-android-cache",
            target="android",
            profile="development",
            abi=1,
        )
        self.assertEqual(warm["contentRevision"], cold_receipt["contentRevision"])
        self.assertEqual(warm["compatibility"], cold_receipt["compatibility"])
        self.assertEqual(warm["imports"]["keys"], cold_receipt["imports"]["keys"])
        self.assertEqual(
            _snapshot(self.out / warm["directory"]),
            _snapshot(self.work / "cold-android-out" / cold_receipt["directory"]),
        )

        # Switching windows -> web -> android hits each target's own partition without reimporting.
        for target in ("windows", "web", "android"):
            with patch.object(library_catalog, "_import_block", wraps=library_catalog._import_block) as imp:
                switched = self._build(target=target, profile="development", abi=1)
            self.assertEqual(imp.call_count, 0)
            self.assertEqual(set(switched["imports"]["hits"]), V05_GUIDS)
            self.assertEqual(switched["imports"]["misses"], [])
            self.assertEqual(switched["contentRevision"], receipts[target]["contentRevision"])
            self.assertEqual(switched["imports"]["keys"], receipts[target]["imports"]["keys"])
            self.assertTrue(switched["changes"]["compatibilityChanged"])
            self.assertEqual(switched["changes"]["invalidated"], sorted(V05_GUIDS))

        # Corrupting a single Android cache entry repairs only Android BLADE without affecting Windows/Web.
        android_blade_key = receipts["android"]["imports"]["keys"][BLADE]
        blade_cache = self.cache / "imports-v1" / (android_blade_key + ".cache")
        original_cache = blade_cache.read_bytes()
        blade_cache.write_bytes(original_cache[:-1] + bytes([original_cache[-1] ^ 0xFF]))

        # Windows and Web still achieve 100% hits despite damaged Android cache entry.
        for other in ("windows", "web"):
            check = self._build(target=other, profile="development", abi=1)
            self.assertEqual(set(check["imports"]["hits"]), V05_GUIDS)
            self.assertEqual(check["imports"]["repaired"], [])

        # Android repairs only BLADE and hits MAIN + PREVIEW.
        repaired = self._build(target="android", profile="development", abi=1)
        self.assertEqual(repaired["imports"]["misses"], [BLADE])
        self.assertEqual(repaired["imports"]["repaired"], [BLADE])
        self.assertEqual(set(repaired["imports"]["hits"]), {MAIN, PREVIEW})
        self.assertEqual(repaired["contentRevision"], receipts["android"]["contentRevision"])
        self.assertEqual(blade_cache.read_bytes(), original_cache)

    def test_android_development_sources_json_presence_vs_shipping_exclusion(self):
        """Android development writes verified sources.json; shipping excludes it and rejects leaks."""
        dev = self._build(target="android", profile="development", abi=1)
        dev_dir = self.out / dev["directory"]
        dev_files = _snapshot(dev_dir)
        self.assertEqual(
            set(dev_files),
            {"delivery.json", "catalog.json", "startup.pack", "onDemand.pack", "sources.json"},
        )
        self.assertIn("sourceMap", dev)
        self.assertEqual(dev["sourceMap"], {
            "file": "sources.json",
            "sha256": sha256(dev_files["sources.json"]).hexdigest(),
        })
        dev_delivery = _read_json(dev_dir / "delivery.json")
        self.assertEqual(dev_delivery["sourceMap"], dev["sourceMap"])
        sources = _read_json(dev_dir / "sources.json")
        self.assertEqual(sources["buildId"], dev["buildId"])
        self.assertEqual(sources["contentRevision"], dev["contentRevision"])
        self.assertEqual(set(sources["assets"]), V05_GUIDS)
        self.assertEqual(sources["assets"][BLADE]["path"], "art/blade.png")
        self.assertEqual(sources["assets"][BLADE]["declaredAt"], "art/blade.png.meta")
        self.assertEqual(sources["assets"][MAIN]["path"], "prefabs/main.json")
        self.assertEqual(sources["assets"][PREVIEW]["path"], "prefabs/preview.json")

        # Tampering or deleting sources.json in development fails both inspect_project and inspect_delivery.
        src_path = dev_dir / "sources.json"
        saved_sources = src_path.read_bytes()
        for mode in ("truncated", "tampered", "missing"):
            with self.subTest(dev_damage=mode):
                if mode == "missing":
                    src_path.unlink()
                    expected_code = "missing_input"
                elif mode == "truncated":
                    src_path.write_bytes(saved_sources[:-1])
                    expected_code = "source_map_mismatch"
                else:
                    tampered = deepcopy(sources)
                    tampered["assets"][BLADE]["path"] = "art/forged.png"
                    src_path.write_bytes(canonical(tampered))
                    expected_code = "source_map_mismatch"
                for startup_only in (False, True):
                    self._reject(expected_code, builder.inspect_project, self.out, startup_only=startup_only)
                    self._reject(expected_code, builder.inspect_delivery, dev_dir, startup_only=startup_only)
                src_path.write_bytes(saved_sources)
        self.assertEqual(builder.inspect_project(self.out)["target"], "android")

        # Shipping Android build: no sourceMap, no sources.json, zero provenance markers anywhere.
        ship = self._build(target="android", profile="shipping", abi=1)
        self.assertEqual(ship["profile"], "shipping")
        self.assertEqual(ship["target"], "android")
        self.assertNotIn("sourceMap", ship)
        self.assertTrue(ship["changes"]["mappingChanged"])
        self.assertTrue(ship["changes"]["compatibilityChanged"])
        self.assertNotEqual(ship["compatibility"], dev["compatibility"])
        self.assertNotEqual(ship["contentRevision"], dev["contentRevision"])
        self.assertTrue(
            set(ship["imports"]["keys"].values()).isdisjoint(set(dev["imports"]["keys"].values()))
        )
        self.assertEqual(set(ship["imports"]["misses"]), V05_GUIDS)

        ship_dir = self.out / ship["directory"]
        ship_files = _snapshot(ship_dir)
        self.assertEqual(
            set(ship_files),
            {"delivery.json", "catalog.json", "startup.pack", "onDemand.pack"},
        )
        self.assertFalse((ship_dir / "sources.json").exists())
        ship_delivery = _read_json(ship_dir / "delivery.json")
        self.assertNotIn("sourceMap", ship_delivery)
        self.assertEqual(ship_delivery["profile"], "shipping")
        self.assertEqual(ship_delivery["target"], "android")

        for filename, payload in ship_files.items():
            for marker in (
                b"sources.json", b"sourceMap", b"declaredAt",
                b"art/blade.png", b"prefabs/main.json", b"prefabs/preview.json",
                b"assets.ids.json", self.project.as_posix().encode("utf-8"),
            ):
                self.assertNotIn(marker, payload, f"shipping file {filename} leaked {marker!r}")

        # Injecting a leaked sources.json into a shipping delivery must be rejected.
        leaked = ship_dir / "sources.json"
        leaked.write_bytes(saved_sources)
        try:
            for startup_only in (False, True):
                self._reject("unexpected_source_map", builder.inspect_project, self.out,
                             startup_only=startup_only, path="sources.json")
                self._reject("unexpected_source_map", builder.inspect_delivery, ship_dir,
                             startup_only=startup_only, path="sources.json")
        finally:
            leaked.unlink(missing_ok=True)
        self.assertEqual(builder.inspect_delivery(ship_dir, target="android")["profile"], "shipping")

        # Switching back to development reuses dev cache hits and leaves shipping directory intact.
        dev_again = self._build(target="android", profile="development", abi=1)
        self.assertEqual(set(dev_again["imports"]["hits"]), V05_GUIDS)
        self.assertEqual(dev_again["sourceMap"], dev["sourceMap"])
        self.assertEqual(_snapshot(ship_dir), ship_files)

    def test_android_abi_1_vs_3_separation(self):
        """Android ABI 1 and ABI 3 produce separate compatibility, packs, buildIds, and cache keys."""
        abi1 = self._build(target="android", profile="development", abi=1)
        abi3 = self._build(target="android", profile="development", abi=3)

        self.assertEqual(abi1["abi"], 1)
        self.assertEqual(abi3["abi"], 3)
        self.assertEqual(set(abi1["imports"]["misses"]), V05_GUIDS)
        self.assertEqual(set(abi3["imports"]["misses"]), V05_GUIDS)
        self.assertEqual(abi3["imports"]["hits"], [])
        self.assertTrue(abi3["changes"]["compatibilityChanged"])
        self.assertTrue(abi3["changes"]["codeChanged"])
        self.assertTrue(abi3["changes"]["contentChanged"])
        self.assertEqual(abi3["changes"]["invalidated"], sorted(V05_GUIDS))

        for field in ("compatibility", "buildId", "contentRevision"):
            self.assertNotEqual(abi1[field], abi3[field], field)

        keys1 = set(abi1["imports"]["keys"].values())
        keys3 = set(abi3["imports"]["keys"].values())
        self.assertTrue(keys1.isdisjoint(keys3))

        dir1 = self.out / abi1["directory"]
        dir3 = self.out / abi3["directory"]
        self.assertEqual(_read_json(dir1 / "delivery.json")["abi"], 1)
        self.assertEqual(_read_json(dir3 / "delivery.json")["abi"], 3)

        # Both ABI 1 and ABI 3 encode Target::Android (3), but carry different compatibility digests in NPK1 headers.
        for group in ("startup", "onDemand"):
            raw1 = (dir1 / f"{group}.pack").read_bytes()
            raw3 = (dir3 / f"{group}.pack").read_bytes()
            self.assertEqual(raw1[6], ANDROID_TARGET_CODE)
            self.assertEqual(raw3[6], ANDROID_TARGET_CODE)
            self.assertEqual(raw1[16:48], bytes.fromhex(abi1["compatibility"]))
            self.assertEqual(raw3[16:48], bytes.fromhex(abi3["compatibility"]))
            self.assertNotEqual(raw1[16:48], raw3[16:48])

        # Cross-ABI compatibility pins are rejected.
        self._reject("catalog_mismatch", read_catalog, dir3, target="android",
                     compatibility=abi1["compatibility"], field="compatibility")
        self._reject("catalog_mismatch", read_catalog, dir1, target="android",
                     compatibility=abi3["compatibility"], field="compatibility")
        self._reject("delivery_mismatch", builder.inspect_delivery, dir3, target="android",
                     compatibility=abi1["compatibility"], field="compatibility")

        # Swapping an ABI 1 startup.pack into an ABI 3 delivery is rejected even though both target Android (3).
        mixed = self.work / "mixed-abi"
        shutil.copytree(dir3, mixed)
        shutil.copyfile(dir1 / "startup.pack", mixed / "startup.pack")
        self._reject("pack_mismatch", read_catalog, mixed, target="android",
                     compatibility=abi3["compatibility"], path="startup.pack", field="header")
        self._reject("pack_mismatch", builder.inspect_delivery, mixed, target="android",
                     compatibility=abi3["compatibility"], path="startup.pack", field="header")

        # Shipping ABI 1 vs ABI 3 are also separated from each other and from development ABI 1 / ABI 3.
        ship1 = self._build(target="android", profile="shipping", abi=1)
        ship3 = self._build(target="android", profile="shipping", abi=3)
        all_compat = {abi1["compatibility"], abi3["compatibility"], ship1["compatibility"], ship3["compatibility"]}
        self.assertEqual(len(all_compat), 4)
        all_keys = [
            set(r["imports"]["keys"].values()) for r in (abi1, abi3, ship1, ship3)
        ]
        self.assertEqual(len(set().union(*all_keys)), 12)

        # Switching back to development ABI 1 and ABI 3 hits cache 100% and restores original revisions.
        for expected in (abi1, abi3):
            restored = self._build(target="android", profile="development", abi=expected["abi"])
            self.assertEqual(set(restored["imports"]["hits"]), V05_GUIDS)
            self.assertEqual(restored["imports"]["misses"], [])
            self.assertEqual(restored["contentRevision"], expected["contentRevision"])
            self.assertEqual(restored["compatibility"], expected["compatibility"])
            self.assertEqual(restored["imports"]["keys"], expected["imports"]["keys"])

        # Invalid ABI values are rejected cleanly.
        for bad_abi in (0, -1, True, False, 2**32, "3"):
            with self.subTest(bad_abi=bad_abi):
                self._reject("invalid_abi", builder.plan_project, self.project,
                             target="android", tools=self.tools, abi=bad_abi, field="abi")

    def test_android_truncated_and_trailing_pack_rejection(self):
        """Truncated, empty, trailing-byte, and swapped Android packs are rejected."""
        receipt = self._build(target="android", profile="shipping", abi=3)
        directory = self.out / receipt["directory"]
        catalog = builder.inspect_project(self.out)
        startup_path = directory / "startup.pack"
        demand_path = directory / "onDemand.pack"
        startup_orig = startup_path.read_bytes()
        demand_orig = demand_path.read_bytes()

        cases = (
            ("empty", b"", "pack_mismatch"),
            ("short_magic", startup_orig[:3], "pack_mismatch"),
            ("short_header", startup_orig[:PACK_HEADER.size - 1], "pack_mismatch"),
            ("header_only", startup_orig[:PACK_HEADER.size], "pack_invalid"),
            ("mid_block", startup_orig[:PACK_HEADER.size + 12], "pack_invalid"),
            ("minus_one_byte", startup_orig[:-1], "pack_invalid"),
            ("trailing_zero", startup_orig + b"\x00", "pack_mismatch"),
            ("swapped_with_ondemand", demand_orig, "pack_mismatch"),
        )
        for name, damaged, expected_code in cases:
            with self.subTest(pack="startup.pack", case=name):
                startup_path.write_bytes(damaged)
                for startup_only in (False, True):
                    self._reject(expected_code, read_catalog, directory,
                                 startup_only=startup_only, target="android",
                                 compatibility=receipt["compatibility"], path="startup.pack")
                    self._reject(expected_code, builder.inspect_delivery, directory,
                                 startup_only=startup_only, target="android",
                                 compatibility=receipt["compatibility"], path="startup.pack")
                startup_path.write_bytes(startup_orig)
        self.assertEqual(read_catalog(directory, target="android"), catalog)

        # Truncated / trailing / swapped onDemand.pack fails full verification, passes startup_only.
        demand_cases = (
            ("empty", b"", "pack_mismatch"),
            ("short_header", demand_orig[:PACK_HEADER.size - 1], "pack_mismatch"),
            ("minus_one_byte", demand_orig[:-1], "pack_invalid"),
            ("trailing_byte", demand_orig + b"\x01", "pack_mismatch"),
            ("swapped_with_startup", startup_orig, "pack_mismatch"),
        )
        for name, damaged, expected_code in demand_cases:
            with self.subTest(pack="onDemand.pack", case=name):
                demand_path.write_bytes(damaged)
                self._reject(expected_code, read_catalog, directory, startup_only=False,
                             target="android", compatibility=receipt["compatibility"], path="onDemand.pack")
                self._reject(expected_code, builder.inspect_delivery, directory, startup_only=False,
                             target="android", compatibility=receipt["compatibility"], path="onDemand.pack")
                # startup_only never opens onDemand.pack.
                self.assertEqual(
                    read_catalog(directory, startup_only=True, target="android",
                                 compatibility=receipt["compatibility"]),
                    catalog,
                )
                demand_path.write_bytes(demand_orig)
        self.assertEqual(builder.inspect_project(self.out), catalog)

    def test_android_tampered_pack_header_payload_and_resealed_forgeries(self):
        """Raw bit-flips and re-sealed structural forgeries in Android packs are rejected."""
        receipt = self._build(target="android", profile="development", abi=1)
        directory = self.out / receipt["directory"]
        original_catalog = builder.inspect_project(self.out)
        startup_path = directory / "startup.pack"
        startup_orig = startup_path.read_bytes()

        blade_row = original_catalog["assets"][BLADE]
        main_row = original_catalog["assets"][MAIN]

        # 1. Single-byte bit flips across NPK1 header and NBL1 blocks (without resealing).
        flips = (
            ("magic", 0, 0x01, "pack_mismatch"),
            ("version", 4, 0x01, "pack_mismatch"),
            ("target_to_windows", 6, ANDROID_TARGET_CODE ^ 1, "pack_mismatch"),
            ("target_to_web", 6, ANDROID_TARGET_CODE ^ 2, "pack_mismatch"),
            ("target_invalid_zero", 6, ANDROID_TARGET_CODE ^ 0, "pack_mismatch"),
            ("target_invalid_four", 6, ANDROID_TARGET_CODE ^ 4, "pack_mismatch"),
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
                self._reject(expected_code, read_catalog, directory, target="android",
                             compatibility=receipt["compatibility"], path="startup.pack")
                self._reject(expected_code, builder.inspect_project, self.out, path="startup.pack")
                startup_path.write_bytes(startup_orig)
        self.assertEqual(builder.inspect_project(self.out), original_catalog)

        # 2. Re-sealed structural forgeries (refreshed block sha256, catalog binding, and pack sha256).
        candidate = self.work / "resealed-android"
        candidate.mkdir()
        base_packs = {g: (directory / f"{g}.pack").read_bytes() for g in original_catalog["packs"]}

        def restore_candidate():
            _reseal_candidate(candidate, deepcopy(original_catalog),
                              {g: bytearray(b) for g, b in base_packs.items()})
            self.assertEqual(read_catalog(candidate, target="android"), original_catalog)

        restore_candidate()

        forgeries = (
            ("header_target_forged_to_windows", "pack_mismatch"),
            ("header_target_forged_to_web", "pack_mismatch"),
            ("catalog_target_forged_to_windows", "pack_mismatch"),
            ("slice_rect_mismatch", "pack_invalid"),
            ("prefab_local_id_tampered", "pack_invalid"),
            ("prefab_reserved_padding_nonzero", "pack_invalid"),
        )
        for case, expected_code in forgeries:
            with self.subTest(forgery=case):
                cat = deepcopy(original_catalog)
                packs = {g: bytearray(b) for g, b in base_packs.items()}
                startup = packs["startup"]
                main_meta = cat["assets"][MAIN]
                if case == "header_target_forged_to_windows":
                    startup[6] = 1
                elif case == "header_target_forged_to_web":
                    startup[6] = 2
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

    def test_android_truncated_candidate_preserves_previous_publication_and_cache(self):
        """A truncated Android candidate pack never replaces current.json or pollutes the cache."""
        first = self._build(target="android", profile="development", abi=1)
        prev_out = _snapshot(self.out)
        prev_cache = _snapshot(self.cache)
        prev_catalog = builder.inspect_project(self.out)

        (self.project / "art/blade.png").write_bytes(_changed_png())
        real_write = builder.write_catalog

        for pack_name in ("startup.pack", "onDemand.pack"):
            with self.subTest(truncated_pack=pack_name):
                def truncate_pack(directory, *args, **kwargs):
                    result = real_write(directory, *args, **kwargs)
                    target_file = directory / pack_name
                    target_file.write_bytes(target_file.read_bytes()[:-1])
                    return result

                with patch.object(builder, "write_catalog", truncate_pack):
                    self._reject("pack_invalid", self._build, target="android",
                                 profile="development", abi=1, path=pack_name)
                self.assertEqual(_snapshot(self.out), prev_out)
                self.assertEqual(_snapshot(self.cache), prev_cache)
                self.assertEqual(builder.inspect_project(self.out), prev_catalog)

        # Retry without fault publishes the updated pixels and passes full binary verification.
        recovered = self._build(target="android", profile="development", abi=1)
        self.assertNotEqual(recovered["contentRevision"], first["contentRevision"])
        self.assertEqual(set(recovered["imports"]["misses"]), V05_GUIDS)
        new_dir = self.out / recovered["directory"]
        new_catalog = builder.inspect_project(self.out)
        self._assert_pack_binary(new_dir, new_catalog, "startup", [BLADE, MAIN],
                                 expected_pixels=GREEN + RED * 3)
        self._assert_pack_binary(new_dir, new_catalog, "onDemand", [PREVIEW])


if __name__ == "__main__":
    unittest.main()
