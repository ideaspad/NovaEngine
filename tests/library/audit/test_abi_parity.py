"""Unit and negative mutation tests for tests/library/audit/check_abi_parity.py."""
from __future__ import annotations

from contextlib import redirect_stdout
import io
import json
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

_AUDIT_DIR = Path(__file__).resolve().parent
if str(_AUDIT_DIR) not in sys.path:
    sys.path.insert(0, str(_AUDIT_DIR))

import check_abi_parity as parity  # noqa: E402


REPO_ROOT = parity.default_repo_root()


def _clone_audited_files(dest: Path) -> Path:
    """Copy all audited files from the repository into a fresh temp workspace."""
    for rel in parity.REQUIRED_FILES.values():
        src = REPO_ROOT / rel
        target = dest / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, target)
    return dest


def _mutate_text(root: Path, key: str, old: str, new: str, *, count: int = 1) -> None:
    path = root / parity.REQUIRED_FILES[key]
    text = path.read_text(encoding="utf-8")
    if old not in text:
        raise AssertionError(f"expected substring {old!r} not found in {path}")
    path.write_text(text.replace(old, new, count), encoding="utf-8")


def _mutate_abi_json(root: Path, mutator) -> None:
    path = root / parity.REQUIRED_FILES["abi_json"]
    data = json.loads(path.read_text(encoding="utf-8"))
    mutator(data)
    path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")


def _upgrade_to_four_targets(root: Path, *, pack_style: str = "switch", project_const: bool = False) -> None:
    """Configure a cloned workspace to a specific 4-target (Windows/Web/Android/Ios) parity style."""
    if not project_const:
        _mutate_text(
            root,
            "library_project_py",
            'target in _TARGETS',
            'target in ("windows", "web", "android", "ios")',
        )
        _mutate_text(
            root,
            "library_project_py",
            'receipt.get("target") in _TARGETS',
            'receipt.get("target") in ("windows", "web", "android", "ios")',
        )

    if pack_style == "helper":
        return

    _mutate_text(
        root,
        "pack_cpp",
        "uint8_t TargetCode(Target target) noexcept {\n"
        "    switch (target) {\n"
        "    case Target::Windows:\n"
        "        return 1;\n"
        "    case Target::Web:\n"
        "        return 2;\n"
        "    case Target::Android:\n"
        "        return 3;\n"
        "    case Target::Ios:\n"
        "        return 4;\n"
        "    case Target::None:\n"
        "    default:\n"
        "        return 0;\n"
        "    }\n"
        "}\n\n",
        "",
    )

    if pack_style == "switch":
        _mutate_text(
            root,
            "pack_cpp",
            "    const uint8_t targetCode = TargetCode(directory.info.target);\n"
            "    if (!targetCode) {\n"
            "        return Fail(Status::Invalid, Fault::Argument, file);\n"
            "    }\n"
            "\n"
            "    // NPK1 v1 encodes a little-endian count, four reserved zero bytes and two independent pins.\n"
            "    uint8_t expected[kPackHeader] = {'N', 'P', 'K', '1', 1, 0};\n"
            "    expected[6] = targetCode;",
            "    // NPK1 v1 encodes a little-endian count, four reserved zero bytes and two independent pins.\n"
            "    uint8_t expected[kPackHeader] = {'N', 'P', 'K', '1', 1, 0};\n"
            "    switch (directory.info.target) {\n"
            "    case Target::Windows: expected[6] = 1; break;\n"
            "    case Target::Web: expected[6] = 2; break;\n"
            "    case Target::Android: expected[6] = 3; break;\n"
            "    case Target::Ios: expected[6] = 4; break;\n"
            "    default: return Fail(Status::Invalid, Fault::Argument, file);\n"
            "    }",
        )
        _mutate_text(
            root,
            "pack_cpp",
            "        !TargetCode(directory.info.target)) {",
            "        (directory.info.target != Target::Windows && directory.info.target != Target::Web &&\n"
            "         directory.info.target != Target::Android && directory.info.target != Target::Ios)) {",
        )
    elif pack_style == "static_cast":
        _mutate_text(
            root,
            "pack_cpp",
            "    const uint8_t targetCode = TargetCode(directory.info.target);\n"
            "    if (!targetCode) {\n"
            "        return Fail(Status::Invalid, Fault::Argument, file);\n"
            "    }\n"
            "\n"
            "    // NPK1 v1 encodes a little-endian count, four reserved zero bytes and two independent pins.\n"
            "    uint8_t expected[kPackHeader] = {'N', 'P', 'K', '1', 1, 0};\n"
            "    expected[6] = targetCode;",
            "    // NPK1 v1 encodes a little-endian count, four reserved zero bytes and two independent pins.\n"
            "    uint8_t expected[kPackHeader] = {'N', 'P', 'K', '1', 1, 0};\n"
            "    expected[6] = static_cast<uint8_t>(directory.info.target);",
        )
        _mutate_text(
            root,
            "pack_cpp",
            "        !TargetCode(directory.info.target)) {",
            "        (directory.info.target != Target::Windows && directory.info.target != Target::Web &&\n"
            "         directory.info.target != Target::Android && directory.info.target != Target::Ios)) {",
        )
    else:
        raise ValueError(f"unknown pack_style {pack_style!r}")


class RealRepoParityTests(unittest.TestCase):
    def test_real_repo_passes_all_checks(self) -> None:
        report = parity.verify_abi_parity(REPO_ROOT)
        self.assertTrue(report.ok, f"unexpected findings: {report.findings}")
        self.assertEqual(report.findings, ())
        self.assertEqual(report.checks_passed, report.checks_total)
        self.assertEqual(report.checks_total, 11)
        self.assertEqual(report.matrix["abiVersion"], 1)
        self.assertEqual(report.matrix["runtimeVersion"], 1)
        self.assertEqual(report.matrix["callConvention"], "cdecl")
        self.assertEqual(report.matrix["abiStatusCount"], 17)
        self.assertEqual(report.matrix["runtimeStatusCount"], 13)
        self.assertEqual(
            report.matrix["languageOnlyStatuses"],
            ["Denied", "InvalidUtf8", "NotReady", "Overflow"],
        )
        self.assertEqual(
            report.matrix["runtimeStates"],
            ["Created", "Starting", "Ready", "InFrame", "Stopping", "Stopped"],
        )
        self.assertEqual(len(report.matrix["apiFunctions"]), 11)
        # Dynamic target checks: works whether the live repo has 3 targets (12dd10f) or 4 targets (+Ios).
        expected_targets = {k.lower(): v for k, v in report.matrix["targets"].items() if k != "None"}
        self.assertEqual(report.matrix["catalogTargets"], expected_targets)
        self.assertEqual(report.matrix["packGuardTargets"], sorted(expected_targets.keys()))
        self.assertEqual(report.matrix["projectTargets"], sorted(expected_targets.keys()))
        self.assertEqual(report.matrix["platformTargets"], sorted(expected_targets.keys()))
        self.assertEqual(
            report.matrix["catalogTypes"],
            {"Texture": 1, "Prefab": 2, "float32": 3, "uint32": 4},
        )
        self.assertEqual(report.matrix["platformAbiTags"], {"development": 1, "shipping": 3})
        self.assertEqual(report.matrix["faultCount"], 28)

    def test_cli_json_and_human_output_on_real_repo(self) -> None:
        buf = io.StringIO()
        with redirect_stdout(buf):
            rc = parity.main(["--repo-root", str(REPO_ROOT), "--json"])
        self.assertEqual(rc, 0)
        payload = json.loads(buf.getvalue())
        self.assertTrue(payload["ok"])
        self.assertEqual(payload["checks_passed"], 11)
        self.assertEqual(payload["findings"], [])

        buf_text = io.StringIO()
        with redirect_stdout(buf_text):
            rc_text = parity.main(["--repo-root", str(REPO_ROOT)])
        self.assertEqual(rc_text, 0)
        self.assertIn("ABI & Enum Parity Audit: PASS (11/11 checks passed)", buf_text.getvalue())


class FourTargetCompatibilityTests(unittest.TestCase):
    def test_four_target_ios_switch_passes_strictly_with_zero_warnings(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_audited_files(Path(tmp))
            _upgrade_to_four_targets(root, pack_style="switch")
            report = parity.verify_abi_parity(root, strict_pack_header=True)
            self.assertTrue(report.ok, f"findings={report.findings}")
            self.assertEqual(report.warnings, ())
            self.assertEqual(
                report.matrix["catalogTargets"],
                {"windows": 1, "web": 2, "android": 3, "ios": 4},
            )
            self.assertEqual(
                report.matrix["packHeaderMap"],
                {"windows": 1, "web": 2, "android": 3, "ios": 4},
            )
            self.assertEqual(report.matrix["projectTargets"], ["android", "ios", "web", "windows"])

    def test_four_target_ios_helper_and_project_const_passes(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_audited_files(Path(tmp))
            _upgrade_to_four_targets(root, pack_style="helper", project_const=True)
            report = parity.verify_abi_parity(root, strict_pack_header=True)
            self.assertTrue(report.ok, f"findings={report.findings}")
            self.assertEqual(report.warnings, ())

    def test_four_target_ios_static_cast_passes(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_audited_files(Path(tmp))
            _upgrade_to_four_targets(root, pack_style="static_cast")
            report = parity.verify_abi_parity(root, strict_pack_header=True)
            self.assertTrue(report.ok, f"findings={report.findings}")
            self.assertTrue(report.matrix["packUsesStaticCast"])


class ParserUnitTests(unittest.TestCase):
    def test_cpp_enum_parser_handles_explicit_hex_and_comments(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            hdr = Path(tmp) / "sample.hpp"
            hdr.write_text(
                """
                #pragma once
                inline constexpr uint32_t kVersion = 0x02u;
                inline constexpr uint32_t kShift = 1u << 4;
                // enum class Ignored : uint32_t { Bad };
                /* enum class AlsoIgnored : uint32_t { Bad2 }; */
                enum class Sample : uint32_t {
                    None = 0,
                    First, // comment with = 99
                    Second = 0x02u,
                    Third
                };
                """,
                encoding="utf-8",
            )
            enums, consts = parity.parse_cpp_header(hdr)
            self.assertEqual(consts["kVersion"], ("uint32_t", 2))
            self.assertEqual(consts["kShift"], ("uint32_t", 16))
            self.assertEqual(list(enums.keys()), ["Sample"])
            self.assertEqual(
                enums["Sample"].entries,
                (("None", 0), ("First", 1), ("Second", 2), ("Third", 3)),
            )

    def test_csharp_parser_ignores_comments_and_strings(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_audited_files(Path(tmp))
            cs_path = root / parity.REQUIRED_FILES["csharp_wrapper"]
            cs_path.write_text(
                cs_path.read_text(encoding="utf-8")
                + '\n// NovaLangStatus.FakeComment NovaLangFakeRecord api->fakeComment(1, 2)\n'
                + '/* api->blockFake() NovaLangStatus.AlsoFake */\n',
                encoding="utf-8",
            )
            report = parity.verify_abi_parity(root)
            self.assertTrue(report.ok, f"comments caused false positive: {report.findings}")

    def test_split_top_level_args_nested_calls(self) -> None:
        args = parity._split_top_level_args("&scope, Foo(a, b), new int[] {1, 2}, &result")
        self.assertEqual(args, ["&scope", "Foo(a, b)", "new int[] {1, 2}", "&result"])
        self.assertEqual(parity._split_top_level_args("   "), [])

    def test_strict_json_rejects_duplicate_keys_and_nan(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p1 = Path(tmp) / "dup.json"
            p1.write_text('{"a": 1, "a": 2}', encoding="utf-8")
            with self.assertRaises(parity.ParityParseError):
                parity.parse_abi_json(p1)

            p2 = Path(tmp) / "nan.json"
            p2.write_text('{"a": NaN}', encoding="utf-8")
            with self.assertRaises(parity.ParityParseError):
                parity.parse_abi_json(p2)


class NegativeMutationTests(unittest.TestCase):
    def _run_mutated(self, mutator, *, strict_pack_header: bool = False) -> parity.ParityReport:
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_audited_files(Path(tmp))
            mutator(root)
            return parity.verify_abi_parity(root, strict_pack_header=strict_pack_header)

    def _assert_has_code(self, report: parity.ParityReport, expected_code: str) -> None:
        self.assertFalse(report.ok, f"expected failure with code {expected_code!r}, but report passed")
        codes = {f.code for f in report.findings}
        self.assertIn(expected_code, codes, f"expected {expected_code!r} in {codes}; findings={report.findings}")

    # --- Input / Parse failures ---
    def test_missing_required_file_fails_cleanly(self) -> None:
        def mutate(root: Path) -> None:
            (root / parity.REQUIRED_FILES["resources_hpp"]).unlink()

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "missing_file")

    def test_cli_returns_nonzero_on_failure(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = _clone_audited_files(Path(tmp))
            _mutate_text(root, "runtime_hpp", "kRuntimeVersion = 1;", "kRuntimeVersion = 2;")
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = parity.main(["--repo-root", str(root), "--json"])
            self.assertEqual(rc, 1)
            payload = json.loads(buf.getvalue())
            self.assertFalse(payload["ok"])
            self.assertTrue(any(f["code"] == "runtime_version_mismatch" for f in payload["findings"]))

    # --- pack.cpp & library_project.py mutations ---
    def test_strict_pack_header_catches_baseline_legacy_ternary(self) -> None:
        report = self._run_mutated(lambda _root: None, strict_pack_header=True)
        # Only expected to fail when the repo still has the legacy ternary.
        if report.matrix.get("catalogTargets") == {"windows": 1, "web": 2, "android": 3}:
            self._assert_has_code(report, "pack_header_target_mismatch")

    def test_pack_cpp_wrong_two_way_ternary_fails_even_without_strict_flag(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "pack_cpp",
                "    const uint8_t targetCode = TargetCode(directory.info.target);\n"
                "    if (!targetCode) {\n"
                "        return Fail(Status::Invalid, Fault::Argument, file);\n"
                "    }\n"
                "\n"
                "    // NPK1 v1 encodes a little-endian count, four reserved zero bytes and two independent pins.\n"
                "    uint8_t expected[kPackHeader] = {'N', 'P', 'K', '1', 1, 0};\n"
                "    expected[6] = targetCode;",
                "    // NPK1 v1 encodes a little-endian count, four reserved zero bytes and two independent pins.\n"
                "    uint8_t expected[kPackHeader] = {'N', 'P', 'K', '1', 1, 0};\n"
                "    expected[6] = directory.info.target == Target::Windows ? 1 : 9;",
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "pack_header_target_mismatch")

    def test_pack_cpp_missing_ios_in_four_target_tree_fails_closed(self) -> None:
        def mutate(root: Path) -> None:
            _upgrade_to_four_targets(root, pack_style="switch")
            _mutate_text(
                root,
                "pack_cpp",
                "    case Target::Ios: expected[6] = 4; break;\n",
                "",
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "pack_header_target_mismatch")

    def test_pack_cpp_wrong_ios_byte_fails_closed(self) -> None:
        def mutate(root: Path) -> None:
            _upgrade_to_four_targets(root, pack_style="switch")
            _mutate_text(
                root,
                "pack_cpp",
                "case Target::Ios: expected[6] = 4;",
                "case Target::Ios: expected[6] = 5;",
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "pack_header_target_mismatch")

    def test_pack_cpp_guard_missing_android_fails_closed(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "pack_cpp",
                "    case Target::Android:\n        return 3;\n",
                "",
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "pack_target_guard_drift")

    def test_library_project_target_whitelist_drift_fails_closed(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "library_project_py",
                '_TARGETS = ("windows", "web", "android", "ios")',
                '_TARGETS = ("windows", "web")',
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "library_project_targets_drift")

    def test_library_project_receipt_target_drift_fails_closed(self) -> None:
        def mutate(root: Path) -> None:
            _upgrade_to_four_targets(root, pack_style="switch")
            _mutate_text(
                root,
                "library_project_py",
                'receipt.get("target") in ("windows", "web", "android", "ios")',
                'receipt.get("target") in ("windows", "web", "android")',
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "library_project_targets_drift")

    def test_library_project_profile_whitelist_drift_fails_closed(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "library_project_py",
                'profile in ("development", "shipping")',
                'profile in ("development", "shipping", "staging")',
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "library_project_profiles_drift")

    # --- abi.json mutations ---
    def test_abi_duplicate_json_key_rejected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(root, "abi_json", '"Ok": 0,', '"Ok": 0, "Ok": 0,')

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "parse_error")

    def test_abi_status_gap_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_abi_json(root, lambda d: d["statusCodes"].__setitem__("InvalidUtf8", 99))

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "abi_noncontiguous_statuses")

    def test_abi_ok_nonzero_detected(self) -> None:
        def mutate(root: Path) -> None:
            def _swap(d: dict) -> None:
                d["statusCodes"]["Ok"] = 1
                d["statusCodes"]["Incompatible"] = 0
            _mutate_abi_json(root, _swap)

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "abi_ok_not_zero")
        self._assert_has_code(report, "status_ok_mismatch")

    def test_abi_call_convention_drift_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_abi_json(root, lambda d: d.__setitem__("callConvention", "stdcall"))

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "abi_invalid_call_convention")
        self._assert_has_code(report, "platform_language_abi_mismatch")

    def test_abi_version_drift_caught_against_platform(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_abi_json(root, lambda d: d.__setitem__("abiVersion", 2))

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "platform_language_abi_mismatch")

    def test_abi_runtime_version_drift_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_abi_json(root, lambda d: d.__setitem__("runtimeVersion", 2))

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "runtime_version_mismatch")

    def test_abi_missing_runtime_status_detected(self) -> None:
        def mutate(root: Path) -> None:
            def _drop(d: dict) -> None:
                ordered = [k for k in d["statusCodes"] if k != "Reentrant"]
                d["statusCodes"] = {k: i for i, k in enumerate(ordered)}
            _mutate_abi_json(root, _drop)

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "status_missing_in_abi")

    def test_abi_extra_unwired_api_function_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_abi_json(
                root,
                lambda d: d["functions"]["Api"].__setitem__("haloReset", ["u32", "const Scope*"]),
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "csharp_uncalled_api_function")

    def test_abi_function_arity_drift_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_abi_json(
                root,
                lambda d: d["functions"]["Api"].__setitem__(
                    "haloSetOpacity", ["u32", "const Scope*", "const HaloToken*", "HaloResult*"]
                ),
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "csharp_api_arity_mismatch")

    def test_abi_record_field_rename_caught_by_csharp_check(self) -> None:
        def mutate(root: Path) -> None:
            def _rename(d: dict) -> None:
                halo = d["records"]["HaloDefinition"]
                halo["alpha"] = halo.pop("opacity")
            _mutate_abi_json(root, _rename)

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "csharp_unknown_initializer_field")

    def test_abi_record_function_name_overlap_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_abi_json(root, lambda d: d["records"]["Api"].__setitem__("batch", "u32"))

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "abi_field_function_overlap")

    # --- Nova.Language.cs mutations ---
    def test_csharp_unknown_status_reference_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(root, "csharp_wrapper", "NovaLangStatus.Overflow", "NovaLangStatus.TimedOut")

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "csharp_unknown_status")

    def test_csharp_unknown_record_reference_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "csharp_wrapper",
                "public NovaLangScope Scope { get; }",
                "public NovaLangScope Scope { get; }\n    private NovaLangPhantom? _phantom;",
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "csharp_unknown_record")

    def test_csharp_unknown_api_call_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(root, "csharp_wrapper", "api->requestStop(&scope)", "api->haltNow(&scope)")

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "csharp_unknown_api_function")
        self._assert_has_code(report, "csharp_uncalled_api_function")

    def test_csharp_wrong_api_arg_count_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(root, "csharp_wrapper", "api->haloCommit(&scope, &token, &result)", "api->haloCommit(&scope, &token)")

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "csharp_api_arity_mismatch")

    def test_csharp_unknown_initializer_field_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(root, "csharp_wrapper", "opacity = opacity", "opacity = opacity,\n            extraField = 1u")

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "csharp_unknown_initializer_field")

    def test_csharp_unknown_member_access_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(root, "csharp_wrapper", "request.registration == Scope.registration", "request.bogusSlot == Scope.registration")

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "csharp_unknown_member_access")

    # --- runtime.hpp mutations ---
    def test_runtime_new_status_missing_from_abi_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(root, "runtime_hpp", "WrongThread, Reentrant", "WrongThread, Reentrant, TimedOut")

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "status_missing_in_abi")

    def test_runtime_status_wrong_underlying_type_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(root, "runtime_hpp", "enum class Status : uint32_t", "enum class Status : int32_t")

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "cpp_enum_underlying_type")

    def test_runtime_state_reorder_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "runtime_hpp",
                "Created, Starting, Ready, InFrame, Stopping, Stopped",
                "Created, Starting, Ready, InFrame, Stopped, Stopping",
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "runtime_state_sequence_drift")

    def test_runtime_version_constant_drift_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(root, "runtime_hpp", "kRuntimeVersion = 1;", "kRuntimeVersion = 3;")

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "runtime_version_mismatch")

    # --- resources.hpp mutations ---
    def test_resources_new_target_without_catalog_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "resources_hpp",
                "enum class Target : uint32_t { None, Windows, Web, Android, Ios };",
                "enum class Target : uint32_t { None, Windows, Web, Android, Ios, Linux };",
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "target_enum_drift")
        self._assert_has_code(report, "pack_target_guard_drift")

    def test_resources_kind_explicit_value_drift_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "resources_hpp",
                "enum class Kind : uint32_t { None, Texture, Prefab, Float32, UInt32 };",
                "enum class Kind : uint32_t { None, Texture, Prefab, Float32 = 9, UInt32 };",
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "cpp_enum_noncontiguous")
        self._assert_has_code(report, "kind_type_enum_drift")

    def test_resources_new_profile_without_platform_abi_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "resources_hpp",
                "enum class Profile : uint32_t { None, Development, Shipping };",
                "enum class Profile : uint32_t { None, Development, Shipping, Profiling };",
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "profile_abi_keys_drift")

    def test_resources_fault_duplicate_value_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(root, "resources_hpp", "    Digest,", "    Digest = 6,")

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "cpp_enum_duplicate_value")

    def test_resources_fault_removed_core_entry_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(root, "resources_hpp", "    Cancelled\n", "")

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "resources_fault_missing_core")

    # --- library_catalog.py mutations ---
    def test_catalog_target_value_drift_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "library_catalog_py",
                '_TARGET = {"windows": 1, "web": 2, "android": 3, "ios": 4}',
                '_TARGET = {"windows": 1, "web": 2, "android": 5, "ios": 4}',
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "target_enum_drift")

    def test_catalog_type_value_drift_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "library_catalog_py",
                '_TYPE = {"Texture": 1, "Prefab": 2, "float32": 3, "uint32": 4}',
                '_TYPE = {"Texture": 1, "Prefab": 2, "float32": 3, "uint32": 5}',
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "kind_type_enum_drift")

    def test_catalog_duplicate_dict_key_rejected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "library_catalog_py",
                '_TARGET = {"windows": 1, "web": 2, "android": 3, "ios": 4}',
                '_TARGET = {"windows": 1, "web": 2, "android": 3, "ios": 4, "web": 2}',
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "parse_error")

    # --- platform.py mutations ---
    def test_platform_abi_collision_between_profiles_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "platform_py",
                '_ABI = {"development": 1, "shipping": 3}',
                '_ABI = {"development": 1, "shipping": 1}',
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "platform_abi_collision")

    def test_platform_abi_zero_value_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "platform_py",
                '_ABI = {"development": 1, "shipping": 3}',
                '_ABI = {"development": 0, "shipping": 3}',
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "platform_abi_value_range")

    def test_platform_abi_extra_profile_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "platform_py",
                '_ABI = {"development": 1, "shipping": 3}',
                '_ABI = {"development": 1, "shipping": 3, "staging": 5}',
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "profile_abi_keys_drift")

    def test_platform_entry_target_drift_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(
                root,
                "platform_py",
                '"ios": ("NovaGame.ipa", "metal")}',
                '"ios": ("NovaGame.ipa", "metal"), "linux": ("NovaGame", "vulkan")}',
            )

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "platform_entry_targets_drift")

    def test_platform_language_abi_version_drift_detected(self) -> None:
        def mutate(root: Path) -> None:
            _mutate_text(root, "platform_py", 'meta["abiVersion"] == 1', 'meta["abiVersion"] == 2')

        report = self._run_mutated(mutate)
        self._assert_has_code(report, "platform_language_abi_mismatch")


if __name__ == "__main__":
    unittest.main()
