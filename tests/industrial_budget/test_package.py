"""BUD-01 / TEST-009-04. All sizes are per-file Brotli bytes."""
import unittest

from package import analyze


class PackageBudgetTests(unittest.TestCase):
    def setUp(self):
        self.core = {"name": "core.wasm", "br_bytes": 900_000, "first_screen": True}
        self.lazy = {"name": "levels/logic.wasm", "br_bytes": 300_000, "first_screen": False}
        self.glue = {"name": "host.js", "br_bytes": 500_000, "first_screen": True}
        self.extra = {"name": "core.wasm.map", "br_bytes": 40_000, "first_screen": False}
        self.data = {
            "required_wasm": [self.lazy["name"], self.core["name"]],
            "files": [self.core, self.glue, self.lazy, self.extra],
        }

    def test_all_wasm_count_even_when_loaded_later(self):
        # Decimal 1.2 MB is inclusive. The first-screen and download totals
        # include non-WASM files and are reported separately from this limit.
        report = analyze(self.data)
        self.assertEqual(report["wasm_bytes"], 1_200_000)
        self.assertEqual(report["first_bytes"], 1_400_000)
        self.assertEqual(report["total_bytes"], 1_740_000)
        self.assertIs(report["passed"], True)

    def test_one_byte_over_budget_keeps_all_measurements(self):
        self.lazy["br_bytes"] += 1
        report = analyze(self.data)
        self.assertIs(report["passed"], False)
        self.assertEqual(report["wasm_bytes"], 1_200_001)
        self.assertEqual(report["first_bytes"], 1_400_000)
        self.assertEqual(report["total_bytes"], 1_740_001)

    def test_single_file(self):
        report = analyze({"required_wasm": ["core.wasm"], "files": [self.core]})
        for key in ("wasm_bytes", "first_bytes", "total_bytes"):
            self.assertEqual(report[key], 900_000)
        self.assertIs(report["passed"], True)

    def test_reject_missing_empty_or_malformed_collections(self):
        for key in self.data:
            missing = self.data.copy()
            del missing[key]
            with self.subTest(missing=key), self.assertRaises(ValueError):
                analyze(missing)
            for value in (None, [], {}, "core.wasm", [None], [True], [[], {}]):
                with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                    analyze(self.data | {key: value})

    def test_required_list_and_files_must_match_exactly(self):
        for required in (
            ["core.wasm"],  # Unlisted on-demand module.
            ["core.wasm", "missing.wasm"],  # Same count, different names.
            [*self.data["required_wasm"], "missing.wasm"],
            [*self.data["required_wasm"], "core.wasm"],
            [*self.data["required_wasm"], "host.js"],
        ):
            with self.subTest(required=required), self.assertRaises(ValueError):
                analyze(self.data | {"required_wasm": required})
        for row in (self.core, self.glue):
            duplicate = row | {"br_bytes": 1, "first_screen": False}
            with self.subTest(duplicate=duplicate), self.assertRaises(ValueError):
                analyze(self.data | {"files": [*self.data["files"], duplicate]})

    def test_each_file_requires_valid_name_positive_bytes_and_boolean(self):
        invalid = {
            "name": ("", "  ", None, 5, True, []),
            "br_bytes": (0, -1, True, False, None, 3.0, "3", float("inf"), float("nan")),
            "first_screen": (0, 1, "false", None),
        }
        for key, values in invalid.items():
            for value in values:
                for row in (self.lazy, self.extra):
                    files = [item | {key: value} if item is row else item for item in self.data["files"]]
                    with self.subTest(name=row["name"], key=key, value=value), self.assertRaises(ValueError):
                        analyze(self.data | {"files": files})
            missing = self.glue.copy()
            del missing[key]
            with self.subTest(missing=key), self.assertRaises(ValueError):
                analyze(self.data | {"files": [self.core, self.lazy, missing]})
