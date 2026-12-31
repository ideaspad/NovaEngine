"""Pure Python native-side declaration tests. No managed SDK is needed."""
from copy import deepcopy
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/binding_generator"))
try:
    from declared_types import build_catalog, export
finally:
    sys.path.pop(0)


class Declarations(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.path = self.root / "project.json"
        self.halo = ROOT / "tests/library/metadata/halo.json"
        self.history = self.halo.with_name("history.json")
        self.project = json.loads(self.halo.read_bytes())
        self.item = self.project["types"][0]
        self.fields = self.item["fields"]

    def build(self, development=False):
        self.path.write_text(json.dumps(self.project), encoding="utf-8")
        return build_catalog(native=[self.path], history=[self.history], development=development)

    def test_halo_authoring_and_inspection(self):
        item, = self.build()["types"]
        self.assertEqual(item["retiredIds"], ["4"])
        texture, opacity = item["fields"]
        self.assertEqual((texture["required"], texture["referenceType"], texture["defaultText"]),
                         (True, "Texture", None))
        self.assertEqual((opacity["stableId"], opacity["name"], opacity["unit"], opacity["minimumText"],
                          opacity["maximumText"], opacity["defaultText"]), ("2", "opacity", "ratio", "0", "1", "1"))
        self.assertEqual(opacity["permissions"], ["create", "prefab", "read", "update"])
        texture, opacity, count = self.build(True)["types"][0]["fields"]
        self.assertNotIn("write", texture["permissions"])
        self.assertIn("write", opacity["permissions"])
        self.assertEqual((count["name"], count["permissions"], count["development"]),
                         ("submittedCount", ["inspect"], True))

    def test_decimal_text_keeps_more_precision_than_binary64(self):
        source = self.halo.read_text(encoding="utf-8").replace('"default": 1, "range": [0, 1]',
            '"default": 0.10000000000000000001, "range": [0, 0.10000000000000000001]')
        self.path.write_text(source, encoding="utf-8")
        field = build_catalog(native=[self.path])["types"][0]["fields"][1]
        self.assertEqual(field["maximumText"], "0.10000000000000000001")
        self.assertEqual(field["defaultText"], field["maximumText"])

    def test_duplicate_serialized_name_and_alias(self):
        self.fields[1]["aliases"] = ["texture"]
        with self.assertRaisesRegex(ValueError, "duplicate field name or alias"):
            self.build()
        self.fields[1]["aliases"] = ["oldOpacity"]
        self.assertEqual(self.build()["types"][0]["fields"][1]["aliases"], ["oldOpacity"])

    def test_reuse_after_deleting_tombstone(self):
        self.item["retired"] = []
        self.fields[1]["id"] = 4
        with self.assertRaisesRegex(ValueError, "reused historical retired field"):
            self.build()

    def test_history_rejects_renumbering_and_unretired_deletion(self):
        self.fields[1]["id"] = 9
        for retired in ([4], [2, 4]):
            self.item["retired"] = retired
            with self.assertRaisesRegex(ValueError, "alias opacity reassigned from field 2 to 9"):
                self.build()
        self.fields[1]["name"] = "alpha"
        self.item["retired"] = [4]
        with self.assertRaisesRegex(ValueError, "deleted field 2 must be retired"):
            self.build()
        self.fields[1]["id"] = 2
        with self.assertRaisesRegex(ValueError, "missing historical name"):
            self.build()
        self.fields[1]["aliases"] = ["opacity"]
        self.assertEqual(self.build()["types"][0]["fields"][1]["stableId"], "2")

    def test_history_rejects_ambiguous_id_encoding(self):
        history = json.loads(self.history.read_bytes())
        history["types"][0]["retiredIds"] = []
        self.history = self.root / "ambiguous.json"
        self.history.write_text(json.dumps(history), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "ambiguous retirement history"):
            self.build()

    def test_type_name_cannot_be_assigned_to_another_guid(self):
        self.item["guid"] = "a001002003004006"
        with self.assertRaisesRegex(ValueError, "historical type Halo reassigned"):
            self.build()

    def test_reject_duplicate_type_guid_and_name(self):
        other = deepcopy(self.item)
        self.project["types"].append(other)
        with self.assertRaisesRegex(ValueError, "duplicate type GUID"):
            self.build()
        other["guid"] = "a001002003004006"
        with self.assertRaisesRegex(ValueError, "duplicate serialized type name"):
            self.build()

    def test_duplicate_json_key_never_publishes(self):
        self.path.write_text('{"schema":1,"schema":1}', encoding="utf-8")
        directory = self.root / "result"
        with self.assertRaisesRegex(ValueError, "duplicate JSON key"):
            export(directory, native=[self.path])
        self.assertFalse(directory.exists())
        digest = export(directory, native=[self.halo])
        self.assertEqual(len(digest), 64)
        original = (directory / "types.json").read_bytes()
        with self.assertRaisesRegex(ValueError, "output exists"):
            export(directory, native=[self.halo], development=True)
        self.assertEqual((directory / "types.json").read_bytes(), original)

    def test_order_independent_and_no_uint64_rounding(self):
        self.item.update(guid="a001002003004006", name="OtherHalo")
        self.fields[1]["id"] = 9007199254740993
        self.fields[0]["id"] = 9007199254740992
        first = self.build()
        self.assertEqual([f["stableId"] for f in first["types"][0]["fields"]],
                         ["9007199254740992", "9007199254740993"])
        self.fields.reverse()
        self.assertEqual(first, self.build())

    def test_invalid_guid_version_and_scalar(self):
        self.item["guid"] = self.item["guid"].upper()
        with self.assertRaisesRegex(ValueError, "lowercase type GUID"):
            self.build()
        self.item["guid"] = self.item["guid"].lower()
        self.project["schema"] = 2
        with self.assertRaisesRegex(ValueError, "unsupported declaration schema"):
            self.build()
        self.project["schema"] = 1
        self.fields[1]["default"] = 1.5
        with self.assertRaisesRegex(ValueError, "default outside range"):
            self.build()


if __name__ == "__main__":
    unittest.main(verbosity=2)
