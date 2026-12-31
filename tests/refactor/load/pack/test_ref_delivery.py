"""RFLOAD-03. Inspect actual package ranges, source separation and publication failures."""
from hashlib import sha256
import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[4]
sys.path[:0] = [str(ROOT / d) for d in ("tools/asset_baker", "tools/binding_generator", "tests/refactor/data")]
try:
    import card_fixture as cards
    from declared_types import build_catalog
    from nova_baker import ref_delivery as baker
finally:
    del sys.path[:3]


def encode(obj):
    return json.dumps(obj, ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode()


def inventory(root):
    return {p.relative_to(root).as_posix(): p.read_bytes() for p in root.rglob("*") if p.is_file()}


def sha(data):
    return sha256(data).hexdigest()


def read(path):
    return json.loads(path.read_bytes())


class DeliveryTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory(prefix="REF delivery ")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.project = self.root / "source"
        self.options = dict(target="windows", abi=1, build_id=sha(b"test host"), types_sha256=cards.TYPES_SHA256)

    def build(self, name="A", **options):
        return baker.build_delivery(self.project, self.root / name, **(self.options | options))

    def small_project(self):
        """A public renamed root, a private dependency and an unreachable entry."""
        types = encode(build_catalog(native=[ROOT / "tests/library/metadata/halo.json"]))
        self.options["types_sha256"] = sha(types)
        project = dict(namespace="game", assetRoots=["data"], identityFiles=["assets.ids.json"],
                       declarations=dict(path="types.json", version=1, sha256=sha(types)),
                       groups=dict(startup=["old"], onDemand=["game:new"]))
        ids = [f"{number:016x}" for number in (10, 20, 30)]
        events = [dict(allocate=ids[0], key="game:old", locals=["9007199254740993"]),
                  dict(rename=ids[0], old="game:old", new="game:new", redirect=True),
                  dict(allocate=ids[1]), dict(allocate=ids[2])]
        (self.project / "data").mkdir(parents=True)
        (self.project / "nova.project.json").write_bytes(encode(project))
        (self.project / "types.json").write_bytes(types)
        (self.project / "assets.ids.json").write_bytes(encode({"events": events}))
        for i, guid in enumerate(ids):
            asset = dict(schemaVersion=1, type="Prefab", guid=guid, children=[])
            if i == 0:
                asset.update(key="new", children=[dict(localId="9007199254740993", prefab={"guid": ids[1]})])
            (self.project / f"data/{i}.json").write_bytes(encode(asset))
        return ids

    def test_redirect_private_and_overlapping_closures(self):
        public, private, unused = self.small_project()
        receipt = self.build()
        self.assertEqual((receipt["startup"], receipt["onDemand"]), ([public, private], []))
        delivery = self.root / "A/delivery"
        self.assertEqual(set(inventory(delivery)), {"catalog.json", "startup.pack"})
        assets = read(delivery / "catalog.json")["assets"]
        self.assertEqual(assets[public]["aliases"], ["game:old"])
        self.assertEqual(assets[public]["dependencies"], [private])
        self.assertIsNone(assets[private]["key"])
        self.assertNotIn(unused, assets)
        path = self.project / "data/2.json"
        original = path.read_bytes()
        path.write_bytes(original[:-1])
        with self.assertRaisesRegex(ValueError, "invalid_json"):
            self.build("B")
        self.assertFalse((self.root / "B").exists())
        path.write_bytes(original)
        self.assertEqual(receipt, self.build("B"))

    def test_publish_checks_both_inputs_and_outputs(self):
        self.small_project()
        self.build()
        keep = inventory(self.root / "A")
        with self.assertRaises(FileExistsError):
            self.build()
        with self.assertRaisesRegex(ValueError, "invalid_destination"):
            self.build("source/inside")
        source = self.project / "data/0.json"
        original = source.read_bytes()
        write = baker._write

        def interfere(path, parts):
            result = write(path, parts)
            if path.name == "sources.json":
                file = source if kind == "source_changed" else path.parent / "delivery/startup.pack"
                stamp = file.stat()
                data = file.read_bytes()
                file.write_bytes(data[:-1] + bytes([data[-1] ^ 1]))
                os.utime(file, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
            return result

        for kind in ("source_changed", "delivery_mismatch"):
            with self.subTest(kind=kind), patch.object(baker, "_write", side_effect=interfere):
                with self.assertRaisesRegex(ValueError, kind):
                    self.build("B")
            self.assertFalse((self.root / "B").exists())
            self.assertEqual(inventory(self.root / "A"), keep)
            source.write_bytes(original)
        self.build("B")
        self.assertEqual(inventory(self.root / "B"), keep)

    def test_compatibility_and_declared_inputs(self):
        self.small_project()
        for changes in (dict(build_id="0" * 64), dict(abi=True), dict(abi=2**32), dict(target="other"),
                        dict(types_sha256=sha(b"wrong"))):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                self.build(**changes)
        project = self.project / "nova.project.json"
        raw = read(project)
        for change in (dict(assetRoots=["../data"]), dict(groups={"startup": []}),
                       dict(groups={"startup": ["missing"]}), dict(groups={"startup": ["old", "new"]})):
            project.write_bytes(encode(raw | change))
            with self.subTest(change=change), self.assertRaises(ValueError):
                self.build()
        self.assertFalse((self.root / "A").exists())
        project.write_bytes(encode(raw))
        self.build()

    def card_project(self):
        if not os.environ.get("NOVA_REF_TYPES"):
            self.skipTest("set NOVA_REF_TYPES to the RFTYPE-03 full types.json")
        cards.make_project(self.project, Path(os.environ["NOVA_REF_TYPES"]))

    def test_five_plus_two_including_exact_payload_bytes(self):
        self.card_project()
        before = inventory(self.project)
        receipt = self.build()
        self.assertEqual(before, inventory(self.project))
        self.assertEqual(receipt["startup"], sorted([cards.UI_GUID, cards.CARD_GUID, cards.SWORD_GUID,
                                                     cards.IMAGE_GUID, cards.FX_GUID]))
        self.assertEqual(receipt["onDemand"], [cards.SCENE_GUID, cards.DATA_GUID])
        files = inventory(self.root / "A/delivery")
        self.assertEqual(set(files), {"catalog.json", "startup.pack", "onDemand.pack"})
        self.assertEqual(sha(files["catalog.json"]), receipt["contentRevision"])
        for name in (*before, "sources.json", "receipt.json"):
            self.assertNotIn(name.encode(), b"".join(files.values()))
        origins = read(self.root / "A/sources.json")
        self.assertEqual(origins["contentRevision"], receipt["contentRevision"])
        catalog = json.loads(files["catalog.json"])
        unsigned = {k: v for k, v in catalog.items() if k not in ("binding", "packs")}
        binding = sha256(encode(unsigned)).digest()
        self.assertEqual(catalog["binding"], binding.hex())
        for number, group in enumerate(("startup", "onDemand"), start=1):
            data = files[group + ".pack"]
            self.assertEqual(catalog["packs"][group], {"size": len(data), "sha256": sha(data)})
            self.assertEqual(data[:40], b"RFP1" + bytes([number, 0, 0, 0]) + binding)
            offset = 40
            if group == "startup":
                types = before["types.json"]
                self.assertEqual(catalog["declarations"], dict(offset=40, size=len(types), version=1,
                                                               sha256=cards.TYPES_SHA256))
                self.assertEqual(data[40:40 + len(types)], types)
                offset += len(types)
            for guid in receipt[group]:
                row = catalog["assets"][guid]
                self.assertEqual(row["pack"], group)
                if group == "startup":
                    self.assertLessEqual(set(row["dependencies"]), set(receipt["startup"]))
                for field in (("document", "image") if guid == cards.IMAGE_GUID else ("document",)):
                    source = origins["files"][guid][field]
                    raw = before[source["path"]]
                    self.assertEqual(source["sha256"], sha(raw))
                    if field == "document":
                        self.assertEqual(json.loads(raw)["guid"], guid)
                        raw = json.dumps(json.loads(raw), ensure_ascii=False, separators=(",", ":")).encode()
                    self.assertEqual(row[field], dict(offset=offset, size=len(raw), sha256=sha(raw)))
                    self.assertEqual(data[offset:offset + len(raw)], raw)
                    offset += len(raw)
            self.assertEqual(offset, len(data))

    def test_same_demand_bytes_different_binding_and_move(self):
        self.card_project()
        scene = self.project / cards.SCENE_PATH
        literal = b"5.00000000000000001e-1"
        scene.write_bytes(scene.read_bytes().replace(b"0.5", literal))
        self.build()
        panel = self.project / cards.UI_PATH
        panel.write_bytes(panel.read_bytes().replace(b'"width": 80', b'"width": 120'))
        self.build("B")
        old, new = (inventory(self.root / version / "delivery") for version in ("A", "B"))
        self.assertIn(literal, old["onDemand.pack"])
        self.assertEqual(old["onDemand.pack"][40:], new["onDemand.pack"][40:])
        self.assertNotEqual(old["onDemand.pack"][8:40], new["onDemand.pack"][8:40])
        panel.rename(panel.with_name("renamed.json"))
        self.build("moved")
        self.assertEqual(new, inventory(self.root / "moved/delivery"))
        origins = read(self.root / "moved/sources.json")
        self.assertEqual(origins["files"][cards.UI_GUID]["document"]["path"], "assets/renamed.json")

    def test_bad_slice_then_retry(self):
        self.card_project()
        meta = self.project / cards.META_PATH
        original = meta.read_bytes()
        bad = json.loads(original)
        bad["import"]["slices"][0]["rect"] = [1, 0, 2, 1]
        meta.write_bytes(encode(bad))
        with self.assertRaises(baker.CookError) as caught:
            self.build()
        self.assertEqual(caught.exception.diagnostic,
                         dict(code="invalid_import", path=cards.META_PATH, field="import.slices[0].rect"))
        self.assertFalse((self.root / "A").exists())
        meta.write_bytes(original)
        self.build()


if __name__ == "__main__":
    unittest.main()
