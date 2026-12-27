"""TEST-010-09: public schema, application ABI and offline tool identity."""
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(Path(__file__).resolve().parent), str(ROOT / "tools/asset_baker"),
                str(ROOT / "tools/project_builder")]
from nova_baker import library_catalog
from nova_baker.registry import CookError
from nova_builder import library_project as builder
from project_fixture import BLADE, MAIN, PREVIEW, write_project


HALO = "a001002003004005"
ORDER = [BLADE, MAIN, PREVIEW]
GENERATORS = {
    "share/NovaModules/generate.py": "engine/bridges/registration/generate.py",
    "share/NovaMetadata/library_metadata.py": "tools/binding_generator/library_metadata.py",
}


def _read(path):
    return json.loads(path.read_bytes())


def _write(path, obj):
    path.write_bytes(json.dumps(obj, ensure_ascii=False, indent=2).encode("utf-8"))


def _files(directory):
    return {p.relative_to(directory): p.read_bytes() for p in directory.rglob("*") if p.is_file()}


class SchemaChanges(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory(prefix="Nova schema ")
        self.addCleanup(scratch.cleanup)
        self.work = Path(scratch.name)
        self.out = self.work / "output"
        self.cache = self.work / "cache"
        self.tools = self.work / "SDK tools"
        # Mutate only a private, byte-identical copy of the installed generators.
        prefix = os.environ.get("NOVA_LIBRARY_TOOLS")
        for name, source in GENERATORS.items():
            tool = self.tools / name
            tool.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(Path(prefix) / name if prefix else ROOT / source, tool)

        self.root = write_project(self.work / "project")
        self.config = self.root / "nova.project.json"
        self.schema = self.root / "types/halo.json"
        self.schema.parent.mkdir()
        project = _read(self.config)
        project["modules"].append("Glow")
        project["metadata"] = {"project": "types/halo.json", "history": "types/history.json"}
        for name in ("halo.json", "history.json"):
            shutil.copyfile(ROOT / "tests/library/metadata" / name, self.schema.parent / name)
        _write(self.config, project)
        # The two real consumers use the same texture. Only main inherits opacity.
        for name, values in (("main", {}), ("preview", {"2": 0.25})):
            path = self.root / f"prefabs/{name}.json"
            prefab = _read(path)
            node = prefab["nodes"][0]
            fields = {"1": node["image"], **values}
            node["components"] = [{"typeGuid": HALO, "fields": fields}]
            _write(path, prefab)
        self.options = dict(target="windows", tools=self.tools, abi=1)

    def build(self, misses, *, cold=False):
        if cold:
            base = Path(tempfile.mkdtemp(prefix="independent ", dir=self.work))
            out, cache = base / "out", base / "cache"
        else:
            out, cache = self.out, self.cache
        before = _files(self.root)
        with patch.object(library_catalog, "_import_block", wraps=library_catalog._import_block) as importer:
            receipt = builder.build_project(self.root, out, cache=cache, **self.options)
        self.assertEqual(before, _files(self.root))
        imported = [call.args[0].guid for call in importer.call_args_list]
        self.assertEqual(imported, misses)
        self.assertEqual(receipt["imports"]["misses"], misses)
        self.assertEqual(receipt["imports"]["hits"], [g for g in ORDER if g not in misses])
        self.assertEqual(receipt["imports"]["repaired"], [])
        self.assertEqual(set(receipt["imports"]["keys"]), set(ORDER))
        catalog = builder.inspect_project(out)
        self.assertEqual(receipt["compatibility"], catalog["compatibility"])
        self.assertEqual(receipt["abi"], self.options["abi"])
        self.assertEqual(receipt["profile"], self.options.get("profile", "development"))
        self.assertFalse(receipt["linked"])
        self.assertEqual(catalog["graph"]["order"], ORDER)
        return receipt, catalog, _files(out / receipt["directory"])

    def compare_cold(self, actual):
        cold = self.build(ORDER, cold=True)
        for name in ("buildId", "contentRevision", "compatibility"):
            self.assertEqual(actual[0][name], cold[0][name])
        self.assertEqual(actual[0]["imports"]["keys"], cold[0]["imports"]["keys"])
        self.assertEqual(actual[1:], cold[1:])

    def transition(self, old, new, invalidated, *, code, content, compatibility):
        previous, current = old[0], new[0]
        changes = current["changes"]
        for key, flag, expected in (("buildId", "codeChanged", code),
                                    ("contentRevision", "contentChanged", content),
                                    ("compatibility", "compatibilityChanged", compatibility)):
            self.assertEqual(previous[key] != current[key], expected, key)
            self.assertIs(changes[flag], expected, flag)
        self.assertEqual(changes["added"], [])
        self.assertEqual(changes["removed"], [])
        self.assertEqual(changes["invalidated"], sorted(invalidated))
        self.assertEqual(changes["unchanged"], sorted(set(ORDER) - set(invalidated)))
        self.assertIs(changes["mappingChanged"], previous.get("sourceMap") != current.get("sourceMap"))
        changed = [g for g in ORDER if previous["imports"]["keys"][g] != current["imports"]["keys"][g]]
        self.assertEqual(changed, invalidated)
        if compatibility:
            with self.assertRaises(CookError) as raised:
                library_catalog.read_catalog(self.out / current["directory"],
                                             compatibility=previous["compatibility"])
            self.assertEqual(raised.exception.diagnostic["code"], "catalog_mismatch")

    def rejected(self, previous, code):
        pointer = self.out / "current.json"
        before = pointer.read_bytes()
        with self.assertRaises(CookError) as raised:
            builder.build_project(self.root, self.out, cache=self.cache, **self.options)
        self.assertEqual(raised.exception.diagnostic["code"], code)
        self.assertEqual(before, pointer.read_bytes())
        self.assertEqual(previous[2], _files(self.out / previous[0]["directory"]))
        self.assertEqual(previous[1], builder.inspect_project(self.out))
        return raised.exception.diagnostic

    def test_default_change_revalidates_omitted_and_explicit_fields(self):
        original = self.build(ORDER)
        saved = self.schema.read_bytes()
        schema = _read(self.schema)
        opacity = next(f for f in schema["types"][0]["fields"] if f["id"] == 2)
        opacity["default"] = 0.5
        _write(self.schema, schema)
        updated = self.build(ORDER)
        self.transition(original, updated, ORDER, code=True, content=True, compatibility=True)
        self.compare_cold(updated)
        plan = builder.plan_project(self.root, **self.options)
        fields = plan["descriptions"]["types"][HALO]["fields"]
        self.assertEqual(next(f["default"] for f in fields if f["stableId"] == "2"), 0.5)
        for guid, explicit in ((MAIN, False), (PREVIEW, True)):
            component = updated[1]["assets"][guid]["nodes"][0]["components"][1]
            self.assertEqual(component["typeGuid"], HALO)
            slots = {f["stableFieldId"]: f for f in component["fields"]}
            self.assertEqual("2" in slots, explicit)
            if explicit:
                self.assertEqual(slots["2"]["bits"], 0x3E800000)
        opacity["default"] = 1.5
        _write(self.schema, schema)
        self.rejected(updated, "metadata_error")
        self.schema.write_bytes(saved)
        restored = self.build([])
        # Reverting to a cached revision still changes identity relative to current.json.
        self.transition(updated, restored, ORDER, code=True, content=True, compatibility=True)
        self.assertEqual(restored[1:], original[1:])

    def test_explicit_value_only_reimports_its_owner(self):
        self.options["target"] = "web"
        initial = self.build(ORDER)
        path = self.root / "prefabs/preview.json"
        doc = _read(path)
        values = doc["nodes"][0]["components"][0]["fields"]
        values["2"] = 0.75
        _write(path, doc)
        edited = self.build([PREVIEW])
        self.transition(initial, edited, [PREVIEW], code=False, content=True, compatibility=False)
        self.compare_cold(edited)
        fields = edited[1]["assets"][PREVIEW]["nodes"][0]["components"][1]["fields"]
        self.assertEqual(next(f["bits"] for f in fields if f["stableFieldId"] == "2"), 0x3F400000)
        values["2"] = 1.5
        _write(path, doc)
        error = self.rejected(edited, "field_out_of_range")
        self.assertEqual((error["typeGuid"], error["stableFieldId"]), (HALO, "2"))
        values["2"] = 0.25
        _write(path, doc)
        self.assertEqual(self.build([])[1:], initial[1:])

    def test_unselected_provider_cannot_be_supplied_by_cache(self):
        initial = self.build(ORDER)
        project = _read(self.config)
        project["modules"].remove("Glow")
        _write(self.config, project)
        error = self.rejected(initial, "missing_provider")
        self.assertEqual((error["provider"], error["field"]), ("Glow", "nodes[0].components[0].typeGuid"))
        project["modules"].append("Glow")
        _write(self.config, project)
        restored = self.build([])
        self.transition(initial, restored, [], code=False, content=False, compatibility=False)
        self.assertEqual(restored[1:], initial[1:])

        # The same TypeGUID and fields now belong to a different selected module.
        schema = _read(self.schema)
        declaration = next(t for t in schema["types"] if t["guid"] == HALO)
        module = next(m for m in schema["definitions"] if m["name"] == "Glow")
        declaration["provider"] = module["name"] = "GlowV2"
        schema["modules"] = ["GlowV2"]
        project["modules"][project["modules"].index("Glow")] = "GlowV2"
        _write(self.schema, schema)
        _write(self.config, project)
        changed = self.build(ORDER)
        self.transition(restored, changed, ORDER, code=True, content=True, compatibility=True)
        self.compare_cold(changed)
        plan = builder.plan_project(self.root, **self.options)
        self.assertEqual(plan["descriptions"]["types"][HALO]["provider"], "GlowV2")
        self.assertIn("GlowV2", plan["toolPlan"]["modules"])
        self.assertNotIn("Glow", plan["toolPlan"]["modules"])

    def test_abi_is_part_of_the_contract(self):
        self.options.update(target="web", profile="shipping")
        initial = self.build(ORDER)
        self.options["abi"] = 2
        changed = self.build(ORDER)
        self.transition(initial, changed, ORDER, code=True, content=True, compatibility=True)
        self.compare_cold(changed)
        for invalid in (0, -1, True, 2.5):
            with self.subTest(abi=invalid):
                self.options["abi"] = invalid
                self.assertEqual(self.rejected(changed, "invalid_abi")["field"], "abi")
        self.options["abi"] = 1
        restored = self.build([])
        self.transition(changed, restored, ORDER, code=True, content=True, compatibility=True)
        self.assertEqual(restored[1:], initial[1:])

    def test_generator_identity_changes_without_changing_the_contract(self):
        initial = self.build(ORDER)
        for name in GENERATORS:
            with self.subTest(tool=name):
                path = self.tools / name
                saved = path.read_bytes()
                path.write_bytes(saved + b"\n# Same public description, different tool bytes.\n")
                changed = self.build(ORDER)
                self.transition(initial, changed, ORDER, code=True, content=False, compatibility=False)
                self.assertEqual(changed[1], initial[1])
                self.compare_cold(changed)
                path.write_bytes(saved + b"\ndef broken(\n")
                self.rejected(changed, "metadata_error")
                path.write_bytes(saved)
                restored = self.build([])
                self.transition(changed, restored, ORDER, code=True, content=False, compatibility=False)
                self.assertEqual(restored[1:], initial[1:])


if __name__ == "__main__":
    unittest.main()
