"""Native module closure and signature checks without a managed runtime."""
from copy import deepcopy
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/binding_generator"))
try:
    from selected_types import compatible, export
finally:
    sys.path.pop(0)


class Selection(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.work = Path(temp.name)
        self.project = json.loads((ROOT / "tests/library/metadata/halo.json").read_bytes())

    def make(self, label, modules=("Glow",), *, version=1, platform="windows", required=()):
        path = self.work / f"{label}.json"
        path.write_text(json.dumps(self.project), encoding="utf-8")
        out = self.work / label
        pin = export(out, native=[path], modules=list(modules), version=version, platform=platform,
                     required=required, assembly="Example")
        return out, pin

    def test_closure_and_unselected_declarations(self):
        self.project["definitions"].extend([dict(name="Game", private=["Glow"]), dict(name="Unused")])
        self.project["types"].append(dict(name="Unsupported", guid="d100000000000003", provider="Unused"))
        path, _ = self.make("selected", ("Game",))
        actual = json.loads((path / "contract.json").read_bytes())
        self.assertEqual(actual["modules"], ["Game", "Glow", "RuntimeCore"])
        self.assertEqual([item["name"] for item in actual["types"]], ["Halo"])
        self.assertFalse((path / "linker.xml").exists())
        self.assertNotIn("Unused", "".join(f.read_text(encoding="utf-8") for f in path.iterdir()))
        with self.assertRaisesRegex(ValueError, "missing provider"):
            self.make("bad", ("Game",), required=["d100000000000003"])
        self.assertFalse((self.work / "bad").exists())

    def test_provider_and_root_must_resolve(self):
        with self.assertRaisesRegex(ValueError, "missing"):
            self.make("unknown", ("Unknown",))
        self.project["types"][0]["provider"] = "Absent"
        with self.assertRaisesRegex(ValueError, "missing provider Absent"):
            self.make("missing")
        self.assertFalse((self.work / "missing").exists())

    def test_method_signature_changes_while_fields_remain_identical(self):
        base = self.make("initial")
        prior = deepcopy(self.project)
        self.project["types"][0]["methods"][0]["parameters"].append("uint32_t")
        candidate = self.make("changed")
        self.assertEqual((base[0] / "types.json").read_bytes(), (candidate[0] / "types.json").read_bytes())
        with self.assertRaisesRegex(ValueError, "signature mismatch a001002003004005"):
            compatible(*base, *candidate)
        self.project = prior
        self.project["types"][0]["methods"].reverse()
        self.project["types"][0]["fields"].reverse()
        fixed = self.make("fixed")
        compatible(*base, *fixed)
        self.assertEqual(base[1], fixed[1])

    def test_pins_and_version_precede_binding(self):
        base = self.make("base")
        with self.assertRaisesRegex(ValueError, "incompatible version"):
            compatible(*base, *self.make("next", version=2))
        with self.assertRaisesRegex(ValueError, "incompatible platform"):
            compatible(*base, *self.make("other", platform="web"))
        candidate = self.make("candidate")
        with self.assertRaisesRegex(ValueError, "contract digest mismatch"):
            compatible(*base, candidate[0], "0" * 64)
        (candidate[0] / "types.json").write_bytes(b"{}")
        with self.assertRaisesRegex(ValueError, "catalog digest mismatch"):
            compatible(*base, *candidate)


if __name__ == "__main__":
    unittest.main(verbosity=2)
