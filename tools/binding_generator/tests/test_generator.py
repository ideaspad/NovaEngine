import copy
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parents[1]
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import export_schema  # noqa: E402
import generate  # noqa: E402
import verify_generated  # noqa: E402

FIXTURES = Path(__file__).resolve().parent / "fixtures"
RAW_FIXTURE = FIXTURES / "sample_api_schema.json"
INVALID_UNMAPPED_FIXTURE = FIXTURES / "invalid_unmapped_type.json"
TMP_ROOT = os.environ.get("NOVA_BINDING_TMP") or None


def temporary_directory():
    if TMP_ROOT:
        Path(TMP_ROOT).mkdir(parents=True, exist_ok=True)
    return tempfile.TemporaryDirectory(dir=TMP_ROOT)


def load_fixture(path=RAW_FIXTURE):
    return json.loads(path.read_text(encoding="utf-8"))


def run_script(script, *arguments):
    return subprocess.run(
        [sys.executable, "-B", str(TOOLS_DIR / script), *[str(item) for item in arguments]],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )


def compiler_list(environment_name, default):
    value = os.environ.get(environment_name, default)
    return [item.strip() for item in value.split(",") if item.strip()]


class ExportSchemaTests(unittest.TestCase):
    def test_canonical_export_is_deterministic_and_strips_metadata(self):
        raw = load_fixture()
        canonical = export_schema.canonicalize(raw)
        text = export_schema.canonical_json(raw)
        digest = export_schema.canonical_digest(text)
        self.assertEqual(len(digest), 64)
        for marker in (
            "sourcePath",
            "generatedAt",
            "metadata",
            "secret",
            "2026-12-15",
            "devbox",
        ):
            self.assertNotIn(marker, text)
        self.assertEqual(export_schema.canonicalize(canonical), canonical)
        self.assertEqual(export_schema.canonical_json(canonical), text)
        self.assertEqual(export_schema.canonical_digest(text), digest)

    def test_reordered_schema_and_changed_metadata_have_same_digest(self):
        raw = load_fixture()
        canonical = export_schema.canonicalize(raw)
        shuffled = copy.deepcopy(raw)
        shuffled["sourcePath"] = "D:/another/checkout/class_db.cpp"
        shuffled["generatedAt"] = "2030-01-01T00:00:00Z"
        shuffled["metadata"] = {"host": "other-machine", "buildDir": "D:/elsewhere"}
        shuffled["types"] = list(reversed(shuffled["types"]))
        for type_obj in shuffled["types"]:
            type_obj["properties"] = list(reversed(type_obj["properties"]))
            type_obj["methods"] = list(reversed(type_obj["methods"]))
            type_obj["signals"] = list(reversed(type_obj["signals"]))
            for prop in type_obj["properties"]:
                prop["flags"] = list(reversed(prop["flags"]))
        shuffled["enums"] = list(reversed(shuffled["enums"]))
        for enum in shuffled["enums"]:
            enum["values"] = list(reversed(enum["values"]))
        self.assertEqual(export_schema.canonicalize(shuffled), canonical)
        first_text = export_schema.canonical_json(raw)
        second_text = export_schema.canonical_json(shuffled)
        self.assertEqual(first_text, second_text)
        self.assertEqual(
            export_schema.canonical_digest(first_text),
            export_schema.canonical_digest(second_text),
        )

    def test_export_cli_two_runs_match_with_different_metadata(self):
        raw = load_fixture()
        with temporary_directory() as temporary:
            root = Path(temporary)
            first_input = root / "raw_first.json"
            second_input = root / "raw_second.json"
            first_input.write_text(json.dumps(raw), encoding="utf-8")
            other = copy.deepcopy(raw)
            other["sourcePath"] = "X:/different/path.cpp"
            other["generatedAt"] = "2027-07-07T07:07:07Z"
            second_input.write_text(json.dumps(other), encoding="utf-8")
            first_output = root / "first" / "api_schema.json"
            second_output = root / "second" / "api_schema.json"
            first_digest = root / "first" / "api_schema.sha256"
            second_digest = root / "second" / "api_schema.sha256"
            result1 = run_script(
                "export_schema.py",
                "--input",
                first_input,
                "--output",
                first_output,
                "--digest-out",
                first_digest,
            )
            result2 = run_script(
                "export_schema.py",
                "--input",
                second_input,
                "--output",
                second_output,
                "--digest-out",
                second_digest,
            )
            self.assertEqual(result1.returncode, 0, result1.stderr)
            self.assertEqual(result2.returncode, 0, result2.stderr)
            self.assertEqual(first_output.read_bytes(), second_output.read_bytes())
            self.assertEqual(first_digest.read_bytes(), second_digest.read_bytes())
            self.assertEqual(
                first_digest.read_text(encoding="utf-8").strip(),
                export_schema.canonical_digest(first_output.read_text(encoding="utf-8")),
            )
            self.assertIn("sha256=", result1.stdout)

    def test_invalid_schemas_rejected(self):
        raw = load_fixture()
        duplicate_field = copy.deepcopy(raw)
        duplicate_field["types"][0]["properties"][2]["stableFieldId"] = "7"
        with self.assertRaises(export_schema.SchemaError) as context:
            export_schema.canonicalize(duplicate_field)
        self.assertIn("duplicate stableFieldId", str(context.exception))

        transient_save = copy.deepcopy(raw)
        transient_save["types"][0]["properties"][0]["flags"] = ["Transient", "Save"]
        with self.assertRaises(export_schema.SchemaError) as context:
            export_schema.canonicalize(transient_save)
        self.assertIn("Transient+Save", str(context.exception))

        duplicate_method = copy.deepcopy(raw)
        duplicate_method["types"][0]["methods"].append(
            copy.deepcopy(duplicate_method["types"][0]["methods"][0])
        )
        with self.assertRaises(export_schema.SchemaError) as context:
            export_schema.canonicalize(duplicate_method)
        self.assertIn("duplicate/ambiguous method signature", str(context.exception))

        default_mismatch = copy.deepcopy(raw)
        default_mismatch["types"][0]["properties"][1]["defaultValue"] = {
            "type": "Float64",
            "value": 0.0,
        }
        with self.assertRaises(export_schema.SchemaError) as context:
            export_schema.canonicalize(default_mismatch)
        self.assertIn("does not match type", str(context.exception))

        duplicate_type = copy.deepcopy(raw)
        duplicate_type["types"][1]["guid"] = duplicate_type["types"][0]["guid"]
        with self.assertRaises(export_schema.SchemaError) as context:
            export_schema.canonicalize(duplicate_type)
        self.assertIn("duplicate type guid", str(context.exception))

        # C19-01 additional schema validation guards:
        # 1. Empty property name
        empty_prop_name = copy.deepcopy(raw)
        empty_prop_name["types"][0]["properties"][0]["name"] = ""
        with self.assertRaises(export_schema.SchemaError) as context:
            export_schema.canonicalize(empty_prop_name)
        self.assertIn("empty property name", str(context.exception))

        # 2. Animatable without Writable
        anim_readonly = copy.deepcopy(raw)
        anim_readonly["types"][0]["properties"][0]["flags"] = ["Export", "Animatable"]
        with self.assertRaises(export_schema.SchemaError) as context:
            export_schema.canonicalize(anim_readonly)
        self.assertIn("Animatable property must be Writable", str(context.exception))

        # 3. Cross-namespace enum/type GUID and name collision
        enum_guid_collision = copy.deepcopy(raw)
        enum_guid_collision["types"][0]["guid"] = enum_guid_collision["enums"][0]["guid"]
        with self.assertRaises(export_schema.SchemaError) as context:
            export_schema.canonicalize(enum_guid_collision)
        self.assertIn("duplicate type guid", str(context.exception))

        enum_name_collision = copy.deepcopy(raw)
        enum_name_collision["types"][0]["name"] = enum_name_collision["enums"][0]["name"]
        with self.assertRaises(export_schema.SchemaError) as context:
            export_schema.canonicalize(enum_name_collision)
        self.assertIn("duplicate type name", str(context.exception))

        # 4. Tombstone validation: zero ID, duplicate ID, and active field reuse
        zero_tomb = copy.deepcopy(raw)
        zero_tomb["types"][0]["tombstoneFieldIds"] = ["0"]
        with self.assertRaises(export_schema.SchemaError) as context:
            export_schema.canonicalize(zero_tomb)
        self.assertIn("non-zero", str(context.exception))

        dup_tomb = copy.deepcopy(raw)
        dup_tomb["types"][0]["tombstoneFieldIds"] = ["999", "999"]
        with self.assertRaises(export_schema.SchemaError) as context:
            export_schema.canonicalize(dup_tomb)
        self.assertIn("duplicate tombstoneFieldId", str(context.exception))

        reuse_tomb = copy.deepcopy(raw)
        reuse_tomb["types"][0]["tombstoneFieldIds"] = ["7"]
        with self.assertRaises(export_schema.SchemaError) as context:
            export_schema.canonicalize(reuse_tomb)
        self.assertIn("reuses tombstoned field ID", str(context.exception))

        # 5. Ambiguous trailing-default method overload
        ambig_overload = copy.deepcopy(raw)
        ambig_overload["types"][0]["methods"].append(
            {
                "name": "add_score",
                "returnType": "Int64",
                "returnTypeGuid": "0",
                "hasSideEffects": True,
                "parameters": [
                    {
                        "name": "delta",
                        "type": "Int64",
                        "exactTypeGuid": "0",
                        "enumTypeGuid": "0",
                        "mutableRef": False,
                        "hasDefault": False,
                        "defaultValue": None,
                    }
                ],
            }
        )
        with self.assertRaises(export_schema.SchemaError) as context:
            export_schema.canonicalize(ambig_overload)
        self.assertIn("duplicate/ambiguous method signature", str(context.exception))

        # 6. Non-finite default value rejected
        nan_default = copy.deepcopy(raw)
        nan_default["types"][0]["properties"][0]["defaultValue"] = {"type": "Float64", "value": float("nan")}
        with self.assertRaises(export_schema.SchemaError) as context:
            export_schema.canonicalize(nan_default)
        self.assertIn("non-finite", str(context.exception))

    def test_compatibility_gate_same_width_retype_tombstone_and_signals(self):
        base = copy.deepcopy(load_fixture())
        # Annotate score(7) with exactTypeGuid for i32 and add tombstone 999.
        for prop in base["types"][0]["properties"]:
            if prop["stableFieldId"] == "7":
                prop["exactTypeGuid"] = "1000032"
        base["types"][0]["tombstoneFieldIds"] = ["999", "500"]

        # Reordered identical schema must be compatible with zero issues.
        reordered = copy.deepcopy(base)
        reordered["types"] = list(reversed(reordered["types"]))
        reordered["types"][-1]["tombstoneFieldIds"] = ["500", "999"]
        self.assertEqual(export_schema.check_schema_compatibility(base, reordered), [])

        # ClassDB and generated binding gates retain existing consumer permissions.
        guarded = copy.deepcopy(base)
        score = next(p for p in guarded["types"][0]["properties"] if p["stableFieldId"] == "7")
        score["flags"] = ["Readable", "Writable", "Save", "Observe", "Animatable", "Replicated"]
        original = export_schema.canonical_json(guarded)
        for flag in ("Readable", "Animatable", "Replicated"):
            with self.subTest(flag=flag):
                candidate = copy.deepcopy(guarded)
                field = next(p for p in candidate["types"][0]["properties"] if p["stableFieldId"] == "7")
                field["name"] = "new_score"
                field["flags"].remove(flag)
                errors = export_schema.check_schema_compatibility(guarded, candidate)
                self.assertTrue(errors and "stableFieldId=7" in errors[0] and f"lost {flag}" in errors[0])
                self.assertEqual(export_schema.canonical_json(guarded), original)
                self.assertEqual(export_schema.check_schema_compatibility(candidate, guarded), [])
                field["flags"].append(flag)
                self.assertEqual(export_schema.check_schema_compatibility(guarded, candidate), [])

        # Same VariantType (Int64) + same byte width, exactTypeGuid i32 -> u32 must fail.
        retype_u32 = copy.deepcopy(base)
        for prop in retype_u32["types"][0]["properties"]:
            if prop["stableFieldId"] == "7":
                prop["exactTypeGuid"] = "2000032"
        errs = export_schema.check_schema_compatibility(base, retype_u32)
        self.assertTrue(errs and "stableFieldId=7" in errs[0] and "exact=1000032" in errs[0] and "exact=2000032" in errs[0])

        # Reusing tombstoned field ID 500 in candidate (after dropping it from tombstones) must fail.
        reuse_tb = copy.deepcopy(base)
        reuse_tb["types"][0]["tombstoneFieldIds"] = ["999"]
        reuse_tb["types"][0]["properties"].append(
            {
                "stableFieldId": "500",
                "name": "resurrected",
                "type": "Int64",
                "exactTypeGuid": "0",
                "flags": ["Save"],
                "defaultValue": {"type": "Int64", "value": "0"},
            }
        )
        errs_tb = export_schema.check_schema_compatibility(base, reuse_tb)
        self.assertTrue(errs_tb and "tombstoned field ID reused" in errs_tb[0] and "500" in errs_tb[0])

        # Dropping a signal payload field must fail.
        broken_sig = copy.deepcopy(base)
        broken_sig["types"][0]["signals"][0]["parameters"] = []
        errs_sig = export_schema.check_schema_compatibility(base, broken_sig)
        self.assertTrue(errs_sig and "score_changed" in errs_sig[0])


class GeneratorTests(unittest.TestCase):
    def test_generate_deterministic_outputs_and_expected_symbols(self):
        raw = load_fixture()
        first = generate.generate_all(raw)
        second = generate.generate_all(copy.deepcopy(raw))
        self.assertEqual(sorted(first.keys()), ["DAS_GAME_API.md", "das_bindings.hpp", "engine_c_api.h"])
        self.assertEqual(first, second)
        c_header = first["engine_c_api.h"]
        das_header = first["das_bindings.hpp"]
        markdown = first["DAS_GAME_API.md"]
        for marker in ("secret", "devbox", "sourcePath", "generatedAt"):
            for text in first.values():
                self.assertNotIn(marker, text)
        self.assertIn("#define NOVA_GEN_API_MAJOR 1u", c_header)
        self.assertIn("#define NOVA_GEN_API_SCHEMA_SHA256 ", c_header)
        self.assertIn("typedef struct NovaPlayer NovaPlayer;", c_header)
        self.assertIn("#define NOVA_ENUM_ENTITY_KIND_PLAYER INT64_C(1)", c_header)
        self.assertIn("int32_t nova_player_add_score(", c_header)
        self.assertIn("int32_t nova_player_set_score(NovaPlayer* self, int64_t value);", c_header)
        self.assertNotIn("nova_player_set_health", c_header)
        self.assertIn("int32_t nova_player_scale__i64(", c_header)
        self.assertIn("int32_t nova_player_scale__f64(", c_header)
        self.assertIn("kApiSchemaSha256", das_header)
        self.assertIn("enum class EntityKind : int64_t {", das_header)
        self.assertIn("static constexpr uint64_t kScore = UINT64_C(7);", das_header)
        self.assertIn("inline constexpr uint32_t kTypeCount = 3u;", das_header)
        self.assertIn("kEntityKindValues", das_header)
        self.assertIn("nova_player_scale__i64", das_header)
        self.assertIn("| `7` | `score` | `Int64` |", markdown)
        self.assertIn("### WorldMarker", markdown)

        # Shuffled registration order must produce byte-identical generated files & API schema SHA-256.
        shuffled = copy.deepcopy(raw)
        shuffled["types"] = list(reversed(shuffled["types"]))
        for t in shuffled["types"]:
            t["properties"] = list(reversed(t["properties"]))
            t["methods"] = list(reversed(t["methods"]))
            t["signals"] = list(reversed(t["signals"]))
        shuffled_out = generate.generate_all(shuffled)
        self.assertEqual(first, shuffled_out)

    def test_generator_cli_is_deterministic(self):
        with temporary_directory() as temporary:
            root = Path(temporary)
            first_dir = root / "first"
            second_dir = root / "second"
            first_manifest = root / "first_manifest.json"
            second_manifest = root / "second_manifest.json"
            result1 = run_script(
                "generate.py",
                "--schema",
                RAW_FIXTURE,
                "--out-dir",
                first_dir,
                "--manifest",
                first_manifest,
            )
            result2 = run_script(
                "generate.py",
                "--schema",
                RAW_FIXTURE,
                "--out-dir",
                second_dir,
                "--manifest",
                second_manifest,
            )
            self.assertEqual(result1.returncode, 0, result1.stderr)
            self.assertEqual(result2.returncode, 0, result2.stderr)
            self.assertEqual(first_manifest.read_text(encoding="utf-8"), second_manifest.read_text(encoding="utf-8"))
            for name in ("engine_c_api.h", "das_bindings.hpp", "DAS_GAME_API.md"):
                self.assertEqual((first_dir / name).read_bytes(), (second_dir / name).read_bytes())

    def test_unmapped_type_rejected_with_exact_type_and_field(self):
        with temporary_directory() as temporary:
            root = Path(temporary)
            output_dir = root / "should_not_exist"
            result = run_script(
                "generate.py",
                "--schema",
                INVALID_UNMAPPED_FIXTURE,
                "--out-dir",
                output_dir,
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("unmapped type 'BogusType'", result.stderr)
            self.assertIn("type 'Player'", result.stderr)
            self.assertIn("field 'health'", result.stderr)
            self.assertFalse(output_dir.exists())

        raw = load_fixture()
        bad_parameter = copy.deepcopy(raw)
        bad_parameter["types"][0]["methods"][0]["parameters"][0]["type"] = "BogusParam"
        with self.assertRaises(export_schema.SchemaError) as context:
            generate.generate_all(bad_parameter)
        message = str(context.exception)
        for token in ("unmapped type 'BogusParam'", "type 'Player'", "method 'set_kind'", "parameter 'kind'"):
            self.assertIn(token, message)

        bad_return = copy.deepcopy(raw)
        bad_return["types"][0]["methods"][1]["returnType"] = "BogusReturn"
        with self.assertRaises(export_schema.SchemaError) as context:
            generate.generate_all(bad_return)
        message = str(context.exception)
        for token in ("unmapped type 'BogusReturn'", "type 'Player'", "method 'add_score'", "return type"):
            self.assertIn(token, message)

        bad_enum = copy.deepcopy(raw)
        bad_enum["types"][0]["methods"][0]["parameters"][0]["enumTypeGuid"] = "999"
        with self.assertRaises(export_schema.SchemaError) as context:
            generate.generate_all(bad_enum)
        message = str(context.exception)
        for token in ("unknown enum guid '999'", "type 'Player'", "method 'set_kind'", "parameter 'kind'"):
            self.assertIn(token, message)

    def test_invalid_identifier_and_unsupported_abi_rejected(self):
        raw = load_fixture()
        invalid_name = copy.deepcopy(raw)
        invalid_name["types"][0]["name"] = "Bad-Name"
        with self.assertRaises(export_schema.SchemaError) as context:
            generate.generate_all(invalid_name)
        self.assertIn("invalid identifier 'Bad-Name'", str(context.exception))

        future_abi = copy.deepcopy(raw)
        future_abi["abi"]["major"] = 2
        with self.assertRaises(export_schema.SchemaError) as context:
            generate.generate_all(future_abi)
        self.assertIn("unsupported ABI major 2", str(context.exception))

        overflow_guid = copy.deepcopy(raw)
        overflow_guid["types"][0]["guid"] = str(1 << 64)
        with self.assertRaises(export_schema.SchemaError) as context:
            export_schema.canonicalize(overflow_guid)
        self.assertIn("exceeds maximum", str(context.exception))

        overflow_i64 = copy.deepcopy(raw)
        overflow_i64["enums"][0]["values"][0]["value"] = str(1 << 63)
        with self.assertRaises(export_schema.SchemaError) as context:
            export_schema.canonicalize(overflow_i64)
        self.assertIn("exceeds maximum", str(context.exception))

        macro_collision = copy.deepcopy(raw)
        macro_collision["enums"][0]["values"].append({"name": "player", "value": "99"})
        with self.assertRaises(export_schema.SchemaError) as context:
            generate.generate_all(macro_collision)
        self.assertIn("collides with", str(context.exception))

    def test_generated_code_compiles_and_stl_scan_negative_control(self):
        raw = load_fixture()
        raw["types"][0]["tombstoneFieldIds"] = ["900", "500"]
        outputs = generate.generate_all(raw)
        c_compilers = compiler_list("NOVA_BINDING_C_COMPILERS", "emcc")
        cpp_compilers = compiler_list("NOVA_BINDING_CPP_COMPILERS", "em++")
        with temporary_directory() as temporary:
            root = Path(temporary)
            output_dir = root / "generated"
            output_dir.mkdir(parents=True)
            for name, content in outputs.items():
                (output_dir / name).write_text(content, encoding="utf-8", newline="\n")
            verify_generated.verify_outputs(output_dir, c_compilers, cpp_compilers, root / "compile_work")

            injected_dir = root / "injected"
            injected_dir.mkdir(parents=True)
            for name, content in outputs.items():
                (injected_dir / name).write_text(content, encoding="utf-8", newline="\n")
            with (injected_dir / "das_bindings.hpp").open("a", encoding="utf-8") as handle:
                handle.write("\n#include <vector>\nusing Injected = std::vector<int>;\n")
            result = run_script(
                "verify_generated.py",
                "--out-dir",
                injected_dir,
                "--work-dir",
                root / "injected_work",
                "--c-compilers",
                ",".join(c_compilers),
                "--cpp-compilers",
                ",".join(cpp_compilers),
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("violations", result.stderr)

        direct = verify_generated.scan_generated_source(
            "direct.hpp", "#include <vector>\nstatic int x = 0;\nusing X = std::vector<int>;\n"
        )
        self.assertTrue(any("vector" in finding for finding in direct))
        private = verify_generated.scan_generated_source(
            "direct.h", '#include "engine/kernel/core/kernel.hpp"\n'
        )
        self.assertTrue(any("kernel.hpp" in finding for finding in private))
        std_opt = verify_generated.scan_generated_source(
            "direct_opt.hpp", "#include <optional>\nusing BadOpt = std::optional<int>;\n"
        )
        self.assertTrue(any("optional" in finding for finding in std_opt))

    def test_error_codes_entity_uuid_and_optional_types_generation_and_compile(self):
        raw = load_fixture()
        # Add 128-bit EntityUuid & Optional* properties, methods, and signals to Player.
        raw["types"][0]["properties"].append(
            {
                "stableFieldId": "11",
                "name": "entity_uuid",
                "type": "EntityUuid",
                "exactTypeGuid": "0",
                "flags": ["Save", "Writable", "Readable"],
                "defaultValue": {"type": "EntityUuid", "value": {"high": "0", "low": "0"}},
            }
        )
        raw["types"][0]["methods"].extend(
            [
                {
                    "name": "find_nearest_uuid",
                    "returnType": "OptionalEntityUuid",
                    "returnTypeGuid": "0",
                    "hasSideEffects": False,
                    "parameters": [
                        {
                            "name": "origin",
                            "type": "Vec2",
                            "exactTypeGuid": "0",
                            "enumTypeGuid": "0",
                            "mutableRef": False,
                            "hasDefault": False,
                            "defaultValue": None,
                        },
                        {
                            "name": "exclude",
                            "type": "EntityUUID",
                            "exactTypeGuid": "0",
                            "enumTypeGuid": "0",
                            "mutableRef": False,
                            "hasDefault": False,
                            "defaultValue": None,
                        },
                    ],
                },
                {
                    "name": "try_read_slot",
                    "returnType": "OptionalI64",
                    "returnTypeGuid": "0",
                    "hasSideEffects": False,
                    "parameters": [
                        {
                            "name": "fallback_flag",
                            "type": "OptionalBool",
                            "exactTypeGuid": "0",
                            "enumTypeGuid": "0",
                            "mutableRef": False,
                            "hasDefault": False,
                            "defaultValue": None,
                        },
                        {
                            "name": "hint_i32",
                            "type": "OptionalI32",
                            "exactTypeGuid": "0",
                            "enumTypeGuid": "0",
                            "mutableRef": False,
                            "hasDefault": False,
                            "defaultValue": None,
                        },
                        {
                            "name": "hint_u64",
                            "type": "OptionalU64",
                            "exactTypeGuid": "0",
                            "enumTypeGuid": "0",
                            "mutableRef": False,
                            "hasDefault": False,
                            "defaultValue": None,
                        },
                        {
                            "name": "hint_f32",
                            "type": "OptionalF32",
                            "exactTypeGuid": "0",
                            "enumTypeGuid": "0",
                            "mutableRef": False,
                            "hasDefault": False,
                            "defaultValue": None,
                        },
                        {
                            "name": "hint_f64",
                            "type": "OptionalF64",
                            "exactTypeGuid": "0",
                            "enumTypeGuid": "0",
                            "mutableRef": False,
                            "hasDefault": False,
                            "defaultValue": None,
                        },
                    ],
                },
            ]
        )

        # Determinism check with reordered properties/methods and sorted dict default_repr.
        reordered = copy.deepcopy(raw)
        reordered["types"][0]["properties"] = list(reversed(reordered["types"][0]["properties"]))
        reordered["types"][0]["methods"] = list(reversed(reordered["types"][0]["methods"]))
        outputs = generate.generate_all(raw)
        outputs_reordered = generate.generate_all(reordered)
        self.assertEqual(outputs["engine_c_api.h"], outputs_reordered["engine_c_api.h"])
        self.assertEqual(outputs["das_bindings.hpp"], outputs_reordered["das_bindings.hpp"])
        self.assertEqual(
            generate.default_repr({"type": "EntityUuid", "value": {"low": "0", "high": "0"}}),
            generate.default_repr({"type": "EntityUuid", "value": {"high": "0", "low": "0"}}),
        )

        c_header = outputs["engine_c_api.h"]
        das_header = outputs["das_bindings.hpp"]

        # Verify all 29 ErrorCode entries match foundation/sequence/error.hpp 1:1.
        foundation_codes = verify_generated.parse_foundation_error_codes()
        self.assertEqual(len(foundation_codes), 29)
        self.assertEqual(verify_generated.verify_error_code_definitions("engine_c_api.h", c_header, foundation_codes), [])
        self.assertEqual(verify_generated.verify_error_code_definitions("das_bindings.hpp", das_header, foundation_codes), [])
        self.assertEqual(verify_generated.verify_uuid_and_optional_layout_assertions("engine_c_api.h", c_header), [])
        self.assertEqual(verify_generated.verify_uuid_and_optional_layout_assertions("das_bindings.hpp", das_header), [])
        self.assertEqual(verify_generated.scan_generated_source("engine_c_api.h", c_header), [])
        self.assertEqual(verify_generated.scan_generated_source("das_bindings.hpp", das_header), [])

        # Verify EntityUuid and Optional* C signatures were emitted from TYPE_MAP.
        self.assertIn("int32_t nova_player_get_entity_uuid(const NovaPlayer* self, NovaEntityUuid* out_value);", c_header)
        self.assertIn("int32_t nova_player_set_entity_uuid(NovaPlayer* self, NovaEntityUuid value);", c_header)
        self.assertIn(
            "int32_t nova_player_find_nearest_uuid(NovaPlayer* self, NovaVec2 origin, NovaEntityUuid exclude, NovaOptionalEntityUuid* out_result);",
            c_header,
        )
        self.assertIn(
            "int32_t nova_player_try_read_slot(NovaPlayer* self, NovaOptionalBool fallback_flag, "
            "NovaOptionalI32 hint_i32, NovaOptionalU64 hint_u64, NovaOptionalF32 hint_f32, "
            "NovaOptionalF64 hint_f64, NovaOptionalI64* out_result);",
            c_header,
        )

        # Compile-verify generated headers with all configured compilers.
        c_compilers = compiler_list("NOVA_BINDING_C_COMPILERS", "emcc")
        cpp_compilers = compiler_list("NOVA_BINDING_CPP_COMPILERS", "em++")
        with temporary_directory() as temporary:
            root = Path(temporary)
            out_dir = root / "generated_core27"
            out_dir.mkdir(parents=True)
            for name, content in outputs.items():
                (out_dir / name).write_text(content, encoding="utf-8", newline="\n")
            verify_generated.verify_outputs(out_dir, c_compilers, cpp_compilers, root / "compile_core27")

    def test_error_code_and_uuid_optional_negative_controls(self):
        raw = load_fixture()
        outputs = generate.generate_all(raw)
        c_header = outputs["engine_c_api.h"]
        das_header = outputs["das_bindings.hpp"]
        foundation_codes = verify_generated.parse_foundation_error_codes()

        # 1. Missing/renumbered NOVA_ERR_* in C header must fail.
        bad_c_val = c_header.replace("NOVA_ERR_STALE_LEASE = 27", "NOVA_ERR_STALE_LEASE = 77")
        self.assertTrue(verify_generated.verify_error_code_definitions("engine_c_api.h", bad_c_val, foundation_codes))
        bad_c_missing = c_header.replace("    NOVA_ERR_BUFFER_TOO_SMALL = 28\n", "")
        self.assertTrue(verify_generated.verify_error_code_definitions("engine_c_api.h", bad_c_missing, foundation_codes))
        bad_c_count = c_header.replace("#define NOVA_ERR_COUNT 29u", "#define NOVA_ERR_COUNT 28u")
        self.assertTrue(verify_generated.verify_error_code_definitions("engine_c_api.h", bad_c_count, foundation_codes))

        # 2. Missing/renumbered ErrorCode or kNovaErr* in C++ header must fail.
        bad_cpp_enum = das_header.replace("StaleLease = 27u,", "StaleLease = 77u,")
        self.assertTrue(verify_generated.verify_error_code_definitions("das_bindings.hpp", bad_cpp_enum, foundation_codes))
        bad_cpp_const = das_header.replace("kNovaErrStaleLease = 27;", "kNovaErrStaleLease = 77;")
        self.assertTrue(verify_generated.verify_error_code_definitions("das_bindings.hpp", bad_cpp_const, foundation_codes))
        bad_cpp_count = das_header.replace("kErrorCodeCount = 29u;", "kErrorCodeCount = 28u;")
        self.assertTrue(verify_generated.verify_error_code_definitions("das_bindings.hpp", bad_cpp_count, foundation_codes))

        # 3. Missing NovaEntityUuid / NovaOptional* layout assertions in C header must fail.
        stripped_c_uuid = "\n".join(
            line for line in c_header.splitlines() if "nova_assert_entity_uuid_" not in line
        )
        c_uuid_errs = verify_generated.verify_uuid_and_optional_layout_assertions("engine_c_api.h", stripped_c_uuid)
        self.assertGreaterEqual(len(c_uuid_errs), 3)

        stripped_c_opt = "\n".join(
            line for line in c_header.splitlines() if "nova_assert_opt_entity_uuid_" not in line
        )
        c_opt_errs = verify_generated.verify_uuid_and_optional_layout_assertions("engine_c_api.h", stripped_c_opt)
        self.assertGreaterEqual(len(c_opt_errs), 3)

        # 4. Missing EntityUuid / Optional<T> layout assertions in C++ header must fail.
        stripped_cpp_uuid = "\n".join(
            line for line in das_header.splitlines() if not ("static_assert" in line and "EntityUuid" in line)
        )
        cpp_uuid_errs = verify_generated.verify_uuid_and_optional_layout_assertions("das_bindings.hpp", stripped_cpp_uuid)
        self.assertGreaterEqual(len(cpp_uuid_errs), 4)

        stripped_cpp_opt = "\n".join(
            line for line in das_header.splitlines() if not ("static_assert" in line and "OptionalI64" in line)
        )
        cpp_opt_errs = verify_generated.verify_uuid_and_optional_layout_assertions("das_bindings.hpp", stripped_cpp_opt)
        self.assertGreaterEqual(len(cpp_opt_errs), 4)


if __name__ == "__main__":
    unittest.main()
