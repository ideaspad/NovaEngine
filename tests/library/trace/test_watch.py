"""TEST-010-12 / V07. Read the eight real V05 publications produced by fixtures.py.

Set NOVA_TRACE_DATA to the fixtures --out directory. All fault injections use
temporary copies. The originals and their argv.json digests remain the oracle.
"""
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/qa_cli"))
try:
    from trace_catalog import load
finally:
    del sys.path[0]

TARGETS = ("windows", "web")
BLADE = "c300000000000012"
MAIN = "c300000000000021"
LOCATIONS = {"A": "art/blade.png", "M": "art/weapons/b.png"}
PAYLOAD = ("catalog.json", "startup.pack", "onDemand.pack")


def files(root):
    return {path.name: path.read_bytes() for path in root.iterdir()}


def digest(data):
    return sha256(data).hexdigest()


def encode(value):
    return json.dumps(value, sort_keys=True, ensure_ascii=False, separators=(",", ":")).encode("utf-8")


def changed(data):
    return data[:-1] + bytes([data[-1] ^ 1])


class TraceCatalog(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not os.environ.get("NOVA_TRACE_DATA"):
            raise RuntimeError("Set NOVA_TRACE_DATA to the fixtures.py --out directory")
        cls.data = Path(os.environ["NOVA_TRACE_DATA"]).resolve(strict=True)
        cls.argv = json.loads((cls.data / "argv.json").read_bytes())
        cls.summary = json.loads((cls.data / "summary.json").read_bytes())
        cls.original = {}
        for target in TARGETS:
            for code in ("d", "s"):
                for version in LOCATIONS:
                    key = f"{code}/{target}/{version}"
                    cls.original[key] = files(cls.data / "out" / key)

    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="Nova trace 目录 ")
        self.addCleanup(temporary.cleanup)
        self.temp = Path(temporary.name)

    def tearDown(self):
        for key, original in self.original.items():
            self.assertEqual(files(self.data / "out" / key), original, key)

    def check_development(self, root, target, version="A"):
        key = f"d/{target}/{version}"
        saved = self.original[key]
        manifest = json.loads(saved["delivery.json"])
        result = load(root, target=target)
        self.assertEqual(result["delivery"], self.argv[key][5])
        self.assertEqual(result["sourceMap"], digest(saved["sources.json"]))
        for field in ("target", "profile", "abi", "compatibility", "buildId", "contentRevision"):
            self.assertEqual(result[field], manifest[field], field)
        # Frozen arrays may be tuples. Compare the full JSON values consumed by the CLI.
        for field, name in (("mapping", "sources.json"), ("catalog", "catalog.json")):
            self.assertEqual(json.loads(encode(result[field])), json.loads(saved[name]))
        texture = result["mapping"]["assets"][BLADE]
        self.assertEqual(texture["path"], LOCATIONS[version])
        self.assertEqual(texture["declaredAt"], LOCATIONS[version] + ".meta")
        self.assertEqual(texture["slices"][0]["localId"], "7")
        sources = self.summary["inputs"][version]
        self.assertEqual(texture["sha256"], sources[texture["path"]])
        self.assertEqual(texture["declarationSha256"], sources[texture["declaredAt"]])
        return result

    def test_original_publications(self):
        self.assertEqual(digest((self.data / "argv.json").read_bytes()), self.summary["argv"])
        for key, payload in self.original.items():
            code, target, version = key.split("/")
            with self.subTest(key=key):
                dev = code == "d"
                profile, abi = ("development", 1) if dev else ("shipping", 3)
                expected = {"delivery.json", *PAYLOAD}
                if dev:
                    expected.add("sources.json")
                self.assertEqual(set(payload), expected)
                for name, raw in payload.items():
                    self.assertEqual(digest(raw), self.summary["files"][f"{key}/{name}"], name)
                doc = json.loads(payload["delivery.json"])
                self.assertEqual((doc["target"], doc["profile"], doc["abi"]), (target, profile, abi))
                self.assertEqual(self.argv[key], [key, target, profile, str(abi), doc["compatibility"],
                                                  digest(payload["delivery.json"])])
                self.assertEqual(doc["contentRevision"], digest(payload["catalog.json"]))
                self.assertEqual(doc["catalog"]["sha256"], doc["contentRevision"])
                for pack in ("startup", "onDemand"):
                    raw = payload[pack + ".pack"]
                    self.assertEqual(doc["packs"][pack],
                                     {"file": pack + ".pack", "sha256": digest(raw), "size": len(raw)})
                root = self.data / "out" / key
                if dev:
                    self.assertEqual(doc["sourceMap"], {"file": "sources.json",
                                                        "sha256": digest(payload["sources.json"])})
                    self.check_development(root, target, version)
                else:
                    self.assertNotIn("sourceMap", doc)
                    with self.assertRaises(ValueError):
                        load(root, target=target)
                    self.assertEqual(payload, self.original[f"s/{target}/A"])

    def test_move_preserves_content_and_previous_locations(self):
        for target in TARGETS:
            with self.subTest(target=target):
                a, m = (self.original[f"d/{target}/{v}"] for v in ("A", "M"))
                for name in PAYLOAD:
                    self.assertEqual(a[name], m[name], name)
                expected = json.loads(a["sources.json"])
                expected["assets"][BLADE].update(path=LOCATIONS["M"], declaredAt=LOCATIONS["M"] + ".meta")
                self.assertEqual(json.loads(m["sources.json"]), expected)
                # Keep the actual directory, then restore it to the same name.
                # A cache keyed only by the path or content revision is stale.
                root = self.temp / target / "current"
                previous = root.with_name("previous")
                publications = self.data / "out/d" / target
                shutil.copytree(publications / "A", root)
                first = self.check_development(root, target)
                root.rename(previous)
                with self.assertRaises(ValueError):
                    load(root, target=target)
                shutil.copytree(publications / "M", root)
                moved = self.check_development(root, target, "M")
                root.rename(root.with_name("moved"))
                previous.rename(root)
                restored = self.check_development(root, target)
                self.assertEqual(files(root), a)
                self.assertEqual(encode(first), encode(restored))
                for field in ("buildId", "compatibility", "contentRevision"):
                    self.assertEqual(first[field], moved[field], field)
                for field in ("sourceMap", "delivery"):
                    self.assertNotEqual(first[field], moved[field], field)
                for record, version in ((first, "A"), (moved, "M")):
                    self.assertEqual(record["mapping"]["assets"][BLADE]["path"], LOCATIONS[version])
                with self.assertRaises(TypeError):
                    first["mapping"]["assets"][BLADE]["path"] = LOCATIONS["M"]
                with self.assertRaises(TypeError):
                    moved["catalog"]["assets"][BLADE]["slices"][0] = {}

    def reject_and_restore(self, target, changes):
        key = f"d/{target}/A"
        root = self.temp / target
        shutil.copytree(self.data / "out" / key, root, dirs_exist_ok=True)
        before = encode(self.check_development(root, target))
        for name, data in changes.items():
            if data is None:
                (root / name).unlink()
            else:
                (root / name).write_bytes(data)
        self.assertNotEqual(files(root), self.original[key])
        with self.assertRaises(ValueError):
            load(root, target=target)
        for name in changes:
            (root / name).write_bytes(self.original[key][name])
        self.assertEqual(files(root), self.original[key])
        self.assertEqual(encode(self.check_development(root, target)), before)

    def test_missing_or_corrupt_file_then_restore(self):
        for target in TARGETS:
            for name, payload in self.original[f"d/{target}/A"].items():
                for fault, data in (("missing", None), ("changed", changed(payload))):
                    with self.subTest(target=target, name=name, fault=fault):
                        self.reject_and_restore(target, {name: data})

    def test_mixed_publications_then_restore(self):
        for target, other in (("windows", "web"), ("web", "windows")):
            with self.subTest(target=target, fault="target"):
                root = self.data / f"out/d/{target}/A"
                with self.assertRaises(ValueError):
                    load(root, target=other)
                self.check_development(root, target)
            moved = f"d/{target}/M"
            for key, name in ((moved, "sources.json"), (moved, "delivery.json"), (f"d/{other}/A", "catalog.json")):
                with self.subTest(target=target, wrong=key, file=name):
                    self.reject_and_restore(target, {name: self.original[key][name]})
            with self.subTest(target=target, fault="shipping with leftover map"):
                self.reject_and_restore(target, self.original[f"s/{target}/A"])

    def test_inconsistent_mapping_even_with_updated_digest(self):
        for target in TARGETS:
            original = self.original[f"d/{target}/A"]
            for case in ("buildId", "contentRevision", "extra asset", "reference", "slice", "path", "duplicate"):
                with self.subTest(target=target, case=case):
                    mapping = json.loads(original["sources.json"])
                    assets = mapping["assets"]
                    if case in ("buildId", "contentRevision"):
                        mapping[case] = "f" * 64
                    elif case == "extra asset":
                        assets["c300000000000099"] = assets[BLADE]
                    elif case == "reference":
                        assets[MAIN]["references"][0]["localId"] = "8"
                    elif case == "slice":
                        assets[BLADE]["slices"][0]["rect"][0] = 1
                    elif case == "path":
                        assets[BLADE].update(path="../b.png", declaredAt="../b.png.meta")
                    raw = encode(mapping)
                    if case == "duplicate":
                        raw = b'{"assets":{},' + raw[1:]
                    manifest = json.loads(original["delivery.json"])
                    manifest["sourceMap"]["sha256"] = digest(raw)
                    self.reject_and_restore(target, {"delivery.json": encode(manifest), "sources.json": raw})


if __name__ == "__main__":
    unittest.main()
