"""TEST-010-05/09. Source component identity and scalar bounds in NBL1."""
from copy import deepcopy
from decimal import Decimal
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_schema_changes as fixture
from nova_baker.library_catalog import read_catalog
from nova_baker.library_types import _scalar, check_resources
from nova_baker.registry import CookError, canonical
from nova_builder.library_project import _load_tools, plan_project


class PrefabFieldEncoding(unittest.TestCase):
    def setUp(self):
        # Reuse the two-consumer project and the cache/publication checks.
        self.project = fixture.SchemaChanges()
        self.addCleanup(self.project.doCleanups)
        self.project.setUp()

    def test_component_identity_is_unique_per_node(self):
        project = self.project
        path = project.root / "prefabs/main.json"
        prefab = fixture._read(path)
        first = project.build(fixture.ORDER)
        node = prefab["nodes"][0]
        other = deepcopy(node["components"][0])
        other["fields"]["2"] = 0.5
        node["components"].append(other)
        fixture._write(path, prefab)
        issue = project.rejected(first, "duplicate_component_type")
        self.assertEqual((issue["path"], issue["field"], issue["nodeLocalId"], issue["typeGuid"]),
                         ("prefabs/main.json", "nodes[0].components[1].typeGuid", "1", fixture.HALO))
        self.assertEqual(issue["firstField"], "nodes[0].components[0].typeGuid")

        # The same component is valid on a separate node.
        prefab["nodes"].append({"localId": "2", "components": [node["components"].pop()]})
        fixture._write(path, prefab)
        history = project.root / "assets.ids.json"
        events = fixture._read(history)
        events["events"].append({"addLocal": fixture.MAIN, "localId": "2"})
        fixture._write(history, events)
        fixed = project.build([fixture.MAIN])
        nodes = fixed[1]["assets"][fixture.MAIN]["nodes"]
        self.assertEqual([(n["localId"], n["components"][1]["typeGuid"]) for n in nodes],
                         [("1", fixture.HALO), ("2", fixture.HALO)])
        project.compare_cold(fixed)

    def test_catalog_rejects_duplicate_before_loading_optional_pack(self):
        project = self.project
        receipt, catalog, _ = project.build(fixture.ORDER)
        directory = project.out / receipt["directory"]
        rows = catalog["assets"][fixture.PREVIEW]["nodes"][0]["components"]
        rows.append({"typeGuid": fixture.HALO, "fields": []})
        (directory / "catalog.json").write_bytes(canonical(catalog))
        with self.assertRaises(CookError) as caught:
            read_catalog(directory, startup_only=True)
        problem = caught.exception.diagnostic
        self.assertEqual((problem["code"], problem["field"]),
                         ("catalog_invalid", "nodes[0].components[2].typeGuid"))

    def test_declared_decimal_endpoints_match_explicit_and_default_values(self):
        project = self.project
        path = project.root / "prefabs/preview.json"
        prefab = fixture._read(path)
        schema = fixture._read(project.schema)
        opacity = next(f for f in schema["types"][0]["fields"] if f["id"] == 2)
        # The lower endpoint rounds upward, the upper rounds downward.
        for target, endpoint, bits, outside in (
                ("windows", 0.1, 0x3DCCCCCD, "0.09999999999999999999"),
                ("web", 0.7, 0x3F333333, "0.70000000000000000001")):
            with self.subTest(target=target):
                project.options["target"] = target
                opacity.update(default=endpoint, range=[0.1, 0.7])
                fixture._write(project.schema, schema)
                prefab["nodes"][0]["components"][0]["fields"]["2"] = endpoint
                fixture._write(path, prefab)
                result = project.build(fixture.ORDER)
                plan = plan_project(project.root, **project.options)
                check_resources(plan["index"], plan["toolPlan"], plan["descriptions"])
                fields = plan["descriptions"]["types"][fixture.HALO]["fields"]
                default = next(f["default"] for f in fields if f["stableId"] == "2")
                self.assertEqual(struct.pack("<f", default), bits.to_bytes(4, "little"))
                for guid in (fixture.MAIN, fixture.PREVIEW):
                    component = result[1]["assets"][guid]["nodes"][0]["components"][1]
                    explicit = [f["bits"] for f in component["fields"] if f["stableFieldId"] == "2"]
                    self.assertEqual(explicit, [] if guid == fixture.MAIN else [bits])
                # The preview's final NBL1 record is the explicit scalar (field 2).
                row = result[1]["assets"][fixture.PREVIEW]
                data = result[2][Path(row["pack"] + ".pack")]
                end = row["offset"] + row["size"]
                self.assertEqual(data[end - 32:end], struct.pack("<QQQBB6x", 2, 0, bits, 3, 0))
                # Even values rounding to the same float32 must obey the authored decimal limit.
                valid = path.read_bytes()
                path.write_bytes(valid.replace(str(endpoint).encode(), outside.encode()))
                error = project.rejected(result, "field_out_of_range")
                self.assertEqual(error["field"], "nodes[0].components[0].fields.2")
                path.write_bytes(valid)
                self.assertEqual(project.build([])[1:], result[1:])

    def test_public_only_bounds_use_binary32_rounding_even_without_converter(self):
        convert = _load_tools(self.project.tools).float32
        site = {"source": fixture.MAIN, "field": "opacity"}
        # With no source schema, the SDK only provides the rounded binary32 interval.
        for bits, token, accepted in (
                (0x3DCCCCCD, "0.1", True),
                (0x3F333333, "0.7", True),
                (0x3F800000, "1.000000059604644775390625", True),
                (0x3F800001, "1.000000059604644775390625", False),
                (1, Decimal.from_float(2**-150), False),
                (0x7F7FFFFF, 2**128 - 2**103, False)):
            endpoint, = struct.unpack("<f", struct.pack("<I", bits))
            for sign in (1, -1):
                bound = sign * endpoint
                value = Decimal(token) if sign > 0 else Decimal(token).copy_negate()
                spec = {"type": "float32", "range": [bound, bound]}
                for converter in (None, convert):
                    with self.subTest(bound=bound, value=value, conversion=converter is not None):
                        if accepted:
                            result = _scalar(site, value, spec, converter)
                            self.assertEqual(result, value if converter is None else bound)
                        else:
                            with self.assertRaises(CookError) as error:
                                _scalar(site, value, spec, converter)
                            self.assertEqual(error.exception.diagnostic["code"], "field_out_of_range")


if __name__ == "__main__":
    unittest.main()
