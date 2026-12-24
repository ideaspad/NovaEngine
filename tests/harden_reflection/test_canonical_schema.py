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

    def test_corrupt_json_syntax_and_non_object_roots_rejected(self):
        valid = json.dumps(self.schema)
        corrupt_samples = [
            "",
            "   ",
            "{",
            valid[:-1],
            valid + " trailing",
            valid + "{}",
            '{"schemaVersion": 1, "abi": {"major": 1, "minor": 0},}',
            '{"a": "\\u123"}',
            '{"a": "raw\x00nul"}',
            '{"a": "raw\nnewline"}',
        ]
        for raw in corrupt_samples:
            with self.subTest(raw=raw[:32]), self.assertRaises(json.JSONDecodeError):
                verify.validate_canonical_schema(raw)
        for non_obj in ("[]", "null", "true", "42", '"schema"'):
            with self.subTest(non_obj=non_obj), self.assertRaisesRegex(RuntimeError, "schema object"):
                verify.validate_canonical_schema(non_obj)

    def test_duplicate_top_level_and_property_keys_rejected(self):
        text = json.dumps(self.schema)
        with self.assertRaisesRegex(RuntimeError, "Duplicate schema key: schemaVersion"):
            verify.validate_canonical_schema(text.replace('"schemaVersion": 1', '"schemaVersion": 1, "schemaVersion": 1', 1))
        with self.assertRaisesRegex(RuntimeError, "Duplicate schema key: stableFieldId"):
            verify.validate_canonical_schema(
                text.replace('"stableFieldId": "5"', '"stableFieldId": "5", "stableFieldId": "5"', 1)
            )

    def test_missing_or_wrong_version_abi_and_counts_rejected(self):
        for bad_ver in (0, 2, -1, "1", None):
            with self.subTest(schemaVersion=bad_ver), self.assertRaisesRegex(RuntimeError, "schemaVersion"):
                mut = json.loads(json.dumps(self.schema))
                mut["schemaVersion"] = bad_ver
                verify.validate_canonical_schema(json.dumps(mut))

        for bad_abi in ({}, {"major": 1}, {"major": 2, "minor": 0}, {"major": 1, "minor": 1}, {"major": 1, "minor": 0, "patch": 0}):
            with self.subTest(abi=bad_abi), self.assertRaisesRegex(RuntimeError, "abi"):
                mut = json.loads(json.dumps(self.schema))
                mut["abi"] = bad_abi
                verify.validate_canonical_schema(json.dumps(mut))

        # Wrong enum count and wrong type count.
        mut_enums = json.loads(json.dumps(self.schema))
        mut_enums["enums"].pop()
        with self.assertRaisesRegex(RuntimeError, "Expected 4 enums"):
            verify.validate_canonical_schema(json.dumps(mut_enums))

        mut_types = json.loads(json.dumps(self.schema))
        mut_types["types"].pop()
        with self.assertRaisesRegex(RuntimeError, "Expected 6 types"):
            verify.validate_canonical_schema(json.dumps(mut_types))

    def test_enum_and_type_guid_ordering_uniqueness_and_format(self):
        for collection, label in (("enums", "enum GUID"), ("types", "type GUID")):
            # Reversed order
            mut_rev = json.loads(json.dumps(self.schema))
            mut_rev[collection].reverse()
            with self.subTest(case="reversed", collection=collection), self.assertRaisesRegex(RuntimeError, "Unsorted"):
                verify.validate_canonical_schema(json.dumps(mut_rev))

            # Duplicate GUID
            mut_dup = json.loads(json.dumps(self.schema))
            mut_dup[collection][1]["guid"] = mut_dup[collection][0]["guid"]
            with self.subTest(case="duplicate", collection=collection), self.assertRaisesRegex(RuntimeError, "Unsorted"):
                verify.validate_canonical_schema(json.dumps(mut_dup))

            # Malformed GUID values
            for bad_guid in ("0", "01", "-5", "0x10", str(2**64), 7, True):
                mut_bad = json.loads(json.dumps(self.schema))
                mut_bad[collection][0]["guid"] = bad_guid
                with self.subTest(collection=collection, bad_guid=bad_guid), self.assertRaisesRegex(RuntimeError, label):
                    verify.validate_canonical_schema(json.dumps(mut_bad))

    def test_forbidden_runtime_keys_and_escaped_label_guards(self):
        for key in ("typeId", "propertyId", "methodId", "signalId", "byteOffset"):
            mut = json.loads(json.dumps(self.schema))
            mut["types"][0][key] = 1
            with self.subTest(scope="type", key=key), self.assertRaisesRegex(RuntimeError, f"Forbidden key {key}"):
                verify.validate_canonical_schema(json.dumps(mut))

        for key in ("propertyId", "byteOffset"):
            mut = json.loads(json.dumps(self.schema))
            mut["types"][0]["properties"][0][key] = 0
            with self.subTest(scope="property", key=key), self.assertRaisesRegex(RuntimeError, f"Forbidden key {key}"):
                verify.validate_canonical_schema(json.dumps(mut))

        mut_m = json.loads(json.dumps(self.schema))
        mut_m["types"][0]["methods"][0]["methodId"] = 1
        with self.assertRaisesRegex(RuntimeError, "Forbidden key methodId"):
            verify.validate_canonical_schema(json.dumps(mut_m))

        mut_s = json.loads(json.dumps(self.schema))
        mut_s["types"][0]["signals"][0]["signalId"] = 1
        with self.assertRaisesRegex(RuntimeError, "Forbidden key signalId"):
            verify.validate_canonical_schema(json.dumps(mut_s))

        # Corrupted or missing EntityLinks.label escaped string.
        mut_lbl = json.loads(json.dumps(self.schema))
        mut_lbl["types"][0]["properties"][0]["defaultValue"]["value"] = "plain_unescaped"
        with self.assertRaisesRegex(RuntimeError, "escaped string"):
            verify.validate_canonical_schema(json.dumps(mut_lbl))

        mut_nolbl = json.loads(json.dumps(self.schema))
        mut_nolbl["types"][0]["name"] = "RenamedType"
        with self.assertRaisesRegex(RuntimeError, "Missing EntityLinks.label"):
            verify.validate_canonical_schema(json.dumps(mut_nolbl))

    def test_wasm_imports_reject_unexpected_wasi_or_kind(self):
        verify.verify_wasm_imports([
            {"module": "wasi_snapshot_preview1", "name": "fd_write", "kind": "function"},
            {"module": "env", "name": "exit", "kind": "function"},
        ])
        for bad in (
            {"module": "wasi_snapshot_preview1", "name": "path_open", "kind": "function"},
            {"module": "env", "name": "exit", "kind": "memory"},
            {"module": "env", "name": "clock_time_get", "kind": "function"},
        ):
            with self.subTest(bad=bad), self.assertRaisesRegex(RuntimeError, "import"):
                verify.verify_wasm_imports([bad])


if __name__ == "__main__":
    unittest.main()
