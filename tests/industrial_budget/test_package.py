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

    def test_rejects_non_dict_unexpected_keys_and_invalid_sha256(self):
        for bad in (None, [], "files", 0, True):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                analyze(bad)
        for extra in ({"extra": 1}, {"mock": True}, {"passed": True}):
            with self.subTest(top_extra=extra), self.assertRaises(ValueError):
                analyze(self.data | extra)
        for extra in ({"extra": 1}, {"leak_bytes": 1}, {"mock": False}):
            with self.subTest(file_extra=extra), self.assertRaises(ValueError):
                analyze({"required_wasm": ["core.wasm"], "files": [self.core | extra]})

        good_sha = "0123456789abcdef" * 4
        report = analyze({"required_wasm": ["core.wasm"], "files": [self.core | {"sha256": good_sha}]})
        self.assertIs(report["passed"], True)
        for bad_sha in ("", "a" * 63, "a" * 65, "A" * 64, "g" * 64, 123, None, True, "a" * 63 + "\x00"):
            with self.subTest(bad_sha=bad_sha), self.assertRaises(ValueError):
                analyze({"required_wasm": ["core.wasm"], "files": [self.core | {"sha256": bad_sha}]})

    def test_rejects_u64_overflow_single_and_cumulative(self):
        u64_max = (1 << 64) - 1
        boundary = analyze({
            "required_wasm": ["core.wasm"],
            "files": [
                {"name": "core.wasm", "br_bytes": 1_200_000, "first_screen": True},
                {"name": "host.js", "br_bytes": u64_max - 1_200_000, "first_screen": False},
            ],
        })
        self.assertEqual(boundary["total_bytes"], u64_max)
        self.assertIs(boundary["passed"], True)

        with self.assertRaises(ValueError):
            analyze({"required_wasm": ["core.wasm"],
                     "files": [{"name": "core.wasm", "br_bytes": 1 << 64, "first_screen": True}]})
        with self.assertRaises(ValueError):
            analyze({
                "required_wasm": ["core.wasm"],
                "files": [
                    {"name": "core.wasm", "br_bytes": 1 << 63, "first_screen": True},
                    {"name": "host.js", "br_bytes": 1 << 63, "first_screen": False},
                ],
            })

    def test_rejects_unsafe_paths_and_case_collisions(self):
        unsafe_wasm = (
            "../core.wasm",
            "levels/../logic.wasm",
            "./core.wasm",
            "levels/./logic.wasm",
            "/core.wasm",
            "C:/core.wasm",
            "C:core.wasm",
            "levels\\logic.wasm",
            "levels//logic.wasm",
            " core.wasm",
            "core.wasm ",
            "core.wasm\x00",
            "core.wasm\n",
            "//server/share/core.wasm",
        )
        for bad_name in unsafe_wasm:
            with self.subTest(unsafe_wasm=bad_name), self.assertRaises(ValueError):
                analyze({
                    "required_wasm": [bad_name],
                    "files": [{"name": bad_name, "br_bytes": 100, "first_screen": True}],
                })
        for bad_asset in ("../host.js", "assets/", "assets\\host.js", "assets/ host.js", "/host.js"):
            with self.subTest(unsafe_asset=bad_asset), self.assertRaises(ValueError):
                analyze({
                    "required_wasm": ["core.wasm"],
                    "files": [self.core, {"name": bad_asset, "br_bytes": 100, "first_screen": False}],
                })
        with self.assertRaises(ValueError):
            analyze({
                "required_wasm": ["core.wasm"],
                "files": [
                    self.core,
                    {"name": "host.js", "br_bytes": 100, "first_screen": True},
                    {"name": "HOST.JS", "br_bytes": 100, "first_screen": False},
                ],
            })
        with self.assertRaises(ValueError):
            analyze({
                "required_wasm": ["core.wasm", "CORE.WASM"],
                "files": [
                    {"name": "core.wasm", "br_bytes": 100, "first_screen": True},
                    {"name": "CORE.WASM", "br_bytes": 100, "first_screen": False},
                ],
            })
