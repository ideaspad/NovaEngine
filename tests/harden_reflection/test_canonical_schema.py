"""GEN-01 negative cases for the hardening runner's canonical JSON output."""

import importlib.util
import json
from pathlib import Path
import unittest


spec = importlib.util.spec_from_file_location("reflection_verify", Path(__file__).with_name("verify.py"))
verify = importlib.util.module_from_spec(spec)
spec.loader.exec_module(verify)


class WasmImportTests(unittest.TestCase):
    def test_memcpy_helpers_are_only_allowed_as_env_functions(self):
        for name in ("emscripten_memcpy_big", "emscripten_memcpy_js"):
            entry = {"name": name, "kind": "function", "module": "env"}
            verify.verify_wasm_imports([entry])
            for invalid in ({"module": "other"}, {"kind": "global"}, {"name": "unrelated"}):
                with self.subTest(name=name, invalid=invalid), self.assertRaisesRegex(RuntimeError, "import"):
                    verify.verify_wasm_imports([entry, entry | invalid])


class CanonicalSchemaTests(unittest.TestCase):
    def setUp(self):
        self.schema = {
            "schemaVersion": 1,
            "abi": {"major": 1, "minor": 0},
            "enums": [
                {"name": f"E{i}", "guid": str(i), "values": [{"value": "-1"}, {"value": "0"}]}
                for i in range(1, 5)
            ],
            "types": [{"name": f"T{i}", "guid": str(i)} for i in range(5, 11)],
        }
        self.links = self.schema["types"][0]
        self.links.update(
            name="EntityLinks",
            properties=[
                {"name": "label", "stableFieldId": "5", "defaultValue": {"value": 'line1\n"quoted"\\slash\t\x01'}},
                {"name": "owner", "stableFieldId": str(2**64 - 1)},
            ],
            methods=[
                {"name": "scale", "parameters": [{"type": "Float64"}]},
                {"name": "scale", "parameters": [{"type": "Int64"}]},
            ],
            signals=[{"name": "changed"}, {"name": "moved"}],
        )

    def test_high_ids_overloads_and_escaped_label(self):
        self.assertEqual(verify.validate_canonical_schema(json.dumps(self.schema)), self.schema)

    def test_invalid_json_constants_and_duplicate_nested_keys(self):
        text = json.dumps(self.schema)
        for constant in ("NaN", "Infinity", "-Infinity"):
            with self.subTest(constant=constant), self.assertRaisesRegex(RuntimeError, "JSON constant"):
                verify.validate_canonical_schema(text.replace('"minor": 0', f'"minor": {constant}'))
        with self.assertRaisesRegex(RuntimeError, "Duplicate schema key: major"):
            verify.validate_canonical_schema(text.replace('"major": 1', '"major": 2, "major": 1'))

    def test_versions_are_integer_tokens(self):
        for key, expected in (("schemaVersion", 1), ("major", 1), ("minor", 0)):
            for value in (bool(expected), float(expected)):
                with self.subTest(key=key, value=value), self.assertRaisesRegex(RuntimeError, "Unexpected"):
                    raw = json.dumps(self.schema).replace(f'"{key}": {expected}', f'"{key}": {json.dumps(value)}')
                    verify.validate_canonical_schema(raw)

    def test_stable_field_id_is_unique_nonzero_decimal_uint64(self):
        for invalid in ("0", "05", "5", "-1", str(2**64), 6, True, 6.5):
            with self.subTest(value=invalid), self.assertRaisesRegex(RuntimeError, "stableFieldId"):
                self.links["properties"][1]["stableFieldId"] = invalid
                verify.validate_canonical_schema(json.dumps(self.schema))

    def test_duplicate_or_reversed_entries(self):
        for entries, label in (
            (self.schema["enums"][0]["values"], "enum values"),
            (self.links["methods"], "methods"),
            (self.links["signals"], "signals"),
        ):
            original = entries.copy()
            for invalid in (original[::-1], [original[0], original[0]]):
                with self.subTest(label=label, invalid=invalid), self.assertRaisesRegex(RuntimeError, label):
                    entries[:] = invalid
                    verify.validate_canonical_schema(json.dumps(self.schema))
            entries[:] = original


if __name__ == "__main__":
    unittest.main()
