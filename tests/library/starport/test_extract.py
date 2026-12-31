"""Lossless STARPORT texture round trip through the public Nova Baker."""
from importlib.util import module_from_spec, spec_from_file_location
from io import BytesIO
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
from zipfile import ZipFile


HERE = Path(__file__).resolve().parent
spec = spec_from_file_location("starport_extract", HERE / "extract.py")
extract = module_from_spec(spec)
spec.loader.exec_module(extract)


class StarportTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        path = str(extract.ROOT / "tools/asset_baker")
        sys.path.insert(0, path)
        cls.addClassCleanup(sys.path.remove, path)
        temp = TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.base = Path(temp.name)
        art = cls.base / "art"
        art.mkdir()
        events = []
        for number, name in enumerate(extract.NAMES, 1):
            key, guid = "starport:" + name, f"{0xa731000000000000 + number:016x}"
            local = [{"localId": "65", "name": "u65", "rect": [0, 1, 1, 1]}] if name == "alphabet" else []
            events.append({"allocate": guid, "key": key, "locals": [s["localId"] for s in local]})
            meta = {"type": "Texture", "guid": guid, "key": key, "import": {"slices": local}}
            (art / f"{name}.png.meta").write_text(json.dumps(meta), "utf-8")
            pixels = bytes([255, number, 1, 0, 0, number, 165, 75])
            (art / f"{name}.png").write_bytes(extract.png(1, 2, pixels))
        (cls.base / "assets.ids.json").write_text(json.dumps({"events": events}), "utf-8")
        project = {"assetRoots": ["art"], "identityFiles": ["assets.ids.json"], "namespace": "starport",
                   "groups": {"startup": [row["key"] for row in events]}}
        (cls.base / "nova.project.json").write_text(json.dumps(project), "utf-8")
        content = cls.base / "cooked"
        catalog = extract.bake(cls.base, content, "e" * 64)
        data = (content / "catalog.json").read_bytes()
        rev = extract.digest(data)
        receipt = {"schema": "nova.library.delivery.v1", "profile": "shipping", "abi": 3,
                   "target": "android", "contentRevision": rev, "compatibility": catalog["compatibility"],
                   "catalog": {"file": "catalog.json", "sha256": rev}, "packs": catalog["packs"]}
        cls.files = {"startup.pack": (content / "startup.pack").read_bytes(), "catalog.json": data,
                     "delivery.json": json.dumps(receipt).encode("utf-8")}

    def recover(self, files):
        target = self.base / self._testMethodName
        target.mkdir()
        data = BytesIO()
        with ZipFile(data, "w") as z:
            for name, payload in files.items():
                z.writestr("assets/p/" + name, payload)
        with ZipFile(data) as z:
            return extract.recover(z, target)

    def test_roundtrip(self):
        result = self.recover(self.files)
        self.assertEqual(result["images"]["alphabet"]["slices"], 1)
        self.assertEqual(result["images"]["alphabet"]["pixels"],
                         extract.digest(bytes([255, 9, 1, 0, 0, 9, 165, 75])))
        self.assertEqual(len(result["images"]), 9)

    def test_missing_pack(self):
        with self.assertRaisesRegex(ValueError, "Missing or duplicate"):
            self.recover({k: v for k, v in self.files.items() if k != "startup.pack"})

    def test_truncated_pack(self):
        with self.assertRaisesRegex(ValueError, "pack_invalid"):
            self.recover({**self.files, "startup.pack": self.files["startup.pack"][:-1]})

    def test_wrong_content_revision(self):
        receipt = json.loads(self.files["delivery.json"])
        receipt["contentRevision"] = "0" * 64
        with self.assertRaisesRegex(ValueError, "Inconsistent"):
            self.recover({**self.files, "delivery.json": json.dumps(receipt).encode("utf-8")})


if __name__ == "__main__":
    unittest.main()
