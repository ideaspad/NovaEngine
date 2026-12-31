"""REF data reader edge cases. Uses the actual Halo declaration and no .NET runtime."""
from decimal import Decimal, localcontext
from hashlib import sha256
import json
from pathlib import Path
import struct
import sys
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/binding_generator"))
try:
    import declared_types
    import library_metadata
    from type_catalog import Catalog, CatalogError, _binary32
    from type_schema import encode, fields_schema
finally:
    sys.path.pop(0)


def open_catalog(data, development=False):
    return Catalog.from_bytes(data, digest=sha256(data).hexdigest(), version=1, development=development)


class CatalogTests(unittest.TestCase):
    def setUp(self):
        self.halo = ROOT / "tests/library/metadata/halo.json"
        self.root = declared_types.build_catalog(native=[self.halo])
        self.fields = self.root["types"][0]["fields"]
        self.catalog = self.load()

    def load(self):
        return open_catalog(encode(self.root).encode())

    def test_binding_precedes_data(self):
        data = encode(self.root).encode()
        for version, digest, code in ((1, "0" * 64, "digest"), (2, sha256(data).hexdigest(), "version")):
            with self.assertRaisesRegex(CatalogError, f"catalog_{code}_mismatch"):
                Catalog.from_bytes(data, version=version, digest=digest)
        with self.assertRaisesRegex(CatalogError, "catalog_profile_mismatch"):
            open_catalog(data, development=True)
        with self.assertRaisesRegex(CatalogError, "duplicate_key"):
            open_catalog(data.replace(b'"version":1', b'"version":1,"version":1'))

    def test_unknown_declared_identity_and_retired_fields(self):
        with self.assertRaisesRegex(CatalogError, "unknown_type"):
            self.catalog.describe("HALO")
        self.fields[1]["aliases"] = ["texture"]
        with self.assertRaisesRegex(CatalogError, "invalid_catalog"):
            self.load()
        self.fields[1]["aliases"] = []
        self.fields[1]["stableId"] = "4"
        with self.assertRaisesRegex(CatalogError, "invalid_catalog"):
            self.load()

    def test_invalid_catalog_is_rejected_even_with_a_matching_digest(self):
        original = self.fields[1].copy()
        for replacement in (dict(stableId=2), dict(defaultText="1.0000000000000001"), dict(minimumText="2"),
                            dict(required=True), dict(defaultText="01"), dict(permissions=["read", "write"]),
                            dict(unknown=True), dict(type="string"), dict(aliases=["texture"])):
            self.fields[1] = {**original, **replacement}
            with self.subTest(replacement=replacement), self.assertRaisesRegex(CatalogError, "invalid_catalog"):
                self.load()
        self.fields[1] = original
        self.assertEqual(self.load().field("Halo", "opacity")["stableId"], "2")

    def test_source_presence_and_partial_overrides(self):
        texture = {"texture": {"key": "ui/badge"}}
        omitted = self.catalog.validate_fields("Halo", texture)["2"]
        explicit = self.catalog.validate_fields("Halo", {**texture, "opacity": 1})["2"]
        self.assertEqual((omitted.value, omitted.supplied, omitted.source_name), (1, False, None))
        self.assertEqual((explicit.value, explicit.supplied, explicit.source_name), (1, True, "opacity"))
        self.assertEqual(self.catalog.read_fields("Halo", b"{}", partial=True), {})
        with self.assertRaisesRegex(CatalogError, "missing_field"):
            self.catalog.read_fields("Halo", b"{}")
        self.assertNotIn("required", fields_schema(self.catalog, "Halo", partial=True))
        self.assertNotIn("default", fields_schema(self.catalog, "Halo", partial=True)["properties"]["opacity"])

    def test_malformed_values_and_raw_duplicate_keys(self):
        for raw, code in (
            (b'{"opacity":0,"\\u006fpacity":1}', "duplicate_key"),
            (b'{"opacity":1,}', "invalid_json"),
            (b'{"opacity":NaN}', "invalid_number"),
            (b'{"opacity":true}', "invalid_field_value"),
            (b'{"opacity":null}', "invalid_field_value"),
            (b'{"opacity":-0.000000000000000001}', "field_out_of_range"),
            (b'{"opacity":1.00000000000000000001}', "field_out_of_range"),
            (b'{"2":0.5}', "unknown_field"),
            (b'{"alpha":0.5}', "unknown_field"),
            (b'{"opacity":1e-80}', "field_out_of_range"),
            (b'{"opacity":1e200}', "field_out_of_range"),
            (b'{"opacity":"0.5"}', "invalid_field_value"),
            (b'[]', "expected_object"),
        ):
            with self.subTest(raw=raw), self.assertRaisesRegex(CatalogError, code):
                self.catalog.read_fields("Halo", raw, partial=True)
        with self.assertRaisesRegex(CatalogError, "invalid_field_value"):
            self.catalog.validate_fields("Halo", {"opacity": 0.1}, partial=True)
        self.assertEqual(self.catalog.read_fields("Halo", b'{"opacity":0.25}', partial=True)["2"].runtime, 0.25)

    def test_reference_shape_and_exact_subresource_identity(self):
        for key in ("9007199254740992", "9007199254740993", "18446744073709551615"):
            shape = {"guid": "aa01002003004005", "localId": key}
            result = self.catalog.validate_fields("Halo", {"texture": shape})
            self.assertEqual(result["1"].runtime["localId"], key)
        for shape in ({"guid": "0000000000000000"}, {"key": " "}, {"key": "x", "guid": "aa01002003004005"},
                      {"key": "x", "localId": "01"}, {"key": "x", "localId": 1}, {"key": "x", "localId": "0"},
                      {"key": "x", "localId": "18446744073709551616"}, {"key": "x", "path": "x"}):
            with self.subTest(value=shape), self.assertRaisesRegex(CatalogError, "invalid_reference"):
                self.catalog.validate_fields("Halo", {"texture": shape})

    def test_alias_completion_and_copy_isolation(self):
        self.fields[1]["aliases"] = ["alpha", "oldOpacity"]
        catalog = self.load()
        catalog.field("Halo", "alpha")["permissions"].clear()
        catalog.describe("Halo")["fields"].clear()
        hint, = catalog.complete("Halo", "old")
        self.assertEqual((hint["name"], hint["stableId"]), ("opacity", "2"))
        self.assertEqual(catalog.read_fields("Halo", b'{"alpha":0.5}', partial=True)["2"].name, "opacity")
        for raw in (b'{"opacity":1,"alpha":0}', b'{"alpha":1,"oldOpacity":0}'):
            with self.assertRaisesRegex(CatalogError, "duplicate_field"):
                catalog.read_fields("Halo", raw, partial=True)

    def test_permissions_enforced_even_in_development(self):
        root = declared_types.build_catalog(native=[self.halo], development=True)
        catalog = open_catalog(encode(root).encode(), development=True)
        self.assertEqual(catalog.complete("Halo", "sub"), [])
        self.assertNotIn("submittedCount", fields_schema(catalog, "Halo")["properties"])
        self.assertEqual(catalog.field("Halo", "submittedCount", permission="inspect")["stableId"], "3")
        with self.assertRaisesRegex(CatalogError, "permission_denied"):
            catalog.validate_fields("Halo", {"submittedCount": 0}, partial=True)

    def test_source_precision_and_location(self):
        text = "0.10000000000000000001"
        self.fields[1].update(defaultText=text, maximumText=text)
        catalog = self.load()
        target = "nodes[0].components[1].fields"
        prop = json.loads(encode(fields_schema(catalog, "Halo")), parse_float=Decimal)["properties"]["opacity"]
        self.assertEqual(prop["default"], Decimal(text))
        accepted = catalog.read_fields("Halo", encode({"opacity": prop["default"]}).encode(), partial=True)["2"]
        self.assertEqual(accepted.value, Decimal(text))
        self.assertEqual(accepted.runtime, 0.10000000149011612)
        with self.assertRaises(CatalogError) as caught:
            catalog.read_fields("Halo", b'{"opacity":0.10000000149011612}', path=target, partial=True)
        self.assertEqual((caught.exception.code, caught.exception.path, caught.exception.stable_id),
                         ("field_out_of_range", target + ".opacity", "2"))

    def test_binary32_midpoints_match_native_metadata(self):
        def binary(bits):
            return struct.unpack("<f", struct.pack("<I", bits))[0]

        with localcontext() as context:
            context.prec = 230
            for bits in (0, 1, 2, 0x007fffff, 0x00800000, 0x3dcccccc, 0x3f800000, 0x3f800001, 0x7f7ffffe):
                midpoint = Decimal((binary(bits) + binary(bits + 1)) / 2)
                for sign in (1, -1):
                    for delta in (Decimal("-1e-160"), 0, Decimal("1e-160")):
                        value = sign * (midpoint + delta)
                        with self.subTest(bits=bits, sign=sign, delta=delta):
                            try:
                                actual = library_metadata.float32(value, "native")
                            except ValueError:
                                with self.assertRaises(OverflowError):
                                    _binary32(value)
                            else:
                                self.assertEqual(_binary32(value), actual)
        with self.assertRaises(OverflowError):
            _binary32(Decimal(2**128 - 2**103))


if __name__ == "__main__":
    unittest.main(verbosity=2)
